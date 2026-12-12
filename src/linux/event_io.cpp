#include "event_io.h"

#include "evdev_group.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <libevdev/libevdev.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace xkeys::pad
{
namespace
{
using namespace linux_input;

constexpr qsizetype maxFrameBytes = 4096;
constexpr int maxSyncSteps = 128;

volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

bool installSignalHandlers()
{
    interrupted = 0;
    struct sigaction action{};
    action.sa_handler = interrupt;
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    return sigemptyset(&action.sa_mask) == 0 && sigemptyset(&ignore.sa_mask) == 0 &&
           sigaction(SIGINT, &action, nullptr) == 0 && sigaction(SIGTERM, &action, nullptr) == 0 &&
           sigaction(SIGPIPE, &ignore, nullptr) == 0;
}

bool writeJson(const QJsonObject &frame)
{
    auto bytes = QJsonDocument(frame).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    return writeBoundedFrame(STDOUT_FILENO, bytes, maxFrameBytes, 100);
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

NodeIdentity toIdentity(const InterfaceDescriptor &expected)
{
    return {expected.path,   expected.deviceNumber, expected.filesystemDevice,
            expected.inode,  expected.ctimeSeconds, expected.ctimeNanoseconds,
            expected.vendor, expected.product};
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
    explicit LinuxIo(qsizetype count) : m_handles(static_cast<std::size_t>(count))
    {
        m_clock.start();
    }

    Result<void> open(int source, const InterfaceDescriptor &expected) override
    {
        auto &handle = m_handles.at(static_cast<std::size_t>(source));
        const auto opened = handle.open(
            toIdentity(expected),
            QStringLiteral("Cannot open Tartarus interface %1 with current user permissions.")
                .arg(source),
            changed().error().message);
        if (!opened) {
            return opened;
        }
        if (!capabilitiesMatch(handle.device(), expected)) {
            handle.close();
            return changed();
        }
        return Result<void>::success();
    }

    Result<void> grab(int source) override
    {
        return m_handles.at(static_cast<std::size_t>(source))
            .grab(QStringLiteral("Tartarus interface %1 is already grabbed. Stop this pad's "
                                 "input-remapper preset explicitly, then retry.")
                      .arg(source),
                  QStringLiteral("Cannot acquire Tartarus interface %1.").arg(source));
    }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        const auto inventory = inventoryTartarus();
        if (!inventory) {
            return Result<void>::failure(inventory.error().code, inventory.error().message);
        }
        const auto current = discoverTartarus(inventory.value());
        if (!current || current.value().usbParent != expected.usbParent ||
            current.value().interfaces != expected.interfaces ||
            static_cast<std::size_t>(expected.interfaces.size()) != m_handles.size()) {
            return changed();
        }
        for (qsizetype source = 0; source < expected.interfaces.size(); ++source) {
            if (!m_handles.at(static_cast<std::size_t>(source))
                     .matches(toIdentity(expected.interfaces[source]))) {
                return changed();
            }
        }
        return Result<void>::success();
    }

    Result<bool> neutral(int source) override
    {
        return m_handles.at(static_cast<std::size_t>(source))
            .neutral(true, QStringLiteral("Cannot check held Tartarus controls."));
    }

    Result<std::optional<Event>> read(int source) override
    {
        using Read = Result<std::optional<Event>>;
        auto &handle = m_handles.at(static_cast<std::size_t>(source));
        for (int step = 0; step < maxSyncSteps; ++step) {
            input_event event{};
            const auto status = handle.nextEvent(
                event, QStringLiteral("Tartarus interface disconnected or failed during capture."));
            if (!status) {
                m_pollDevices = false;
                return Read::failure(status.error().code, status.error().message);
            }
            switch (status.value()) {
            case ReadStatus::Empty:
                return Read::success(std::nullopt);
            case ReadStatus::Ignored:
                continue;
            case ReadStatus::SyncDropped:
                m_pollDevices = false;
                return Read::failure(
                    ErrorCode::Io,
                    QStringLiteral("Tartarus events were dropped. Discard this sample and retry."));
            case ReadStatus::Disconnected:
                m_pollDevices = false;
                return Read::failure(
                    ErrorCode::Io,
                    QStringLiteral("Tartarus interface disconnected or failed during capture."));
            case ReadStatus::Event: {
                const qint64 timestamp =
                    static_cast<qint64>(event.input_event_sec) * 1000000 + event.input_event_usec;
                return Read::success(Event{event.type, event.code, event.value, timestamp});
            }
            }
        }
        return Read::success(std::nullopt);
    }

    void close(int source) override { m_handles.at(static_cast<std::size_t>(source)).close(); }
    qint64 elapsedMs() const override { return m_clock.elapsed(); }
    qint64 eventTimeUs() const override { return monotonicTimeUs(); }
    bool cancelled() const override { return interrupted != 0; }

    void wait(int milliseconds) override
    {
        if (!m_pollDevices) {
            poll(nullptr, 0, milliseconds);
            return;
        }
        std::vector<pollfd> fds;
        fds.reserve(m_handles.size());
        for (const auto &handle : m_handles) {
            if (handle.isOpen()) {
                fds.push_back({handle.fd(), POLLIN, 0});
            }
        }
        if (fds.empty()) {
            poll(nullptr, 0, milliseconds);
            return;
        }
        const int ready = poll(fds.data(), static_cast<nfds_t>(fds.size()), milliseconds);
        if (ready > 0 && std::ranges::any_of(fds, [](const pollfd &item) {
                return (item.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
            })) {
            m_pollDevices = false;
        }
    }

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
    std::vector<EvdevHandle> m_handles;
    bool m_pollDevices = true;
};

class LinuxTartarusBackend final : public TartarusBackend
{
  public:
    ~LinuxTartarusBackend() override
    {
        for (auto &handle : m_handles) {
            handle.close();
        }
    }

    Result<TartarusDescriptor> discover() override
    {
        using Discovered = Result<TartarusDescriptor>;
        if (!isRegularUser()) {
            return Discovered::failure(
                ErrorCode::Io,
                QStringLiteral("Run the physical Test service as the normal desktop user."));
        }
        const auto inventory = inventoryTartarus();
        if (!inventory) {
            return Discovered::failure(inventory.error().code, inventory.error().message);
        }
        const auto found = discoverTartarus(inventory.value());
        if (!found) {
            return found;
        }
        m_handles.resize(static_cast<std::size_t>(found.value().interfaces.size()));
        return found;
    }

    Result<int> open(int source, const InterfaceDescriptor &expected) override
    {
        using Opened = Result<int>;
        if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
            return Opened::failure(ErrorCode::Invalid, changed().error().message);
        }
        auto &handle = m_handles.at(static_cast<std::size_t>(source));
        const auto opened = handle.open(
            toIdentity(expected),
            QStringLiteral("Cannot open Tartarus interface %1 with current user permissions.")
                .arg(expected.interfaceNumber),
            changed().error().message);
        if (!opened) {
            return Opened::failure(opened.error().code, opened.error().message);
        }
        if (!capabilitiesMatch(handle.device(), expected)) {
            handle.close();
            return Opened::failure(ErrorCode::Invalid, changed().error().message);
        }
        return Opened::success(handle.fd());
    }

    Result<void> grab(int source, int interfaceNumber) override
    {
        if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
            return changed();
        }
        return m_handles.at(static_cast<std::size_t>(source))
            .grab(QStringLiteral("Tartarus interface %1 is already grabbed. Stop this pad's "
                                 "input-remapper preset explicitly, then retry.")
                      .arg(interfaceNumber),
                  QStringLiteral("Cannot acquire Tartarus interface %1.").arg(interfaceNumber));
    }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        const auto inventory = inventoryTartarus();
        if (!inventory) {
            return Result<void>::failure(inventory.error().code, inventory.error().message);
        }
        const auto current = discoverTartarus(inventory.value());
        if (!current || current.value().usbParent != expected.usbParent ||
            current.value().interfaces != expected.interfaces ||
            static_cast<std::size_t>(expected.interfaces.size()) != m_handles.size()) {
            return changed();
        }
        for (qsizetype index = 0; index < expected.interfaces.size(); ++index) {
            if (!m_handles.at(static_cast<std::size_t>(index))
                     .matches(toIdentity(expected.interfaces[index]))) {
                return changed();
            }
        }
        return Result<void>::success();
    }

    Result<bool> neutral(int source) override
    {
        if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
            return Result<bool>::failure(ErrorCode::Io, QStringLiteral("Tartarus is not open."));
        }
        return m_handles.at(static_cast<std::size_t>(source))
            .neutral(
                true, QStringLiteral("Cannot check held Tartarus controls."),
                QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
    }

    Result<std::optional<InputEvent>> read(int source) override
    {
        using Read = Result<std::optional<InputEvent>>;
        if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
            return Read::failure(ErrorCode::Io, QStringLiteral("Tartarus is not open."));
        }
        auto &handle = m_handles.at(static_cast<std::size_t>(source));
        for (int step = 0; step < maxSyncSteps; ++step) {
            input_event event{};
            const auto status = handle.nextEvent(
                event,
                QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
            if (!status) {
                return Read::failure(status.error().code, status.error().message);
            }
            switch (status.value()) {
            case ReadStatus::Empty:
                return Read::success(std::nullopt);
            case ReadStatus::Ignored:
                continue;
            case ReadStatus::SyncDropped:
                return Read::failure(
                    ErrorCode::Io,
                    QStringLiteral(
                        "Tartarus events were dropped. Release all controls to resynchronize."));
            case ReadStatus::Disconnected:
                return Read::failure(
                    ErrorCode::Io,
                    QStringLiteral(
                        "Tartarus disconnected. Reconnect it and release all controls."));
            case ReadStatus::Event:
                return Read::success(InputEvent{event.type, event.code, event.value});
            }
        }
        return Read::failure(ErrorCode::Io, QStringLiteral("Tartarus input queue did not settle."));
    }

    void close(int source) override
    {
        if (source >= 0 && static_cast<std::size_t>(source) < m_handles.size()) {
            m_handles.at(static_cast<std::size_t>(source)).close();
        }
    }

  private:
    std::vector<EvdevHandle> m_handles;
};

