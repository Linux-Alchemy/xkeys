#pragma once

#include "core/types.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

#include <memory>

namespace xkeys::pad
{

using xkeys::AccessState;
using xkeys::DeviceClass;
using xkeys::DeviceTransport;
using xkeys::DiscoveredDevice;

// Metadata-only snapshot of one /sys/class/input/eventN node.
// Never requires opening /dev/input/event*.
struct RawInputNode {
    QString eventPath;
    QString name;
    quint16 busType = 0;
    quint16 vendor = 0;
    quint16 product = 0;
    QString phys;
    QString uniq;
    QString usbParent;
    QString syspath;
    QSet<int> evBits;
    QSet<int> keyBits;
    QSet<int> relBits;
    QSet<int> absBits;
    bool readable = false;
    bool isVirtual = false;
    int interfaceNumber = -1;
    int interfaceClass = -1;
    int interfaceSubclass = -1;
    int interfaceProtocol = -1;
};

// Pure grouping, classification, access aggregation, and noise-exclusion pipeline.
QList<DiscoveredDevice> classifyAndGroupDevices(const QList<RawInputNode> &nodes);

// Unprivileged, metadata-only physical HID discovery seam.
class DeviceDiscovery : public QObject
{
    Q_OBJECT

  public:
    explicit DeviceDiscovery(QObject *parent = nullptr) : QObject(parent) {}
    ~DeviceDiscovery() override = default;

    virtual Result<QList<DiscoveredDevice>> list() const = 0;

  signals:
    void devicesChanged();
};

std::unique_ptr<DeviceDiscovery> createUdevDeviceDiscovery(QObject *parent = nullptr);

} // namespace xkeys::pad
