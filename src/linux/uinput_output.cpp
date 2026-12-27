#include "uinput_output.h"

#include "evdev_group.h"

#include <QElapsedTimer>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace xkeys::pad
{
namespace
{
using namespace linux_input;

bool virtualKeyboardReady(udev *ctx, const QString &syspathPrefix)
{
    if (!ctx || !syspathPrefix.startsWith(QStringLiteral("/sys/devices/virtual/input/"))) {
        return false;
    }
    UdevEnumeratePtr enumerator(udev_enumerate_new(ctx));
    if (!enumerator || udev_enumerate_add_match_subsystem(enumerator.get(), "input") < 0 ||
        udev_enumerate_scan_devices(enumerator.get()) < 0) {
        return false;
    }
    const QString prefixWithSlash = syspathPrefix + u'/';
    for (auto *entry = udev_enumerate_get_list_entry(enumerator.get()); entry != nullptr;
         entry = udev_list_entry_get_next(entry)) {
        const char *syspath = udev_list_entry_get_name(entry);
        if (!syspath) {
            continue;
        }
        const QString path = utf8Text(syspath);
        if (!path.startsWith(prefixWithSlash)) {
            continue;
        }
        UdevDevicePtr node(udev_device_new_from_syspath(ctx, syspath));
        if (!node) {
            continue;
        }
        const QString devnode = utf8Text(udev_device_get_devnode(node.get()));
        if (!isEventPath(devnode) || udev_device_get_is_initialized(node.get()) != 1) {
            continue;
        }
        const QByteArray encoded = devnode.toUtf8();
        struct stat metadata{};
        if (::lstat(encoded.constData(), &metadata) == 0 && S_ISCHR(metadata.st_mode)) {
            return true;
        }
    }
    return false;
}

bool waitForVirtualKeyboardReady(udev *ctx, udev_monitor *monitor, const QString &syspathPrefix)
{
    if (!ctx || syspathPrefix.isEmpty()) {
        return false;
    }
    if (virtualKeyboardReady(ctx, syspathPrefix)) {
        return true;
    }

    const int monitorFd = monitor ? udev_monitor_get_fd(monitor) : -1;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 500) {
        const int remaining = static_cast<int>(std::max<qint64>(1, 500 - clock.elapsed()));
        if (monitorFd >= 0) {
            pollfd pfd{monitorFd, POLLIN, 0};
            const int ready = ::poll(&pfd, 1, std::min(remaining, 50));
            if (ready > 0 && (pfd.revents & POLLIN) != 0) {
                for (int step = 0; step < 32; ++step) {
                    UdevDevicePtr dev(udev_monitor_receive_device(monitor));
                    if (!dev) {
                        break;
                    }
                    const QString syspath = utf8Text(udev_device_get_syspath(dev.get()));
                    const QString devnode = utf8Text(udev_device_get_devnode(dev.get()));
                    if (syspath.startsWith(syspathPrefix + u'/') && isEventPath(devnode) &&
                        udev_device_get_is_initialized(dev.get()) == 1) {
                        const QByteArray encoded = devnode.toUtf8();
                        struct stat metadata{};
                        if (::lstat(encoded.constData(), &metadata) == 0 &&
                            S_ISCHR(metadata.st_mode)) {
                            return true;
                        }
                    }
                }
            } else if (ready > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                ::poll(nullptr, 0, std::min(remaining, 25));
            }
        } else {
            ::poll(nullptr, 0, std::min(remaining, 25));
        }
        if (virtualKeyboardReady(ctx, syspathPrefix)) {
            return true;
        }
    }
    return false;
}

class LinuxUinputBackend final : public UinputBackend
{
  public:
    ~LinuxUinputBackend() override { destroy(); }

    Result<void> create(const QString &name, const QList<int> &keyCodes) override
    {
        destroy();
        if (!isRegularUser()) {
            return Result<void>::failure(
                ErrorCode::Io, QStringLiteral("Run the xkeys service as the normal desktop user."));
        }
        const int fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            return Result<void>::failure(
                ErrorCode::Io,
                QStringLiteral("Cannot open /dev/uinput with current user permissions."));
        }
        struct stat metadata{};
        if (::fstat(fd, &metadata) != 0 || !S_ISCHR(metadata.st_mode)) {
            ::close(fd);
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("/dev/uinput is not a character device."));
        }

        libevdev *templateDev = libevdev_new();
        if (!templateDev) {
            ::close(fd);
            return Result<void>::failure(
                ErrorCode::Io, QStringLiteral("Cannot allocate virtual keyboard template."));
        }
        const QByteArray utf8Name = name.toUtf8();
        libevdev_set_name(templateDev, utf8Name.constData());
        libevdev_set_id_bustype(templateDev, BUS_VIRTUAL);
        libevdev_set_id_vendor(templateDev, 0x0000);
        libevdev_set_id_product(templateDev, 0x0000);
        libevdev_set_id_version(templateDev, 1);

        // Enable EV_SYN and supported EV_KEY codes only; intentionally omit EV_REP
        // so virtual key autorepeat stays disabled per ADR 0003.
        bool configured = libevdev_enable_event_type(templateDev, EV_SYN) == 0 &&
                          libevdev_enable_event_type(templateDev, EV_KEY) == 0;
        for (const int code : keyCodes) {
            if (!configured) {
                break;
            }
            configured = libevdev_enable_event_code(templateDev, EV_KEY,
                                                    static_cast<unsigned int>(code), nullptr) == 0;
        }
        if (!configured) {
            libevdev_free(templateDev);
            ::close(fd);
            return Result<void>::failure(
                ErrorCode::Io, QStringLiteral("Cannot configure virtual keyboard capabilities."));
        }

        UdevPtr ctx(udev_new());
        UdevMonitorPtr monitor;
        if (ctx) {
            UdevMonitorPtr candidate(udev_monitor_new_from_netlink(ctx.get(), "udev"));
            if (candidate &&
                udev_monitor_filter_add_match_subsystem_devtype(candidate.get(), "input",
                                                                nullptr) >= 0 &&
                udev_monitor_enable_receiving(candidate.get()) >= 0) {
                const int mfd = udev_monitor_get_fd(candidate.get());
                const int flags = mfd >= 0 ? ::fcntl(mfd, F_GETFL, 0) : -1;
                if (flags >= 0) {
                    (void)::fcntl(mfd, F_SETFL, flags | O_NONBLOCK);
                }
                monitor = std::move(candidate);
            }
        }

        libevdev_uinput *created = nullptr;
        const int rc = libevdev_uinput_create_from_device(templateDev, fd, &created);
        libevdev_free(templateDev);
        if (rc != 0 || !created) {
            ::close(fd);
            return Result<void>::failure(
                ErrorCode::Io,
                QStringLiteral("Cannot create the xkeys virtual keyboard via /dev/uinput."));
        }

        m_fd = fd;
        m_uinput = created;

        const char *rawSyspath = libevdev_uinput_get_syspath(m_uinput);
        const QString syspathPrefix = rawSyspath ? QString::fromUtf8(rawSyspath) : QString{};
        if (!waitForVirtualKeyboardReady(ctx.get(), monitor.get(), syspathPrefix)) {
            destroy();
            return Result<void>::failure(
                ErrorCode::Io,
                QStringLiteral("The xkeys virtual keyboard did not become ready in time."));
        }
        return Result<void>::success();
    }

    Result<void> writeEvent(int type, int code, int value) override
    {
        if (!isOpen()) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("Virtual keyboard output is not open."));
        }
        const int rc = libevdev_uinput_write_event(m_uinput, static_cast<unsigned int>(type),
                                                   static_cast<unsigned int>(code), value);
        if (rc != 0) {
            return Result<void>::failure(
                ErrorCode::Io, QStringLiteral("Failed writing to the xkeys virtual keyboard."));
        }
        return Result<void>::success();
    }

    void destroy() override
    {
        if (m_uinput) {
            libevdev_uinput_destroy(m_uinput);
            m_uinput = nullptr;
        }
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }

    bool isOpen() const override { return m_uinput != nullptr && m_fd >= 0; }

  private:
    int m_fd = -1;
    libevdev_uinput *m_uinput = nullptr;
};

