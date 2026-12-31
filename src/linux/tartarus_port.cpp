#include "tartarus_port.h"

#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <fcntl.h>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <linux/input.h>

namespace xkeys::pad
{
namespace
{
using namespace linux_input;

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

class LinuxTartarusBackend final : public TartarusBackend
{
  public:
    ~LinuxTartarusBackend() override
    {
        m_monitor.reset();
        m_udev.reset();
        m_handles.closeAll();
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
        m_handles.resize(found.value().interfaces.size());
        ensureMonitor();
        return found;
    }

    Result<int> open(int source, const InterfaceDescriptor &expected) override
    {
        return m_handles.open(source, expected, expected.interfaceNumber);
    }

    Result<void> grab(int source, int interfaceNumber) override
    {
        return m_handles.grab(source, interfaceNumber);
    }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        return m_handles.validate(expected);
    }

    Result<bool> neutral(int source) override
    {
        return m_handles.neutral(
            source,
            QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
    }

    Result<std::optional<InputEvent>> read(int source) override
    {
        using Read = Result<std::optional<InputEvent>>;
        for (int step = 0; step < maxSyncSteps; ++step) {
            input_event event{};
            const auto status = m_handles.nextEvent(
                source, event,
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
                return Read::success(InputEvent{EV_SYN, SYN_DROPPED, 0});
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

    void close(int source) override { m_handles.close(source); }

    int topologyFd() const override
    {
        return m_monitor ? udev_monitor_get_fd(m_monitor.get()) : -1;
    }

    void drainTopologyEvents() override
    {
        if (!m_monitor) {
            return;
        }
        for (int step = 0; step < 1024; ++step) {
            UdevDevicePtr device(udev_monitor_receive_device(m_monitor.get()));
            if (!device) {
                break;
            }
        }
    }

    void closeTopology() override
    {
        m_monitor.reset();
        m_udev.reset();
    }

    bool needsPollingFallback() const override { return !m_monitor; }

  private:
    void ensureMonitor()
    {
        if (m_monitor) {
            return;
        }
        UdevPtr ctx(udev_new());
        if (!ctx) {
            return;
        }
        UdevMonitorPtr monitor(udev_monitor_new_from_netlink(ctx.get(), "udev"));
        if (!monitor ||
            udev_monitor_filter_add_match_subsystem_devtype(monitor.get(), "input", nullptr) < 0 ||
            udev_monitor_filter_add_match_subsystem_devtype(monitor.get(), "usb", "usb_device") <
                0 ||
            udev_monitor_enable_receiving(monitor.get()) < 0) {
            return;
        }
        const int fd = udev_monitor_get_fd(monitor.get());
        if (fd < 0) {
            return;
        }
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
        const int fdFlags = ::fcntl(fd, F_GETFD, 0);
        if (fdFlags >= 0) {
            (void)::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
        }
        m_udev = std::move(ctx);
        m_monitor = std::move(monitor);
    }

    TartarusHandleGroup m_handles;
    UdevPtr m_udev;
    UdevMonitorPtr m_monitor;
};

class TartarusDevicePort final : public DevicePort
{
  public:
    explicit TartarusDevicePort(std::unique_ptr<TartarusBackend> backend, QObject *parent = nullptr)
        : DevicePort(parent), m_backend(std::move(backend))
    {
        m_fallbackTimer.setInterval(2000);
        connect(&m_fallbackTimer, &QTimer::timeout, this, &TartarusDevicePort::checkTopology);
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

        const int topoFd = m_backend->topologyFd();
        if (topoFd >= 0) {
            m_backend->drainTopologyEvents();
            m_topologyNotifier = new QSocketNotifier(topoFd, QSocketNotifier::Read, this);
            connect(m_topologyNotifier, &QSocketNotifier::activated, this, [this] {
                if (m_backend) {
                    m_backend->drainTopologyEvents();
                }
                checkTopology();
            });
        } else if (m_backend->needsPollingFallback()) {
            m_fallbackTimer.start();
        }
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
        m_fallbackTimer.stop();
        if (m_topologyNotifier) {
            m_topologyNotifier->setEnabled(false);
            m_topologyNotifier->disconnect(this);
            m_topologyNotifier->deleteLater();
            m_topologyNotifier = nullptr;
        }
        // Disable and disconnect notifiers before closing fds, and defer deletion so
        // unplug/error callbacks fired from QSocketNotifier::activated never UAF.
        for (QSocketNotifier *notifier : m_notifiers) {
            notifier->setEnabled(false);
            notifier->disconnect(this);
            notifier->deleteLater();
        }
        m_notifiers.clear();
        if (m_backend) {
            m_backend->closeTopology();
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
                if ((type == EV_SYN && event.value()->code == SYN_DROPPED) ||
                    (type != EV_SYN && type != EV_MSC && type != EV_LED)) {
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
            if (event.value()->type == EV_SYN && event.value()->code == SYN_DROPPED) {
                handleSyncDropped(QStringLiteral(
                    "Tartarus events were dropped. Release all controls to resynchronize."));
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

    void handleSyncDropped(const QString &reason)
    {
        if (!isAcquired()) {
            return;
        }
        if (!drainPending()) {
            return;
        }
        emit syncDropped(reason);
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
    QSocketNotifier *m_topologyNotifier = nullptr;
    QTimer m_fallbackTimer;
};
} // namespace

void TartarusHandleGroup::resize(qsizetype count)
{
    m_handles.resize(static_cast<std::size_t>(std::max<qsizetype>(0, count)));
}

Result<int> TartarusHandleGroup::open(int source, const InterfaceDescriptor &expected,
                                      int labelIndex)
{
    using Opened = Result<int>;
    if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
        return Opened::failure(ErrorCode::Invalid, changed().error().message);
    }
    auto &handle = m_handles.at(static_cast<std::size_t>(source));
    const auto opened = handle.open(
        toIdentity(expected),
        QStringLiteral("Cannot open Tartarus interface %1 with current user permissions.")
            .arg(labelIndex),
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

Result<void> TartarusHandleGroup::grab(int source, int labelIndex)
{
    if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
        return changed();
    }
    return m_handles.at(static_cast<std::size_t>(source))
        .grab(QStringLiteral("Tartarus interface %1 is already grabbed. Stop this pad's "
                             "input-remapper preset explicitly, then retry.")
                  .arg(labelIndex),
              QStringLiteral("Cannot acquire Tartarus interface %1.").arg(labelIndex));
}

Result<void> TartarusHandleGroup::validate(const TartarusDescriptor &expected) const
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

Result<bool> TartarusHandleGroup::neutral(int source, const QString &disconnectedError) const
{
    if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
        return Result<bool>::failure(ErrorCode::Io, QStringLiteral("Tartarus is not open."));
    }
    return m_handles.at(static_cast<std::size_t>(source))
        .neutral(true, QStringLiteral("Cannot check held Tartarus controls."), disconnectedError);
}

Result<ReadStatus> TartarusHandleGroup::nextEvent(int source, input_event &event,
                                                  const QString &ioError)
{
    if (source < 0 || static_cast<std::size_t>(source) >= m_handles.size()) {
        return Result<ReadStatus>::failure(ErrorCode::Io, QStringLiteral("Tartarus is not open."));
    }
    return m_handles.at(static_cast<std::size_t>(source)).nextEvent(event, ioError);
}

void TartarusHandleGroup::close(int source)
{
    if (source >= 0 && static_cast<std::size_t>(source) < m_handles.size()) {
        m_handles.at(static_cast<std::size_t>(source)).close();
    }
}

void TartarusHandleGroup::closeAll()
{
    for (auto &handle : m_handles) {
        handle.close();
    }
}

std::unique_ptr<DevicePort> createLinuxDevicePort(QObject *parent)
{
    return createTartarusDevicePort(std::make_unique<LinuxTartarusBackend>(), parent);
}

std::unique_ptr<DevicePort> createTartarusDevicePort(std::unique_ptr<TartarusBackend> backend,
                                                     QObject *parent)
{
    return std::make_unique<TartarusDevicePort>(std::move(backend), parent);
}

} // namespace xkeys::pad