class TartarusDevicePort final : public DevicePort
{
  public:
    explicit TartarusDevicePort(std::unique_ptr<TartarusBackend> backend, QObject *parent = nullptr)
        : DevicePort(parent), m_backend(std::move(backend))
    {
        m_topologyTimer.setInterval(500);
        connect(&m_topologyTimer, &QTimer::timeout, this, &TartarusDevicePort::checkTopology);
    }

    ~TartarusDevicePort() override { release(); }

    Result<void> acquire() override
    {
        release();
        if (!m_backend) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("No Tartarus device backend."));
        }
        const auto discovered = m_backend->discover();
        if (!discovered) {
            return Result<void>::failure(discovered.error().code, discovered.error().message);
        }

        const auto &device = discovered.value();
        m_device = device;
        const auto count = static_cast<int>(device.interfaces.size());
        m_open.assign(static_cast<std::size_t>(count), false);
        std::vector<int> fds(static_cast<std::size_t>(count), -1);

        for (int index = 0; index < count; ++index) {
            const auto opened = m_backend->open(index, device.interfaces[index]);
            if (!opened) {
                release();
                return Result<void>::failure(opened.error().code, opened.error().message);
            }
            m_open.at(static_cast<std::size_t>(index)) = true;
            fds.at(static_cast<std::size_t>(index)) = opened.value();
        }

        if (const auto verified = m_backend->validate(*m_device); !verified) {
            release();
            return verified;
        }

        for (int index = 0; index < count; ++index) {
            const auto grabbed = m_backend->grab(index, device.interfaces[index].interfaceNumber);
            if (!grabbed) {
                release();
                return grabbed;
            }
        }

        if (const auto armed = m_backend->validate(*m_device); !armed) {
            release();
            return armed;
        }

        if (const auto drained = drainBeforeReady(); !drained) {
            release();
            return drained;
        }

        const auto neutralState = checkNeutralAll();
        if (!neutralState) {
            release();
            return Result<void>::failure(neutralState.error().code, neutralState.error().message);
        }
        if (!neutralState.value()) {
            release();
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Release all Tartarus controls before entering Test mode."));
        }

        m_notifiers.reserve(static_cast<std::size_t>(count));
        for (int index = 0; index < count; ++index) {
            const int fd = fds.at(static_cast<std::size_t>(index));
            if (fd >= 0) {
                auto *notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
                connect(notifier, &QSocketNotifier::activated, this,
                        [this, index] { readSource(index); });
                m_notifiers.push_back(notifier);
            }
        }
        m_topologyTimer.start();
        return Result<void>::success();
    }

    Result<bool> verifyAndCheckNeutral() override
    {
        using Neutral = Result<bool>;
        if (!isAcquired()) {
            return Neutral::failure(ErrorCode::Io, QStringLiteral("Tartarus is not acquired."));
        }
        if (const auto valid = m_backend->validate(*m_device); !valid) {
            handleDeviceLoss(valid.error().message);
            return Neutral::failure(valid.error().code, valid.error().message);
        }
        const auto state = checkNeutralAll();
        if (!state) {
            handleDeviceLoss(state.error().message);
            return Neutral::failure(state.error().code, state.error().message);
        }
        return state;
    }

    Result<void> drainPending() override
    {
        if (!isAcquired()) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("Tartarus is not acquired."));
        }
        const auto count = static_cast<int>(m_device->interfaces.size());
        for (int index = 0; index < count; ++index) {
            bool empty = false;
            for (int step = 0; step < maxSyncSteps; ++step) {
                const auto event = m_backend->read(index);
                if (!event) {
                    handleDeviceLoss(event.error().message);
                    return Result<void>::failure(event.error().code, event.error().message);
                }
                if (!event.value()) {
                    empty = true;
                    break;
                }
            }
            if (!empty) {
                const QString message = QStringLiteral(
                    "Tartarus input queue did not settle. Release all controls and retry.");
                handleDeviceLoss(message);
                return Result<void>::failure(ErrorCode::Conflict, message);
            }
        }
        return Result<void>::success();
    }

    void release() override
    {
        m_topologyTimer.stop();
        // Disable and disconnect notifiers before closing fds, and defer deletion so
        // unplug/error callbacks fired from QSocketNotifier::activated never UAF.
        for (QSocketNotifier *notifier : m_notifiers) {
            notifier->setEnabled(false);
            notifier->disconnect(this);
            notifier->deleteLater();
        }
        m_notifiers.clear();
        if (m_backend) {
            for (std::size_t index = 0; index < m_open.size(); ++index) {
                if (m_open.at(index)) {
                    m_backend->close(static_cast<int>(index));
                    m_open.at(index) = false;
                }
            }
        }
        m_open.clear();
        m_device.reset();
    }

    bool isAcquired() const override
    {
        return m_device.has_value() && !m_open.empty() &&
               std::ranges::all_of(m_open, [](bool open) { return open; });
    }

  private:
    Result<bool> checkNeutralAll() const
    {
        const auto count = static_cast<int>(m_device->interfaces.size());
        for (int index = 0; index < count; ++index) {
            const auto state = m_backend->neutral(index);
            if (!state) {
                return state;
            }
            if (!state.value()) {
                return Result<bool>::success(false);
            }
        }
        return Result<bool>::success(true);
    }

    Result<void> drainBeforeReady()
    {
        const auto count = static_cast<int>(m_device->interfaces.size());
        for (int index = 0; index < count; ++index) {
            bool empty = false;
            for (int step = 0; step < maxSyncSteps; ++step) {
                const auto event = m_backend->read(index);
                if (!event) {
                    return Result<void>::failure(event.error().code, event.error().message);
                }
                if (!event.value()) {
                    empty = true;
                    break;
                }
                const int type = event.value()->type;
                if (type != EV_SYN && type != EV_MSC && type != EV_LED) {
                    return Result<void>::failure(
                        ErrorCode::Conflict,
                        QStringLiteral("Input changed while preparing Test mode. Release all "
                                       "controls and retry."));
                }
            }
            if (!empty) {
                return Result<void>::failure(
                    ErrorCode::Conflict,
                    QStringLiteral("Tartarus input queue did not settle. Release all controls."));
            }
        }
        return Result<void>::success();
    }

    void checkTopology()
    {
        if (!isAcquired()) {
            return;
        }
        if (const auto valid = m_backend->validate(*m_device); !valid) {
            handleDeviceLoss(valid.error().message);
        }
    }

    void readSource(int source)
    {
        if (!isAcquired() || source < 0 ||
            source >= static_cast<int>(m_device->interfaces.size())) {
            return;
        }
        const InterfaceDescriptor descriptor = m_device->interfaces[source];
        for (int step = 0; step < maxSyncSteps; ++step) {
            if (!isAcquired()) {
                return;
            }
            const auto event = m_backend->read(source);
            if (!event) {
                handleDeviceLoss(event.error().message);
                return;
            }
            if (!event.value()) {
                return;
            }
            const auto decoded = decodeControl(*event.value(), descriptor);
            if (!decoded) {
                emit decodeError(decoded.error().message);
                continue;
            }
            if (decoded.value()) {
                emit controlEvent(*decoded.value());
            }
        }
    }

    void handleDeviceLoss(const QString &reason)
    {
        if (!isAcquired()) {
            return;
        }
        release();
        emit deviceLost(reason);
    }

    std::unique_ptr<TartarusBackend> m_backend;
    std::optional<TartarusDescriptor> m_device;
    std::vector<bool> m_open;
    std::vector<QSocketNotifier *> m_notifiers;
    QTimer m_topologyTimer;
};

