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
#include <fcntl.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/stat.h>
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
                ErrorCode::Io, QStringLiteral("Run the xkeys service as the normal desktop user."));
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
        const auto count = static_cast<int>(device.interfaces.size());
        if (count <= 0) {
            return Result<void>::failure(
                ErrorCode::Invalid,
                QStringLiteral("The Tartarus interface group is incomplete or unexpected."));
        }
        m_device = device;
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
                QStringLiteral("Release all Tartarus controls before acquiring the Tartarus."));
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
                        QStringLiteral("Input changed while preparing the Tartarus. Release all "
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

bool validOutputKeyCode(int code)
{
    return code > KEY_RESERVED && code < BTN_MISC && code != KEY_UNKNOWN;
}

bool virtualKeyboardReady(const QString &syspathPrefix)
{
    if (!syspathPrefix.startsWith(QStringLiteral("/sys/devices/virtual/input/"))) {
        return false;
    }
    struct UdevDeleter {
        void operator()(udev *ctx) const
        {
            if (ctx) {
                udev_unref(ctx);
            }
        }
    };
    struct EnumDeleter {
        void operator()(udev_enumerate *enumerator) const
        {
            if (enumerator) {
                udev_enumerate_unref(enumerator);
            }
        }
    };
    struct DeviceDeleter {
        void operator()(udev_device *device) const
        {
            if (device) {
                udev_device_unref(device);
            }
        }
    };

    std::unique_ptr<udev, UdevDeleter> ctx(udev_new());
    if (!ctx) {
        return false;
    }
    std::unique_ptr<udev_enumerate, EnumDeleter> enumerator(udev_enumerate_new(ctx.get()));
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
        std::unique_ptr<udev_device, DeviceDeleter> node(
            udev_device_new_from_syspath(ctx.get(), syspath));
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

        // Wait briefly for systemd-udevd to initialize the virtual keyboard event node
        // (matching syspath under /sys/devices/virtual/input/ and verified S_ISCHR) before Active.
        const char *rawSyspath = libevdev_uinput_get_syspath(m_uinput);
        const QString syspathPrefix = rawSyspath ? QString::fromUtf8(rawSyspath) : QString{};
        QElapsedTimer clock;
        clock.start();
        bool nodeReady = false;
        while (!syspathPrefix.isEmpty() && clock.elapsed() < 500) {
            if (virtualKeyboardReady(syspathPrefix)) {
                nodeReady = true;
                break;
            }
            poll(nullptr, 0, 10);
        }
        if (!nodeReady) {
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
            if (code != KEY_UNKNOWN) {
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
            if (!validOutputKeyCode(event.code)) {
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

std::unique_ptr<OutputDevice> createLinuxOutputDevice()
{
    return createUinputOutputDevice(std::make_unique<LinuxUinputBackend>());
}

std::unique_ptr<OutputDevice> createUinputOutputDevice(std::unique_ptr<UinputBackend> backend)
{
    return std::make_unique<UinputOutputDevice>(std::move(backend));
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
