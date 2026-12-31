#pragma once

#include "core/types.h"

#include <QByteArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringView>

#include <functional>
#include <linux/input.h>
#include <memory>
#include <optional>
#include <utility>

struct libevdev;
struct udev;
struct udev_device;
struct udev_enumerate;
struct udev_monitor;

namespace xkeys::linux_input
{

struct UdevDeleter {
    void operator()(udev *context) const;
};
struct UdevEnumerateDeleter {
    void operator()(udev_enumerate *enumerator) const;
};
struct UdevDeviceDeleter {
    void operator()(udev_device *device) const;
};
struct UdevMonitorDeleter {
    void operator()(udev_monitor *monitor) const;
};

using UdevPtr = std::unique_ptr<udev, UdevDeleter>;
using UdevEnumeratePtr = std::unique_ptr<udev_enumerate, UdevEnumerateDeleter>;
using UdevDevicePtr = std::unique_ptr<udev_device, UdevDeviceDeleter>;
using UdevMonitorPtr = std::unique_ptr<udev_monitor, UdevMonitorDeleter>;

inline constexpr qsizetype maxInputNodes = 256;

struct NodeIdentity {
    QString path;
    quint64 deviceNumber = 0;
    quint64 filesystemDevice = 0;
    quint64 inode = 0;
    qint64 ctimeSeconds = 0;
    qint64 ctimeNanoseconds = 0;
    int vendor = 0;
    int product = 0;
};

struct CharDeviceInfo {
    bool valid = false;
    bool readable = false;
    quint64 filesystemDevice = 0;
    quint64 inode = 0;
    qint64 ctimeSeconds = 0;
    qint64 ctimeNanoseconds = 0;
};

enum class ReadStatus { Empty, Ignored, Event, SyncDropped, Disconnected };

bool isRegularUser();
void disableCoreDumps();
bool isEventName(QStringView name);
bool isEventPath(const QString &path);
bool isPhysicalUsbParent(const QString &path);
QString utf8Text(const char *value);
int hexSysattr(udev_device *device, const char *name);

std::optional<QList<unsigned long>> parseCapabilityWords(const QString &raw, int maxBits);
std::optional<QSet<int>> parseCapabilitySet(const QString &raw, int maxBits);
CharDeviceInfo inspectCharDevice(const QString &path, quint64 expectedDeviceNumber);

struct UdevMonitorHandle {
    UdevPtr udev;
    UdevMonitorPtr monitor;

    int fd() const;
    explicit operator bool() const { return monitor != nullptr; }
    void reset();
};

Result<void> enumerateInputNodes(const std::function<void(udev_device *node)> &visitor);
Result<void>
enumerateUsbInputNodes(const std::function<void(udev_device *node, udev_device *usb)> &visitor);
UdevMonitorHandle openUdevMonitor(const QList<std::pair<const char *, const char *>> &filters);
bool drainUdevMonitor(udev_monitor *monitor, int limit = 256);

qint64 monotonicTimeUs();
bool writeBoundedFrame(int fd, const QByteArray &bytes, qsizetype maxBytes, int timeoutMs = 100);

class EvdevHandle
{
  public:
    EvdevHandle() = default;
    EvdevHandle(const EvdevHandle &) = delete;
    EvdevHandle &operator=(const EvdevHandle &) = delete;
    EvdevHandle(EvdevHandle &&other) noexcept;
    EvdevHandle &operator=(EvdevHandle &&other) noexcept;
    ~EvdevHandle();

    Result<void> open(const NodeIdentity &expected, const QString &openError,
                      const QString &identityError);
    Result<void> grab(const QString &busyError, const QString &ioError);
    bool matches(const NodeIdentity &expected) const;
    Result<bool> neutral(bool checkHats, const QString &ioError,
                         const QString &disconnectedError = {}) const;
    Result<ReadStatus> nextEvent(input_event &event, const QString &ioError);
    void close();

    int fd() const { return m_fd; }
    libevdev *device() const { return m_device.get(); }
    bool isOpen() const { return m_fd >= 0; }

  private:
    struct EvdevDeleter {
        void operator()(libevdev *device) const;
    };

    int m_fd = -1;
    std::unique_ptr<libevdev, EvdevDeleter> m_device;
    bool m_syncing = false;
};

} // namespace xkeys::linux_input
