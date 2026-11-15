#include "event_io.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <libevdev/libevdev.h>
#include <linux/input.h>
#include <memory>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

namespace xkeys::pad
{
namespace
{
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

bool writeJson(const QJsonObject &frame)
{
    auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    pollfd output{STDOUT_FILENO, POLLOUT, 0};
    return bytes.size() <= 4096 && poll(&output, 1, 100) == 1 && (output.revents & POLLOUT) != 0 &&
           ::write(STDOUT_FILENO, bytes.constData(), static_cast<std::size_t>(bytes.size())) ==
               bytes.size();
}

void diagnostic(const QByteArray &text)
{
    // The supervising process bounds even a stalled diagnostic output stream.
    const auto ignored =
        ::write(STDERR_FILENO, text.constData(), static_cast<std::size_t>(text.size()));
    (void)ignored;
}

Result<void> changed()
{
    return Result<void>::failure(
        ErrorCode::Invalid,
        QStringLiteral("The Tartarus group changed. Release the pad and rediscover it."));
}

struct Handle {
    int fd = -1;
    std::unique_ptr<libevdev, decltype(&libevdev_free)> device{nullptr, libevdev_free};
    Handle() = default;
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { close(); }
    void close()
    {
        device.reset();
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
};

bool matches(int fd, const InterfaceDescriptor &expected)
{
    struct stat info{};
    input_id id{};
    return fstat(fd, &info) == 0 && S_ISCHR(info.st_mode) &&
           static_cast<quint64>(info.st_rdev) == expected.deviceNumber &&
           static_cast<quint64>(info.st_dev) == expected.filesystemDevice &&
           static_cast<quint64>(info.st_ino) == expected.inode &&
           info.st_ctim.tv_sec == expected.ctimeSeconds &&
           info.st_ctim.tv_nsec == expected.ctimeNanoseconds && ioctl(fd, EVIOCGID, &id) == 0 &&
           id.bustype == BUS_USB && id.vendor == expected.vendor && id.product == expected.product;
}

bool capabilitiesMatch(libevdev *device, const InterfaceDescriptor &expected)
{
    for (int type = 0; type < EV_CNT; ++type) {
        if (bool(libevdev_has_event_type(device, type)) != expected.events.contains(type)) {
            return false;
        }
    }
    for (int code = 0; code < KEY_CNT; ++code) {
        if (bool(libevdev_has_event_code(device, EV_KEY, code)) != expected.keys.contains(code)) {
            return false;
        }
    }
    for (int code = 0; code < REL_CNT; ++code) {
        if (bool(libevdev_has_event_code(device, EV_REL, code)) !=
            expected.relativeAxes.contains(code)) {
            return false;
        }
    }
    return true;
}

class LinuxIo final : public Io
{
  public:
    LinuxIo() { m_clock.start(); }

    Result<void> open(int source, const InterfaceDescriptor &expected) override
    {
        auto &handle = m_handles.at(source);
        const auto path = QFile::encodeName(expected.path);
        handle.fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (handle.fd < 0) {
            return Result<void>::failure(
                ErrorCode::Io,
                QStringLiteral("Cannot open Tartarus interface %1 with current user permissions.")
                    .arg(source));
        }
        libevdev *device = nullptr;
        if (!matches(handle.fd, expected) || libevdev_new_from_fd(handle.fd, &device) < 0) {
            handle.close();
            return changed();
        }
        handle.device.reset(device);
        if (!capabilitiesMatch(device, expected) ||
            libevdev_set_clock_id(device, CLOCK_MONOTONIC) < 0) {
            handle.close();
            return changed();
        }
        return Result<void>::success();
    }

    Result<void> grab(int source) override
    {
        const int result = libevdev_grab(m_handles.at(source).device.get(), LIBEVDEV_GRAB);
        if (result == -EBUSY) {
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Tartarus interface %1 is already grabbed. Stop this pad's "
                               "input-remapper preset explicitly, then retry.")
                    .arg(source));
        }
        if (result < 0) {
            return Result<void>::failure(
                ErrorCode::Io, QStringLiteral("Cannot acquire Tartarus interface %1.").arg(source));
        }
        return Result<void>::success();
    }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        const auto inventory = inventoryTartarus();
        if (!inventory) {
            return Result<void>::failure(inventory.error().code, inventory.error().message);
        }
        const auto current = discoverTartarus(inventory.value());
        if (!current || current.value().usbParent != expected.usbParent ||
            current.value().interfaces != expected.interfaces) {
            return changed();
        }
        for (int source = 0; source < 3; ++source) {
            if (!matches(m_handles.at(source).fd, expected.interfaces[source])) {
                return changed();
            }
        }
        return Result<void>::success();
    }

    Result<bool> neutral(int source) override
    {
        auto &handle = m_handles.at(source);
        std::array<unsigned char, (KEY_CNT + CHAR_BIT - 1) / CHAR_BIT> bits{};
        if (ioctl(handle.fd, EVIOCGKEY(bits.size()), bits.data()) < 0) {
            return Result<bool>::failure(ErrorCode::Io,
                                         QStringLiteral("Cannot check held Tartarus controls."));
        }
        if (std::ranges::any_of(bits, [](auto byte) { return byte != 0; })) {
            return Result<bool>::success(false);
        }
        for (int axis = ABS_HAT0X; axis <= ABS_HAT3Y; ++axis) {
            if (libevdev_has_event_code(handle.device.get(), EV_ABS, axis)) {
                input_absinfo value{};
                if (ioctl(handle.fd, EVIOCGABS(axis), &value) < 0) {
                    return Result<bool>::failure(
                        ErrorCode::Io, QStringLiteral("Cannot check the Tartarus D-pad state."));
                }
                if (value.value != 0) {
                    return Result<bool>::success(false);
                }
            }
        }
        return Result<bool>::success(true);
    }

