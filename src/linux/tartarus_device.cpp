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

constexpr int vendorId = 0x1532;
constexpr int productId = 0x022b;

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

} // namespace xkeys
