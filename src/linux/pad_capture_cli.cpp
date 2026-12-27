#include "pad_capture_cli.h"

#include "evdev_group.h"
#include "tartarus_port.h"

#include <QElapsedTimer>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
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

class LinuxIo final : public Io
{
  public:
    explicit LinuxIo(qsizetype count)
    {
        m_handles.resize(count);
        m_clock.start();
    }

    Result<void> open(int source, const InterfaceDescriptor &expected) override
    {
        const auto opened = m_handles.open(source, expected, source);
        if (!opened) {
            return Result<void>::failure(opened.error().code, opened.error().message);
        }
        return Result<void>::success();
    }

    Result<void> grab(int source) override { return m_handles.grab(source, source); }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        return m_handles.validate(expected);
    }

    Result<bool> neutral(int source) override { return m_handles.neutral(source); }

    Result<std::optional<Event>> read(int source) override
    {
        using Read = Result<std::optional<Event>>;
        for (int step = 0; step < maxSyncSteps; ++step) {
            input_event event{};
            const auto status = m_handles.nextEvent(
                source, event,
                QStringLiteral("Tartarus interface disconnected or failed during capture."));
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

    void close(int source) override { m_handles.close(source); }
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
        fds.reserve(m_handles.handles().size());
        for (const auto &handle : m_handles.handles()) {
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
    TartarusHandleGroup m_handles;
    bool m_pollDevices = true;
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
