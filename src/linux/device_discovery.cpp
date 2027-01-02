#include "device_discovery.h"

#include "evdev_group.h"
#include "tartarus_device.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QIODevice>
#include <QMap>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <libudev.h>
#include <linux/input-event-codes.h>
#include <linux/input.h>
#include <optional>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace xkeys::pad
{
namespace
{
using namespace linux_input;

constexpr int udevDrainLimit = 256;
constexpr int topologyDebounceMs = 150;
constexpr quint16 keychronVendor = 0x3434;
constexpr quint16 keychronLinkProduct = 0xd030;
constexpr quint16 logitechVendor = 0x046d;
constexpr quint16 yubicoVendor = 0x1050;

QString collapseWhitespace(const QString &raw)
{
    QString result;
    result.reserve(raw.size());
    bool inSpace = true;
    for (const QChar ch : raw) {
        if (ch.isSpace()) {
            if (!inSpace) {
                result.append(u' ');
                inSpace = true;
            }
            continue;
        }
        if (ch.isNull() || ch < u' ' || ch == QChar(0x7f)) {
            continue;
        }
        result.append(ch);
        inSpace = false;
    }
    if (result.endsWith(u' ')) {
        result.chop(1);
    }
    return result;
}

QString cleanDeviceName(const QString &raw)
{
    QString cleaned = collapseWhitespace(raw);
    const QStringList words = cleaned.split(u' ', Qt::SkipEmptyParts);
    if (words.size() >= 3 && words.at(0).compare(words.at(1), Qt::CaseInsensitive) == 0) {
        cleaned = words.mid(1).join(u' ');
    }
    if (cleaned.size() > maxDeviceNameLength) {
        cleaned = cleaned.left(maxDeviceNameLength).trimmed();
    }
    return cleaned;
}

QString stripBluetoothProfileSuffix(const QString &name)
{
    constexpr QLatin1StringView avrcpSuffix(" (avrcp)");
    if (name.size() > avrcpSuffix.size() && name.endsWith(avrcpSuffix, Qt::CaseInsensitive)) {
        return name.left(name.size() - avrcpSuffix.size()).trimmed();
    }
    return name;
}

QString physBase(const QString &phys)
{
    const QString trimmed = phys.trimmed();
    const qsizetype inputMarker = trimmed.lastIndexOf(QStringLiteral("/input"));
    if (inputMarker > 0) {
        return trimmed.left(inputMarker);
    }
    return trimmed;
}

// Removes ephemeral /input/inputN/eventM (or /inputN/eventM, /eventM) suffixes so
// fallback syspaths never embed volatile kernel numbering into stable IDs or group keys.
QString stripInputSyspathSuffix(const QString &syspath)
{
    QString trimmed = syspath.trimmed();
    const qsizetype inputSubdir = trimmed.lastIndexOf(QStringLiteral("/input/input"));
    if (inputSubdir > 0) {
        return trimmed.left(inputSubdir);
    }
    const qsizetype inputLeaf = trimmed.lastIndexOf(QStringLiteral("/input"));
    if (inputLeaf > 0) {
        const QStringView tail = QStringView(trimmed).sliced(inputLeaf + 6);
        const qsizetype slash = tail.indexOf(u'/');
        const QStringView digits = slash >= 0 ? tail.left(slash) : tail;
        if (!digits.isEmpty() &&
            std::ranges::all_of(digits, [](QChar c) { return c >= u'0' && c <= u'9'; })) {
            return trimmed.left(inputLeaf);
        }
    }
    const qsizetype eventLeaf = trimmed.lastIndexOf(QStringLiteral("/event"));
    if (eventLeaf > 0 && isEventName(QStringView(trimmed).sliced(eventLeaf + 1))) {
        return trimmed.left(eventLeaf);
    }
    return trimmed;
}

bool hasUsefulCapabilities(const RawInputNode &node)
{
    const bool hasKeys = node.evBits.contains(EV_KEY) && !node.keyBits.isEmpty();
    const bool hasRel = node.evBits.contains(EV_REL) && !node.relBits.isEmpty();
    const bool hasAbs = node.evBits.contains(EV_ABS) && !node.absBits.isEmpty();
    return hasKeys || hasRel || hasAbs;
}

bool isCameraOnly(const RawInputNode &node)
{
    if (!node.evBits.contains(EV_KEY) || node.keyBits.isEmpty() ||
        (node.evBits.contains(EV_REL) && !node.relBits.isEmpty()) ||
        (node.evBits.contains(EV_ABS) && !node.absBits.isEmpty())) {
        return false;
    }
    static const QSet<int> cameraKeys{
        KEY_CAMERA,    KEY_CAMERA_FOCUS, KEY_CAMERA_ZOOMIN, KEY_CAMERA_ZOOMOUT,
        KEY_CAMERA_UP, KEY_CAMERA_DOWN,  KEY_CAMERA_LEFT,   KEY_CAMERA_RIGHT,
    };
    return std::ranges::all_of(node.keyBits, [](int code) { return cameraKeys.contains(code); });
}

bool isExcludedNode(const RawInputNode &node)
{
    if (node.eventPath.isEmpty() || node.isVirtual || node.busType == BUS_VIRTUAL) {
        return true;
    }

    const QString trimmedName = collapseWhitespace(node.name);
    const QString lowerName = trimmedName.toLower();

    if (lowerName.startsWith(QStringLiteral("xkeys virtual")) ||
        lowerName.startsWith(QStringLiteral("input-remapper"))) {
        return true;
    }

    if (lowerName == QStringLiteral("power button") ||
        lowerName == QStringLiteral("sleep button") || lowerName == QStringLiteral("lid switch") ||
        lowerName == QStringLiteral("video bus") || lowerName == QStringLiteral("pc speaker")) {
        return true;
    }

    if (node.phys.trimmed().compare(QStringLiteral("ALSA"), Qt::CaseInsensitive) == 0) {
        return true;
    }

    if (node.vendor == yubicoVendor || lowerName.contains(QStringLiteral("yubikey")) ||
        lowerName.contains(QStringLiteral("yubico")) ||
        lowerName.contains(QStringLiteral("fido")) ||
        lowerName.contains(QStringLiteral("nitrokey")) ||
        lowerName.contains(QStringLiteral("solokey")) ||
        lowerName.contains(QStringLiteral("onlykey")) ||
        lowerName.contains(QStringLiteral("titan security key"))) {
        return true;
    }

    if (!hasUsefulCapabilities(node) || isCameraOnly(node)) {
        return true;
    }

    return false;
}

bool isCompleteTartarusGroup(const QList<RawInputNode> &nodes)
{
    if (nodes.size() != 3 || nodes.first().busType != BUS_USB) {
        return false;
    }
    QList<TartarusInterfaceCaps> caps;
    caps.reserve(nodes.size());
    for (const auto &node : nodes) {
        caps.append({node.interfaceNumber, node.interfaceClass, node.interfaceSubclass,
                     node.interfaceProtocol, node.evBits, node.keyBits, node.relBits});
    }
    return isCompleteTartarusTopology(nodes.first().vendor, nodes.first().product, caps, false);
}

bool isMouseNode(const RawInputNode &node)
{
    return node.evBits.contains(EV_REL) && node.relBits.contains(REL_X) &&
           node.relBits.contains(REL_Y) && node.evBits.contains(EV_KEY) &&
           node.keyBits.contains(BTN_LEFT);
}

bool isKeyboardNode(const RawInputNode &node)
{
    return node.evBits.contains(EV_KEY) && node.keyBits.contains(KEY_A) &&
           node.keyBits.contains(KEY_Z);
}

bool isPrimaryInterface(const RawInputNode &node)
{
    if (node.interfaceNumber >= 0) {
        return node.interfaceNumber == 0;
    }
    return node.phys.trimmed().endsWith(QStringLiteral("/input0"), Qt::CaseInsensitive);
}

DeviceClass classifyGroup(const QList<RawInputNode> &nodes, const QString &specId)
{
    if (specId == QStringLiteral("razer-tartarus-v2")) {
        return DeviceClass::Keypad;
    }

    QSet<int> allKeys;
    QSet<int> allAbs;
    bool hasMouse = false;
    bool hasKeyboard = false;
    bool primaryPureKeyboard = false;
    bool hasKeyboardNamedInterface = false;
    bool hasMouseNamedInterface = false;

    for (const auto &node : nodes) {
        allKeys.unite(node.keyBits);
        allAbs.unite(node.absBits);
        const bool nodeMouse = isMouseNode(node);
        const bool nodeKeyboard = isKeyboardNode(node);
        hasMouse = hasMouse || nodeMouse;
        hasKeyboard = hasKeyboard || nodeKeyboard;
        if (isPrimaryInterface(node) && nodeKeyboard && !nodeMouse) {
            primaryPureKeyboard = true;
        }
        const QString lowerName = collapseWhitespace(node.name).toLower();
        if (lowerName.contains(QStringLiteral("keyboard"))) {
            hasKeyboardNamedInterface = true;
        }
        if (lowerName.contains(QStringLiteral("mouse"))) {
            hasMouseNamedInterface = true;
        }
    }

    if (allKeys.contains(BTN_STYLUS) || allKeys.contains(BTN_STYLUS2) ||
        allKeys.contains(BTN_TOOL_PEN)) {
        return DeviceClass::Tablet;
    }

    if (allAbs.contains(ABS_MT_POSITION_X) ||
        (allKeys.contains(BTN_TOOL_FINGER) && allAbs.contains(ABS_X) && allAbs.contains(ABS_Y))) {
        return DeviceClass::Touchpad;
    }

    static const QSet<int> gamepadButtons{
        BTN_SOUTH, BTN_EAST,   BTN_NORTH, BTN_WEST, BTN_TL,     BTN_TR,     BTN_TL2,
        BTN_TR2,   BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR,
    };
    const bool hasGamepadButton = std::ranges::any_of(
        gamepadButtons, [&allKeys](int code) { return allKeys.contains(code); });
    if (hasGamepadButton && allAbs.contains(ABS_X) && allAbs.contains(ABS_Y)) {
        return DeviceClass::Gamepad;
    }

    if (hasMouse && hasKeyboard) {
        const auto &first = nodes.first();
        const bool knownKeyboardReceiver =
            first.vendor == keychronVendor && first.product == keychronLinkProduct;
        if (knownKeyboardReceiver || primaryPureKeyboard ||
            (hasKeyboardNamedInterface && !hasMouseNamedInterface)) {
            return DeviceClass::Keyboard;
        }
        return DeviceClass::Mouse;
    }
    if (hasMouse) {
        return DeviceClass::Mouse;
    }
    if (hasKeyboard) {
        return DeviceClass::Keyboard;
    }

    static const QSet<int> mediaKeys{
        KEY_MUTE,   KEY_VOLUMEDOWN,  KEY_VOLUMEUP, KEY_PLAYPAUSE,    KEY_STOPCD,
        KEY_PLAYCD, KEY_PAUSECD,     KEY_NEXTSONG, KEY_PREVIOUSSONG, KEY_MICMUTE,
        KEY_MEDIA,  KEY_FASTFORWARD, KEY_REWIND,
    };
    const bool hasMediaKey =
        std::ranges::any_of(mediaKeys, [&allKeys](int code) { return allKeys.contains(code); });
    if (hasMediaKey) {
        return DeviceClass::Media;
    }

    return DeviceClass::Other;
}

DeviceTransport classifyTransport(const QList<RawInputNode> &nodes, const QString &cleanName)
{
    const auto &first = nodes.first();
    if (first.busType == BUS_BLUETOOTH) {
        return DeviceTransport::Bluetooth;
    }
    if (first.busType == BUS_USB) {
        if ((first.vendor == keychronVendor && first.product == keychronLinkProduct) ||
            (first.vendor == logitechVendor &&
             (first.product == 0xc52b || first.product == 0xc548 || first.product == 0xc539 ||
              first.product == 0xc547))) {
            return DeviceTransport::WirelessReceiver;
        }
        const QString lower = cleanName.toLower();
        if (lower.contains(QStringLiteral("receiver")) ||
            lower.contains(QStringLiteral("dongle")) ||
            lower.contains(QStringLiteral("wireless")) || lower.contains(QStringLiteral("2.4g")) ||
            lower.contains(QStringLiteral("2.4 ghz")) ||
            lower.contains(QStringLiteral("unifying")) ||
            lower.contains(QStringLiteral("lightspeed")) ||
            lower.contains(QStringLiteral("hyperspeed")) ||
            lower.contains(QStringLiteral("slipstream")) ||
            lower.contains(QStringLiteral("keychron link"))) {
            return DeviceTransport::WirelessReceiver;
        }
        return DeviceTransport::Usb;
    }
    return DeviceTransport::Other;
}

QString pickGroupName(const QList<RawInputNode> &nodes)
{
    const bool bluetooth = nodes.first().busType == BUS_BLUETOOTH;
    QStringList candidates;
    candidates.reserve(nodes.size());
    for (const auto &node : nodes) {
        QString candidate = cleanDeviceName(node.name);
        if (bluetooth) {
            candidate = stripBluetoothProfileSuffix(candidate);
        }
        if (!candidate.isEmpty()) {
            candidates.append(candidate);
        }
    }
    if (candidates.isEmpty()) {
        return QStringLiteral("HID Device %1:%2")
            .arg(nodes.first().vendor, 4, 16, u'0')
            .arg(nodes.first().product, 4, 16, u'0');
    }
    std::ranges::sort(candidates, [](const QString &a, const QString &b) {
        if (a.size() != b.size()) {
            return a.size() < b.size();
        }
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return candidates.first();
}

QString makeStableDeviceId(const QString &groupKey, const QList<RawInputNode> &nodes,
                           const QString &groupName)
{
    const auto &first = nodes.first();
    QString canonicalUniq;
    QString canonicalTopology;

    for (const auto &node : nodes) {
        const QString u = node.uniq.trimmed().toLower();
        if (!u.isEmpty() && (canonicalUniq.isEmpty() || u < canonicalUniq)) {
            canonicalUniq = u;
        }
    }

    if (first.busType == BUS_BLUETOOTH) {
        canonicalTopology =
            !canonicalUniq.isEmpty() ? canonicalUniq : first.phys.trimmed().toLower();
    } else if (first.busType == BUS_USB) {
        for (const auto &node : nodes) {
            QString topo = !node.usbParent.trimmed().isEmpty() ? node.usbParent.trimmed()
                                                               : physBase(node.phys);
            if (topo.isEmpty() && canonicalUniq.isEmpty()) {
                topo = stripInputSyspathSuffix(node.syspath);
            }
            if (!topo.isEmpty() && (canonicalTopology.isEmpty() || topo < canonicalTopology)) {
                canonicalTopology = topo;
            }
        }
    } else if (canonicalUniq.isEmpty()) {
        for (const auto &node : nodes) {
            QString topo = physBase(node.phys);
            if (topo.isEmpty()) {
                topo = stripInputSyspathSuffix(node.syspath);
            }
            if (!topo.isEmpty() && (canonicalTopology.isEmpty() || topo < canonicalTopology)) {
                canonicalTopology = topo;
            }
        }
    }

    // Feed the normalized grouping discriminator (which never contains eventN/inputN) so
    // distinct groups (such as two unmatched empty-uniq Bluetooth devices on one adapter)
    // always produce distinct stable IDs.
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << first.busType << first.vendor << first.product << canonicalUniq << canonicalTopology
           << groupKey
           << (canonicalTopology.isEmpty() && canonicalUniq.isEmpty() ? groupName : QString{});
    const QString digest =
        QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex())
            .left(12);

    return QStringLiteral("dev:%1:%2:%3:%4")
        .arg(first.busType, 4, 16, u'0')
        .arg(first.vendor, 4, 16, u'0')
        .arg(first.product, 4, 16, u'0')
        .arg(digest);
}

AccessState computeAccessState(const QList<RawInputNode> &nodes)
{
    qsizetype readableCount = 0;
    for (const auto &node : nodes) {
        if (node.readable) {
            ++readableCount;
        }
    }
    if (readableCount == 0) {
        return AccessState::NoAccess;
    }
    if (readableCount == nodes.size()) {
        return AccessState::Ready;
    }
    return AccessState::PartialAccess;
}

constexpr int maxSysfsReadBytes = 4096;

struct DirGuard {
    DIR *dir = nullptr;
    explicit DirGuard(DIR *handle) : dir(handle) {}
    ~DirGuard()
    {
        if (dir) {
            ::closedir(dir);
        }
    }
    DirGuard(const DirGuard &) = delete;
    DirGuard &operator=(const DirGuard &) = delete;
};

std::optional<QString> readSysfsText(const QString &path)
{
    const QByteArray encoded = QFile::encodeName(path);
    const int fd = ::open(encoded.constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return std::nullopt;
    }
    std::array<char, maxSysfsReadBytes> buffer{};
    qsizetype total = 0;
    while (total < static_cast<qsizetype>(buffer.size())) {
        const ssize_t n =
            ::read(fd, buffer.data() + total, static_cast<std::size_t>(buffer.size() - total));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return std::nullopt;
        }
        total += static_cast<qsizetype>(n);
    }
    ::close(fd);
    return QString::fromUtf8(buffer.data(), total).trimmed();
}

int readSysfsHex(const QString &path)
{
    const auto text = readSysfsText(path);
    if (!text || text->isEmpty()) {
        return -1;
    }
    bool valid = false;
    const int value = text->toInt(&valid, 16);
    return valid ? value : -1;
}

std::optional<quint64> parseSysfsDevNum(const QString &devText)
{
    const qsizetype colon = devText.indexOf(u':');
    if (colon <= 0 || colon + 1 >= devText.size()) {
        return std::nullopt;
    }
    bool okMajor = false;
    bool okMinor = false;
    const unsigned int maj = QStringView(devText).left(colon).toUInt(&okMajor, 10);
    const unsigned int min = QStringView(devText).sliced(colon + 1).toUInt(&okMinor, 10);
    if (!okMajor || !okMinor) {
        return std::nullopt;
    }
    return static_cast<quint64>(makedev(maj, min));
}

std::optional<QSet<int>> readOptionalSysfsCap(const QString &path, int maxBits)
{
    const auto text = readSysfsText(path);
    if (!text || text->isEmpty()) {
        return QSet<int>{};
    }
    return parseCapabilitySet(*text, maxBits);
}

bool ueventHasDevType(const QString &dirPath, QLatin1StringView devType)
{
    const auto text = readSysfsText(dirPath + QStringLiteral("/uevent"));
    if (!text) {
        return false;
    }
    const QString target = QStringLiteral("DEVTYPE=") + devType;
    qsizetype start = 0;
    while (start < text->size()) {
        const qsizetype nl = text->indexOf(u'\n', start);
        const QStringView line = nl < 0 ? QStringView(*text).sliced(start)
                                        : QStringView(*text).sliced(start, nl - start);
        if (line == target) {
            return true;
        }
        if (nl < 0) {
            break;
        }
        start = nl + 1;
    }
    return false;
}

class UdevDeviceDiscovery final : public DeviceDiscovery
{
  public:
    explicit UdevDeviceDiscovery(QObject *parent = nullptr) : DeviceDiscovery(parent)
    {
        m_debounce.setSingleShot(true);
        m_debounce.setInterval(topologyDebounceMs);
        connect(&m_debounce, &QTimer::timeout, this, [this] {
            m_cache.reset();
            emit devicesChanged();
        });
        startMonitor();
    }

    ~UdevDeviceDiscovery() override
    {
        m_debounce.stop();
        if (m_notifier) {
            m_notifier->setEnabled(false);
            m_notifier->disconnect(this);
            delete m_notifier;
            m_notifier = nullptr;
        }
        m_monitor.reset();
    }

    Result<QList<DiscoveredDevice>> list() const override
    {
        using Devices = Result<QList<DiscoveredDevice>>;
        if (m_notifier && m_cache.has_value()) {
            return Devices::success(*m_cache);
        }

        const DirGuard classDir(::opendir("/sys/class/input"));
        if (!classDir.dir) {
            return Devices::failure(ErrorCode::Io,
                                    QStringLiteral("Cannot enumerate Linux input metadata."));
        }

        QList<RawInputNode> nodes;
        qsizetype count = 0;
        while (const dirent *entry = ::readdir(classDir.dir)) {
            const QString name = QString::fromUtf8(entry->d_name);
            if (!isEventName(name)) {
                continue;
            }
            if (++count > maxInputNodes) {
                return Devices::failure(ErrorCode::Invalid,
                                        QStringLiteral("Too many input nodes to verify safely."));
            }

            const QByteArray linkPath =
                QFile::encodeName(QStringLiteral("/sys/class/input/") + name);
            std::array<char, PATH_MAX> resolved{};
            if (!::realpath(linkPath.constData(), resolved.data())) {
                continue;
            }
            const QString syspath = QString::fromUtf8(resolved.data());
            const auto devText = readSysfsText(syspath + QStringLiteral("/dev"));
            if (!devText) {
                continue;
            }
            const auto devnum = parseSysfsDevNum(*devText);
            if (!devnum) {
                continue;
            }

            const QString devnode = QStringLiteral("/dev/input/") + name;
            const auto charInfo = inspectCharDevice(devnode, *devnum);
            if (!charInfo.valid) {
                continue;
            }

            const qsizetype lastSlash = syspath.lastIndexOf(u'/');
            if (lastSlash <= 0) {
                continue;
            }
            const QString inputDir = syspath.left(lastSlash);
            const int bus = readSysfsHex(inputDir + QStringLiteral("/id/bustype"));
            const int vendor = readSysfsHex(inputDir + QStringLiteral("/id/vendor"));
            const int product = readSysfsHex(inputDir + QStringLiteral("/id/product"));
            if (bus < 0 || bus > 0xffff || vendor < 0 || vendor > 0xffff || product < 0 ||
                product > 0xffff) {
                continue;
            }

            const auto evBits =
                readOptionalSysfsCap(inputDir + QStringLiteral("/capabilities/ev"), EV_CNT);
            const auto keyBits =
                readOptionalSysfsCap(inputDir + QStringLiteral("/capabilities/key"), KEY_CNT);
            const auto relBits =
                readOptionalSysfsCap(inputDir + QStringLiteral("/capabilities/rel"), REL_CNT);
            const auto absBits =
                readOptionalSysfsCap(inputDir + QStringLiteral("/capabilities/abs"), ABS_CNT);
            if (!evBits || !keyBits || !relBits || !absBits) {
                continue;
            }

            RawInputNode item;
            item.eventPath = devnode;
            item.name = readSysfsText(inputDir + QStringLiteral("/name")).value_or(QString{});
            item.busType = static_cast<quint16>(bus);
            item.vendor = static_cast<quint16>(vendor);
            item.product = static_cast<quint16>(product);
            item.phys = readSysfsText(inputDir + QStringLiteral("/phys")).value_or(QString{});
            item.uniq = readSysfsText(inputDir + QStringLiteral("/uniq")).value_or(QString{});
            item.syspath = syspath;
            item.evBits = *evBits;
            item.keyBits = *keyBits;
            item.relBits = *relBits;
            item.absBits = *absBits;
            item.readable = charInfo.readable;
            item.isVirtual = syspath.startsWith(QStringLiteral("/sys/devices/virtual/")) &&
                             item.busType != BUS_BLUETOOTH;

            if (!syspath.startsWith(QStringLiteral("/sys/devices/virtual/"))) {
                QString cur = inputDir;
                bool foundInterface = false;
                bool foundUsbDevice = false;
                for (int depth = 0; depth < 8 && !foundUsbDevice; ++depth) {
                    const qsizetype slash = cur.lastIndexOf(u'/');
                    if (slash <= 12) { // Stop at "/sys/devices"
                        break;
                    }
                    cur = cur.left(slash);
                    if (!foundInterface &&
                        ueventHasDevType(cur, QLatin1StringView("usb_interface"))) {
                        foundInterface = true;
                        item.interfaceNumber =
                            readSysfsHex(cur + QStringLiteral("/bInterfaceNumber"));
                        item.interfaceClass =
                            readSysfsHex(cur + QStringLiteral("/bInterfaceClass"));
                        item.interfaceSubclass =
                            readSysfsHex(cur + QStringLiteral("/bInterfaceSubClass"));
                        item.interfaceProtocol =
                            readSysfsHex(cur + QStringLiteral("/bInterfaceProtocol"));
                    } else if (ueventHasDevType(cur, QLatin1StringView("usb_device"))) {
                        foundUsbDevice = true;
                        item.usbParent = cur;
                    }
                }
            }
            nodes.append(std::move(item));
        }

        auto grouped = classifyAndGroupDevices(nodes);
        if (m_notifier) {
            m_cache = grouped;
        }
        return Devices::success(std::move(grouped));
    }

  private:
    void startMonitor()
    {
        m_monitor =
            openUdevMonitor({{"input", nullptr}, {"usb", "usb_device"}, {"bluetooth", nullptr}});
        const int fd = m_monitor.fd();
        if (fd < 0) {
            return;
        }
        m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated, this,
                &UdevDeviceDiscovery::onMonitorReadable);
    }

    void onMonitorReadable()
    {
        if (drainUdevMonitor(m_monitor.monitor.get(), udevDrainLimit)) {
            m_cache.reset();
            m_debounce.start();
        }
    }

    UdevMonitorHandle m_monitor;
    QSocketNotifier *m_notifier = nullptr;
    QTimer m_debounce;
    mutable std::optional<QList<DiscoveredDevice>> m_cache;
};

} // namespace

