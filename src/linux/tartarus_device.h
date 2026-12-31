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

struct InputEvent {
    int type = 0;
    int code = 0;
    int value = 0;
};

inline constexpr quint16 tartarusVendorId = 0x1532;
inline constexpr quint16 tartarusProductId = 0x022b;

struct TartarusInterfaceCaps {
    int interfaceNumber = -1;
    int interfaceClass = -1;
    int interfaceSubclass = -1;
    int interfaceProtocol = -1;
    QSet<int> events;
    QSet<int> keys;
    QSet<int> relativeAxes;
};

bool matchesTartarusInterfaceRole(const TartarusInterfaceCaps &item, int role,
                                  bool requireUsbInterfaceMeta = true);
bool isCompleteTartarusTopology(quint16 vendor, quint16 product,
                                const QList<TartarusInterfaceCaps> &interfaces,
                                bool requireUsbInterfaceMeta = true);

Result<DeviceInventory> inventoryTartarus();
Result<TartarusDescriptor> discoverTartarus(const DeviceInventory &inventory);
// Decodes one verified Tartarus V2 raw event.
// Returns std::nullopt for expected non-control events (EV_SYN, EV_MSC,
// REL_WHEEL_HI_RES, EV_KEY autorepeat value==2, REL_WHEEL value==0).
// Returns ErrorCode::Invalid for unknown or unexpected events on any interface.
Result<std::optional<ControlEvent>> decodeControl(const InputEvent &event,
                                                  const InterfaceDescriptor &source);

} // namespace xkeys
