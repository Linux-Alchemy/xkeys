#include "evdev_group.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace xkeys::linux_input
{

namespace
{
constexpr int wordBits = sizeof(unsigned long) * CHAR_BIT;
using Udev = UdevPtr;
using Enumeration = UdevEnumeratePtr;
using Device = UdevDevicePtr;
} // namespace

void UdevDeleter::operator()(udev *context) const
{
    if (context) {
        udev_unref(context);
    }
}

void UdevEnumerateDeleter::operator()(udev_enumerate *enumerator) const
{
    if (enumerator) {
        udev_enumerate_unref(enumerator);
    }
}

void UdevDeviceDeleter::operator()(udev_device *device) const
{
    if (device) {
        udev_device_unref(device);
    }
}

void UdevMonitorDeleter::operator()(udev_monitor *monitor) const
{
    if (monitor) {
        udev_monitor_unref(monitor);
    }
}

bool isRegularUser() { return getuid() != 0 && geteuid() == getuid(); }

void disableCoreDumps()
{
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    return;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    return;
#endif
#endif
    (void)prctl(PR_SET_DUMPABLE, 0);
}

bool isEventName(QStringView name)
{
    return name.startsWith(u"event") && name.size() > 5 &&
           std::ranges::all_of(name.sliced(5), [](QChar character) {
               return character >= u'0' && character <= u'9';
           });
}

bool isEventPath(const QString &path)
{
    return path.startsWith(QStringLiteral("/dev/input/")) &&
           isEventName(QStringView(path).sliced(11));
}

bool isPhysicalUsbParent(const QString &path)
{
    return path.startsWith(QStringLiteral("/sys/devices/")) &&
           !path.startsWith(QStringLiteral("/sys/devices/virtual/")) &&
           !path.contains(QChar::Null) && QDir::cleanPath(path) == path;
}

QString utf8Text(const char *value) { return QString::fromUtf8(value); }

int hexSysattr(udev_device *device, const char *name)
{
    bool valid = false;
    const int value = utf8Text(udev_device_get_sysattr_value(device, name)).toInt(&valid, 16);
    return valid ? value : -1;
}

std::optional<QList<unsigned long>> parseCapabilityWords(const QString &raw, int maxBits)
{
    const auto words = raw.split(u' ', Qt::SkipEmptyParts);
    if (words.isEmpty() || words.size() > (maxBits + wordBits - 1) / wordBits) {
        return std::nullopt;
    }
    QList<unsigned long> bits;
    bits.reserve(words.size());
    for (auto word = words.crbegin(); word != words.crend(); ++word) {
        bool valid = false;
        const auto value = word->toULong(&valid, 16);
        if (!valid) {
            return std::nullopt;
        }
        bits.append(value);
    }
    return bits;
}

std::optional<QSet<int>> parseCapabilitySet(const QString &raw, int maxBits)
{
    const auto words = parseCapabilityWords(raw, maxBits);
    if (!words) {
        return std::nullopt;
    }
    QSet<int> result;
    int offset = 0;
    for (const unsigned long value : *words) {
        for (int bit = 0; bit < wordBits; ++bit) {
            if ((value & (1UL << bit)) != 0) {
                if (offset + bit >= maxBits) {
                    return std::nullopt;
                }
                result.insert(offset + bit);
            }
        }
        offset += wordBits;
    }
    return result;
}

CharDeviceInfo inspectCharDevice(const QString &path, quint64 expectedDeviceNumber)
{
    CharDeviceInfo result;
    if (!isEventPath(path)) {
        return result;
    }
    const QByteArray encoded = QFile::encodeName(path);
    struct stat info{};
    if (lstat(encoded.constData(), &info) != 0 || !S_ISCHR(info.st_mode) ||
        static_cast<quint64>(info.st_rdev) != expectedDeviceNumber) {
        return result;
    }
    result.valid = true;
    result.readable = access(encoded.constData(), R_OK) == 0;
    result.filesystemDevice = static_cast<quint64>(info.st_dev);
    result.inode = static_cast<quint64>(info.st_ino);
    result.ctimeSeconds = info.st_ctim.tv_sec;
    result.ctimeNanoseconds = info.st_ctim.tv_nsec;
    return result;
}

int UdevMonitorHandle::fd() const { return monitor ? udev_monitor_get_fd(monitor.get()) : -1; }

void UdevMonitorHandle::reset()
{
    monitor.reset();
    udev.reset();
}

Result<void> enumerateInputNodes(const std::function<void(udev_device *node)> &visitor)
{
    const Udev context(udev_new());
    if (!context) {
        return Result<void>::failure(ErrorCode::Io,
                                     QStringLiteral("Cannot initialize input metadata discovery."));
    }
    const Enumeration enumeration(udev_enumerate_new(context.get()));
    if (!enumeration || udev_enumerate_add_match_subsystem(enumeration.get(), "input") < 0 ||
        udev_enumerate_scan_devices(enumeration.get()) < 0) {
        return Result<void>::failure(ErrorCode::Io,
                                     QStringLiteral("Cannot enumerate Linux input metadata."));
    }

    qsizetype count = 0;
    for (auto *entry = udev_enumerate_get_list_entry(enumeration.get()); entry;
         entry = udev_list_entry_get_next(entry)) {
        const char *syspath = udev_list_entry_get_name(entry);
        const QString path = utf8Text(syspath);
        if (!isEventName(QStringView(path).sliced(path.lastIndexOf(u'/') + 1))) {
            continue;
        }
        if (++count > maxInputNodes) {
            return Result<void>::failure(ErrorCode::Invalid,
                                         QStringLiteral("Too many input nodes to verify safely."));
        }
        const Device node(udev_device_new_from_syspath(context.get(), syspath));
        if (!node) {
            // Skip transient nodes that vanished mid-scan (for example an unrelated hot-unplugged
            // device); if a required Tartarus or keyboard interface vanished, group discovery will
            // detect the missing interface and fail closed.
            continue;
        }
        visitor(node.get());
    }
    return Result<void>::success();
}

Result<void>
enumerateUsbInputNodes(const std::function<void(udev_device *node, udev_device *usb)> &visitor)
{
    return enumerateInputNodes([&visitor](udev_device *node) {
        auto *usb = udev_device_get_parent_with_subsystem_devtype(node, "usb", "usb_device");
        if (usb) {
            visitor(node, usb);
        }
    });
}

UdevMonitorHandle openUdevMonitor(const QList<std::pair<const char *, const char *>> &filters)
{
    UdevPtr ctx(udev_new());
    if (!ctx) {
        return {};
    }
    UdevMonitorPtr monitor(udev_monitor_new_from_netlink(ctx.get(), "udev"));
    if (!monitor) {
        return {};
    }
    for (const auto &[subsystem, devtype] : filters) {
        if (udev_monitor_filter_add_match_subsystem_devtype(monitor.get(), subsystem, devtype) <
            0) {
            return {};
        }
    }
    if (udev_monitor_enable_receiving(monitor.get()) < 0) {
        return {};
    }
    const int fd = udev_monitor_get_fd(monitor.get());
    if (fd < 0) {
        return {};
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    const int fdFlags = ::fcntl(fd, F_GETFD, 0);
    if (fdFlags >= 0) {
        (void)::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
    }
    return {std::move(ctx), std::move(monitor)};
}

bool drainUdevMonitor(udev_monitor *monitor, int limit)
{
    if (!monitor) {
        return false;
    }
    bool received = false;
    for (int step = 0; step < limit; ++step) {
        const Device device(udev_monitor_receive_device(monitor));
        if (!device) {
            break;
        }
        received = true;
    }
    return received;
}

qint64 monotonicTimeUs()
{
    timespec value{};
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) {
        return -1;
    }
    return static_cast<qint64>(value.tv_sec) * 1000000 + value.tv_nsec / 1000;
}

bool writeBoundedFrame(int fd, const QByteArray &bytes, qsizetype maxBytes, int timeoutMs)
{
    if (bytes.isEmpty() || bytes.size() > maxBytes) {
        return false;
    }
    QElapsedTimer clock;
    clock.start();
    qsizetype written = 0;
    while (written < bytes.size()) {
        const qint64 remaining = timeoutMs - clock.elapsed();
        if (remaining <= 0) {
            return false;
        }
        pollfd output{fd, POLLOUT, 0};
        const int ready = poll(&output, 1, static_cast<int>(remaining));
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (ready == 0 || (output.revents & POLLOUT) == 0 ||
            (output.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return false;
        }
        const auto count = ::write(fd, bytes.constData() + written,
                                   static_cast<std::size_t>(bytes.size() - written));
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return false;
        }
        if (count == 0) {
            return false;
        }
        written += count;
    }
    return true;
}

void EvdevHandle::EvdevDeleter::operator()(libevdev *device) const { libevdev_free(device); }

EvdevHandle::EvdevHandle(EvdevHandle &&other) noexcept
    : m_fd(std::exchange(other.m_fd, -1)), m_device(std::move(other.m_device)),
      m_syncing(std::exchange(other.m_syncing, false))
{
}

EvdevHandle &EvdevHandle::operator=(EvdevHandle &&other) noexcept
{
    if (this != &other) {
        close();
        m_fd = std::exchange(other.m_fd, -1);
        m_device = std::move(other.m_device);
        m_syncing = std::exchange(other.m_syncing, false);
    }
    return *this;
}

EvdevHandle::~EvdevHandle() { close(); }

void EvdevHandle::close()
{
    m_device.reset();
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_syncing = false;
}

bool EvdevHandle::matches(const NodeIdentity &expected) const
{
    if (m_fd < 0) {
        return false;
    }
    struct stat metadata{};
    input_id id{};
    return fstat(m_fd, &metadata) == 0 && S_ISCHR(metadata.st_mode) &&
           static_cast<quint64>(metadata.st_rdev) == expected.deviceNumber &&
           static_cast<quint64>(metadata.st_dev) == expected.filesystemDevice &&
           static_cast<quint64>(metadata.st_ino) == expected.inode &&
           metadata.st_ctim.tv_sec == expected.ctimeSeconds &&
           metadata.st_ctim.tv_nsec == expected.ctimeNanoseconds &&
           ioctl(m_fd, EVIOCGID, &id) == 0 && id.bustype == BUS_USB &&
           id.vendor == expected.vendor && id.product == expected.product;
}

Result<void> EvdevHandle::open(const NodeIdentity &expected, const QString &openError,
                               const QString &identityError)
{
    close();
    const auto path = QFile::encodeName(expected.path);
    m_fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (m_fd < 0) {
        return Result<void>::failure(ErrorCode::Io, openError);
    }
    if (!matches(expected)) {
        close();
        return Result<void>::failure(ErrorCode::Invalid, identityError);
    }
    libevdev *device = nullptr;
    if (libevdev_new_from_fd(m_fd, &device) < 0) {
        close();
        return Result<void>::failure(ErrorCode::Io, openError);
    }
    m_device.reset(device);
    if (libevdev_set_clock_id(device, CLOCK_MONOTONIC) < 0) {
        close();
        return Result<void>::failure(ErrorCode::Invalid, identityError);
    }
    return Result<void>::success();
}

Result<void> EvdevHandle::grab(const QString &busyError, const QString &ioError)
{
    if (!m_device) {
        return Result<void>::failure(ErrorCode::Io, ioError);
    }
    const int result = libevdev_grab(m_device.get(), LIBEVDEV_GRAB);
    if (result == -EBUSY) {
        return Result<void>::failure(ErrorCode::Conflict, busyError);
    }
    if (result < 0) {
        return Result<void>::failure(ErrorCode::Io, ioError);
    }
    return Result<void>::success();
}

Result<bool> EvdevHandle::neutral(bool checkHats, const QString &ioError,
                                  const QString &disconnectedError) const
{
    if (m_fd < 0 || !m_device) {
        return Result<bool>::failure(ErrorCode::Io, ioError);
    }
    std::array<unsigned char, (KEY_CNT + CHAR_BIT - 1) / CHAR_BIT> bits{};
    if (ioctl(m_fd, EVIOCGKEY(bits.size()), bits.data()) < 0) {
        if (errno == ENODEV && !disconnectedError.isEmpty()) {
            return Result<bool>::failure(ErrorCode::NotFound, disconnectedError);
        }
        return Result<bool>::failure(ErrorCode::Io, ioError);
    }
    if (std::ranges::any_of(bits, [](unsigned char byte) { return byte != 0; })) {
        return Result<bool>::success(false);
    }
    if (checkHats) {
        for (int axis = ABS_HAT0X; axis <= ABS_HAT3Y; ++axis) {
            if (libevdev_has_event_code(m_device.get(), EV_ABS, axis)) {
                input_absinfo value{};
                if (ioctl(m_fd, EVIOCGABS(axis), &value) < 0) {
                    return Result<bool>::failure(ErrorCode::Io, ioError);
                }
                if (value.value != 0) {
                    return Result<bool>::success(false);
                }
            }
        }
    }
    return Result<bool>::success(true);
}

Result<ReadStatus> EvdevHandle::nextEvent(input_event &event, const QString &ioError)
{
    using Status = Result<ReadStatus>;
    if (!m_device) {
        return Status::failure(ErrorCode::Io, ioError);
    }
    const unsigned int mode = m_syncing ? LIBEVDEV_READ_FLAG_SYNC : LIBEVDEV_READ_FLAG_NORMAL;
    const int result = libevdev_next_event(m_device.get(), mode, &event);
    if (result == -EAGAIN) {
        if (m_syncing) {
            m_syncing = false;
            return Status::success(ReadStatus::Ignored);
        }
        return Status::success(ReadStatus::Empty);
    }
    if (result == -EINTR) {
        return Status::success(ReadStatus::Ignored);
    }
    if (result == -ENODEV) {
        m_syncing = false;
        return Status::success(ReadStatus::Disconnected);
    }
    if (result < 0) {
        m_syncing = false;
        return Status::failure(ErrorCode::Io, ioError);
    }
    if (m_syncing) {
        return Status::success(ReadStatus::Ignored);
    }
    if (result == LIBEVDEV_READ_STATUS_SYNC) {
        m_syncing = true;
        return Status::success(ReadStatus::SyncDropped);
    }
    return Status::success(ReadStatus::Event);
}

} // namespace xkeys::linux_input
