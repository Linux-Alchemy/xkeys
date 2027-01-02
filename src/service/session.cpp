#include "session.h"

#include "core/device_spec.h"
#include "ipc/endpoint.h"

#include <QJsonArray>
#include <QLocalSocket>
#include <QUuid>

#include <algorithm>

namespace xkeys
{

using namespace ipc;

namespace
{
QJsonObject profileData(const Profile &profile)
{
    return {{QStringLiteral("profile"), profileToJson(profile)}};
}

QJsonObject profilesReply(const ProfileStore &store, const QString &id)
{
    const auto profiles = store.list();
    if (!profiles) {
        return errorReply(id, profiles.error().message);
    }
    QJsonArray list;
    for (const auto &profile : profiles.value()) {
        list.append(metadataToJson(profile));
    }
    return successReply(id, {{QStringLiteral("profiles"), list}});
}

QList<DiscoveredDevice> boundedDevices(const QList<DiscoveredDevice> &devices)
{
    if (devices.size() <= maxDiscoveredDevices) {
        return devices;
    }
    return devices.mid(0, maxDiscoveredDevices);
}

QJsonObject saveProfileReply(ProfileStore &store, const QString &id, Profile profile,
                             Revision expected)
{
    const auto saved = store.save(profile, expected);
    if (!saved) {
        return errorReply(id, saved.error().message);
    }
    profile.revision = saved.value();
    return successReply(id, profileData(profile));
}

QJsonObject createProfileReply(ProfileStore &store, const QString &id, const QJsonObject &args)
{
    const QString name = args.value(QStringLiteral("name")).toString();
    const ProfileId profileId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (args.contains(QStringLiteral("devices"))) {
        const auto devices = createDevicesFromJson(args.value(QStringLiteral("devices")));
        if (!devices) {
            return errorReply(id, QStringLiteral("Invalid profile devices."));
        }
        return saveProfileReply(store, id, makeBlankProfile(profileId, name, *devices), 0);
    }
    return saveProfileReply(store, id, makeBlankProfile(profileId, name), 0);
}

QJsonObject renameProfileReply(ProfileStore &store, const QString &id, const ProfileId &profileId,
                               const QString &name, Revision expected)
{
    auto profile = store.load(profileId);
    if (!profile) {
        return errorReply(id, profile.error().message);
    }
    if (profile.value().revision != expected) {
        return errorReply(id,
                          QStringLiteral("The saved profile changed. Reload it and try again."));
    }
    profile.value().name = name;
    return saveProfileReply(store, id, std::move(profile.value()), expected);
}
} // namespace

DemoSession::DemoSession(const QString &profilesDir, QObject *parent)
    : Session(parent), m_profilesDir(profilesDir), m_store(profilesDir)
{
}

QJsonObject DemoSession::handle(const QLocalSocket &peer, const Request &request)
{
    switch (request.operation) {
    case Operation::Hello: {
        auto data = stateData();
        data.insert(QStringLiteral("profilesDir"), m_profilesDir);
        return successReply(request.id, data);
    }
    case Operation::Profiles:
        return profilesReply(m_store, request.id);
    case Operation::Devices: {
        const QList<DiscoveredDevice> demoDevices{
            DiscoveredDevice{
                defaultDeviceId(),
                defaultDeviceId(),
                tartarusV2Spec().name,
                0x1532,
                0x022b,
                DeviceTransport::Usb,
                DeviceClass::Keypad,
                AccessState::Ready,
                3,
            },
        };
        return successReply(request.id,
                            {{QStringLiteral("devices"), discoveredDevicesToJson(demoDevices)}});
    }
    case Operation::LoadProfile: {
        const auto profile =
            m_store.load(request.args.value(QStringLiteral("profileId")).toString());
        return profile ? successReply(request.id, profileData(profile.value()))
                       : errorReply(request.id, profile.error().message);
    }
    default:
        if (m_owner && m_owner != &peer) {
            return errorReply(request.id, QStringLiteral("Another editor is using the demo."));
        }
        const auto reply = mutate(request);
        if (reply.value(QStringLiteral("ok")).toBool()) {
            m_owner = m_state.mode == Mode::Inactive ? nullptr : &peer;
        }
        return reply;
    }
}

void DemoSession::disconnect(const QLocalSocket &peer)
{
    if (m_owner != &peer) {
        return;
    }
    m_owner = nullptr;
    m_remapper.reset();
    m_state.output.clear();
    if (m_state.mode == Mode::Edit) {
        m_state = {};
    }
}

Snapshot DemoSession::snapshot() const
{
    Snapshot current = m_state;
    current.activeLayer = m_remapper.activeLayer();
    current.heldControls = m_remapper.heldControls();
    current.ownedKeys = m_remapper.ownedKeys();
    return current;
}

QJsonObject DemoSession::stateData() const
{
    return {{QStringLiteral("state"), snapshotToJson(snapshot())}};
}

QJsonObject DemoSession::mutate(const Request &request)
{
    const auto &id = request.id;
    const auto &args = request.args;
    const auto profileId = args.value(QStringLiteral("profileId")).toString();
    const auto expected = args.value(QStringLiteral("expected")).toInteger();
    const auto name = args.value(QStringLiteral("name")).toString();

    switch (request.operation) {
    case Operation::CreateProfile:
        return createProfileReply(m_store, id, args);
    case Operation::SaveProfile: {
        auto profile = profileFromJson(args.value(QStringLiteral("profile")).toObject());
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (m_state.mode != Mode::Edit || m_state.editProfileId != profile.value().id) {
            return errorReply(id, QStringLiteral("Edit this profile before saving bindings."));
        }
        return saveProfileReply(m_store, id, std::move(profile.value()), expected);
    }
    case Operation::RenameProfile:
        return renameProfileReply(m_store, id, profileId, name, expected);
    case Operation::DeleteProfile: {
        if (m_state.mode == Mode::Active && m_state.activeId == profileId) {
            return errorReply(id, QStringLiteral("Deactivate this profile before deleting it."));
        }
        const auto removed = m_store.remove(profileId, expected);
        if (!removed) {
            return errorReply(id, removed.error().message);
        }
        if (m_state.mode == Mode::Edit && m_state.editProfileId == profileId) {
            m_state = {};
        }
        m_state.output.clear();
        return successReply(id, stateData());
    }
    case Operation::Activate:
    case Operation::Edit:
        return useProfile(request);
    case Operation::Deactivate: {
        auto released = m_remapper.reset();
        m_remapper = {};
        m_state = {};
        m_state.output = std::move(released);
        return successReply(id, stateData());
    }
    case Operation::Reset:
        m_state.output = m_remapper.reset();
        return successReply(id, stateData());
    case Operation::Input:
        return input(request);
    case Operation::Hello:
    case Operation::Stop:
    case Operation::Profiles:
    case Operation::Devices:
    case Operation::LoadProfile:
    case Operation::EnterTest:
    case Operation::ResumeTest:
        return errorReply(id, QStringLiteral("This operation is not available in demo mode."));
    }
    return errorReply(id, QStringLiteral("Unknown operation."));
}

QJsonObject DemoSession::useProfile(const Request &request)
{
    if (!m_remapper.heldControls().isEmpty()) {
        return errorReply(request.id,
                          QStringLiteral("Release all controls before changing profiles."));
    }
    const auto profile = m_store.load(request.args.value(QStringLiteral("profileId")).toString());
    if (!profile) {
        return errorReply(request.id, profile.error().message);
    }
    const auto &saved = profile.value();
    if (request.operation == Operation::Edit) {
        m_remapper = {};
        m_state = {};
        m_state.mode = Mode::Edit;
        m_state.editProfileId = saved.id;
        auto data = stateData();
        data.insert(QStringLiteral("profile"), profileToJson(saved));
        return successReply(request.id, data);
    }
    if (saved.revision != request.args.value(QStringLiteral("expected")).toInteger()) {
        return errorReply(request.id,
                          QStringLiteral("The saved profile changed. Reload it and try again."));
    }
    const DeviceEntry *tartarus = saved.findSpec(defaultDeviceId());
    if (!tartarus) {
        return errorReply(
            request.id,
            QStringLiteral("Demo activation for non-Tartarus devices is not yet available."));
    }
    const auto activated = m_remapper.activate(*tartarus);
    if (!activated) {
        return errorReply(request.id, activated.error().message);
    }
    m_state = {};
    m_state.mode = Mode::Active;
    m_state.activeId = saved.id;
    m_state.activeName = saved.name;
    m_state.activeRevision = saved.revision;
    return successReply(request.id, stateData());
}

QJsonObject DemoSession::input(const Request &request)
{
    const auto control = request.args.value(QStringLiteral("control")).toString();
    if (!knownControl(control)) {
        return errorReply(request.id, QStringLiteral("Unknown control."));
    }
    if (m_state.mode != Mode::Active) {
        return errorReply(request.id,
                          QStringLiteral("Activate a demo profile before testing controls."));
    }

    const auto action = request.args.value(QStringLiteral("action")).toString();
    const bool tap = action == QStringLiteral("tap");
    const bool held = m_remapper.heldControls().contains(control);
    if (tap && held) {
        return errorReply(request.id, QStringLiteral("Release this control before tapping it."));
    }
    auto type = ControlEventType::Press;
    if (action == QStringLiteral("release") || (action == QStringLiteral("toggle") && held)) {
        type = ControlEventType::Release;
    } else if (action == QStringLiteral("repeat")) {
        type = ControlEventType::Repeat;
    }
    const auto resolution = m_remapper.consume({control, type});
    if (!resolution.valid) {
        return errorReply(request.id, resolution.error);
    }
    m_state.output = resolution.output;
    if (tap) {
        m_state.output.append(m_remapper.consume({control, ControlEventType::Release}).output);
    }
    auto data = stateData();
    data.insert(QStringLiteral("resolution"), resolutionToJson(resolution));
    return successReply(request.id, data);
}

LiveSession::LiveSession(const QString &profilesDir, std::unique_ptr<pad::DevicePort> port,
                         std::unique_ptr<pad::OutputDevice> output,
                         std::unique_ptr<pad::SleepMonitor> sleepMonitor, QString initialReason,
                         std::unique_ptr<pad::DeviceDiscovery> discovery, QObject *parent)
    : Session(parent), m_profilesDir(profilesDir), m_store(profilesDir), m_port(std::move(port)),
      m_output(std::move(output)), m_sleepMonitor(std::move(sleepMonitor)),
      m_discovery(std::move(discovery))
{
    m_state.reason = std::move(initialReason);
    if (m_port) {
        connect(m_port.get(), &pad::DevicePort::controlEvent, this, &LiveSession::onControlEvent);
        connect(m_port.get(), &pad::DevicePort::decodeError, this, &LiveSession::onDecodeError);
        connect(m_port.get(), &pad::DevicePort::syncDropped, this, &LiveSession::onSyncDropped);
        connect(m_port.get(), &pad::DevicePort::deviceLost, this, &LiveSession::onDeviceLost);
    }
    if (m_sleepMonitor) {
        connect(m_sleepMonitor.get(), &pad::SleepMonitor::prepareForSleep, this,
                &LiveSession::onPrepareForSleep);
    }
    if (m_discovery) {
        connect(m_discovery.get(), &pad::DeviceDiscovery::devicesChanged, this,
                &LiveSession::onDevicesChanged);
    }
}

LiveSession::~LiveSession()
{
    if (m_discovery) {
        m_discovery->disconnect(this);
    }
    shutdown();
}

void LiveSession::shutdown()
{
    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }
    if (m_port) {
        m_port->release();
    }
    m_remapper = {};
    m_activeProfile.reset();
    m_activeIntent = Mode::Inactive;
    m_suspended = false;
    m_editNeedsTartarus = false;
    m_owner = nullptr;
    m_state = {};
}

