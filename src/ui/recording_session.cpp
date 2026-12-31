#include "recording_session.h"

#include "core/profile_store.h"
#include "core/remapper.h"

#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace xkeys
{

namespace
{
const DeviceEntry *targetDevice(const Profile &profile)
{
    if (const auto *tartarus = profile.findSpec(defaultDeviceId())) {
        return tartarus;
    }
    return profile.primaryDevice();
}

DeviceEntry *targetDevice(Profile &profile)
{
    if (auto *tartarus = profile.findSpec(defaultDeviceId())) {
        return tartarus;
    }
    return profile.primaryDevice();
}
} // namespace

RecordingSession::RecordingSession(std::unique_ptr<CaptureBackend> capture,
                                   std::unique_ptr<ShortcutContext> context,
                                   TargetValidator validator, QObject *parent)
    : QObject(parent), m_capture(std::move(capture)), m_context(std::move(context)),
      m_validator(std::move(validator))
{
    m_recordingTick.setInterval(250);
    connect(&m_recordingTick, &QTimer::timeout, this, [this] {
        if (remainingSeconds() == 0) {
            cancel();
        } else {
            emit changed();
        }
    });
    connect(m_context.get(), &ShortcutContext::prepared, this,
            [this](bool ok, const QString &reason) {
                if (m_state != State::Preparing || m_captureStarted) {
                    return;
                }
                const auto *keyboard = selectedKeyboard();
                if (!ok || !validTarget() || !keyboard || !keyboard->accessible) {
                    discard(State::Error, reason.isEmpty()
                                              ? QStringLiteral("Recording could not be prepared.")
                                              : reason);
                    refreshKeyboards();
                    return;
                }
                m_layoutKeyboardId = keyboard->id;
                m_captureStarted = true;
                emit changed();
                emit layoutChanged();
                m_capture->start(*keyboard);
            });
    connect(m_capture.get(), &CaptureBackend::ready, this, [this] {
        if (m_state == State::Preparing && m_captureStarted && validTarget()) {
            m_captureClock.start();
            m_recordingTick.start();
            setState(State::Recording, QStringLiteral("Press your shortcut."));
        }
    });
    connect(m_capture.get(), &CaptureBackend::progress, this, [this](const QList<int> &codes) {
        if (m_state == State::Recording && validTarget()) {
            m_draftChord = m_context->label(codes);
            emit changed();
        }
    });
    connect(m_capture.get(), &CaptureBackend::completed, this, &RecordingSession::finishCapture);
    connect(m_capture.get(), &CaptureBackend::cancelled, this,
            [this](const QString &reason) { captureEnded(reason, false); });
    connect(m_capture.get(), &CaptureBackend::failed, this,
            [this](const QString &reason) { captureEnded(reason, true); });
}

RecordingSession::~RecordingSession()
{
    m_recordingTick.stop();
    if (m_context) {
        m_context->disconnect(this);
    }
    if (m_capture) {
        m_capture->disconnect(this);
    }
}

QString RecordingSession::unavailableReason() const
{
    return available() ? m_inventoryError : m_capture->unavailableReason();
}

QVariantList RecordingSession::keyboards() const
{
    QVariantList result;
    for (const auto &keyboard : m_keyboards) {
        result.append(QVariantMap{{QStringLiteral("id"), keyboard.id},
                                  {QStringLiteral("name"), keyboard.name},
                                  {QStringLiteral("accessible"), keyboard.accessible},
                                  {QStringLiteral("reason"), keyboard.reason}});
    }
    return result;
}

QString RecordingSession::stateName() const
{
    switch (m_state) {
    case State::Idle:
        return QStringLiteral("Idle");
    case State::Preparing:
        return QStringLiteral("Preparing");
    case State::Recording:
        return QStringLiteral("Recording");
    case State::Stopping:
        return QStringLiteral("Stopping");
    case State::Draft:
        return QStringLiteral("Draft");
    case State::Saving:
        return QStringLiteral("Saving");
    case State::Error:
        return QStringLiteral("Error");
    }
    return {};
}

bool RecordingSession::busy() const
{
    return m_state == State::Preparing || m_state == State::Recording || m_state == State::Stopping;
}

bool RecordingSession::validDraft(const std::optional<Profile> &profile) const
{
    if (m_state != State::Draft || !validTarget() || !profile || m_draftCodes.isEmpty()) {
        return false;
    }
    const auto *device = targetDevice(*profile);
    if (!device || m_target->layer < 1 || m_target->layer > 2 ||
        !validControlForDevice(*device, m_target->control)) {
        return false;
    }
    return static_cast<bool>(validateBinding({m_draftActionLabel.trimmed(), m_draftCodes}));
}

bool RecordingSession::canSaveDraft(const std::optional<Profile> &profile) const
{
    if (!validDraft(profile)) {
        return false;
    }
    return (m_conflictsChecked && m_conflicts.isEmpty()) || m_conflictAcknowledged;
}

QString RecordingSession::conflictCheckNote() const
{
    return m_state == State::Draft || m_state == State::Saving ? m_context->advisory() : QString{};
}

void RecordingSession::setDraftActionLabel(const QString &label)
{
    if (m_state == State::Draft && label != m_draftActionLabel) {
        m_draftActionLabel = label;
        emit changed();
    }
}

int RecordingSession::remainingSeconds() const
{
    if (m_state != State::Recording) {
        return 0;
    }
    return std::max(0, static_cast<int>((10000 - m_captureClock.elapsed() + 999) / 1000));
}

QString RecordingSession::savedChordLabel(const QList<int> &codes) const
{
    if (!m_layoutKeyboardId.isEmpty() && m_layoutKeyboardId == m_recordingKeyboardId) {
        const auto label = m_context->label(codes);
        if (!label.isEmpty()) {
            return label;
        }
    }
    return chordLabel(codes);
}

void RecordingSession::refreshKeyboards()
{
    if (!available() || busy() || saving()) {
        return;
    }
    const auto *previous = selectedKeyboard();
    const auto approved = previous ? std::optional<KeyboardSelection>(*previous) : std::nullopt;
    auto inventory = m_capture->keyboards();
    if (inventory) {
        m_keyboards = std::move(inventory.value());
        m_inventoryError =
            m_keyboards.isEmpty() ? QStringLiteral("No supported USB keyboards found.") : QString{};
    } else {
        m_inventoryError = inventory.error().message;
        m_keyboards.clear();
    }
    const auto *keyboard = selectedKeyboard();
    const bool changedSelection =
        approved && (!keyboard || !keyboard->accessible || keyboard->name != approved->name ||
                     keyboard->nodes != approved->nodes ||
                     keyboard->interfaceNames != approved->interfaceNames ||
                     keyboard->typingNames != approved->typingNames ||
                     keyboard->fingerprint != approved->fingerprint);
    if (!keyboard || !keyboard->accessible || changedSelection) {
        m_recordingKeyboardId.clear();
        m_layoutKeyboardId.clear();
    }
    if (changedSelection && inventory) {
        m_inventoryError = QStringLiteral("The selected keyboard changed. Choose it again.");
    }
    emit changed();
    emit layoutChanged();
}

void RecordingSession::selectKeyboard(const QString &id)
{
    if (!available() || busy() || saving() || id == m_recordingKeyboardId) {
        return;
    }
    const auto item = std::ranges::find(m_keyboards, id, &KeyboardSelection::id);
    if (!id.isEmpty() && (item == m_keyboards.end() || !item->accessible)) {
        m_recordingKeyboardId.clear();
        m_layoutKeyboardId.clear();
        discard(State::Error, item != m_keyboards.end() && !item->reason.isEmpty()
                                  ? item->reason
                                  : QStringLiteral("Choose an accessible keyboard."));
        emit layoutChanged();
        return;
    }
    m_recordingKeyboardId = id;
    m_layoutKeyboardId.clear();
    if (!id.isEmpty()) {
        m_inventoryError.clear();
    }
    emit errorCleared();
    discard(State::Idle);
    emit layoutChanged();
}

void RecordingSession::setWindowActive(bool active)
{
    m_windowActive = active;
    if (!active && (busy() || m_state == State::Draft)) {
        cancel();
    }
}

void RecordingSession::setConflictAcknowledged(bool acknowledged)
{
    if (m_state == State::Draft && m_conflictAcknowledged != acknowledged) {
        m_conflictAcknowledged = acknowledged;
        emit changed();
    }
}

void RecordingSession::selectTarget(bool isLayerControl)
{
    if (isLayerControl) {
        discard(State::Idle,
                QStringLiteral("The thumb controls Layer 2. You can clear its saved shortcut."));
        return;
    }
    if (!available()) {
        discard(State::Idle, unavailableReason());
        return;
    }
    discard(State::Idle,
            QStringLiteral("Choose your recording device, then click Start recording."));
}

void RecordingSession::startRecording(const Profile &profile, const ControlId &control, int layer,
                                      const std::optional<QString> &initialActionLabel)
{
    if (!m_windowActive) {
        discard(State::Error, QStringLiteral("Focus the editor before recording."));
        return;
    }
    const auto *keyboard = selectedKeyboard();
    if (!keyboard || !keyboard->accessible) {
        discard(State::Error, QStringLiteral("Choose an accessible keyboard first."));
        refreshKeyboards();
        return;
    }

    refreshKeyboards();
    keyboard = selectedKeyboard();
    if (!keyboard || !keyboard->accessible) {
        discard(State::Error,
                m_inventoryError.isEmpty()
                    ? QStringLiteral("The selected keyboard changed. Choose it again.")
                    : m_inventoryError);
        return;
    }

    const auto *device = targetDevice(profile);
    if (!device || layer < 1 || layer > 2 || !validControlForDevice(*device, control)) {
        discard(State::Error, QStringLiteral("The recording target is not valid for this device."));
        return;
    }

    discard(State::Preparing, QStringLiteral("Preparing keyboard. Wait before pressing keys."));
    m_target = Target{profile.id, profile.revision, control, layer};
    m_targetProfile = profile;
    const QString existingLabel =
        device->layers.at(static_cast<std::size_t>(layer - 1)).value(control).label;
    m_draftActionLabel = initialActionLabel.value_or(existingLabel);
    m_layoutKeyboardId.clear();
    m_context->refresh(*keyboard);
}

std::optional<Profile> RecordingSession::beginSave(const std::optional<Profile> &profile)
{
    if (!canSaveDraft(profile)) {
        return std::nullopt;
    }
    auto updated = *profile;
    auto *device = targetDevice(updated);
    if (!device) {
        return std::nullopt;
    }
    device->layers.at(static_cast<std::size_t>(m_target->layer - 1))
        .insert(m_target->control, {m_draftActionLabel.trimmed(), m_draftCodes});
    setState(State::Saving, QStringLiteral("Saving shortcut."));
    return updated;
}

void RecordingSession::finishSave(bool ok, const QString &error)
{
    if (m_state != State::Saving) {
        return;
    }
    if (ok) {
        discard(State::Idle, QStringLiteral("Saved."));
    } else if (m_windowActive) {
        setState(State::Draft, error);
    } else {
        discard(State::Idle);
    }
}

void RecordingSession::cancel()
{
    if (m_state == State::Stopping || m_state == State::Idle) {
        return;
    }
    if (m_captureStarted) {
        m_recordingTick.stop();
        setState(State::Stopping, QStringLiteral("Stopping. Release all keys."));
        m_capture->cancel();
    } else {
        discard(State::Idle, QStringLiteral("Recording cancelled."));
    }
}

void RecordingSession::discard(State next, const QString &message)
{
    m_recordingTick.stop();
    m_target.reset();
    m_targetProfile.reset();
    m_draftCodes.clear();
    m_draftChord.clear();
    m_draftActionLabel.clear();
    m_conflicts.clear();
    m_conflictsChecked = false;
    m_conflictAcknowledged = false;
    setState(next, message);
}

const KeyboardSelection *RecordingSession::selectedKeyboard() const
{
    const auto item = std::ranges::find(m_keyboards, m_recordingKeyboardId, &KeyboardSelection::id);
    return item == m_keyboards.cend() ? nullptr : &*item;
}

bool RecordingSession::validTarget() const
{
    return m_windowActive && m_target && m_validator && m_validator(*m_target);
}

void RecordingSession::setState(State state, const QString &message)
{
    m_state = state;
    m_message = message;
    emit changed();
}

void RecordingSession::finishCapture(const QList<int> &codes)
{
    if (!m_captureStarted) {
        return;
    }
    m_captureStarted = false;
    m_recordingTick.stop();
    if (m_state == State::Stopping) {
        discard(State::Idle, QStringLiteral("Recording cancelled."));
        return;
    }
    if (m_state != State::Recording || !validTarget() || !m_targetProfile) {
        discard(State::Error, QStringLiteral("The recording target is no longer available."));
        return;
    }

    const auto label = m_context->label(codes);
    const auto *device = targetDevice(*m_targetProfile);
    if (codes.isEmpty() || label.isEmpty() || !device || m_target->layer < 1 ||
        m_target->layer > 2 || !validControlForDevice(*device, m_target->control) ||
        !validateBinding({QString{}, codes})) {
        discard(State::Error,
                QStringLiteral("The recorded keys could not be mapped to a shortcut."));
        return;
    }

    m_draftChord = label;
    m_draftCodes = codes;
    m_conflicts = m_context->conflicts(codes);
    m_conflictsChecked = m_context->bindingsAvailable();
    setState(State::Draft, QStringLiteral("Review the shortcut, then Save or Cancel."));
}

void RecordingSession::captureEnded(const QString &reason, bool failed)
{
    if (!m_captureStarted) {
        return;
    }
    m_captureStarted = false;
    discard(failed ? State::Error : State::Idle, reason);
    if (failed) {
        refreshKeyboards();
    }
}

} // namespace xkeys