    Result<std::optional<Event>> read(int source) override
    {
        using Read = Result<std::optional<Event>>;
        input_event event{};
        const int result = libevdev_next_event(m_handles.at(source).device.get(),
                                               LIBEVDEV_READ_FLAG_NORMAL, &event);
        if (result == -EAGAIN || result == -EINTR) {
            return Read::success(std::nullopt);
        }
        if (result == LIBEVDEV_READ_STATUS_SYNC) {
            return Read::failure(
                ErrorCode::Io,
                QStringLiteral("Tartarus events were dropped. Discard this sample and retry."));
        }
        if (result < 0) {
            return Read::failure(
                ErrorCode::Io,
                QStringLiteral("Tartarus interface disconnected or failed during capture."));
        }
        const qint64 timestamp =
            static_cast<qint64>(event.input_event_sec) * 1000000 + event.input_event_usec;
        return Read::success(Event{event.type, event.code, event.value, timestamp});
    }

    void close(int source) override { m_handles.at(source).close(); }
    qint64 elapsedMs() const override { return m_clock.elapsed(); }
    qint64 eventTimeUs() const override
    {
        timespec value{};
        return clock_gettime(CLOCK_MONOTONIC, &value) == 0
                   ? static_cast<qint64>(value.tv_sec) * 1000000 + value.tv_nsec / 1000
                   : -1;
    }
    bool cancelled() const override { return interrupted != 0; }
    void wait(int milliseconds) override { poll(nullptr, 0, milliseconds); }
    bool publish(const QJsonObject &frame) override
    {
        const bool sent = writeJson(frame);
        const auto type = frame.value(QStringLiteral("type")).toString();
        if (sent && type == QStringLiteral("ready")) {
            diagnostic("READY: " + frame.value(QStringLiteral("label")).toString().toUtf8() +
                       " — press only this control, then release it.\n");
        } else if (type == QStringLiteral("draining")) {
            diagnostic("Release all pad controls now.\n");
        } else if (frame.contains(QStringLiteral("captureReleased"))) {
            diagnostic(frame.value(QStringLiteral("reason")).toString().toUtf8() +
                       " Capture released.\n");
        }
        return sent;
    }

  private:
    QElapsedTimer m_clock;
    std::array<Handle, 3> m_handles{};
};

int worker(const QString &label, int durationMs)
{
    const auto inventory = inventoryTartarus();
    if (!inventory) {
        diagnostic(inventory.error().message.toUtf8() + '\n');
        return 1;
    }
    const auto device = discoverTartarus(inventory.value());
    if (!device) {
        diagnostic(device.error().message.toUtf8() + '\n');
        return 1;
    }
    LinuxIo io;
    return observe(device.value(), label, durationMs, io);
}
} // namespace

int capture(const QString &label, int durationMs)
{
    if (getuid() == 0 || geteuid() != getuid() || durationMs < 2000 || durationMs > 15000) {
        diagnostic("Run the bounded pad capture as the normal desktop user.\n");
        return 2;
    }
    return supervise([&] { return worker(label, durationMs); }, durationMs + 5000);
}

int supervise(const std::function<int()> &operation, int timeoutMs)
{
    if (timeoutMs <= 0 || timeoutMs > 20000) {
        return 2;
    }
    interrupted = 0;
    struct sigaction action{};
    action.sa_handler = interrupt;
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    if (sigemptyset(&action.sa_mask) != 0 || sigemptyset(&ignore.sa_mask) != 0 ||
        sigaction(SIGINT, &action, nullptr) != 0 || sigaction(SIGTERM, &action, nullptr) != 0 ||
        sigaction(SIGPIPE, &ignore, nullptr) != 0) {
        return 2;
    }
    // The supervisor never owns device descriptors. It can kill a stopped or
    // blocked worker; parent death also kills the worker, releasing OS grabs.
    const pid_t supervisor = getpid();
    const pid_t child = fork();
    if (child < 0) {
        diagnostic("Cannot start the capture watchdog.\n");
        return 1;
    }
    if (child == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != supervisor) {
            _exit(1);
        }
        _exit(operation());
    }
    QElapsedTimer clock;
    clock.start();
    qint64 cancellationAt = -1;
    int status = 0;
    while (true) {
        const pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        if (result < 0 && errno != EINTR) {
            return 1;
        }
        if (interrupted && cancellationAt < 0) {
            cancellationAt = clock.elapsed();
            kill(child, SIGTERM);
        }
        if (clock.elapsed() >= timeoutMs ||
            (cancellationAt >= 0 && clock.elapsed() - cancellationAt >= 2500)) {
            kill(child, SIGKILL);
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
            }
            diagnostic(
                "Capture watchdog ended the trial. Grabs released; release all pad controls.\n");
            return 1;
        }
        poll(nullptr, 0, 20);
    }
}

} // namespace xkeys::pad