QJsonObject LiveSession::handle(const QLocalSocket &peer, const Request &request)
{
    switch (request.operation) {
    case Operation::Hello: {
        auto data = stateData();
        data.insert(QStringLiteral("profilesDir"), m_profilesDir);
        data.insert(QStringLiteral("outputEnabled"), m_output != nullptr);
        return successReply(request.id, data);
    }
    case Operation::Profiles:
        return profilesReply(m_store, request.id);
    case Operation::Devices: {
        if (!m_discovery) {
            return successReply(request.id, {{QStringLiteral("devices"), QJsonArray{}}});
        }
        const auto discovered = m_discovery->list();
        if (!discovered) {
            return errorReply(request.id, discovered.error().message);
        }
        return successReply(request.id,
                            {{QStringLiteral("devices"),
                              discoveredDevicesToJson(boundedDevices(discovered.value()))}});
    }
    case Operation::LoadProfile: {
        const auto profile =
            m_store.load(request.args.value(QStringLiteral("profileId")).toString());
        return profile ? successReply(request.id, profileData(profile.value()))
                       : errorReply(request.id, profile.error().message);
    }
    default:
        if (m_owner && m_owner != &peer) {
            return errorReply(request.id, QStringLiteral("Another editor is using the service."));
        }
        const auto reply = mutate(request);
        if (reply.value(QStringLiteral("ok")).toBool()) {
            const bool ownedMode = m_state.mode == Mode::Edit || m_state.mode == Mode::Test ||
                                   (m_state.mode == Mode::Fault && m_owner == &peer);
            m_owner = ownedMode ? &peer : nullptr;
        }
        return reply;
    }
}

