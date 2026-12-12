#include "keyboard_inventory.h"

#include "evdev_group.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <climits>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <linux/input-event-codes.h>

namespace xkeys::keyboard
{
namespace
{
using namespace linux_input;

constexpr qsizetype maxGroupNodes = 16;
constexpr int wordBits = sizeof(unsigned long) * CHAR_BIT;
constexpr int keychronVendor = 0x3434;
constexpr int q1MaxWired = 0x0810;
constexpr int keychronLink = 0xd030;

bool keyPresent(const QList<unsigned long> &bits, int code)
{
    return (bits.value(code / wordBits) & (1UL << (code % wordBits))) != 0;
}

bool keyboardBearing(const QList<unsigned long> &bits)
{
    for (int code = KEY_RESERVED + 1; code < KEY_CNT; ++code) {
        if (!keyPresent(bits, code)) {
            continue;
        }
        const char *name = libevdev_event_code_get_name(EV_KEY, code);
        if (code < BTN_MISC || (name && QByteArrayView(name).startsWith("KEY_"))) {
            return true;
        }
    }
    return false;
}

Interface inspect(udev_device *node, udev_device *usb)
{
    Interface result;
    result.parentId = utf8Text(udev_device_get_syspath(usb));
    result.product = utf8Text(udev_device_get_sysattr_value(usb, "product")).trimmed();
    result.serial = utf8Text(udev_device_get_sysattr_value(usb, "serial"));
    result.path = utf8Text(udev_device_get_devnode(node));
    result.syspath = utf8Text(udev_device_get_syspath(node));
    result.deviceNumber = static_cast<quint64>(udev_device_get_devnum(node));

    const int vendor = hexSysattr(usb, "idVendor");
    const int productId = hexSysattr(usb, "idProduct");
    const bool idsValid = vendor >= 0 && vendor <= 0xffff && productId >= 0 && productId <= 0xffff;
    result.vendor = idsValid ? vendor : 0;
    result.productId = idsValid ? productId : 0;

    auto *input = udev_device_get_parent_with_subsystem_devtype(node, "input", nullptr);
    result.capabilities =
        input ? utf8Text(udev_device_get_sysattr_value(input, "capabilities/key")) : QString{};
    const auto bits = parseCapabilityWords(result.capabilities, KEY_CNT);
    if (bits) {
        result.keyboard = keyboardBearing(*bits);
        result.typing =
            keyPresent(*bits, KEY_A) && keyPresent(*bits, KEY_Z) && keyPresent(*bits, KEY_ENTER);
    }
    if (input) {
        result.name = utf8Text(udev_device_get_sysattr_value(input, "name")).trimmed();
    }

    const auto charInfo = inspectCharDevice(result.path, result.deviceNumber);
    result.filesystemDevice = charInfo.filesystemDevice;
    result.inode = charInfo.inode;
    result.ctimeSeconds = charInfo.ctimeSeconds;
    result.ctimeNanoseconds = charInfo.ctimeNanoseconds;
    result.complete = isPhysicalUsbParent(result.parentId) && idsValid && input && bits &&
                      charInfo.valid && (!result.keyboard || !result.name.isEmpty());
    result.readable = charInfo.readable;
    return result;
}

QString fingerprint(const QString &groupId, QList<Interface> interfaces)
{
    std::ranges::sort(interfaces, {}, &Interface::syspath);
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << groupId << static_cast<qint32>(interfaces.size());
    for (const auto &item : std::as_const(interfaces)) {
        stream << item.parentId << item.vendor << item.productId << item.serial << item.syspath
               << item.path << item.deviceNumber << item.filesystemDevice << item.inode
               << item.ctimeSeconds << item.ctimeNanoseconds << item.name << item.capabilities
               << item.keyboard << item.typing;
    }
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

Group makeGroup(const QString &id, const QString &name, const QList<Interface> &nodes,
                const QString &unavailable = {})
{
    Group group;
    auto &selection = group.selection;
    selection.id = id;
    selection.name = name.isEmpty() ? QStringLiteral("USB keyboard") : name;

    bool complete = nodes.size() <= maxGroupNodes;
    bool readable = true;
    QSet<QString> paths;
    QSet<quint64> deviceNumbers;
    QMap<QString, std::pair<int, int>> parentDevices;
    for (const auto &interface : nodes) {
        const auto identity = std::pair{interface.vendor, interface.productId};
        if (!interface.complete || !isEventPath(interface.path) ||
            !interface.syspath.startsWith(interface.parentId + u'/') ||
            paths.contains(interface.path) || deviceNumbers.contains(interface.deviceNumber) ||
            parentDevices.value(interface.parentId, identity) != identity) {
            complete = false;
        }
        paths.insert(interface.path);
        deviceNumbers.insert(interface.deviceNumber);
        parentDevices.insert(interface.parentId, identity);
        if (interface.keyboard) {
            group.interfaces.append(interface);
            readable = readable && interface.readable;
        }
    }

    std::ranges::sort(group.interfaces, {}, &Interface::path);
    for (const auto &interface : std::as_const(group.interfaces)) {
        selection.nodes.append(interface.path);
        selection.interfaceNames.append(interface.name);
        if (interface.typing) {
            selection.typingNames.append(interface.name);
        }
    }

    selection.accessible =
        unavailable.isEmpty() && complete && readable && !selection.typingNames.isEmpty();
    if (selection.accessible) {
        selection.fingerprint = fingerprint(selection.id, nodes);
    } else if (!unavailable.isEmpty()) {
        selection.reason = unavailable;
    } else if (!complete || selection.typingNames.isEmpty()) {
        selection.reason =
            QStringLiteral("This USB keyboard group could not be verified completely.");
    } else {
        selection.reason =
            QStringLiteral("This session cannot read every interface of this keyboard.");
    }
    return group;
}

bool q1MaxRoute(const Interface &interface)
{
    return interface.vendor == keychronVendor &&
           (interface.productId == q1MaxWired || interface.productId == keychronLink);
}
} // namespace

bool Interface::sameIdentity(const Interface &other) const
{
    return complete && other.complete && parentId == other.parentId && path == other.path &&
           syspath == other.syspath && deviceNumber == other.deviceNumber &&
           vendor == other.vendor && productId == other.productId && name == other.name &&
           keyboard == other.keyboard && typing == other.typing && serial == other.serial &&
           capabilities == other.capabilities && filesystemDevice == other.filesystemDevice &&
           inode == other.inode && ctimeSeconds == other.ctimeSeconds &&
           ctimeNanoseconds == other.ctimeNanoseconds;
}

Result<QList<Group>> groupInterfaces(const QList<Interface> &interfaces)
{
    using Groups = Result<QList<Group>>;
    if (interfaces.size() > maxInputNodes) {
        return Groups::failure(
            ErrorCode::Invalid,
            QStringLiteral("Too many input interfaces to identify a keyboard safely."));
    }

    QMap<QString, QList<Interface>> usbGroups;
    for (const auto &interface : interfaces) {
        if (isPhysicalUsbParent(interface.parentId) &&
            !(interface.vendor == 0x1532 && interface.productId == 0x022b)) {
            usbGroups[interface.parentId].append(interface);
        }
    }

    QList<Group> groups;
    QList<Interface> q1MaxNodes;
    int wired = 0;
    int wireless = 0;
    bool incompleteRoute = false;
    for (auto it = usbGroups.cbegin(); it != usbGroups.cend(); ++it) {
        const auto &nodes = it.value();
        const bool hasTyping = std::ranges::any_of(nodes, &Interface::typing);
        const auto route = std::ranges::find_if(nodes, q1MaxRoute);
        if (route != nodes.end()) {
            if (route->productId == q1MaxWired) {
                ++wired;
            } else {
                ++wireless;
            }
            incompleteRoute = incompleteRoute || !hasTyping;
            q1MaxNodes.append(nodes);
        } else if (hasTyping) {
            groups.append(makeGroup(it.key(), nodes.first().product, nodes));
        }
    }

    if (!q1MaxNodes.isEmpty()) {
        QString name = QStringLiteral("Keychron Q1 Max — ");
        if (wired > 0 && wireless > 0) {
            name += QStringLiteral("wired / 2.4 GHz");
        } else {
            name += wired > 0 ? QStringLiteral("wired") : QStringLiteral("2.4 GHz");
        }
        QString unavailable;
        if (wired > 1 || wireless > 1) {
            unavailable = QStringLiteral("Multiple matching Keychron routes are connected. "
                                         "Disconnect the extra keyboard or receiver.");
        } else if (incompleteRoute) {
            unavailable = QStringLiteral("An attached Keychron keyboard route is incomplete.");
        }
        groups.append(
            makeGroup(QStringLiteral("keyboard:keychron-q1-max"), name, q1MaxNodes, unavailable));
    }

    std::ranges::sort(groups, [](const Group &first, const Group &second) {
        const int nameOrder =
            first.selection.name.compare(second.selection.name, Qt::CaseInsensitive);
        return nameOrder != 0 ? nameOrder < 0 : first.selection.id < second.selection.id;
    });
    return Groups::success(std::move(groups));
}

Result<QList<Group>> discoverGroups()
{
    using Groups = Result<QList<Group>>;
    QList<Interface> interfaces;
    const auto scan = enumerateUsbInputNodes([&interfaces](udev_device *node, udev_device *usb) {
        interfaces.append(inspect(node, usb));
    });
    if (!scan) {
        return Groups::failure(scan.error().code, scan.error().message);
    }
    return groupInterfaces(interfaces);
}

} // namespace xkeys::keyboard

namespace xkeys
{
Result<QList<KeyboardSelection>> discoverKeyboards()
{
    using Keyboards = Result<QList<KeyboardSelection>>;
    const auto groups = keyboard::discoverGroups();
    if (!groups) {
        return Keyboards::failure(groups.error().code, groups.error().message);
    }

    QList<KeyboardSelection> selections;
    for (const auto &group : groups.value()) {
        selections.append(group.selection);
    }
    return Keyboards::success(std::move(selections));
}
} // namespace xkeys
