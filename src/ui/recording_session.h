#pragma once

#include "capture_backend.h"
#include "hyprland_context.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <QVariantList>

#include <functional>
#include <memory>
#include <optional>

namespace xkeys
{

class RecordingSession : public QObject
{
    Q_OBJECT

  public:
    enum class State { Idle, Preparing, Recording, Stopping, Draft, Saving, Error };

    struct Target {
        ProfileId profileId;
        Revision revision = 0;
        DeviceId deviceId;
        ControlId control;
        int layer = 1;
    };

    using TargetValidator = std::function<bool(const Target &)>;

    RecordingSession(std::unique_ptr<CaptureBackend> capture,
                     std::unique_ptr<ShortcutContext> context, TargetValidator validator,
                     QObject *parent = nullptr);
    ~RecordingSession() override;

    bool available() const { return m_capture->available(); }
    QString unavailableReason() const;
    QVariantList keyboards() const;
    QString keyboardId() const { return m_recordingKeyboardId; }
    State state() const { return m_state; }
    QString stateName() const;
    QString message() const { return m_message; }
    QString draftChord() const { return m_draftChord; }
    QString draftActionLabel() const { return m_draftActionLabel; }
    void setDraftActionLabel(const QString &label);
    bool busy() const;
    bool saving() const { return m_state == State::Saving; }
    bool validDraft(const std::optional<Profile> &profile) const;
    bool canSaveDraft(const std::optional<Profile> &profile) const;
    QStringList conflicts() const { return m_conflicts; }
    bool conflictsChecked() const { return m_conflictsChecked; }
    bool conflictAcknowledged() const { return m_conflictAcknowledged; }
    QString conflictCheckNote() const;
    int remainingSeconds() const;

    QString savedChordLabel(const QList<int> &codes) const;
    void refreshKeyboards();
    void selectKeyboard(const QString &id);
    void setWindowActive(bool active);
    void setConflictAcknowledged(bool acknowledged);
    void selectTarget(bool isLayerControl);
    void startRecording(const Profile &profile, const DeviceId &deviceId, const ControlId &control,
                        int layer, const std::optional<QString> &initialActionLabel = std::nullopt);
    std::optional<Profile> beginSave(const std::optional<Profile> &profile);
    void finishSave(bool ok, const QString &error = {});
    void cancel();
    void discard(State next = State::Idle, const QString &message = {});

  signals:
    void changed();
    void layoutChanged();
    void errorCleared();

  private:
    const KeyboardSelection *selectedKeyboard() const;
    bool validTarget() const;
    void setState(State state, const QString &message);
    void finishCapture(const QList<int> &codes);
    void captureEnded(const QString &reason, bool failed);

    std::unique_ptr<CaptureBackend> m_capture;
    std::unique_ptr<ShortcutContext> m_context;
    TargetValidator m_validator;
    QList<KeyboardSelection> m_keyboards;
    QString m_recordingKeyboardId;
    QString m_layoutKeyboardId;
    QString m_inventoryError;
    std::optional<Target> m_target;
    std::optional<Profile> m_targetProfile;
    State m_state = State::Idle;
    QString m_message;
    QString m_draftChord;
    QString m_draftActionLabel;
    QList<int> m_draftCodes;
    QStringList m_conflicts;
    bool m_conflictsChecked = false;
    bool m_conflictAcknowledged = false;
    bool m_captureStarted = false;
    bool m_windowActive = false;
    QElapsedTimer m_captureClock;
    QTimer m_recordingTick;
};

} // namespace xkeys
