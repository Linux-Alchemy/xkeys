#include "session.h"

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
} // namespace

DemoSession::DemoSession(const QString &profilesDir)
    : m_profilesDir(profilesDir), m_store(profilesDir)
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
        return profilesReply(request.id);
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

QJsonObject DemoSession::stateData() const
{
    Snapshot snapshot = m_state;
    snapshot.activeLayer = m_remapper.activeLayer();
    snapshot.heldControls = m_remapper.heldControls();
    snapshot.ownedKeys = m_remapper.ownedKeys();
    return {{QStringLiteral("state"), snapshotToJson(snapshot)}};
}

QJsonObject DemoSession::profilesReply(const QString &id) const
{
    const auto profiles = m_store.list();
    if (!profiles) {
        return errorReply(id, profiles.error().message);
    }
    QJsonArray list;
    for (const auto &profile : profiles.value()) {
        list.append(metadataToJson(profile));
    }
    return successReply(id, {{QStringLiteral("profiles"), list}});
}

QJsonObject DemoSession::saveProfile(const QString &id, Profile profile, Revision expected)
{
    const auto saved = m_store.save(profile, expected);
    if (!saved) {
        return errorReply(id, saved.error().message);
    }
    profile.revision = saved.value();
    return successReply(id, profileData(profile));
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
        return saveProfile(
            id, makeBlankProfile(QUuid::createUuid().toString(QUuid::WithoutBraces), name), 0);
    case Operation::SaveProfile: {
        auto profile = profileFromJson(args.value(QStringLiteral("profile")).toObject());
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (m_state.mode != Mode::Edit || m_state.editProfileId != profile.value().id) {
            return errorReply(id, QStringLiteral("Edit this profile before saving bindings."));
        }
        return saveProfile(id, std::move(profile.value()), expected);
    }
    case Operation::RenameProfile: {
        auto profile = m_store.load(profileId);
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (profile.value().revision != expected) {
            return errorReply(
                id, QStringLiteral("The saved profile changed. Reload it and try again."));
        }
        profile.value().name = name;
        return saveProfile(id, std::move(profile.value()), expected);
    }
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
    const auto activated = m_remapper.activate(saved);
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

TestSession::TestSession(const QString &profilesDir, std::unique_ptr<pad::DevicePort> port,
                         std::unique_ptr<pad::OutputDevice> output, QObject *parent)
    : QObject(parent), m_profilesDir(profilesDir), m_store(profilesDir), m_port(std::move(port)),
      m_output(std::move(output))
{
    if (m_port) {
        connect(m_port.get(), &pad::DevicePort::controlEvent, this, &TestSession::onControlEvent);
        connect(m_port.get(), &pad::DevicePort::decodeError, this, &TestSession::onDecodeError);
        connect(m_port.get(), &pad::DevicePort::deviceLost, this, &TestSession::onDeviceLost);
    }
}

TestSession::~TestSession()
{
    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }
    if (m_port) {
        m_port->release();
    }
}

QJsonObject TestSession::handle(const QLocalSocket &peer, const Request &request)
{
    switch (request.operation) {
    case Operation::Hello: {
        auto data = stateData();
        data.insert(QStringLiteral("profilesDir"), m_profilesDir);
        data.insert(QStringLiteral("outputEnabled"), m_output != nullptr);
        return successReply(request.id, data);
    }
    case Operation::Profiles:
        return profilesReply(request.id);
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

void TestSession::disconnect(const QLocalSocket &peer)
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

Result<void> TestSession::activate(const ProfileId &profileId, Revision expected)
{
    if (!m_output) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Output activation is disabled in Test-only mode; launch with --live "
                           "to emit shortcuts."));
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

    Remapper candidate;
    const auto valid = candidate.activate(saved);
    if (!valid) {
        return valid;
    }

    const bool newlyAcquired = !m_port->isAcquired();
    if (!newlyAcquired) {
        const auto drained = m_port->drainPending();
        if (!drained) {
            return drained;
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            return Result<void>::failure(neutral.error().code, neutral.error().message);
        }
        if (!neutral.value()) {
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Release all Tartarus controls before activating a profile."));
        }
    } else {
        const auto acquired = m_port->acquire();
        if (!acquired) {
            return Result<void>::failure(acquired.error().code, acquired.error().message);
        }
    }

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
    m_owner = nullptr;
    m_state = {};
    m_state.mode = Mode::Active;
    m_state.activeId = saved.id;
    m_state.activeName = saved.name;
    m_state.activeRevision = saved.revision;
    m_state.reason = QStringLiteral("Active. Emitting shortcuts through xkeys virtual keyboard.");
    return Result<void>::success();
}