void LiveSession::disconnect(const QLocalSocket &peer)
{
    if (m_owner != &peer) {
        return;
    }
    m_owner = nullptr;
    m_remapper.reset();
    m_state.output.clear();
    if (m_state.mode == Mode::Edit) {
        if (m_port) {
            m_port->release();
        }
        m_editNeedsTartarus = false;
        m_state = {};
        emitStateChanged();
    } else if (m_state.mode == Mode::Test) {
        if (m_port && m_port->isAcquired()) {
            m_state.mode = Mode::Suppressed;
            m_state.reason = QStringLiteral(
                "Test client disconnected. Pad remains suppressed; choose Resume Test or "
                "Deactivate.");
        } else {
            m_state.mode = Mode::Fault;
            m_state.reason =
                QStringLiteral("Tartarus disconnected. Reconnect it and release all controls.");
        }
        emitStateChanged();
    }
}

Result<bool> LiveSession::ensurePadNeutralOrAcquire(const QString &heldConflictMessage)
{
    using Acquired = Result<bool>;
    if (!m_port) {
        return Acquired::failure(ErrorCode::Io, QStringLiteral("No pad device port."));
    }
    if (m_port->isAcquired()) {
        // Keep existing grabs intact while verifying neutrality so a failed switch
        // never drops suppression or leaks factory events.
        const auto drained = m_port->drainPending();
        if (!drained) {
            return Acquired::failure(drained.error().code, drained.error().message);
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            return Acquired::failure(neutral.error().code, neutral.error().message);
        }
        if (!neutral.value()) {
            return Acquired::failure(ErrorCode::Conflict, heldConflictMessage);
        }
        return Acquired::success(false);
    }
    const auto acquired = m_port->acquire();
    if (!acquired) {
        return Acquired::failure(acquired.error().code, acquired.error().message);
    }
    return Acquired::success(true);
}

Result<void> LiveSession::activate(const ProfileId &profileId, Revision expected)
{
    if (!m_output) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Output activation is disabled because this service has no virtual "
                           "keyboard output."));
    }
    if (!m_port) {
        return Result<void>::failure(ErrorCode::Io, QStringLiteral("No pad device port."));
    }
    if (!m_remapper.heldControls().isEmpty()) {
        return Result<void>::failure(
            ErrorCode::Conflict, QStringLiteral("Release all controls before changing profiles."));
    }
    const auto loaded = m_store.load(profileId);
    if (!loaded) {
        return Result<void>::failure(loaded.error().code, loaded.error().message);
    }
    const auto &saved = loaded.value();
    if (saved.revision != expected) {
        return Result<void>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The saved profile changed. Reload it and try again."));
    }

    const DeviceEntry *tartarus = saved.findSpec(defaultDeviceId());
    if (!tartarus) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Live activation for non-Tartarus devices is not yet available."));
    }

    Remapper candidate;
    const auto valid = candidate.activate(*tartarus);
    if (!valid) {
        return valid;
    }

    const auto padReady = ensurePadNeutralOrAcquire(
        QStringLiteral("Release all Tartarus controls before activating a profile."));
    if (!padReady) {
        return Result<void>::failure(padReady.error().code, padReady.error().message);
    }
    const bool newlyAcquired = padReady.value();

    if (!m_output->isOpen()) {
        const auto opened = m_output->open();
        if (!opened) {
            if (newlyAcquired) {
                m_port->release();
            }
            return opened;
        }
    }

    m_remapper = std::move(candidate);
    m_activeProfile = saved;
    m_activeIntent = Mode::Active;
    m_suspended = false;
    m_editNeedsTartarus = false;
    m_owner = nullptr;
    m_state = {};
    m_state.mode = Mode::Active;
    m_state.activeId = saved.id;
    m_state.activeName = saved.name;
    m_state.activeRevision = saved.revision;
    m_state.reason = QStringLiteral("Active. Emitting shortcuts through xkeys virtual keyboard.");
    return Result<void>::success();
}

Result<void> LiveSession::enterTest(const ProfileId &profileId, Revision expected)
{
    if (!m_port) {
        return Result<void>::failure(ErrorCode::Io, QStringLiteral("No pad device port."));
    }
    if (!m_remapper.heldControls().isEmpty()) {
        return Result<void>::failure(
            ErrorCode::Conflict, QStringLiteral("Release all controls before changing profiles."));
    }
    const auto loaded = m_store.load(profileId);
    if (!loaded) {
        return Result<void>::failure(loaded.error().code, loaded.error().message);
    }
    const auto &saved = loaded.value();
    if (saved.revision != expected) {
        return Result<void>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The saved profile changed. Reload it and try again."));
    }

    const DeviceEntry *tartarus = saved.findSpec(defaultDeviceId());
    if (!tartarus) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Physical Test for non-Tartarus devices is not yet available."));
    }

    Remapper candidate;
    const auto valid = candidate.activate(*tartarus);
    if (!valid) {
        return valid;
    }

    const auto padReady = ensurePadNeutralOrAcquire(
        QStringLiteral("Release all Tartarus controls before entering Test mode."));
    if (!padReady) {
        return Result<void>::failure(padReady.error().code, padReady.error().message);
    }

    // Test mode never keeps a virtual output keyboard open.
    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }

    m_remapper = std::move(candidate);
    m_activeProfile = saved;
    m_activeIntent = Mode::Test;
    m_suspended = false;
    m_editNeedsTartarus = false;
    m_state = {};
    m_state.mode = Mode::Test;
    m_state.activeId = saved.id;
    m_state.activeName = saved.name;
    m_state.activeRevision = saved.revision;
    m_state.reason = QStringLiteral(
        "Physical Test active. Factory pad events are suppressed; no output is injected.");
    return Result<void>::success();
}