int waitForChild(pid_t child, int timeoutMs)
{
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
} // namespace

std::unique_ptr<DevicePort> createLinuxDevicePort(QObject *parent)
{
    return createTartarusDevicePort(std::make_unique<LinuxTartarusBackend>(), parent);
}

std::unique_ptr<DevicePort> createTartarusDevicePort(std::unique_ptr<TartarusBackend> backend,
                                                     QObject *parent)
{
    return std::make_unique<TartarusDevicePort>(std::move(backend), parent);
}

int runWorker(const QString &label, int durationMs)
{
    if (!isRegularUser() || durationMs < 2000 || durationMs > 15000) {
        diagnostic("Run the bounded pad capture as the normal desktop user.\n");
        return 2;
    }
    if (!installSignalHandlers()) {
        return 2;
    }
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
    LinuxIo io(device.value().interfaces.size());
    return observe(device.value(), label, durationMs, io);
}

int capture(const QString &label, int durationMs)
{
    if (!isRegularUser() || durationMs < 2000 || durationMs > 15000 || durationMs % 1000 != 0) {
        diagnostic("Run the bounded pad capture as the normal desktop user.\n");
        return 2;
    }
    if (!installSignalHandlers()) {
        return 2;
    }
    std::fflush(nullptr);
    const QByteArray labelArg = label.toUtf8();
    const QByteArray secondsArg = QByteArray::number(durationMs / 1000);
    std::array<char, 15> exe{"/proc/self/exe"};
    std::array<char, 21> mode{"--capture-pad-worker"};
    std::array<char, 8> labelFlag{"--label"};
    std::array<char, 10> secondsFlag{"--seconds"};
    std::vector<char> labelBuf(labelArg.cbegin(), labelArg.cend());
    labelBuf.push_back('\0');
    std::vector<char> secondsBuf(secondsArg.cbegin(), secondsArg.cend());
    secondsBuf.push_back('\0');
    std::array<char *, 7> argv{exe.data(),      mode.data(),        labelFlag.data(),
                               labelBuf.data(), secondsFlag.data(), secondsBuf.data(),
                               nullptr};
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
        execv(exe.data(), argv.data());
        _exit(1);
    }
    return waitForChild(child, durationMs + 5000);
}

int supervise(const std::function<int()> &operation, int timeoutMs)
{
    if (timeoutMs <= 0 || timeoutMs > 20000 || !installSignalHandlers()) {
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
    return waitForChild(child, timeoutMs);
}

} // namespace xkeys::pad