Result<void> TestSession::enterTest(const ProfileId &profileId, Revision expected)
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

    Remapper candidate;
    const auto valid = candidate.activate(saved);
    if (!valid) {
        return valid;
    }

    if (m_port->isAcquired()) {
        // Keep existing grabs intact while verifying neutrality so a failed switch
        // never drops suppression or leaks factory events.
        const auto drained = m_port->drainPending();
        if (!drained) {
            return drained;
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            return Result<void>::failure(neutral.error().code, neutral.error().message);
        }
        if (!neutral.value()) {
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Release all Tartarus controls before entering Test mode."));
        }
    } else {
        const auto acquired = m_port->acquire();
        if (!acquired) {
            return Result<void>::failure(acquired.error().code, acquired.error().message);
        }
    }

    // Test mode never keeps a virtual output keyboard open.
    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }

    m_remapper = std::move(candidate);
    m_activeProfile = saved;
    m_activeIntent = Mode::Test;
    m_state = {};
    m_state.mode = Mode::Test;
    m_state.activeId = saved.id;
    m_state.activeName = saved.name;
    m_state.activeRevision = saved.revision;
    m_state.reason = QStringLiteral(
        "Physical Test active. Factory pad events are suppressed; no output is injected.");
    return Result<void>::success();
}

Result<void> TestSession::resumeTest()
{
    if (!m_port || !m_activeProfile ||
        (m_state.mode != Mode::Suppressed && m_state.mode != Mode::Fault)) {
        return Result<void>::failure(
            ErrorCode::Invalid, QStringLiteral("No suppressed or faulted Test session to resume."));
    }

    if (m_state.mode == Mode::Suppressed && m_port->isAcquired()) {
        const auto drained = m_port->drainPending();
        if (!drained) {
            return drained;
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            return Result<void>::failure(neutral.error().code, neutral.error().message);
        }
        if (!neutral.value()) {
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Release all Tartarus controls before resuming Test mode."));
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

    Remapper fresh;
    const auto activated = fresh.activate(*m_activeProfile);
    if (!activated) {
        m_port->release();
        m_activeProfile.reset();
        m_activeIntent = Mode::Inactive;
        m_state = {};
        emitStateChanged();
        return activated;
    }
    m_remapper = std::move(fresh);
    m_activeIntent = Mode::Test;
    m_state.mode = Mode::Test;
    m_state.output.clear();
    m_state.reason = QStringLiteral(
        "Physical Test resumed. Factory pad events are suppressed; no output is injected.");
    return Result<void>::success();
}

Result<void> TestSession::deactivate()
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
    m_owner = nullptr;
    m_state = {};
    m_state.mode = Mode::Inactive;
    m_state.reason = QStringLiteral("Deactivated. Factory pad behaviour has returned.");
    return Result<void>::success();
}

Snapshot TestSession::snapshot() const
{
    Snapshot current = m_state;
    current.activeLayer = m_remapper.activeLayer();
    current.heldControls = m_remapper.heldControls();
    current.ownedKeys = m_remapper.ownedKeys();
    return current;
}

void TestSession::pollReconnect()
{
    if (!m_port || m_state.mode != Mode::Fault || !m_activeProfile) {
        return;
    }
    const auto acquired = m_port->acquire();
    if (!acquired) {
        if (m_state.reason != acquired.error().message) {
            m_state.reason = acquired.error().message;
            emitStateChanged();
        }
        return;
    }

    Remapper fresh;
    if (!fresh.activate(*m_activeProfile)) {
        m_port->release();
        return;
    }

    if (m_activeIntent == Mode::Active && m_output) {
        const auto opened = m_output->open();
        if (!opened) {
            m_port->release();
            if (m_state.reason != opened.error().message) {
                m_state.reason = opened.error().message;
                emitStateChanged();
            }
            return;
        }
        m_remapper = std::move(fresh);
        m_state.output.clear();
        m_state.mode = Mode::Active;
        m_state.reason =
            QStringLiteral("Tartarus reconnected and verified. Active mappings resumed.");
        emitStateChanged();
        return;
    }

    m_remapper = std::move(fresh);
    m_state.output.clear();
    if (m_owner) {
        m_state.mode = Mode::Test;
        m_state.reason = QStringLiteral(
            "Tartarus reconnected and verified. Physical Test ready; no output is injected.");
    } else {
        m_state.mode = Mode::Suppressed;
        m_state.reason = QStringLiteral(
            "Tartarus reconnected while suppressed. Choose Resume Test or Deactivate.");
    }
    emitStateChanged();
}

QJsonObject TestSession::stateData() const
{
    return {{QStringLiteral("state"), snapshotToJson(snapshot())}};
}

QJsonObject TestSession::profilesReply(const QString &id) const
{
    const auto profiles = m_store.list();
    if (!profiles) {
        return errorReply(id, profiles.error().message);
    }
    QJsonArray list;
    for (const auto &profile : profiles.value()) {
        list.append(metadataToJson(profile));
    }
    return successReply(id, {{QStringLiteral("profiles"), list}});
}

QJsonObject TestSession::saveProfile(const QString &id, Profile profile, Revision expected)
{
    const auto saved = m_store.save(profile, expected);
    if (!saved) {
        return errorReply(id, saved.error().message);
    }
    profile.revision = saved.value();
    return successReply(id, profileData(profile));
}

QJsonObject TestSession::editProfile(const Request &request)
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
    QString editReason;
    if (m_port && m_port->isAcquired()) {
        const auto drained = m_port->drainPending();
        if (!drained) {
            return errorReply(request.id, drained.error().message);
        }
        const auto neutral = m_port->verifyAndCheckNeutral();
        if (!neutral) {
            return errorReply(request.id, neutral.error().message);
        }
        if (!neutral.value()) {
            return errorReply(
                request.id,
                QStringLiteral("Release all Tartarus controls before entering Edit mode."));
        }
        editReason = QStringLiteral(
            "Bind by feel ready. Press a Tartarus control or click the map to select it.");
    } else if (m_port) {
        const auto acquired = m_port->acquire();
        if (acquired) {
            editReason = QStringLiteral(
                "Bind by feel ready. Press a Tartarus control or click the map to select it.");
        } else if (acquired.error().code == ErrorCode::Conflict) {
            return errorReply(request.id, acquired.error().message);
        } else {
            editReason =
                QStringLiteral("Bind by feel unavailable (%1). Click controls on the map to edit.")
                    .arg(acquired.error().message);
        }
    }

    releaseOwnedOutput();
    if (m_output) {
        m_output->close();
    }

    m_remapper = {};
    m_activeProfile.reset();
    m_activeIntent = Mode::Inactive;
    m_state = {};
    m_state.mode = Mode::Edit;
    m_state.editProfileId = saved.id;
    m_state.reason = editReason;
    auto data = stateData();
    data.insert(QStringLiteral("profile"), profileToJson(saved));
    return successReply(request.id, data);
}

