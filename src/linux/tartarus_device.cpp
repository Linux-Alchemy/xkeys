#include "tartarus_device.h"

#include <QDir>
#include <QFile>
#include <QMap>

#include <algorithm>
#include <climits>
#include <libudev.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace xkeys
{
namespace
{
constexpr int vendorId = 0x1532;
constexpr int productId = 0x022b;
constexpr qsizetype maxNodes = 256;
constexpr int wordBits = sizeof(unsigned long) * CHAR_BIT;
using Udev = std::unique_ptr<udev, decltype(&udev_unref)>;
using Enumeration = std::unique_ptr<udev_enumerate, decltype(&udev_enumerate_unref)>;
using Device = std::unique_ptr<udev_device, decltype(&udev_device_unref)>;

QString text(const char *value) { return QString::fromUtf8(value); }

int hexAttribute(udev_device *device, const char *name)
{
    bool valid = false;
    const int value = text(udev_device_get_sysattr_value(device, name)).toInt(&valid, 16);
    return valid ? value : -1;
}

bool eventName(QStringView name)
{
    return name.startsWith(u"event") && name.size() > 5 &&
           std::ranges::all_of(name.sliced(5), [](QChar character) {
               return character >= u'0' && character <= u'9';
           });
}

bool physicalParent(const QString &path)
{
    return path.startsWith(QStringLiteral("/sys/devices/")) &&
           !path.startsWith(QStringLiteral("/sys/devices/virtual/")) &&
           !path.contains(QChar::Null) && QDir::cleanPath(path) == path;
}

std::optional<QSet<int>> bitmap(udev_device *device, const char *name, int count)
{
    const auto words =
        text(udev_device_get_sysattr_value(device, name)).split(u' ', Qt::SkipEmptyParts);
    if (words.isEmpty() || words.size() > (count + wordBits - 1) / wordBits) {
        return std::nullopt;
    }
    QSet<int> result;
    int offset = 0;
    for (auto word = words.crbegin(); word != words.crend(); ++word, offset += wordBits) {
        bool valid = false;
        const auto value = word->toULong(&valid, 16);
        if (!valid) {
            return std::nullopt;
        }
        for (int bit = 0; bit < wordBits; ++bit) {
            if ((value & (1UL << bit)) != 0) {
                if (offset + bit >= count) {
                    return std::nullopt;
                }
                result.insert(offset + bit);
            }
        }
    }
    return result;
}

InterfaceDescriptor inspect(udev_device *node, udev_device *usb)
{
    InterfaceDescriptor result;
    result.usbParent = text(udev_device_get_syspath(usb));
    result.syspath = text(udev_device_get_syspath(node));
    result.path = text(udev_device_get_devnode(node));
    result.vendor = hexAttribute(usb, "idVendor");
    result.product = hexAttribute(usb, "idProduct");
    result.deviceNumber = static_cast<quint64>(udev_device_get_devnum(node));

    auto *interface = udev_device_get_parent_with_subsystem_devtype(node, "usb", "usb_interface");
    auto *input = udev_device_get_parent_with_subsystem_devtype(node, "input", nullptr);
    if (!interface || !input) {
        return result;
    }
    result.interfaceNumber = hexAttribute(interface, "bInterfaceNumber");
    result.interfaceClass = hexAttribute(interface, "bInterfaceClass");
    result.interfaceSubclass = hexAttribute(interface, "bInterfaceSubClass");
    result.interfaceProtocol = hexAttribute(interface, "bInterfaceProtocol");
    const auto events = bitmap(input, "capabilities/ev", EV_CNT);
    const auto keys = bitmap(input, "capabilities/key", KEY_CNT);
    const auto relative = bitmap(input, "capabilities/rel", REL_CNT);
    if (!events || !keys || !relative) {
        return result;
    }
    result.events = *events;
    result.keys = *keys;
    result.relativeAxes = *relative;

    struct stat info{};
    const QByteArray path = QFile::encodeName(result.path);
    const bool characterDevice = lstat(path.constData(), &info) == 0 && S_ISCHR(info.st_mode) &&
                                 static_cast<quint64>(info.st_rdev) == result.deviceNumber;
    if (characterDevice) {
        result.filesystemDevice = static_cast<quint64>(info.st_dev);
        result.inode = static_cast<quint64>(info.st_ino);
        result.ctimeSeconds = info.st_ctim.tv_sec;
        result.ctimeNanoseconds = info.st_ctim.tv_nsec;
    }
    result.complete = characterDevice;
    result.readable = characterDevice && access(path.constData(), R_OK) == 0;
    return result;
}

bool matchesRole(const InterfaceDescriptor &item)
{
    if (item.interfaceClass != 3 || !item.events.contains(EV_KEY) ||
        !item.events.contains(EV_SYN)) {
        return false;
    }
    switch (item.interfaceNumber) {
    case 0:
        return item.interfaceSubclass == 1 && item.interfaceProtocol == 1 &&
               item.keys.contains(KEY_A) && item.keys.contains(KEY_Z) &&
               item.keys.contains(KEY_ENTER) && !item.events.contains(EV_REL);
    case 1:
        return item.interfaceSubclass == 0 && item.interfaceProtocol == 1 &&
               item.keys.contains(KEY_A) && item.keys.contains(KEY_ENTER) &&
               item.events.contains(EV_REL) && item.relativeAxes.contains(REL_HWHEEL);
    case 2:
        return item.interfaceSubclass == 0 && item.interfaceProtocol == 2 &&
               item.keys.contains(BTN_LEFT) && item.keys.contains(BTN_MIDDLE) &&
               item.events.contains(EV_REL) && item.relativeAxes.contains(REL_WHEEL);
    default:
        return false;
    }
}
} // namespace

Result<DeviceInventory> inventoryTartarus()
{
    using Inventory = Result<DeviceInventory>;
    const Udev context(udev_new(), udev_unref);
    const Enumeration enumeration(context ? udev_enumerate_new(context.get()) : nullptr,
                                  udev_enumerate_unref);
    if (!enumeration || udev_enumerate_add_match_subsystem(enumeration.get(), "input") < 0 ||
        udev_enumerate_scan_devices(enumeration.get()) < 0) {
        return Inventory::failure(ErrorCode::Io,
                                  QStringLiteral("Cannot enumerate input metadata."));
    }
    DeviceInventory inventory;
    qsizetype count = 0;
    for (auto *entry = udev_enumerate_get_list_entry(enumeration.get()); entry;
         entry = udev_list_entry_get_next(entry)) {
        const char *syspath = udev_list_entry_get_name(entry);
        const QString path = text(syspath);
        if (!eventName(QStringView(path).sliced(path.lastIndexOf(u'/') + 1))) {
            continue;
        }
        if (++count > maxNodes) {
            return Inventory::failure(ErrorCode::Invalid,
                                      QStringLiteral("Too many input nodes to verify the pad."));
        }
        const Device node(udev_device_new_from_syspath(context.get(), syspath), udev_device_unref);
        if (!node) {
            return Inventory::failure(ErrorCode::Io,
                                      QStringLiteral("Input topology changed. Refresh discovery."));
        }
        auto *usb = udev_device_get_parent_with_subsystem_devtype(node.get(), "usb", "usb_device");
        if (usb && hexAttribute(usb, "idVendor") == vendorId &&
            hexAttribute(usb, "idProduct") == productId) {
            inventory.append(inspect(node.get(), usb));
        }
    }
    return Inventory::success(std::move(inventory));
}

Result<TartarusDescriptor> discoverTartarus(const DeviceInventory &inventory)
{
    using Selection = Result<TartarusDescriptor>;
    if (inventory.size() > maxNodes) {
        return Selection::failure(ErrorCode::Invalid,
                                  QStringLiteral("Input inventory is too large."));
    }
    QMap<QString, DeviceInventory> groups;
    for (const auto &item : inventory) {
        if (item.vendor != vendorId || item.product != productId ||
            item.syspath.startsWith(QStringLiteral("/sys/devices/virtual/"))) {
            continue;
        }
        if (!physicalParent(item.usbParent)) {
            return Selection::failure(ErrorCode::Invalid,
                                      QStringLiteral("Cannot verify the Tartarus USB parent."));
        }
        groups[item.usbParent].append(item);
    }
    if (groups.isEmpty()) {
        return Selection::failure(ErrorCode::NotFound,
                                  QStringLiteral("No physical Tartarus V2 found."));
    }
    if (groups.size() != 1) {
        return Selection::failure(
            ErrorCode::Conflict,
            QStringLiteral("Multiple Tartarus V2 pads found. Connect only one."));
    }
    auto interfaces = groups.first();
    if (interfaces.size() != 3) {
        return Selection::failure(
            ErrorCode::Invalid,
            QStringLiteral("The Tartarus interface group is incomplete or unexpected."));
    }
    std::ranges::sort(interfaces, {}, &InterfaceDescriptor::interfaceNumber);
    QSet<QString> paths;
    QSet<quint64> devices;
    for (qsizetype index = 0; index < interfaces.size(); ++index) {
        const auto &item = interfaces[index];
        if (!item.complete || item.interfaceNumber != index || !matchesRole(item) ||
            !item.path.startsWith(QStringLiteral("/dev/input/")) ||
            !eventName(QStringView(item.path).sliced(11)) ||
            !item.syspath.startsWith(item.usbParent + u'/') ||
            QDir::cleanPath(item.syspath) != item.syspath || item.syspath.contains(QChar::Null) ||
            paths.contains(item.path) || devices.contains(item.deviceNumber)) {
            return Selection::failure(
                ErrorCode::Invalid,
                QStringLiteral("The Tartarus interface identity or capabilities changed."));
        }
        paths.insert(item.path);
        devices.insert(item.deviceNumber);
    }
    if (std::ranges::any_of(interfaces, [](const auto &item) { return !item.readable; })) {
        return Selection::failure(
            ErrorCode::Io, QStringLiteral("This session cannot read every Tartarus interface."));
    }
    return Selection::success({groups.firstKey(), std::move(interfaces)});
}

} // namespace xkeys