Result<void> LiveSession::resumeTest()
{
    if (!m_port || !m_activeProfile ||
        (m_state.mode != Mode::Suppressed && m_state.mode != Mode::Fault)) {
        return Result<void>::failure(
            ErrorCode::Invalid, QStringLiteral("No suppressed or faulted Test session to resume."));
    }

    if (m_port->isAcquired()) {
        const auto padReady = ensurePadNeutralOrAcquire(
            QStringLiteral("Release all Tartarus controls before resuming Test mode."));
        if (!padReady) {
            return Result<void>::failure(padReady.error().code, padReady.error().message);
        }
    } else {
        const auto acquired = m_port->acquire();
        if (!acquired) {
            m_state.mode = Mode::Fault;
            m_state.reason = acquired.error().message;
            emitStateChanged();
            return Result<void>::failure(acquired.error().code, acquired.error().message);
        }
    }

    if (m_output) {
        m_output->close();
    }

    const DeviceEntry *tartarus = m_activeProfile->findSpec(defaultDeviceId());
    if (!tartarus) {
        m_port->release();
        m_activeProfile.reset();
        m_activeIntent = Mode::Inactive;
        m_suspended = false;
        m_state = {};
        emitStateChanged();
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Physical Test for non-Tartarus devices is not yet available."));
    }

    Remapper fresh;
    const auto activated = fresh.activate(*tartarus);
    if (!activated) {
        m_port->release();
        m_activeProfile.reset();
        m_activeIntent = Mode::Inactive;
        m_suspended = false;
        m_state = {};
        emitStateChanged();
        return activated;
    }
    m_remapper = std::move(fresh);
    m_activeIntent = Mode::Test;
    m_suspended = false;
    m_state.mode = Mode::Test;
    m_state.output.clear();
    m_state.reason = QStringLiteral(
        "Physical Test resumed. Factory pad events are suppressed; no output is injected.");
    return Result<void>::success();
}

Result<void> LiveSession::deactivate()
{
    shutdown();
    m_remapper = {};
    m_activeProfile.reset();
    m_activeIntent = Mode::Inactive;
    m_owner = nullptr;
    m_state = {};
    m_state.mode = Mode::Inactive;
    m_state.reason = QStringLiteral("Deactivated. Factory pad behaviour has returned.");
    return Result<void>::success();
}

Snapshot LiveSession::snapshot() const
{
    Snapshot current = m_state;
    current.activeLayer = m_remapper.activeLayer();
    current.heldControls = m_remapper.heldControls();
    current.ownedKeys = m_remapper.ownedKeys();
    return current;
}

bool LiveSession::needsReconnectPolling() const
{
    if (!m_port || m_suspended) {
        return false;
    }
    if (m_state.mode == Mode::Fault && m_activeProfile.has_value()) {
        return true;
    }
    return m_state.mode == Mode::Edit && m_editNeedsTartarus && !m_port->isAcquired();
}

Result<void> LiveSession::recover()
{
    if (!m_port) {
        return Result<void>::failure(ErrorCode::Io, QStringLiteral("No pad device port."));
    }
    if (m_suspended || m_state.mode == Mode::Inactive) {
        return Result<void>::success();
    }
    if (m_state.mode == Mode::Edit) {
        if (!m_editNeedsTartarus || m_port->isAcquired()) {
            return Result<void>::success();
        }
        const auto acquired = m_port->acquire();
        if (!acquired) {
            if (acquired.error().code == ErrorCode::Conflict) {
                const QString message = QStringLiteral("Bind by feel unavailable (%1). Click "
                                                       "controls on the map to edit.")
                                            .arg(acquired.error().message);
                if (m_state.reason != message) {
                    m_state.reason = message;
                    emitStateChanged();
                }
            }
            return acquired;
        }
        m_state.reason = QStringLiteral(
            "Bind by feel ready. Press a Tartarus control or click the map to select it.");
        emitStateChanged();
        return Result<void>::success();
    }
    if (m_state.mode != Mode::Fault || !m_activeProfile) {
        return Result<void>::success();
    }

    const auto padReady =
        ensurePadNeutralOrAcquire(QStringLiteral("Release all Tartarus controls before resuming."));
    if (!padReady) {
        if (m_state.reason != padReady.error().message) {
            m_state.reason = padReady.error().message;
            emitStateChanged();
        }
        return Result<void>::failure(padReady.error().code, padReady.error().message);
    }

    const DeviceEntry *tartarus = m_activeProfile->findSpec(defaultDeviceId());
    if (!tartarus) {
        m_port->release();
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Live activation for non-Tartarus devices is not yet available."));
    }

    Remapper fresh;
    const auto activated = fresh.activate(*tartarus);
    if (!activated) {
        m_port->release();
        return activated;
    }

    if (m_activeIntent == Mode::Active) {
        if (!m_output) {
            m_port->release();
            return Result<void>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Output activation is disabled because this service has no virtual "
                               "keyboard output."));
        }
        if (!m_output->isOpen()) {
            const auto opened = m_output->open();
            if (!opened) {
                // Keep pad grabs intact and stop reconnect polling so a failing /dev/uinput open
                // never flaps grabs or leaks factory input (mirrors handleOutputWriteFailure).
                m_remapper = std::move(fresh);
                m_activeIntent = Mode::Inactive;
                m_state.output.clear();
                m_state.mode = Mode::Suppressed;
                m_state.reason = QStringLiteral("Virtual keyboard output failed (%1). Pad remains "
                                                "suppressed; Activate again or Deactivate.")
                                     .arg(opened.error().message);
                emit eventReady(ServerEvent{
                    EventKind::DeviceError, snapshot(), std::nullopt, m_state.reason, {}});
                return opened;
            }
        }
        m_remapper = std::move(fresh);
        m_state.output.clear();
        m_state.mode = Mode::Active;
        m_state.reason =
            QStringLiteral("Tartarus reconnected and verified. Active mappings resumed.");
        emitStateChanged();
        return Result<void>::success();
    }

    if (m_output) {
        m_output->close();
    }
    m_remapper = std::move(fresh);
    m_state.output.clear();
    if (m_activeIntent == Mode::Test && m_owner) {
        m_state.mode = Mode::Test;
        m_state.reason = QStringLiteral(
            "Tartarus reconnected and verified. Physical Test ready; no output is injected.");
    } else {
        m_state.mode = Mode::Suppressed;
        m_state.reason =
            m_activeIntent == Mode::Inactive
                ? QStringLiteral(
                      "Tartarus reconnected while suppressed. Choose Activate or Deactivate.")
                : QStringLiteral(
                      "Tartarus reconnected while suppressed. Choose Resume Test or Deactivate.");
    }
    emitStateChanged();
    return Result<void>::success();
}

