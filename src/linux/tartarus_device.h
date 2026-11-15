#pragma once

#include "core/types.h"

#include <QSet>

namespace xkeys
{

// Metadata only. Neither inventory nor selection opens an input event descriptor.
struct InterfaceDescriptor {
    QString usbParent;
    QString syspath;
    QString path;
    int vendor = 0;
    int product = 0;
    int interfaceNumber = -1;
    int interfaceClass = -1;
    int interfaceSubclass = -1;
    int interfaceProtocol = -1;
    QSet<int> events;
    QSet<int> keys;
    QSet<int> relativeAxes;
    quint64 deviceNumber = 0;
    quint64 filesystemDevice = 0;
    quint64 inode = 0;
    qint64 ctimeSeconds = 0;
    qint64 ctimeNanoseconds = 0;
    bool complete = false;
    bool readable = false;

    bool operator==(const InterfaceDescriptor &) const = default;
};

using DeviceInventory = QList<InterfaceDescriptor>;

struct TartarusDescriptor {
    QString usbParent;
    // Ordered by USB interface number, never by event-node number.
    DeviceInventory interfaces;
};

Result<DeviceInventory> inventoryTartarus();
Result<TartarusDescriptor> discoverTartarus(const DeviceInventory &inventory);

} // namespace xkeys
