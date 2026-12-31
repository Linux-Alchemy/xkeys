#include "controller.h"

#include "core/device_spec.h"
#include "core/profile_store.h"
#include "core/remapper.h"

#include <QVariantMap>

#include <utility>

namespace xkeys
{

using namespace ipc;

namespace
{
QString transportDisplayLabel(DeviceTransport transport)
{
    switch (transport) {
    case DeviceTransport::Usb:
        return QStringLiteral("USB");
    case DeviceTransport::WirelessReceiver:
        return QStringLiteral("Wireless");
    case DeviceTransport::Bluetooth:
        return QStringLiteral("Bluetooth");
    case DeviceTransport::Other:
        return QStringLiteral("Other");
    }
    return QStringLiteral("Other");
}

QString classDisplayLabel(DeviceClass deviceClass)
{
    switch (deviceClass) {
    case DeviceClass::Keypad:
        return QStringLiteral("Keypad");
    case DeviceClass::Keyboard:
        return QStringLiteral("Keyboard");
    case DeviceClass::Mouse:
        return QStringLiteral("Mouse");
    case DeviceClass::Gamepad:
        return QStringLiteral("Gamepad");
    case DeviceClass::Touchpad:
        return QStringLiteral("Touchpad");
    case DeviceClass::Tablet:
        return QStringLiteral("Tablet");
    case DeviceClass::Media:
        return QStringLiteral("Media");
    case DeviceClass::Other:
        return QStringLiteral("Other");
    }
    return QStringLiteral("Other");
}

QString accessDisplayLabel(AccessState access)
{
    switch (access) {
    case AccessState::Ready:
        return QStringLiteral("Ready");
    case AccessState::PartialAccess:
        return QStringLiteral("Partial access");
    case AccessState::NoAccess:
        return QStringLiteral("No access");
    }
    return QStringLiteral("No access");
}

bool profileMetadataMatchesDevice(const QVariantMap &profileMap, const DiscoveredDevice &device)
{
    const QVariantList devices = profileMap.value(QStringLiteral("devices")).toList();
    for (const auto &item : devices) {
        const QVariantMap devMap = item.toMap();
        const QString entryDeviceId = devMap.value(QStringLiteral("deviceId")).toString();
        if (entryDeviceId == device.id ||
            (!device.specId.isEmpty() && entryDeviceId == device.specId)) {
            return true;
        }
    }
    return false;
}
} // namespace

Controller::Controller(QObject *parent)
    : Controller(makeCaptureBackend(false), makeShortcutContext(), parent)
{
}

Controller::Controller(std::unique_ptr<CaptureBackend> capture,
                       std::unique_ptr<ShortcutContext> context, QObject *parent)
    : QObject(parent),
      m_recording(std::move(capture), std::move(context),
                  [this](const RecordingSession::Target &target) {
                      return connected() && !pending() && editing() && m_selected &&
                             m_selected->id == target.profileId &&
                             m_selected->revision == target.revision &&
                             m_editControl == target.control && m_editLayer == target.layer;
                  })
{
    connect(&m_client, &ServiceClient::stateChanged, this, [this] {
        emit connectionChanged();
        emit errorChanged();
        emit profileChanged();
        emit controlLabelsChanged();
        emit recordingChanged();
    });
    connect(&m_client, &ServiceClient::pendingChanged, this, [this] {
        emit pendingChanged();
        emit recordingChanged();
    });
    connect(&m_client, &ServiceClient::ready, this, [this] {
        if (m_unexpectedLiveLoss && liveMode() && m_snapshot.mode == Mode::Inactive) {
            if (m_snapshot.reason.isEmpty()) {
                setError(QStringLiteral(
                    "The service restarted after an unexpected stop. Factory pad behaviour "
                    "returned while it was down; starting Inactive."));
            } else {
                setError(m_snapshot.reason);
            }
        } else if (liveMode() && m_snapshot.mode == Mode::Inactive &&
                   !m_snapshot.reason.isEmpty() &&
                   m_snapshot.reason.contains(QStringLiteral("unexpected stop"))) {
            setError(m_snapshot.reason);
        }
        m_unexpectedLiveLoss = false;
        m_recording.refreshKeyboards();
    });
    connect(&m_client, &ServiceClient::transportFailed, this,
            [this](const QString &error, bool unexpectedFromReady, bool peerDisconnected) {
                const Mode priorMode = m_snapshot.mode;
                const bool hadNonInactiveLiveSession =
                    unexpectedFromReady && liveMode() && priorMode != Mode::Inactive;
                m_unexpectedLiveLoss = hadNonInactiveLiveSession;
                const bool hadActiveOrSuppressedSession =
                    hadNonInactiveLiveSession && priorMode != Mode::Edit;
                const bool prevHidden = m_hideGenericDisconnectError;
                m_hideGenericDisconnectError = !hadActiveOrSuppressedSession && peerDisconnected;
                const QString nextError =
                    hadActiveOrSuppressedSession
                        ? QStringLiteral("The service stopped unexpectedly. Factory pad behaviour "
                                         "returned while it was down; start the service to "
                                         "reconnect in Inactive mode.")
                        : error;
                const bool sameError = m_error == nextError;
                setError(nextError);
                if (sameError && prevHidden != m_hideGenericDisconnectError) {
                    emit errorChanged();
                }
                clearPendingNavigation();
                clearRuntime();
            });
    connect(&m_client, &ServiceClient::stopped, this, [this] {
        m_unexpectedLiveLoss = false;
        m_hideGenericDisconnectError = false;
        clearPendingNavigation();
        clearRuntime();
    });
    connect(&m_client, &ServiceClient::replyError, this,
            [this](Operation operation, const QString &error) {
                clearPendingNavigation();
                setError(error);
                if (operation == Operation::SaveProfile) {
                    m_recording.finishSave(false, error);
                }
            });
    connect(&m_client, &ServiceClient::replyReceived, this, &Controller::handleReply);
    connect(&m_client, &ServiceClient::eventReceived, this, &Controller::handleEvent);

    connect(&m_recording, &RecordingSession::changed, this, &Controller::recordingChanged);
    connect(&m_recording, &RecordingSession::layoutChanged, this, [this] {
        emit resolutionChanged();
        emit controlLabelsChanged();
    });
    connect(&m_recording, &RecordingSession::errorCleared, this, [this] { setError({}); });
}

Controller::~Controller()
{
    m_client.disconnect(this);
    m_recording.disconnect(this);
}

void Controller::start(ServiceClient::ServiceMode mode, const QString &socketPath,
                       const QString &profilesDir)
{
    m_unexpectedLiveLoss = false;
    m_hideGenericDisconnectError = false;
    clearPendingNavigation();
    m_profiles.clear();
    m_devices.clear();
    m_selected.reset();
    emit profilesChanged();
    emit devicesChanged();
    emit inspectedDeviceChanged();
    setError({});
    clearRuntime();
    m_client.start(socketPath, profilesDir, mode);
    emit connectionChanged();
}

void Controller::startDemo(const QString &socketPath, const QString &profilesDir)
{
    start(ServiceClient::ServiceMode::Demo, socketPath, profilesDir);
}

void Controller::startLive(const QString &socketPath, const QString &profilesDir)
{
    start(ServiceClient::ServiceMode::Live, socketPath, profilesDir);
}

bool Controller::connected() const { return m_client.connected(); }
bool Controller::liveMode() const { return m_client.mode() == ServiceClient::ServiceMode::Live; }
bool Controller::pending() const { return m_client.pending(); }
QString Controller::statusText() const { return m_client.statusText(); }
QString Controller::errorText() const { return m_error; }

QString Controller::visibleErrorText() const
{
    return (!connected() && m_hideGenericDisconnectError) ? QString{} : m_error;
}
QString Controller::modeReason() const { return m_snapshot.reason; }

QString Controller::selectedControl() const
{
    return editing() ? m_editControl : m_resolution.control;
}

bool Controller::selectedIsLayerControl() const { return isLayerControl(selectedControl()); }

QString Controller::bindingLabel() const
{
    if (editing()) {
        return m_editControl.isEmpty() ? QString{}
                                       : m_recording.savedChordLabel(editBinding().chord);
    }
    return m_resolution.label;
}

QString Controller::actionLabel() const
{
    if (editing()) {
        if (m_editControl.isEmpty() || (thumbLayer() && isLayerControl(m_editControl))) {
            return {};
        }
        return editBinding().label;
    }
    if (!m_selected || m_resolution.control.isEmpty() || m_resolution.layerControl ||
        m_resolution.layer < 1 || m_resolution.layer > 2 || m_selected->id != m_snapshot.activeId ||
        m_selected->revision != m_snapshot.activeRevision) {
        return {};
    }
    const auto *device = selectedDevice();
    if (!device || (device->thumbLayer && isLayerControl(m_resolution.control))) {
        return {};
    }
    return device->layers.at(static_cast<std::size_t>(m_resolution.layer - 1))
        .value(m_resolution.control)
        .label;
}

int Controller::selectedLayer() const { return editing() ? m_editLayer : m_resolution.layer; }

bool Controller::blank() const
{
    return editing() ? !m_editControl.isEmpty() && editBinding().chord.isEmpty()
                     : m_resolution.blank;
}

QVariantList Controller::profiles() const { return m_profiles; }

QVariantList Controller::discoveredDevices() const
{
    QVariantList result;
    result.reserve(m_devices.size());
    for (const auto &device : m_devices) {
        result.append(deviceToVariantMap(device));
    }
    return result;
}

QString Controller::currentView() const { return m_currentView; }
QString Controller::inspectedDeviceId() const { return m_inspectedDeviceId; }

QVariantMap Controller::inspectedDevice() const
{
    for (const auto &device : m_devices) {
        if (device.id == m_inspectedDeviceId) {
            return deviceToVariantMap(device);
        }
    }
    return {};
}

QVariantList Controller::inspectedDeviceProfiles() const
{
    const DiscoveredDevice *inspected = nullptr;
    for (const auto &device : m_devices) {
        if (device.id == m_inspectedDeviceId) {
            inspected = &device;
            break;
        }
    }
    if (!inspected) {
        return {};
    }
    QVariantList filtered;
    for (const auto &entry : m_profiles) {
        if (profileMetadataMatchesDevice(entry.toMap(), *inspected)) {
            filtered.append(entry);
        }
    }
    return filtered;
}

QString Controller::selectedProfileId() const { return m_selected ? m_selected->id : QString{}; }
QString Controller::selectedProfileName() const
{
    return m_selected ? m_selected->name : QString{};
}
bool Controller::hasProfile() const { return m_selected.has_value(); }
bool Controller::thumbLayer() const
{
    const auto *device = selectedDevice();
    return device != nullptr && device->thumbLayer;
}
int Controller::editLayer() const { return m_editLayer; }
QString Controller::activeProfileId() const { return m_snapshot.activeId; }
QString Controller::activeProfileName() const { return m_snapshot.activeName; }
QString Controller::mode() const { return modeName(m_snapshot.mode); }

bool Controller::editing() const
{
    return m_editLease && m_snapshot.mode == Mode::Edit && m_selected &&
           m_snapshot.editProfileId == m_selected->id;
}

bool Controller::previewing() const
{
    const bool liveMode = m_snapshot.mode == Mode::Active || m_snapshot.mode == Mode::Test;
    return connected() && m_selected && !editing() &&
           (!liveMode || m_snapshot.activeId != m_selected->id ||
            m_snapshot.activeRevision != m_selected->revision);
}

int Controller::activeLayer() const { return m_snapshot.activeLayer; }
QStringList Controller::heldControls() const { return m_snapshot.heldControls; }

QString Controller::heldOutputLabel() const
{
    return m_snapshot.ownedKeys.isEmpty() ? QStringLiteral("None")
                                          : chordLabel(m_snapshot.ownedKeys);
}

QStringList Controller::outputEvents() const
{
    QStringList events;
    for (const auto &event : m_snapshot.output) {
        const auto prefix = event.transition == KeyTransition::Down ? QStringLiteral("Down ")
                                                                    : QStringLiteral("Up ");
        events.append(prefix + chordLabel({event.code}));
    }
    return events;
}

bool Controller::recordingAvailable() const { return m_recording.available(); }
QString Controller::recordingUnavailableReason() const { return m_recording.unavailableReason(); }
QVariantList Controller::recordingKeyboards() const { return m_recording.keyboards(); }
QString Controller::recordingKeyboardId() const { return m_recording.keyboardId(); }
QString Controller::recordingState() const { return m_recording.stateName(); }
QString Controller::recordingMessage() const { return m_recording.message(); }
QString Controller::draftChord() const { return m_recording.draftChord(); }
bool Controller::recordingBusy() const { return m_recording.busy(); }
bool Controller::canSaveDraft() const
{
    return m_recording.canSaveDraft(m_selected) || canSaveLabelOnly();
}
bool Controller::canAcknowledgeConflict() const { return m_recording.validDraft(m_selected); }
QStringList Controller::bindingConflicts() const { return m_recording.conflicts(); }
bool Controller::conflictsChecked() const { return m_recording.conflictsChecked(); }
QString Controller::conflictCheckNote() const { return m_recording.conflictCheckNote(); }
bool Controller::conflictAcknowledged() const { return m_recording.conflictAcknowledged(); }
QString Controller::draftActionLabel() const
{
    if (m_recording.state() == RecordingSession::State::Draft ||
        m_recording.state() == RecordingSession::State::Saving || m_recording.busy()) {
        return m_recording.draftActionLabel();
    }
    if (editing() && !m_editControl.isEmpty() && !(thumbLayer() && isLayerControl(m_editControl))) {
        return m_labelDraft;
    }
    return {};
}
void Controller::setDraftActionLabel(const QString &label)
{
    if (m_recording.state() == RecordingSession::State::Draft) {
        m_recording.setDraftActionLabel(label);
        return;
    }
    if (!canEditActionLabel() || m_labelDraft == label) {
        return;
    }
    m_labelDraft = label;
    emit recordingChanged();
}
bool Controller::canEditActionLabel() const
{
    if (m_recording.state() == RecordingSession::State::Draft) {
        return true;
    }
    return editing() && !m_editControl.isEmpty() && !pending() && !m_recording.busy() &&
           !m_recording.saving() && !(thumbLayer() && isLayerControl(m_editControl)) &&
           !editBinding().chord.isEmpty();
}
bool Controller::canSaveLabelOnly() const
{
    if (!canEditActionLabel() || m_recording.state() == RecordingSession::State::Draft) {
        return false;
    }
    const QString trimmed = m_labelDraft.trimmed();
    if (trimmed == editBinding().label.trimmed()) {
        return false;
    }
    return static_cast<bool>(validateBinding({trimmed, editBinding().chord}));
}
void Controller::syncLabelDraft()
{
    m_labelDraft =
        (editing() && !m_editControl.isEmpty() && !(thumbLayer() && isLayerControl(m_editControl)))
            ? editBinding().label
            : QString{};
}
int Controller::recordingRemainingSeconds() const { return m_recording.remainingSeconds(); }

QVariantMap Controller::controlLabels() const
{
    const auto *device = selectedDevice();
    if (!connected() || !device) {
        return {};
    }

    const int layer = editing() || previewing() ? m_editLayer : m_snapshot.activeLayer;
    const auto &bindings = device->layers.at(static_cast<std::size_t>(layer - 1));
    QVariantMap labels;
    for (auto entry = bindings.cbegin(); entry != bindings.cend(); ++entry) {
        const auto text = device->thumbLayer && isLayerControl(entry.key())
                              ? QStringLiteral("Layer 2")
                              : m_recording.savedChordLabel(entry.value().chord);
        labels.insert(entry.key(), text);
    }
    return labels;
}

QVariantMap Controller::controlActionLabels() const
{
    const auto *device = selectedDevice();
    if (!connected() || !device) {
        return {};
    }

    const int layer = editing() || previewing() ? m_editLayer : m_snapshot.activeLayer;
    const auto &bindings = device->layers.at(static_cast<std::size_t>(layer - 1));
    QVariantMap labels;
    for (auto entry = bindings.cbegin(); entry != bindings.cend(); ++entry) {
        if (!entry.value().label.isEmpty() &&
            !(device->thumbLayer && isLayerControl(entry.key()))) {
            labels.insert(entry.key(), entry.value().label);
        }
    }
    return labels;
}

void Controller::refreshRecordingKeyboards() { m_recording.refreshKeyboards(); }
void Controller::setRecordingKeyboard(const QString &id) { m_recording.selectKeyboard(id); }
void Controller::setWindowActive(bool active) { m_recording.setWindowActive(active); }
void Controller::setConflictAcknowledged(bool acknowledged)
{
    m_recording.setConflictAcknowledged(acknowledged);
}

void Controller::beginEdit(const QString &controlId, int layer)
{
    const auto *device = selectedDevice();
    if (!canChange() || !editing() || !device ||
        m_recording.state() == RecordingSession::State::Draft ||
        !validControlForDevice(*device, controlId) || layer != m_editLayer) {
        return;
    }

    m_editControl = controlId;
    syncLabelDraft();
    setError({});
    emit profileChanged();
    emit resolutionChanged();
    m_recording.selectTarget(thumbLayer() && isLayerControl(controlId));
}

void Controller::recordAgain()
{
    const auto *device = selectedDevice();
    if (!canChange() || !editing() || !device || !validControlForDevice(*device, m_editControl) ||
        !recordingAvailable() || (thumbLayer() && isLayerControl(m_editControl))) {
        return;
    }
    m_recording.startRecording(*m_selected, m_editControl, m_editLayer, draftActionLabel());
}

void Controller::saveDraft()
{
    if (m_recording.state() == RecordingSession::State::Draft) {
        const auto updated = m_recording.beginSave(m_selected);
        if (updated) {
            saveProfile(*updated);
        }
        return;
    }
    if (canSaveLabelOnly()) {
        Binding updated = editBinding();
        updated.label = m_labelDraft.trimmed();
        updateBinding(updated);
    }
}

void Controller::cancelDraft()
{
    if (m_recording.saving()) {
        return;
    }
    const QString saved =
        (editing() && !m_editControl.isEmpty() && !(thumbLayer() && isLayerControl(m_editControl)))
            ? editBinding().label
            : QString{};
    const bool labelChanged = m_labelDraft != saved;
    const bool willEmit = m_recording.state() != RecordingSession::State::Idle &&
                          m_recording.state() != RecordingSession::State::Stopping;
    syncLabelDraft();
    if (willEmit) {
        m_recording.cancel();
    } else if (labelChanged) {
        emit recordingChanged();
    }
}

const DeviceEntry *Controller::selectedDevice() const
{
    if (!m_selected) {
        return nullptr;
    }
    if (const auto *tartarus = m_selected->findSpec(defaultDeviceId())) {
        return tartarus;
    }
    return m_selected->primaryDevice();
}

DeviceEntry *Controller::selectedDevice(Profile &profile) const
{
    if (auto *tartarus = profile.findSpec(defaultDeviceId())) {
        return tartarus;
    }
    return profile.primaryDevice();
}

const DeviceSpec *Controller::currentSpec() const
{
    if (const auto *device = selectedDevice()) {
        return findDeviceSpec(device->specId);
    }
    return nullptr;
}

bool Controller::isLayerControl(const QString &controlId) const
{
    const auto *spec = currentSpec();
    return spec != nullptr && !spec->layerControl.isEmpty() && controlId == spec->layerControl;
}

QVariantList Controller::controls() const
{
    QVariantList result;
    for (const Control &control : tartarusV2Spec().controls) {
        result.append(QVariantMap{{QStringLiteral("controlId"), control.id},
                                  {QStringLiteral("label"), control.label}});
    }
    return result;
}

void Controller::dismissTitle()
{
    if (m_currentView == QStringLiteral("title")) {
        setCurrentView(QStringLiteral("devices"));
    }
}

void Controller::showDevices()
{
    if (!canNavigate()) {
        return;
    }
    if (editing()) {
        m_pendingView = QStringLiteral("devices");
        m_pendingInspectedDeviceId.clear();
        m_recording.discard();
        sendRequest(Operation::Deactivate);
        return;
    }
    clearPendingNavigation();
    setCurrentView(QStringLiteral("devices"));
}

void Controller::showProfiles()
{
    if (!canNavigate()) {
        return;
    }
    if (editing()) {
        m_pendingView = QStringLiteral("profiles");
        m_pendingInspectedDeviceId.clear();
        m_recording.discard();
        sendRequest(Operation::Deactivate);
        return;
    }
    clearPendingNavigation();
    setCurrentView(QStringLiteral("profiles"));
}

void Controller::openDevice(const QString &deviceId)
{
    if (!canNavigate() || deviceId.isEmpty() || !hasDevice(deviceId)) {
        return;
    }
    if (editing()) {
        m_pendingView = QStringLiteral("deviceProfiles");
        m_pendingInspectedDeviceId = deviceId;
        m_recording.discard();
        sendRequest(Operation::Deactivate);
        return;
    }
    clearPendingNavigation();
    const bool deviceChanged = m_inspectedDeviceId != deviceId;
    m_inspectedDeviceId = deviceId;
    const bool viewChanged = m_currentView != QStringLiteral("deviceProfiles");
    m_currentView = QStringLiteral("deviceProfiles");
    if (deviceChanged || viewChanged) {
        emit navigationChanged();
    }
    emit inspectedDeviceChanged();
}

void Controller::openProfile(const QString &profileId)
{
    if (!canChange() || m_recording.state() == RecordingSession::State::Draft ||
        profileId.isEmpty()) {
        return;
    }
    selectProfile(profileId);
}

void Controller::createProfile(const QString &name)
{
    if (canChange()) {
        sendAfterLeavingEdit(Operation::CreateProfile, {{QStringLiteral("name"), name}});
    }
}

void Controller::selectProfile(const QString &id)
{
    if (canChange()) {
        sendAfterLeavingEdit(Operation::LoadProfile, {{QStringLiteral("profileId"), id}});
    }
}

void Controller::renameSelected(const QString &name)
{
    if (canChange() && m_selected) {
        m_recording.discard();
        auto args = selectedVersion();
        args.insert(QStringLiteral("name"), name);
        sendRequest(Operation::RenameProfile, args);
    }
}

void Controller::deleteSelected()
{
    if (canChange() && m_selected) {
        m_recording.discard();
        sendRequest(Operation::DeleteProfile, selectedVersion());
    }
}

void Controller::editSelected()
{
    if (canChange() && m_selected) {
        m_recording.discard();
        sendRequest(Operation::Edit, {{QStringLiteral("profileId"), m_selected->id}});
    }
}

void Controller::activateSelected()
{
    if (canChange() && m_selected) {
        m_recording.discard();
        sendRequest(Operation::Activate, selectedVersion());
    }
}

void Controller::enterTestSelected()
{
    if (canChange() && m_selected && liveMode()) {
        m_recording.discard();
        sendRequest(Operation::EnterTest, selectedVersion());
    }
}

void Controller::resumeTest()
{
    if (canChange() && liveMode()) {
        m_recording.discard();
        if (!m_selected && !m_snapshot.activeId.isEmpty()) {
            setError({});
            m_client.sendSequence(Operation::ResumeTest, {}, Operation::LoadProfile,
                                  {{QStringLiteral("profileId"), m_snapshot.activeId}});
            return;
        }
        sendRequest(Operation::ResumeTest);
    }
}

void Controller::deactivate()
{
    if (canChange()) {
        m_recording.discard();
        sendRequest(Operation::Deactivate);
    }
}

void Controller::setEditLayer(int layer)
{
    if (canChange() && (editing() || previewing()) && (layer == 1 || layer == 2) &&
        layer != m_editLayer) {
        m_recording.discard();
        m_editLayer = layer;
        syncLabelDraft();
        emit profileChanged();
        emit controlLabelsChanged();
        emit resolutionChanged();
        emit recordingChanged();
    }
}

void Controller::setThumbLayer(bool enabled)
{
    if (canChange() && editing()) {
        m_recording.discard();
        auto profile = *m_selected;
        if (auto *device = selectedDevice(profile);
            device && (!enabled || supportsThumbLayer(*device))) {
            device->thumbLayer = enabled;
            saveProfile(profile);
        }
    }
}

void Controller::clearBinding() { updateBinding({}); }

void Controller::simulate(const QString &controlId, bool hold)
{
    if (canChange() && !previewing() && !liveMode()) {
        const auto action = hold ? QStringLiteral("toggle") : QStringLiteral("tap");
        sendRequest(Operation::Input,
                    {{QStringLiteral("control"), controlId}, {QStringLiteral("action"), action}});
    }
}

void Controller::releaseAll()
{
    if (canChange()) {
        sendRequest(Operation::Reset);
    }
}

void Controller::selectControl(const QString &controlId)
{
    if (!canChange()) {
        return;
    }
    if (editing()) {
        beginEdit(controlId, m_editLayer);
    } else {
        simulate(controlId, false);
    }
}

void Controller::stopService()
{
    if (canChange()) {
        m_recording.discard();
        sendRequest(Operation::Stop);
    }
}

void Controller::reconnectService()
{
    if (m_client.state() == ServiceClient::State::Disconnected) {
        clearPendingNavigation();
        m_profiles.clear();
        m_devices.clear();
        m_selected.reset();
        if (m_currentView == QStringLiteral("workspace") ||
            m_currentView == QStringLiteral("deviceProfiles")) {
            m_inspectedDeviceId.clear();
            setCurrentView(QStringLiteral("devices"));
        }
        emit profilesChanged();
        emit devicesChanged();
        emit inspectedDeviceChanged();
        setError({});
        clearRuntime();
        m_client.reconnect();
    }
}

void Controller::setError(const QString &error)
{
    const bool prevHidden = m_hideGenericDisconnectError;
    if (error.isEmpty()) {
        m_hideGenericDisconnectError = false;
    }
    if (m_error != error || prevHidden != m_hideGenericDisconnectError) {
        m_error = error;
        emit errorChanged();
    }
}

void Controller::sendRequest(Operation operation, const QJsonObject &args)
{
    setError({});
    m_client.send(operation, args);
}

void Controller::sendAfterLeavingEdit(Operation operation, const QJsonObject &args)
{
    m_recording.discard();
    setError({});
    if (editing()) {
        m_client.sendSequence(Operation::Deactivate, {}, operation, args);
        return;
    }
    m_client.send(operation, args);
}

void Controller::handleReply(const ServiceReply &reply)
{
    if (reply.profiles) {
        QVariantList enriched;
        enriched.reserve(reply.profiles->size());
        for (const auto &entry : *reply.profiles) {
            QVariantMap map = entry.toMap();
            const QVariantList devices = map.value(QStringLiteral("devices")).toList();
            QStringList names;
            names.reserve(devices.size());
            bool anyThumbLayer = false;
            for (const auto &deviceItem : devices) {
                const QVariantMap devMap = deviceItem.toMap();
                const QString displayName = devMap.value(QStringLiteral("displayName")).toString();
                if (!displayName.isEmpty()) {
                    names.append(displayName);
                }
                anyThumbLayer =
                    anyThumbLayer || devMap.value(QStringLiteral("thumbLayer")).toBool();
            }
            map.insert(QStringLiteral("deviceName"), names.join(QStringLiteral(" + ")));
            map.insert(QStringLiteral("thumbLayer"), anyThumbLayer);
            enriched.append(std::move(map));
        }
        m_profiles = std::move(enriched);
        emit profilesChanged();
        emit devicesChanged();
        emit inspectedDeviceChanged();
        return;
    }
    if (reply.devices) {
        m_devices = *reply.devices;
        if (m_currentView == QStringLiteral("deviceProfiles") && !hasDevice(m_inspectedDeviceId)) {
            m_inspectedDeviceId.clear();
            setCurrentView(QStringLiteral("devices"));
        }
        emit devicesChanged();
        emit inspectedDeviceChanged();
        return;
    }
    if (reply.operation == Operation::Stop) {
        return;
    }

    if (reply.resolution) {
        m_resolution = *reply.resolution;
    } else if (reply.operation == Operation::LoadProfile ||
               reply.operation == Operation::CreateProfile || reply.operation == Operation::Edit ||
               reply.operation == Operation::DeleteProfile ||
               reply.operation == Operation::Activate || reply.operation == Operation::EnterTest ||
               reply.operation == Operation::ResumeTest ||
               reply.operation == Operation::Deactivate) {
        m_editControl.clear();
        m_editLayer = 1;
        m_resolution = {};
    }

    const bool selectionChanged =
        reply.profile.has_value() || reply.operation == Operation::DeleteProfile;
    if (selectionChanged) {
        m_selected = reply.profile;
    }
    if (reply.snapshot) {
        m_snapshot = *reply.snapshot;
    }
    if (reply.operation == Operation::Edit) {
        m_editLease = true;
    } else if (m_snapshot.mode != Mode::Edit || selectedProfileId() != m_snapshot.editProfileId) {
        clearEditLease();
    }
    if (reply.operation == Operation::SaveProfile) {
        m_recording.finishSave(true);
    }
    syncLabelDraft();
    if (reply.operation == Operation::LoadProfile || reply.operation == Operation::CreateProfile ||
        reply.operation == Operation::Edit) {
        clearPendingNavigation();
        setCurrentView(QStringLiteral("workspace"));
    } else if (reply.operation == Operation::DeleteProfile && !m_selected &&
               m_currentView == QStringLiteral("workspace")) {
        clearPendingNavigation();
        setCurrentView(QStringLiteral("profiles"));
    } else if (reply.operation == Operation::Deactivate && !m_pendingView.isEmpty()) {
        const QString targetView = m_pendingView;
        const QString targetDevice = m_pendingInspectedDeviceId;
        clearPendingNavigation();
        if (targetView == QStringLiteral("deviceProfiles")) {
            if (hasDevice(targetDevice)) {
                const bool deviceChanged = m_inspectedDeviceId != targetDevice;
                m_inspectedDeviceId = targetDevice;
                const bool viewChanged = m_currentView != targetView;
                m_currentView = targetView;
                if (deviceChanged || viewChanged) {
                    emit navigationChanged();
                }
                emit inspectedDeviceChanged();
            } else {
                m_inspectedDeviceId.clear();
                setCurrentView(QStringLiteral("devices"));
                emit inspectedDeviceChanged();
            }
        } else {
            setCurrentView(targetView);
        }
    }
    if (selectionChanged || reply.snapshot.has_value()) {
        emit simulationChanged();
        emit profileChanged();
        emit controlLabelsChanged();
        emit resolutionChanged();
        emit recordingChanged();
    }
}

void Controller::handleEvent(const ServerEvent &event)
{
    if (event.kind == EventKind::DevicesChanged) {
        m_devices = event.devices;
        if (m_currentView == QStringLiteral("deviceProfiles") && !hasDevice(m_inspectedDeviceId)) {
            m_inspectedDeviceId.clear();
            setCurrentView(QStringLiteral("devices"));
        }
        emit devicesChanged();
        emit inspectedDeviceChanged();
        return;
    }
    const Mode previousMode = m_snapshot.mode;
    const QString previousReason = m_snapshot.reason;
    const int previousLayer = m_snapshot.activeLayer;
    const bool wasEditing = editing();
    const bool wasPreviewing = previewing();
    m_snapshot = event.snapshot;
    if (m_snapshot.mode != Mode::Edit || selectedProfileId() != m_snapshot.editProfileId) {
        clearEditLease();
    }
    bool resolutionUpdated = false;
    switch (event.kind) {
    case EventKind::TestInput:
        setError({});
        if (event.resolution) {
            m_resolution = *event.resolution;
            resolutionUpdated = true;
        }
        break;
    case EventKind::StateChanged:
        if (m_snapshot.mode != Mode::Test && !m_resolution.control.isEmpty()) {
            m_resolution = {};
            resolutionUpdated = true;
        }
        if (previousMode != m_snapshot.mode &&
            (m_snapshot.mode == Mode::Test || m_snapshot.mode == Mode::Active)) {
            setError({});
        } else if (m_snapshot.mode == Mode::Edit && previousReason != m_snapshot.reason &&
                   m_snapshot.reason.startsWith(QStringLiteral("Bind by feel ready"))) {
            setError({});
        }
        break;
    case EventKind::DeviceError:
        if (m_snapshot.mode != Mode::Test && !m_resolution.control.isEmpty()) {
            m_resolution = {};
            resolutionUpdated = true;
        }
        setError(event.error);
        break;
    case EventKind::EditSelect:
        beginEdit(event.controlId, m_editLayer);
        break;
    case EventKind::DevicesChanged:
        break;
    }
    emit simulationChanged();
    const bool modeOrPreviewChanged =
        previousMode != m_snapshot.mode || wasEditing != editing() || wasPreviewing != previewing();
    if (modeOrPreviewChanged) {
        emit profileChanged();
    }
    if (modeOrPreviewChanged || previousLayer != m_snapshot.activeLayer) {
        emit controlLabelsChanged();
    }
    if (resolutionUpdated || modeOrPreviewChanged) {
        emit resolutionChanged();
    }
    if (wasEditing != editing()) {
        emit recordingChanged();
    }
}

void Controller::clearRuntime()
{
    clearEditLease();
    m_editControl.clear();
    m_editLayer = 1;
    m_labelDraft.clear();
    m_snapshot = {};
    m_resolution = {};
    emit simulationChanged();
    emit profileChanged();
    emit controlLabelsChanged();
    emit resolutionChanged();
    emit recordingChanged();
}

void Controller::clearEditLease()
{
    m_editLease = false;
    m_labelDraft.clear();
    m_recording.cancel();
}

void Controller::updateBinding(const Binding &binding)
{
    if (!canChange() || !editing() || m_editControl.isEmpty()) {
        return;
    }
    if (!binding.chord.isEmpty() && thumbLayer() && isLayerControl(m_editControl)) {
        setError(QStringLiteral("Disable the thumb layer before assigning a thumb shortcut."));
        return;
    }
    m_recording.discard();
    auto profile = *m_selected;
    if (auto *device = selectedDevice(profile)) {
        device->layers.at(static_cast<std::size_t>(m_editLayer - 1)).insert(m_editControl, binding);
        saveProfile(profile);
    }
}

void Controller::saveProfile(const Profile &profile)
{
    sendRequest(Operation::SaveProfile, {{QStringLiteral("profile"), profileToJson(profile)},
                                         {QStringLiteral("expected"), profile.revision}});
}

Binding Controller::editBinding() const
{
    const auto *device = selectedDevice();
    if (!device) {
        return {};
    }
    return device->layers.at(static_cast<std::size_t>(m_editLayer - 1)).value(m_editControl);
}

QJsonObject Controller::selectedVersion() const
{
    return {{QStringLiteral("profileId"), m_selected->id},
            {QStringLiteral("expected"), m_selected->revision}};
}

bool Controller::canChange() const
{
    return connected() && !pending() && !m_recording.busy() && !m_recording.saving();
}

bool Controller::canNavigate() const
{
    return connected() && !pending() && !m_recording.busy() && !m_recording.saving() &&
           m_recording.state() != RecordingSession::State::Draft;
}

void Controller::clearPendingNavigation()
{
    m_pendingView.clear();
    m_pendingInspectedDeviceId.clear();
}

void Controller::setCurrentView(const QString &view)
{
    if (m_currentView != view) {
        m_currentView = view;
        emit navigationChanged();
    }
}

bool Controller::hasDevice(const QString &deviceId) const
{
    for (const auto &device : m_devices) {
        if (device.id == deviceId) {
            return true;
        }
    }
    return false;
}

QVariantMap Controller::deviceToVariantMap(const DiscoveredDevice &device) const
{
    int profileCount = 0;
    for (const auto &entry : m_profiles) {
        if (profileMetadataMatchesDevice(entry.toMap(), device)) {
            ++profileCount;
        }
    }
    return {
        {QStringLiteral("id"), device.id},
        {QStringLiteral("specId"), device.specId},
        {QStringLiteral("name"), device.name},
        {QStringLiteral("vendor"), static_cast<int>(device.vendor)},
        {QStringLiteral("product"), static_cast<int>(device.product)},
        {QStringLiteral("transport"), transportName(device.transport)},
        {QStringLiteral("transportLabel"), transportDisplayLabel(device.transport)},
        {QStringLiteral("deviceClass"), deviceClassName(device.deviceClass)},
        {QStringLiteral("classLabel"), classDisplayLabel(device.deviceClass)},
        {QStringLiteral("access"), accessStateName(device.access)},
        {QStringLiteral("accessLabel"), accessDisplayLabel(device.access)},
        {QStringLiteral("interfaceCount"), device.interfaceCount},
        {QStringLiteral("supportedForProfiles"), device.specId == defaultDeviceId()},
        {QStringLiteral("profileCount"), profileCount},
    };
}

} // namespace xkeys