void LiveSession::pollReconnect() { (void)recover(); }

QJsonObject LiveSession::stateData() const
{
    return {{QStringLiteral("state"), snapshotToJson(snapshot())}};
}

QJsonObject LiveSession::editProfile(const Request &request)
{
    if (!m_remapper.heldControls().isEmpty()) {
        return errorReply(request.id,
                          QStringLiteral("Release all controls before changing profiles."));
    }
    const auto profile = m_store.load(request.args.value(QStringLiteral("profileId")).toString());
    if (!profile) {
        return errorReply(request.id, profile.error().message);
    }
    const auto &saved = profile.value();

    // Verify neutral pad state or acquire the pad before draining/closing virtual output so
    // any fallible Conflict rejection (held key or competing grab) leaves prior state untouched.
    const bool hasTartarus = saved.findSpec(defaultDeviceId()) != nullptr;
    QString editReason;
    if (hasTartarus && m_port) {
        const bool wasAcquired = m_port->isAcquired();
        const auto padReady = ensurePadNeutralOrAcquire(
            QStringLiteral("Release all Tartarus controls before entering Edit mode."));
        if (padReady) {
            editReason = QStringLiteral(
                "Bind by feel ready. Press a Tartarus control or click the map to select it.");
        } else if (wasAcquired || padReady.error().code == ErrorCode::Conflict) {
            return errorReply(request.id, padReady.error().message);
        } else {
            editReason =
                QStringLiteral("Bind by feel unavailable (%1). Click controls on the map to edit.")
                    .arg(padReady.error().message);
        }
    } else if (!hasTartarus) {
        editReason = QStringLiteral(
            "Editing profile. Bind by feel is currently available for Razer Tartarus V2.");
    }

    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }
    if (!hasTartarus && m_port && m_port->isAcquired()) {
        m_port->release();
    }

    m_remapper = {};
    m_activeProfile.reset();
    m_activeIntent = Mode::Inactive;
    m_suspended = false;
    m_editNeedsTartarus = hasTartarus;
    m_state = {};
    m_state.mode = Mode::Edit;
    m_state.editProfileId = saved.id;
    m_state.reason = editReason;
    auto data = stateData();
    data.insert(QStringLiteral("profile"), profileToJson(saved));
    return successReply(request.id, data);
}

QJsonObject LiveSession::mutate(const Request &request)
{
    const auto &id = request.id;
    const auto &args = request.args;
    const auto profileId = args.value(QStringLiteral("profileId")).toString();
    const auto expected = args.value(QStringLiteral("expected")).toInteger();
    const auto name = args.value(QStringLiteral("name")).toString();

    switch (request.operation) {
    case Operation::CreateProfile:
        return createProfileReply(m_store, id, args);
    case Operation::SaveProfile: {
        auto profile = profileFromJson(args.value(QStringLiteral("profile")).toObject());
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (m_state.mode != Mode::Edit || m_state.editProfileId != profile.value().id) {
            return errorReply(id, QStringLiteral("Edit this profile before saving bindings."));
        }
        const bool needsTartarus = profile.value().findSpec(defaultDeviceId()) != nullptr;
        const QJsonObject reply =
            saveProfileReply(m_store, id, std::move(profile.value()), expected);
        if (!reply.value(QStringLiteral("ok")).toBool()) {
            return reply;
        }
        if (m_editNeedsTartarus && !needsTartarus) {
            m_editNeedsTartarus = false;
            if (m_port) {
                m_port->release();
            }
            m_state.reason = QStringLiteral(
                "Editing profile. Bind by feel is currently available for Razer Tartarus V2.");
        } else if (!m_editNeedsTartarus && needsTartarus) {
            m_editNeedsTartarus = true;
            if (m_suspended) {
                m_state.reason = QStringLiteral("Suspended. Waiting for resume.");
            } else if (m_port) {
                const auto padReady = ensurePadNeutralOrAcquire(
                    QStringLiteral("Release all Tartarus controls before entering Edit mode."));
                if (padReady) {
                    m_state.reason = QStringLiteral(
                        "Bind by feel ready. Press a Tartarus control or click the map to select "
                        "it.");
                } else {
                    m_state.reason = QStringLiteral("Bind by feel unavailable (%1). Click controls "
                                                    "on the map to edit.")
                                         .arg(padReady.error().message);
                }
            }
        }
        return reply;
    }
    case Operation::RenameProfile:
        return renameProfileReply(m_store, id, profileId, name, expected);
    case Operation::DeleteProfile: {
        if ((m_state.mode == Mode::Active || m_state.mode == Mode::Test ||
             m_state.mode == Mode::Suppressed || m_state.mode == Mode::Fault) &&
            m_state.activeId == profileId) {
            return errorReply(id, QStringLiteral("Deactivate this profile before deleting it."));
        }
        const auto removed = m_store.remove(profileId, expected);
        if (!removed) {
            return errorReply(id, removed.error().message);
        }
        if (m_state.mode == Mode::Edit && m_state.editProfileId == profileId) {
            if (m_port) {
                m_port->release();
            }
            m_editNeedsTartarus = false;
            m_state = {};
        }
        m_state.output.clear();
        return successReply(id, stateData());
    }
    case Operation::Edit:
        return editProfile(request);
    case Operation::EnterTest: {
        const auto entered = enterTest(profileId, expected);
        return entered ? successReply(id, stateData()) : errorReply(id, entered.error().message);
    }
    case Operation::ResumeTest: {
        const auto resumed = resumeTest();
        return resumed ? successReply(id, stateData()) : errorReply(id, resumed.error().message);
    }
    case Operation::Deactivate: {
        const auto stopped = deactivate();
        return stopped ? successReply(id, stateData()) : errorReply(id, stopped.error().message);
    }
    case Operation::Reset: {
        const QList<int> preOwned = m_remapper.ownedKeys();
        const auto released = m_remapper.reset();
        if (m_state.mode == Mode::Active && m_output && m_output->isOpen() && !released.isEmpty()) {
            const auto written = m_output->write(released);
            if (!written) {
                handleOutputWriteFailure(written.error().message, preOwned, released);
                return errorReply(id, written.error().message);
            }
        }
        m_state.output.clear();
        return successReply(id, stateData());
    }
    case Operation::Activate: {
        const auto activated = activate(profileId, expected);
        return activated ? successReply(id, stateData())
                         : errorReply(id, activated.error().message);
    }
    case Operation::Input:
        return errorReply(id, QStringLiteral("Simulated input is only available in demo mode."));
    case Operation::Hello:
    case Operation::Stop:
    case Operation::Profiles:
    case Operation::Devices:
    case Operation::LoadProfile:
        return errorReply(id, QStringLiteral("Invalid request."));
    }
    return errorReply(id, QStringLiteral("Unknown operation."));
}