class UinputOutputDevice final : public OutputDevice
{
  public:
    explicit UinputOutputDevice(std::unique_ptr<UinputBackend> backend)
        : m_backend(std::move(backend))
    {
    }

    ~UinputOutputDevice() override { close(); }

    Result<void> open() override
    {
        close();
        if (!m_backend) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("No virtual keyboard backend."));
        }
        QList<int> keyCodes;
        keyCodes.reserve(BTN_MISC - KEY_RESERVED);
        for (int code = KEY_RESERVED + 1; code < BTN_MISC; ++code) {
            if (isSupportedKeyCode(code)) {
                keyCodes.append(code);
            }
        }
        return m_backend->create(QString::fromLatin1(virtualKeyboardName), keyCodes);
    }

    Result<void> write(const OutputBatch &batch) override
    {
        if (!isOpen()) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("Virtual keyboard output is not open."));
        }
        if (batch.isEmpty()) {
            return Result<void>::success();
        }
        for (const auto &event : batch) {
            if (!isSupportedKeyCode(event.code)) {
                return Result<void>::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Unsupported output keycode %1.").arg(event.code));
            }
        }
        for (const auto &event : batch) {
            const int value = event.transition == KeyTransition::Down ? 1 : 0;
            const auto written = m_backend->writeEvent(EV_KEY, event.code, value);
            if (!written) {
                return written;
            }
        }
        return m_backend->writeEvent(EV_SYN, SYN_REPORT, 0);
    }

    void close() override
    {
        if (m_backend) {
            m_backend->destroy();
        }
    }

    bool isOpen() const override { return m_backend && m_backend->isOpen(); }

  private:
    std::unique_ptr<UinputBackend> m_backend;
};
} // namespace

std::unique_ptr<OutputDevice> createLinuxOutputDevice()
{
    return createUinputOutputDevice(std::make_unique<LinuxUinputBackend>());
}

std::unique_ptr<OutputDevice> createUinputOutputDevice(std::unique_ptr<UinputBackend> backend)
{
    return std::make_unique<UinputOutputDevice>(std::move(backend));
}

} // namespace xkeys::pad