QList<DiscoveredDevice> classifyAndGroupDevices(const QList<RawInputNode> &nodes)
{
    QList<RawInputNode> filtered;
    filtered.reserve(nodes.size());
    for (const auto &node : nodes) {
        if (!isExcludedNode(node)) {
            filtered.append(node);
        }
    }
    if (filtered.isEmpty()) {
        return {};
    }

    // Sort deterministically before grouping so input order never affects output.
    std::ranges::sort(filtered, [](const RawInputNode &a, const RawInputNode &b) {
        if (a.busType != b.busType) {
            return a.busType < b.busType;
        }
        if (a.vendor != b.vendor) {
            return a.vendor < b.vendor;
        }
        if (a.product != b.product) {
            return a.product < b.product;
        }
        if (a.usbParent != b.usbParent) {
            return a.usbParent < b.usbParent;
        }
        if (a.phys != b.phys) {
            return a.phys < b.phys;
        }
        if (a.uniq != b.uniq) {
            return a.uniq < b.uniq;
        }
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return stripInputSyspathSuffix(a.syspath) < stripInputSyspathSuffix(b.syspath);
    });

    QMap<QString, QList<RawInputNode>> groups;
    QList<RawInputNode> btEmptyUniq;

    for (const auto &node : std::as_const(filtered)) {
        const QString uniq = node.uniq.trimmed().toLower();
        if (node.busType == BUS_BLUETOOTH) {
            if (uniq.isEmpty()) {
                btEmptyUniq.append(node);
            } else {
                const QString key = QStringLiteral("bt|%1|%2|%3")
                                        .arg(node.vendor, 4, 16, u'0')
                                        .arg(node.product, 4, 16, u'0')
                                        .arg(uniq);
                groups[key].append(node);
            }
            continue;
        }

        if (node.busType == BUS_USB) {
            QString topology = !node.usbParent.trimmed().isEmpty() ? node.usbParent.trimmed()
                                                                   : physBase(node.phys);
            if (topology.isEmpty() && uniq.isEmpty()) {
                topology = stripInputSyspathSuffix(node.syspath);
            }
            const QString key = QStringLiteral("usb|%1|%2|%3|%4")
                                    .arg(node.vendor, 4, 16, u'0')
                                    .arg(node.product, 4, 16, u'0')
                                    .arg(uniq, topology);
            groups[key].append(node);
            continue;
        }

        QString topology = !uniq.isEmpty() ? uniq : physBase(node.phys);
        if (topology.isEmpty()) {
            topology = stripInputSyspathSuffix(node.syspath);
        }
        const QString key = QStringLiteral("bus%1|%2|%3|%4")
                                .arg(node.busType, 4, 16, u'0')
                                .arg(node.vendor, 4, 16, u'0')
                                .arg(node.product, 4, 16, u'0')
                                .arg(topology);
        groups[key].append(node);
    }

    // Attach empty-uniq Bluetooth AVRCP siblings when they uniquely match an existing
    // Bluetooth group with the same VID:PID, adapter phys MAC, and cleaned base name.
    for (const auto &node : std::as_const(btEmptyUniq)) {
        const QString baseName = stripBluetoothProfileSuffix(cleanDeviceName(node.name));
        const QString adapterPhys = node.phys.trimmed().toLower();
        QString matchedKey;
        int matchCount = 0;

        for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
            if (!it.key().startsWith(QStringLiteral("bt|"))) {
                continue;
            }
            const auto &sibling = it.value().first();
            if (sibling.vendor != node.vendor || sibling.product != node.product) {
                continue;
            }
            if (!adapterPhys.isEmpty() && sibling.phys.trimmed().toLower() != adapterPhys) {
                continue;
            }
            const QString siblingBase = stripBluetoothProfileSuffix(cleanDeviceName(sibling.name));
            if (siblingBase.compare(baseName, Qt::CaseInsensitive) == 0) {
                matchedKey = it.key();
                ++matchCount;
            }
        }

        if (matchCount == 1) {
            groups[matchedKey].append(node);
        } else {
            const QString key = QStringLiteral("bt-phys|%1:%2|%3|%4")
                                    .arg(node.vendor, 4, 16, u'0')
                                    .arg(node.product, 4, 16, u'0')
                                    .arg(adapterPhys, baseName.toLower());
            groups[key].append(node);
        }
    }

    QList<DiscoveredDevice> result;
    result.reserve(groups.size());

    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const auto &groupNodes = it.value();
        if (groupNodes.isEmpty()) {
            continue;
        }
        const auto &first = groupNodes.first();
        const QString name = pickGroupName(groupNodes);
        const QString specId =
            isCompleteTartarusGroup(groupNodes) ? QStringLiteral("razer-tartarus-v2") : QString{};

        DiscoveredDevice device;
        device.id = makeStableDeviceId(it.key(), groupNodes, name);
        device.specId = specId;
        device.name = name;
        device.vendor = first.vendor;
        device.product = first.product;
        device.transport = classifyTransport(groupNodes, name);
        device.deviceClass = classifyGroup(groupNodes, specId);
        device.access = computeAccessState(groupNodes);
        device.interfaceCount = static_cast<int>(groupNodes.size());
        result.append(std::move(device));
    }

    std::ranges::sort(result, [](const DiscoveredDevice &a, const DiscoveredDevice &b) {
        const int nameOrder = a.name.compare(b.name, Qt::CaseInsensitive);
        return nameOrder != 0 ? nameOrder < 0 : a.id < b.id;
    });

    // Enforce deterministic ID uniqueness even under hash collision.
    QMap<QString, int> idCounts;
    for (auto &device : result) {
        const int count = ++idCounts[device.id];
        if (count > 1) {
            device.id = QStringLiteral("%1:%2").arg(device.id).arg(count);
        }
    }

    // Disambiguate identical display names deterministically ("Name", "Name (2)", "Name (3)")
    // while strictly preserving maxDeviceNameLength.
    QMap<QString, int> nameCounts;
    for (auto &device : result) {
        const QString key = device.name.toLower();
        const int count = ++nameCounts[key];
        if (count > 1) {
            const QString suffix = QStringLiteral(" (%1)").arg(count);
            QString base = device.name;
            if (base.size() + suffix.size() > maxDeviceNameLength) {
                base = base.left(std::max<qsizetype>(1, maxDeviceNameLength - suffix.size()))
                           .trimmed();
            }
            device.name = base + suffix;
        }
    }

    return result;
}

std::unique_ptr<DeviceDiscovery> createUdevDeviceDiscovery(QObject *parent)
{
    return std::make_unique<UdevDeviceDiscovery>(parent);
}

} // namespace xkeys::pad