void LiveSession::releaseOwnedOutput()
{
    const auto cleanup = m_remapper.reset();
    if (m_output && m_output->isOpen() && !cleanup.isEmpty()) {
        (void)m_output->write(cleanup);
    }
}

void LiveSession::handleOutputWriteFailure(const QString &reason, const QList<int> &preOwned,
                                           const OutputBatch &failedBatch)
{
    if (m_output && m_output->isOpen()) {
        OutputBatch cleanup;
        const auto appendUniqueUp = [&cleanup](int code) {
            const bool exists = std::ranges::any_of(
                cleanup, [code](const OutputEvent &ev) { return ev.code == code; });
            if (!exists) {
                cleanup.append({code, KeyTransition::Up});
            }
        };
        for (auto it = failedBatch.crbegin(); it != failedBatch.crend(); ++it) {
            if (it->transition == KeyTransition::Down) {
                appendUniqueUp(it->code);
            }
        }
        for (auto it = preOwned.crbegin(); it != preOwned.crend(); ++it) {
            appendUniqueUp(*it);
        }
        if (!cleanup.isEmpty()) {
            (void)m_output->write(cleanup);
        }
        m_output->close();
    }
    m_remapper.reset();
    m_activeIntent = Mode::Inactive;
    if (m_port && m_port->isAcquired()) {
        m_state.mode = Mode::Suppressed;
        m_state.reason = QStringLiteral("Virtual keyboard output failed (%1). Pad remains "
                                        "suppressed; Activate again or Deactivate.")
                             .arg(reason);
    } else {
        m_state.mode = Mode::Fault;
        m_state.reason = reason;
    }
    m_state.output.clear();
    emit eventReady(
        ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, m_state.reason, {}});
}

void LiveSession::onControlEvent(const ControlEvent &event)
{
    if (m_state.mode == Mode::Edit) {
        if (event.type == ControlEventType::Press && knownControl(event.control)) {
            emit eventReady(
                ServerEvent{EventKind::EditSelect, snapshot(), std::nullopt, {}, event.control});
        }
        return;
    }
    if (m_state.mode == Mode::Fault && m_activeProfile && m_port && m_port->isAcquired()) {
        if (event.type == ControlEventType::Release) {
            (void)recover();
        }
        return;
    }
    if (m_state.mode != Mode::Test && m_state.mode != Mode::Active) {
        return;
    }
    const QList<int> preOwned = m_remapper.ownedKeys();
    const auto resolution = m_remapper.consume(event);
    if (!resolution.valid) {
        emit eventReady(
            ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, resolution.error, {}});
        return;
    }
    if (m_state.mode == Mode::Active) {
        if (m_output && !resolution.output.isEmpty()) {
            const auto written = m_output->write(resolution.output);
            if (!written) {
                handleOutputWriteFailure(written.error().message, preOwned, resolution.output);
                return;
            }
        }
        emitStateChanged();
        return;
    }
    emit eventReady(ServerEvent{EventKind::TestInput, snapshot(), resolution, {}, {}});
}

void LiveSession::onDecodeError(const QString &reason)
{
    if (m_state.mode != Mode::Test && m_state.mode != Mode::Active && m_state.mode != Mode::Edit) {
        return;
    }
    emit eventReady(ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, reason, {}});
}

void LiveSession::onSyncDropped(const QString &reason)
{
    if (m_state.mode == Mode::Inactive) {
        return;
    }
    if (m_state.mode == Mode::Edit) {
        if (m_port && m_port->isAcquired()) {
            const auto drained = m_port->drainPending();
            if (!drained) {
                if (m_port && m_port->isAcquired()) {
                    onDeviceLost(drained.error().message);
                }
                return;
            }
            const auto neutral = m_port->verifyAndCheckNeutral();
            if (!neutral && m_port && m_port->isAcquired()) {
                onDeviceLost(neutral.error().message);
            }
        }
        return;
    }

    const QList<int> preOwned = m_remapper.ownedKeys();
    const auto cleanup = m_remapper.reset();
    if (m_output && m_output->isOpen() && !cleanup.isEmpty()) {
        const auto written = m_output->write(cleanup);
        if (!written) {
            handleOutputWriteFailure(written.error().message, preOwned, cleanup);
            return;
        }
    }
    m_state.output.clear();

    if (m_port && m_port->isAcquired()) {
        const auto drained = m_port->drainPending();
        if (!drained) {
            if (m_state.mode != Mode::Fault) {
                onDeviceLost(drained.error().message);
            }
            return;
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            if (m_state.mode != Mode::Fault) {
                onDeviceLost(neutral.error().message);
            }
            return;
        }
        if (neutral.value()) {
            if (m_state.mode == Mode::Fault && m_activeProfile) {
                (void)recover();
                return;
            }
            m_state.reason = QStringLiteral(
                "Tartarus resynchronized after dropped events; all controls neutral.");
            emitStateChanged();
            return;
        }
    }

    if (m_output) {
        m_output->close();
    }
    m_state.mode = Mode::Fault;
    m_state.reason = reason;
    emit eventReady(ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, reason, {}});
}

