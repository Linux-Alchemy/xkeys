#include "tartarus_device.h"

#include "evdev_group.h"

#include <QDir>
#include <QMap>

#include <algorithm>
#include <libudev.h>
#include <linux/input-event-codes.h>

namespace xkeys
{
namespace
{
using namespace linux_input;

constexpr int vendorId = tartarusVendorId;
constexpr int productId = tartarusProductId;

InterfaceDescriptor inspect(udev_device *node, udev_device *usb)
{
    InterfaceDescriptor result;
    result.usbParent = utf8Text(udev_device_get_syspath(usb));
    result.syspath = utf8Text(udev_device_get_syspath(node));
    result.path = utf8Text(udev_device_get_devnode(node));
    result.vendor = hexSysattr(usb, "idVendor");
    result.product = hexSysattr(usb, "idProduct");
    result.deviceNumber = static_cast<quint64>(udev_device_get_devnum(node));

    auto *interface = udev_device_get_parent_with_subsystem_devtype(node, "usb", "usb_interface");
    auto *input = udev_device_get_parent_with_subsystem_devtype(node, "input", nullptr);
    if (!interface || !input) {
        return result;
    }
    result.interfaceNumber = hexSysattr(interface, "bInterfaceNumber");
    result.interfaceClass = hexSysattr(interface, "bInterfaceClass");
    result.interfaceSubclass = hexSysattr(interface, "bInterfaceSubClass");
    result.interfaceProtocol = hexSysattr(interface, "bInterfaceProtocol");
    const auto events = parseCapabilitySet(
        utf8Text(udev_device_get_sysattr_value(input, "capabilities/ev")), EV_CNT);
    const auto keys = parseCapabilitySet(
        utf8Text(udev_device_get_sysattr_value(input, "capabilities/key")), KEY_CNT);
    const auto relative = parseCapabilitySet(
        utf8Text(udev_device_get_sysattr_value(input, "capabilities/rel")), REL_CNT);
    if (!events || !keys || !relative) {
        return result;
    }
    result.events = *events;
    result.keys = *keys;
    result.relativeAxes = *relative;

    const auto charInfo = inspectCharDevice(result.path, result.deviceNumber);
    result.filesystemDevice = charInfo.filesystemDevice;
    result.inode = charInfo.inode;
    result.ctimeSeconds = charInfo.ctimeSeconds;
    result.ctimeNanoseconds = charInfo.ctimeNanoseconds;
    result.complete = charInfo.valid;
    result.readable = charInfo.readable;
    return result;
}

bool matchesRole(const InterfaceDescriptor &item)
{
    return matchesTartarusInterfaceRole({item.interfaceNumber, item.interfaceClass,
                                         item.interfaceSubclass, item.interfaceProtocol,
                                         item.events, item.keys, item.relativeAxes},
                                        item.interfaceNumber, true);
}
} // namespace

bool matchesTartarusInterfaceRole(const TartarusInterfaceCaps &item, int role,
                                  bool requireUsbInterfaceMeta)
{
    if (!item.events.contains(EV_KEY) || !item.events.contains(EV_SYN)) {
        return false;
    }
    const bool checkUsbMeta = requireUsbInterfaceMeta || item.interfaceNumber >= 0;
    if (checkUsbMeta && (item.interfaceNumber != role || item.interfaceClass != 3)) {
        return false;
    }
    switch (role) {
    case 0:
        return (!checkUsbMeta || (item.interfaceSubclass == 1 && item.interfaceProtocol == 1)) &&
               item.keys.contains(KEY_A) && item.keys.contains(KEY_Z) &&
               item.keys.contains(KEY_ENTER) && !item.events.contains(EV_REL);
    case 1:
        return (!checkUsbMeta || (item.interfaceSubclass == 0 && item.interfaceProtocol == 1)) &&
               item.keys.contains(KEY_A) && item.keys.contains(KEY_ENTER) &&
               item.events.contains(EV_REL) && item.relativeAxes.contains(REL_HWHEEL);
    case 2:
        return (!checkUsbMeta || (item.interfaceSubclass == 0 && item.interfaceProtocol == 2)) &&
               item.keys.contains(BTN_LEFT) && item.keys.contains(BTN_MIDDLE) &&
               item.events.contains(EV_REL) && item.relativeAxes.contains(REL_WHEEL);
    default:
        return false;
    }
}

bool isCompleteTartarusTopology(quint16 vendor, quint16 product,
                                const QList<TartarusInterfaceCaps> &interfaces,
                                bool requireUsbInterfaceMeta)
{
    if (vendor != tartarusVendorId || product != tartarusProductId || interfaces.size() != 3) {
        return false;
    }
    bool roleMatched[3] = {false, false, false};
    for (const auto &item : interfaces) {
        for (int role = 0; role < 3; ++role) {
            if (!roleMatched[role] &&
                matchesTartarusInterfaceRole(item, role, requireUsbInterfaceMeta)) {
                roleMatched[role] = true;
                break;
            }
        }
    }
    return roleMatched[0] && roleMatched[1] && roleMatched[2];
}

Result<DeviceInventory> inventoryTartarus()
{
    using Inventory = Result<DeviceInventory>;
    DeviceInventory inventory;
    const auto scan = enumerateUsbInputNodes([&inventory](udev_device *node, udev_device *usb) {
        if (hexSysattr(usb, "idVendor") == vendorId && hexSysattr(usb, "idProduct") == productId) {
            inventory.append(inspect(node, usb));
        }
    });
    if (!scan) {
        return Inventory::failure(scan.error().code, scan.error().message);
    }
    return Inventory::success(std::move(inventory));
}

Result<TartarusDescriptor> discoverTartarus(const DeviceInventory &inventory)
{
    using Selection = Result<TartarusDescriptor>;
    if (inventory.size() > maxInputNodes) {
        return Selection::failure(ErrorCode::Invalid,
                                  QStringLiteral("Input inventory is too large."));
    }
    QMap<QString, DeviceInventory> groups;
    for (const auto &item : inventory) {
        if (item.vendor != vendorId || item.product != productId ||
            item.syspath.startsWith(QStringLiteral("/sys/devices/virtual/"))) {
            continue;
        }
        if (!isPhysicalUsbParent(item.usbParent)) {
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
            !isEventPath(item.path) || !item.syspath.startsWith(item.usbParent + u'/') ||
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

Result<std::optional<ControlEvent>> decodeControl(const InputEvent &event,
                                                  const InterfaceDescriptor &source)
{
    using Decoded = Result<std::optional<ControlEvent>>;
    if (event.type == EV_SYN || event.type == EV_MSC || event.type == EV_LED) {
        return Decoded::success(std::nullopt);
    }

    auto decodeKey = [](const QString &controlId, int value) -> Decoded {
        if (value == 2) {
            return Decoded::success(std::nullopt);
        }
        if (value == 1) {
            return Decoded::success(ControlEvent{controlId, ControlEventType::Press});
        }
        if (value == 0) {
            return Decoded::success(ControlEvent{controlId, ControlEventType::Release});
        }
        return Decoded::failure(ErrorCode::Invalid,
                                QStringLiteral("Unexpected Tartarus key value."));
    };

    switch (source.interfaceNumber) {
    case 0:
        return Decoded::failure(
            ErrorCode::Invalid,
            QStringLiteral("Unexpected input event on Tartarus interface 0 (type %1, code %2).")
                .arg(event.type)
                .arg(event.code));
    case 1: {
        if (event.type != EV_KEY) {
            return Decoded::failure(
                ErrorCode::Invalid,
                QStringLiteral("Unexpected event type %1 on Tartarus interface 1.")
                    .arg(event.type));
        }
        static const QMap<int, QString> interfaceOneKeys{
            {KEY_1, QStringLiteral("key01")},         {KEY_2, QStringLiteral("key02")},
            {KEY_3, QStringLiteral("key03")},         {KEY_4, QStringLiteral("key04")},
            {KEY_5, QStringLiteral("key05")},         {KEY_TAB, QStringLiteral("key06")},
            {KEY_Q, QStringLiteral("key07")},         {KEY_W, QStringLiteral("key08")},
            {KEY_E, QStringLiteral("key09")},         {KEY_R, QStringLiteral("key10")},
            {KEY_CAPSLOCK, QStringLiteral("key11")},  {KEY_A, QStringLiteral("key12")},
            {KEY_S, QStringLiteral("key13")},         {KEY_D, QStringLiteral("key14")},
            {KEY_F, QStringLiteral("key15")},         {KEY_LEFTSHIFT, QStringLiteral("key16")},
            {KEY_Z, QStringLiteral("key17")},         {KEY_X, QStringLiteral("key18")},
            {KEY_C, QStringLiteral("key19")},         {KEY_LEFTALT, QStringLiteral("thumb")},
            {KEY_SPACE, QStringLiteral("paddle")},    {KEY_UP, QStringLiteral("dpadUp")},
            {KEY_RIGHT, QStringLiteral("dpadRight")}, {KEY_DOWN, QStringLiteral("dpadDown")},
            {KEY_LEFT, QStringLiteral("dpadLeft")},
        };
        const auto match = interfaceOneKeys.constFind(event.code);
        if (match == interfaceOneKeys.cend()) {
            return Decoded::failure(
                ErrorCode::Invalid,
                QStringLiteral("Unknown Tartarus control on interface 1 (code %1).")
                    .arg(event.code));
        }
        return decodeKey(match.value(), event.value);
    }
    case 2:
        if (event.type == EV_KEY) {
            if (event.code == BTN_MIDDLE) {
                return decodeKey(QStringLiteral("wheelClick"), event.value);
            }
            return Decoded::failure(
                ErrorCode::Invalid,
                QStringLiteral("Unknown Tartarus button on interface 2 (code %1).")
                    .arg(event.code));
        }
        if (event.type == EV_REL) {
            if (event.code == REL_WHEEL_HI_RES) {
                return Decoded::success(std::nullopt);
            }
            if (event.code == REL_WHEEL) {
                if (event.value == 0) {
                    return Decoded::success(std::nullopt);
                }
                const auto control =
                    event.value > 0 ? QStringLiteral("wheelUp") : QStringLiteral("wheelDown");
                return Decoded::success(ControlEvent{control, ControlEventType::Press});
            }
            return Decoded::failure(
                ErrorCode::Invalid,
                QStringLiteral("Unknown Tartarus relative axis on interface 2 (code %1).")
                    .arg(event.code));
        }
        return Decoded::failure(
            ErrorCode::Invalid,
            QStringLiteral("Unexpected event type %1 on Tartarus interface 2.").arg(event.type));
    default:
        return Decoded::failure(
            ErrorCode::Invalid,
            QStringLiteral("Unknown Tartarus interface %1.").arg(source.interfaceNumber));
    }
}

} // namespace xkeys