QJsonObject TestSession::mutate(const Request &request)
{
    const auto &id = request.id;
    const auto &args = request.args;
    const auto profileId = args.value(QStringLiteral("profileId")).toString();
    const auto expected = args.value(QStringLiteral("expected")).toInteger();
    const auto name = args.value(QStringLiteral("name")).toString();

    switch (request.operation) {
    case Operation::CreateProfile:
        return saveProfile(
            id, makeBlankProfile(QUuid::createUuid().toString(QUuid::WithoutBraces), name), 0);
    case Operation::SaveProfile: {
        auto profile = profileFromJson(args.value(QStringLiteral("profile")).toObject());
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (m_state.mode != Mode::Edit || m_state.editProfileId != profile.value().id) {
            return errorReply(id, QStringLiteral("Edit this profile before saving bindings."));
        }
        return saveProfile(id, std::move(profile.value()), expected);
    }
    case Operation::RenameProfile: {
        auto profile = m_store.load(profileId);
        if (!profile) {
            return errorReply(id, profile.error().message);
        }
        if (profile.value().revision != expected) {
            return errorReply(
                id, QStringLiteral("The saved profile changed. Reload it and try again."));
        }
        profile.value().name = name;
        return saveProfile(id, std::move(profile.value()), expected);
    }
    case Operation::DeleteProfile: {
        if (!m_state.activeId.isEmpty() && m_state.activeId == profileId) {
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
    case Operation::LoadProfile:
        return errorReply(id, QStringLiteral("Unexpected operation."));
    }
    return errorReply(id, QStringLiteral("Unknown operation."));
}

void TestSession::releaseOwnedOutput()
{
    const auto released = m_remapper.reset();
    if (m_output && m_output->isOpen() && !released.isEmpty()) {
        (void)m_output->write(released);
    }
}

void TestSession::handleOutputWriteFailure(const QString &reason, const QList<int> &preOwned,
                                           const OutputBatch &failedBatch)
{
    // Build a deduplicated reverse-order Up cleanup batch covering every key that
    // was owned before the failed write or pressed within the failed batch, because
    // Remapper::consume()/reset() may already have cleared those keys from m_ownedKeys.
    QList<int> toRelease = preOwned;
    for (const auto &ev : failedBatch) {
        if (ev.transition == KeyTransition::Down && !toRelease.contains(ev.code)) {
            toRelease.append(ev.code);
        }
    }
    const auto remaining = m_remapper.reset();
    for (const auto &ev : remaining) {
        if (!toRelease.contains(ev.code)) {
            toRelease.append(ev.code);
        }
    }

    if (m_output && m_output->isOpen() && !toRelease.isEmpty()) {
        OutputBatch cleanup;
        cleanup.reserve(toRelease.size());
        for (qsizetype i = toRelease.size() - 1; i >= 0; --i) {
            cleanup.append({toRelease[i], KeyTransition::Up});
        }
        (void)m_output->write(cleanup);
    }
    if (m_output) {
        m_output->close();
    }
    // Clear Active auto-resume intent so a subsequent unplug/reconnect lands safely
    // in Suppressed rather than silently re-opening virtual keyboard output.
    m_activeIntent = Mode::Suppressed;
    m_state.output.clear();
    if (m_port && m_port->isAcquired()) {
        m_state.mode = Mode::Suppressed;
        m_state.reason =
            QStringLiteral("%1 Mapping suppressed and virtual output closed. Choose Deactivate "
                           "or Activate again.")
                .arg(reason);
    } else {
        m_state.mode = Mode::Fault;
        m_state.reason = reason;
    }
    emit eventReady(
        ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, m_state.reason, {}});
}

void TestSession::onControlEvent(const ControlEvent &event)
{
    if (m_state.mode == Mode::Edit) {
        if (event.type == ControlEventType::Press && knownControl(event.control)) {
            emit eventReady(
                ServerEvent{EventKind::EditSelect, snapshot(), std::nullopt, {}, event.control});
        }
        return;
    }
    if (m_state.mode != Mode::Test && m_state.mode != Mode::Active) {
        return;
    }
    const QList<int> preOwned = m_remapper.ownedKeys();
    const auto resolution = m_remapper.consume(event);
    if (!resolution.valid) {
        return;
    }
    m_state.output.clear();
    if (m_state.mode == Mode::Active) {
        if (!m_output || !m_output->isOpen()) {
            handleOutputWriteFailure(QStringLiteral("Virtual keyboard output is not available."),
                                     preOwned, resolution.output);
            return;
        }
        if (!resolution.output.isEmpty()) {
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

void TestSession::onDecodeError(const QString &reason)
{
    if (m_state.mode != Mode::Test && m_state.mode != Mode::Active && m_state.mode != Mode::Edit) {
        return;
    }
    emit eventReady(ServerEvent{EventKind::DeviceError, snapshot(), std::nullopt, reason, {}});
}

void TestSession::onDeviceLost(const QString &reason)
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

void TestSession::emitStateChanged()
{
    emit eventReady(ServerEvent{EventKind::StateChanged, snapshot(), std::nullopt, {}, {}});
}

TestServer::TestServer(const QString &endpoint, const QString &profilesDir,
                       std::unique_ptr<pad::DevicePort> port, PeerAuthorizer authorizer,
                       std::unique_ptr<pad::OutputDevice> output, QObject *parent)
    : QObject(parent), m_session(profilesDir, std::move(port), std::move(output), this),
      m_authorizer(authorizer ? std::move(authorizer) : PeerAuthorizer(sameUserPeer))
{
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    m_server.setMaxPendingConnections(maxPeers);
    connect(&m_server, &QLocalServer::newConnection, this, &TestServer::acceptPeers);
    connect(&m_session, &TestSession::eventReady, this, [this](const ServerEvent &event) {
        updateReconnectTimer();
        broadcast(event);
    });
    m_reconnectTimer.setInterval(750);
    connect(&m_reconnectTimer, &QTimer::timeout, &m_session, &TestSession::pollReconnect);

    if (!m_server.listen(endpoint)) {
        m_error = m_server.errorString();
    }
}

TestServer::~TestServer()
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

void TestServer::acceptPeers()
{
    while (m_server.hasPendingConnections()) {
        QLocalSocket *socket = m_server.nextPendingConnection();
        if (m_peers.size() >= maxPeers || !m_authorizer(*socket)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }

        socket->setReadBufferSize(maxFrameBytes + 1);
        auto *deadline = new QTimer(socket);
        deadline->setSingleShot(true);
        connect(deadline, &QTimer::timeout, socket, &QLocalSocket::abort);
        deadline->start(timeoutMs);

        m_peers.append({socket, deadline, false});
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            m_peers.removeIf([socket](const Peer &peer) { return peer.socket == socket; });
            m_session.disconnect(*socket);
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { consume(*socket); });
    }
}

void TestServer::consume(QLocalSocket &socket)
{
    auto findPeer = [this, &socket]() -> Peer * {
        const auto item = std::ranges::find(m_peers, &socket, &Peer::socket);
        return item == m_peers.end() ? nullptr : &*item;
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
        } else if (request.operation == Operation::Stop) {
            stop(socket, request.id);
            return;
        } else {
            const Snapshot before = m_session.snapshot();
            const auto reply = m_session.handle(socket, request);
            updateReconnectTimer();
            if (!sendFrame(socket, reply)) {
                socket.abort();
                return;
            }
            const Snapshot after = m_session.snapshot();
            const bool stateChanged =
                before.mode != after.mode || before.activeId != after.activeId ||
                before.activeRevision != after.activeRevision ||
                before.editProfileId != after.editProfileId ||
                before.activeLayer != after.activeLayer ||
                before.heldControls != after.heldControls || before.ownedKeys != after.ownedKeys;
            if (stateChanged && reply.value(QStringLiteral("ok")).toBool()) {
                broadcast(ServerEvent{EventKind::StateChanged, after, std::nullopt, {}, {}},
                          &socket);
            }
        }
    }
}

void TestServer::broadcast(const ServerEvent &event, const QLocalSocket *exclude)
{
    const bool ownerOnly = event.kind == EventKind::EditSelect;
    const QLocalSocket *owner = ownerOnly ? m_session.owner() : nullptr;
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
        if (peer.greeted && peer.socket && peer.socket != exclude &&
            peer.socket->state() == QLocalSocket::ConnectedState) {
            if (!sendFrame(*peer.socket, frame)) {
                failed.append(peer.socket);
            }
        }
    }
    // Defer socket aborts until every healthy peer has received this frame so a
    // disconnect transition cannot re-entrantly reorder snapshots.
    for (QLocalSocket *broken : failed) {
        broken->abort();
    }
}

void TestServer::updateReconnectTimer()
{
    if (m_session.snapshot().mode == Mode::Fault) {
        if (!m_reconnectTimer.isActive()) {
            m_reconnectTimer.start();
        }
    } else if (m_reconnectTimer.isActive()) {
        m_reconnectTimer.stop();
    }
}

void TestServer::stop(QLocalSocket &socket, const QString &id)
{
    m_reconnectTimer.stop();
    m_server.close();
    (void)m_session.deactivate();
    if (!sendFrame(socket, successReply(id))) {
        emit stopped();
        return;
    }

    connect(&socket, &QLocalSocket::disconnected, this, &TestServer::stopped);
    QTimer::singleShot(timeoutMs, this, &TestServer::stopped);
    socket.disconnectFromServer();
}

} // namespace xkeys