void LiveSession::onDeviceLost(const QString &reason)
{
    if (m_state.mode == Mode::Inactive) {
        return;
    }
    if (m_state.mode == Mode::Edit) {
        if (m_port) {
            m_port->release();
        }
        m_state.reason = QStringLiteral(
            "Tartarus disconnected during Edit. Click controls on the map to keep editing.");
        emit eventReady(
            ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, m_state.reason, {}});
        return;
    }
    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }
    if (m_port) {
        m_port->release();
    }
    m_state.mode = Mode::Fault;
    m_state.output.clear();
    m_state.reason = reason;
    emit eventReady(ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, reason, {}});
}

void LiveSession::onPrepareForSleep(bool sleeping)
{
    if (sleeping) {
        if (m_suspended) {
            return;
        }
        m_suspended = true;
        switch (m_state.mode) {
        case Mode::Inactive:
            return;
        case Mode::Active:
            releaseOwnedOutput();
            if (m_output) {
                m_output->close();
            }
            if (m_port) {
                m_port->release();
            }
            m_state.mode = Mode::Fault;
            m_state.output.clear();
            m_state.reason = QStringLiteral(
                "System suspending. Active mappings paused until resume and neutral input.");
            emitStateChanged();
            return;
        case Mode::Test:
            m_remapper.reset();
            if (m_output) {
                m_output->close();
            }
            if (m_port) {
                m_port->release();
            }
            m_state.mode = Mode::Fault;
            m_state.output.clear();
            m_state.reason = QStringLiteral(
                "System suspending. Physical Test paused until resume and neutral input.");
            emitStateChanged();
            return;
        case Mode::Suppressed:
            m_remapper.reset();
            if (m_output) {
                m_output->close();
            }
            if (m_port) {
                m_port->release();
            }
            m_state.mode = Mode::Fault;
            m_state.output.clear();
            m_state.reason =
                QStringLiteral("System suspending. Suppressed session paused until resume.");
            emitStateChanged();
            return;
        case Mode::Edit:
            if (!m_editNeedsTartarus) {
                return;
            }
            if (m_port) {
                m_port->release();
            }
            m_state.reason = QStringLiteral("System suspending. Bind by feel paused until resume.");
            emitStateChanged();
            return;
        case Mode::Fault:
            releaseOwnedOutput();
            if (m_output) {
                m_output->close();
            }
            if (m_port) {
                m_port->release();
            }
            m_state.output.clear();
            m_state.reason =
                QStringLiteral("System suspending. Waiting for resume and neutral input.");
            emitStateChanged();
            return;
        }
        return;
    }

    const bool wasSuspended = m_suspended;
    m_suspended = false;
    if (m_state.mode == Mode::Inactive) {
        return;
    }
    if (m_state.mode == Mode::Fault || (m_state.mode == Mode::Edit && m_editNeedsTartarus)) {
        const QString previousReason = m_state.reason;
        const auto recovered = recover();
        if (!recovered && wasSuspended && m_state.reason == previousReason) {
            if (m_state.mode == Mode::Edit) {
                m_state.reason = QStringLiteral("Bind by feel unavailable (%1). Click controls on "
                                                "the map to edit.")
                                     .arg(recovered.error().message);
            }
            emitStateChanged();
        }
    }
}

void LiveSession::onDevicesChanged()
{
    if (!m_discovery) {
        return;
    }
    const auto discovered = m_discovery->list();
    if (!discovered) {
        return;
    }
    emit eventReady(ServerEvent{
        EventKind::DevicesChanged, {}, std::nullopt, {}, {}, boundedDevices(discovered.value())});
}

void LiveSession::emitStateChanged()
{
    emit eventReady(ServerEvent{EventKind::StateChanged, snapshot(), std::nullopt, {}, {}});
}

ServiceServer::ServiceServer(const QString &endpoint, std::unique_ptr<Session> session,
                             PeerAuthorizer authorizer, QObject *parent)
    : QObject(parent), m_session(std::move(session)), m_authorizer(std::move(authorizer))
{
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    m_server.setMaxPendingConnections(maxPeers);
    connect(&m_server, &QLocalServer::newConnection, this, &ServiceServer::acceptPeers);
    if (m_session) {
        connect(m_session.get(), &Session::eventReady, this, [this](const ServerEvent &event) {
            updateReconnectTimer();
            broadcast(event);
        });
        m_reconnectTimer.setInterval(500);
        connect(&m_reconnectTimer, &QTimer::timeout, m_session.get(), &Session::pollReconnect);
    }
    if (!m_server.listen(endpoint)) {
        m_error = m_server.errorString();
    }
}

ServiceServer::ServiceServer(const QString &endpoint, const QString &profilesDir,
                             std::unique_ptr<pad::DevicePort> port, PeerAuthorizer authorizer,
                             std::unique_ptr<pad::OutputDevice> output, QObject *parent)
    : ServiceServer(endpoint,
                    std::make_unique<LiveSession>(profilesDir, std::move(port), std::move(output)),
                    std::move(authorizer), parent)
{
}

ServiceServer::~ServiceServer()
{
    m_reconnectTimer.stop();
    m_server.close();
    for (const auto &peer : m_peers) {
        if (peer.socket) {
            peer.socket->disconnect(this);
            peer.socket->abort();
        }
    }
    m_peers.clear();
}

void ServiceServer::shutdown()
{
    m_stopping = true;
    m_reconnectTimer.stop();
    m_server.close();
    if (m_session) {
        m_session->shutdown();
    }
    const auto peers = m_peers;
    m_peers.clear();
    for (const auto &peer : peers) {
        if (peer.socket) {
            peer.socket->disconnect(this);
            peer.socket->abort();
        }
    }
    emitStoppedOnce();
}

void ServiceServer::emitStoppedOnce()
{
    if (!m_stoppedEmitted) {
        m_stoppedEmitted = true;
        emit stopped();
    }
}

void ServiceServer::acceptPeers()
{
    while (m_server.hasPendingConnections()) {
        QLocalSocket *socket = m_server.nextPendingConnection();
        if (m_stopping || m_peers.size() >= maxPeers || (m_authorizer && !m_authorizer(*socket))) {
            socket->abort();
            socket->deleteLater();
            continue;
        }

        socket->setReadBufferSize(maxFrameBytes + 1);
        auto *deadline = new QTimer(socket);
        deadline->setSingleShot(true);
        connect(deadline, &QTimer::timeout, socket, &QLocalSocket::abort);
        deadline->start(timeoutMs);

        m_peers.append({socket, deadline, false, false});
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            m_peers.removeIf([socket](const Peer &peer) { return peer.socket == socket; });
            if (m_session) {
                m_session->disconnect(*socket);
            }
            updateReconnectTimer();
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { consume(*socket); });
    }
}

void ServiceServer::consume(QLocalSocket &socket)
{
    if (m_stopping) {
        return;
    }
    auto findPeer = [this, &socket]() -> Peer * {
        const auto it = std::ranges::find(m_peers, &socket, &Peer::socket);
        return it == m_peers.end() ? nullptr : &(*it);
    };

    QJsonObject object;
    while (socket.state() == QLocalSocket::ConnectedState) {
        Peer *peer = findPeer();
        if (!peer) {
            return;
        }
        const Frame frame = readFrame(socket, object);
        if (frame == Frame::Invalid) {
            socket.abort();
            return;
        }
        if (frame == Frame::Incomplete) {
            if (socket.bytesAvailable() > 0 && !peer->deadline->isActive()) {
                peer->deadline->start(timeoutMs);
            }
            return;
        }

        if (peer->greeted) {
            peer->deadline->stop();
        }
        Request request{};
        const QString error = parseRequest(object, request);
        if (request.id.isEmpty()) {
            socket.abort();
            return;
        }
        if (!error.isEmpty()) {
            if (!sendFrame(socket, errorReply(request.id, error))) {
                socket.abort();
            }
            continue;
        }

        if (request.operation == Operation::Hello) {
            peer->greeted = true;
            peer->deadline->stop();
        }
        if (!peer->greeted) {
            if (!sendFrame(socket, errorReply(request.id, QStringLiteral("Send hello first.")))) {
                socket.abort();
            }
            continue;
        }
        if (request.operation == Operation::Stop) {
            stop(socket, request.id);
            return;
        }
        if (request.operation == Operation::Devices) {
            peer->subscribedDevices = true;
        }

        const Snapshot before = m_session->snapshot();
        const QJsonObject reply = m_session->handle(socket, request);
        updateReconnectTimer();
        if (!sendFrame(socket, reply)) {
            socket.abort();
            return;
        }
        if (m_session->pushesEvents() && request.operation != Operation::Hello &&
            request.operation != Operation::Profiles && request.operation != Operation::Devices &&
            request.operation != Operation::LoadProfile) {
            const Snapshot after = m_session->snapshot();
            if (before != after && reply.value(QStringLiteral("ok")).toBool()) {
                const bool replyCarriesState = reply.value(QStringLiteral("data"))
                                                   .toObject()
                                                   .contains(QStringLiteral("state"));
                broadcast(ServerEvent{EventKind::StateChanged, after, std::nullopt, {}, {}},
                          replyCarriesState ? &socket : nullptr);
            }
        }
    }
}

void ServiceServer::broadcast(const ServerEvent &event, const QLocalSocket *exclude)
{
    if (m_peers.isEmpty()) {
        return;
    }

    const bool ownerOnly =
        event.kind == EventKind::EditSelect || event.kind == EventKind::TestInput;
    const bool devicesOnly = event.kind == EventKind::DevicesChanged;
    const QLocalSocket *owner = ownerOnly && m_session ? m_session->owner() : nullptr;
    if (ownerOnly && !owner) {
        return;
    }

    const QJsonObject frame = makeEvent(event);
    const auto peers = m_peers;
    QList<QLocalSocket *> failed;
    for (const auto &peer : peers) {
        if (ownerOnly && peer.socket != owner) {
            continue;
        }
        if (devicesOnly && !peer.subscribedDevices) {
            continue;
        }
        if (peer.greeted && peer.socket && peer.socket != exclude &&
            peer.socket->state() == QLocalSocket::ConnectedState) {
            if (!sendFrame(*peer.socket, frame)) {
                failed.append(peer.socket);
            }
        }
    }
    // Abort failed peers after delivering to healthy peers so disconnect callbacks
    // cannot re-enter broadcast() and reorder snapshots.
    for (QLocalSocket *socket : failed) {
        if (socket->state() == QLocalSocket::ConnectedState) {
            socket->abort();
        }
    }
}

void ServiceServer::updateReconnectTimer()
{
    if (m_session && m_session->needsReconnectPolling()) {
        if (!m_reconnectTimer.isActive()) {
            m_reconnectTimer.start();
        }
    } else if (m_reconnectTimer.isActive()) {
        m_reconnectTimer.stop();
    }
}

void ServiceServer::stop(QLocalSocket &socket, const QString &id)
{
    m_stopping = true;
    m_reconnectTimer.stop();
    m_server.close();
    if (m_session) {
        m_session->shutdown();
    }
    const auto peers = m_peers;
    m_peers.clear();
    for (const auto &peer : peers) {
        if (peer.socket && peer.socket != &socket) {
            peer.socket->disconnect(this);
            peer.socket->abort();
        }
    }
    if (!sendFrame(socket, successReply(id))) {
        socket.abort();
        emitStoppedOnce();
        return;
    }
    connect(&socket, &QLocalSocket::disconnected, this, &ServiceServer::emitStoppedOnce);
    QTimer::singleShot(timeoutMs, this, &ServiceServer::emitStoppedOnce);
    socket.disconnectFromServer();
}

} // namespace xkeys
