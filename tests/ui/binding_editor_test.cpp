#include "src/core/profile_store.h"
#include "src/core/remapper.h"
#include "src/ipc/endpoint.h"
#include "src/service/session.h"
#include "src/ui/capture_backend.h"
#include "src/ui/controller.h"
#include "src/ui/hyprland_context.h"
#include "src/ui/theme.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>

namespace
{

using namespace xkeys;

class FakeEditPort final : public pad::DevicePort
{
  public:
    explicit FakeEditPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        if (acquireError) {
            acquired = false;
            return Result<void>::failure(acquireError->code, acquireError->message);
        }
        if (!neutral) {
            acquired = false;
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Release all Tartarus controls before acquiring the Tartarus."));
        }
        acquired = true;
        return Result<void>::success();
    }

    Result<bool> verifyAndCheckNeutral() override
    {
        if (!acquired) {
            return Result<bool>::failure(ErrorCode::Io, QStringLiteral("Not acquired."));
        }
        return Result<bool>::success(neutral);
    }

    Result<void> drainPending() override
    {
        if (!acquired) {
            return Result<void>::failure(ErrorCode::Io, QStringLiteral("Not acquired."));
        }
        return Result<void>::success();
    }

    void release() override { acquired = false; }
    bool isAcquired() const override { return acquired; }

    void send(const QString &controlId, ControlEventType type)
    {
        emit controlEvent(ControlEvent{controlId, type});
    }

    void unplug(const QString &reason)
    {
        acquired = false;
        emit deviceLost(reason);
    }

    bool acquired = false;
    bool neutral = true;
    std::optional<Error> acquireError;
};

class FakeEditOutput final : public pad::OutputDevice
{
  public:
    Result<void> open() override
    {
        opened = true;
        return Result<void>::success();
    }
    Result<void> write(const OutputBatch &batch) override
    {
        batches.append(batch);
        return Result<void>::success();
    }
    void close() override { opened = false; }
    bool isOpen() const override { return opened; }

    bool opened = false;
    QList<OutputBatch> batches;
};

class FakeEditorCapture final : public CaptureBackend
{
  public:
    bool available() const override { return true; }
    QString unavailableReason() const override { return {}; }
    Result<QList<KeyboardSelection>> keyboards() override
    {
        return Result<QList<KeyboardSelection>>::success({KeyboardSelection{
            .id = QStringLiteral("synthetic-kb"),
            .name = QStringLiteral("Synthetic keyboard"),
            .nodes = {QStringLiteral("fake0")},
            .interfaceNames = {QStringLiteral("synthetic-keyboard")},
            .typingNames = {QStringLiteral("synthetic-keyboard")},
            .accessible = true,
            .reason = {},
            .fingerprint = QString(64, QLatin1Char('a')),
        }});
    }
    void start(const KeyboardSelection &) override
    {
        running = true;
        if (autoReady) {
            QTimer::singleShot(0, this, [this] {
                if (running) {
                    emit ready();
                }
            });
        }
    }
    void cancel() override
    {
        running = false;
        if (autoCancel) {
            QTimer::singleShot(0, this, [this] { emit cancelled(QStringLiteral("Cancelled.")); });
        }
    }
    void finish(const QList<int> &codes)
    {
        QVERIFY(running);
        running = false;
        emit completed(codes);
    }

    bool autoReady = true;
    bool autoCancel = true;
    bool running = false;
};

class FakeEditorContext final : public ShortcutContext
{
  public:
    void refresh(const KeyboardSelection &) override
    {
        QTimer::singleShot(0, this, [this] { emit prepared(true, {}); });
    }
    QString label(const QList<int> &codes) const override { return chordLabel(codes); }
    QStringList conflicts(const QList<int> &) const override { return {}; }
    bool bindingsAvailable() const override { return true; }
    QString advisory() const override { return {}; }
};

class BindingEditorParityTest : public QObject
{
    Q_OBJECT

  private slots:
    void physicalAndMouseSelectionParityWithRecordingLocksAndLayerTwo()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        ProfileStore store(profilesDir);
        Profile profile = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                           QStringLiteral("Warcraft"));
        profile.devices[0].thumbLayer = true;
        profile.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Old action"),
                                                                 {KEY_LEFTCTRL, KEY_1}};
        QVERIFY(store.save(profile, 0));

        auto portPtr = std::make_unique<FakeEditPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeEditOutput>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), ipc::sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        auto capturePtr = std::make_unique<FakeEditorCapture>();
        auto *capture = capturePtr.get();
        QStringList warnings;
        {
            Theme theme;
            Controller controller(std::move(capturePtr), std::make_unique<FakeEditorContext>());
            QQmlApplicationEngine engine;
            connect(&engine, &QQmlApplicationEngine::warnings, this,
                    [&warnings](const QList<QQmlError> &list) {
                        for (const auto &item : list) {
                            warnings.append(item.toString());
                        }
                    });
            engine.setInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(&controller)},
                 {QStringLiteral("theme"), QVariant::fromValue(&theme)}});
            engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
            QVERIFY(!engine.rootObjects().isEmpty());
            controller.setWindowActive(true);

            controller.startLive(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
            controller.selectProfile(profile.id);
            QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);

            // Enter Edit: acquires pad for bind-by-feel and keeps virtual output closed.
            controller.editSelected();
            QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
            QVERIFY(port->isAcquired());
            QVERIFY(!out->isOpen());
            QVERIFY(controller.modeReason().contains(QStringLiteral("Bind by feel")));

            // 1. Physical pad press selects key01 on Layer 1 identically to mouse click, emits
            // nothing.
            port->send(QStringLiteral("key01"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key01"), 5000);
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+1"));
            QVERIFY(out->batches.isEmpty());

            // Already-bound key01 unlocks direct description editing without re-recording:
            // edit, cancel, reject invalid control chars, clear to empty, add from empty (trimmed),
            // and cancel cleanly from RecordingSession::State::Error.
            QVERIFY(controller.canEditActionLabel());
            QCOMPARE(controller.draftActionLabel(), QStringLiteral("Old action"));
            QVERIFY(!controller.canSaveDraft());
            controller.setDraftActionLabel(QStringLiteral("Buy Market"));
            QVERIFY(controller.canSaveDraft());
            controller.cancelDraft();
            QCOMPARE(controller.draftActionLabel(), QStringLiteral("Old action"));
            QVERIFY(!controller.canSaveDraft());
            controller.setDraftActionLabel(QStringLiteral("Bad\tLabel"));
            QVERIFY(!controller.canSaveDraft());
            controller.cancelDraft();
            QCOMPARE(controller.draftActionLabel(), QStringLiteral("Old action"));
            controller.setDraftActionLabel(QString());
            QVERIFY(controller.canSaveDraft());
            controller.saveDraft();
            QTRY_VERIFY_WITH_TIMEOUT(!controller.pending(), 5000);
            QVERIFY(controller.actionLabel().isEmpty());
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+1"));
            QVERIFY(controller.draftActionLabel().isEmpty());
            QVERIFY(!controller.canSaveDraft());
            controller.setDraftActionLabel(QStringLiteral("  Buy Market  "));
            QVERIFY(controller.canSaveDraft());
            controller.saveDraft();
            QTRY_VERIFY_WITH_TIMEOUT(!controller.pending(), 5000);
            QCOMPARE(controller.actionLabel(), QStringLiteral("Buy Market"));
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+1"));
            QCOMPARE(controller.draftActionLabel(), QStringLiteral("Buy Market"));
            QVERIFY(!controller.canSaveDraft());

            // Cancel from State::Error reverts both the error state and an unsaved description
            // AND notifies QML bindings after state reset so UI controls never stay stale.
            auto *rootObject = engine.rootObjects().constFirst();
            auto *labelField = rootObject->findChild<QObject *>(QStringLiteral("draftActionLabel"));
            auto *cancelButton =
                rootObject->findChild<QObject *>(QStringLiteral("cancelRecordingButton"));
            QVERIFY(labelField != nullptr && cancelButton != nullptr);
            controller.recordAgain();
            QCOMPARE(controller.recordingState(), QStringLiteral("Error"));
            controller.setDraftActionLabel(QStringLiteral("Unsaved During Error"));
            QCOMPARE(labelField->property("text").toString(),
                     QStringLiteral("Unsaved During Error"));
            QVERIFY(cancelButton->property("enabled").toBool());
            controller.cancelDraft();
            QCOMPARE(controller.recordingState(), QStringLiteral("Idle"));
            QCOMPARE(controller.draftActionLabel(), QStringLiteral("Buy Market"));
            QCOMPARE(labelField->property("text").toString(), QStringLiteral("Buy Market"));
            QVERIFY(!cancelButton->property("enabled").toBool());
            QVERIFY(!controller.canSaveDraft());

            // Mouse click selects blank key02 (cannot edit description without a chord);
            // physical wheel tap selects wheelUp; thumb selects thumb.
            controller.selectControl(QStringLiteral("key02"));
            QCOMPARE(controller.selectedControl(), QStringLiteral("key02"));
            QVERIFY(!controller.canEditActionLabel());
            QVERIFY(!controller.canSaveDraft());
            port->send(QStringLiteral("wheelUp"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("wheelUp"),
                                      5000);
            port->send(QStringLiteral("thumb"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("thumb"), 5000);

            // 2. Layer 2 selection is explicit and independent of holding thumb physically.
            controller.setEditLayer(2);
            QCOMPARE(controller.editLayer(), 2);
            port->send(QStringLiteral("key01"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key01"), 5000);
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Blank"));

            // 3. Start recording on Layer 2 key01; bumping another pad key while Preparing,
            // Recording, Stopping, or Draft (and direct beginEdit during Draft) MUST NOT change
            // selection or discard the draft!
            controller.setRecordingKeyboard(QStringLiteral("synthetic-kb"));
            QTRY_VERIFY_WITH_TIMEOUT(controller.recordingState() == QStringLiteral("Idle"), 5000);
            capture->autoReady = false;
            controller.recordAgain();
            QTRY_VERIFY_WITH_TIMEOUT(controller.recordingState() == QStringLiteral("Preparing") &&
                                         capture->running,
                                     5000);
            port->send(QStringLiteral("key03"), ControlEventType::Press);
            QCoreApplication::processEvents();
            QTest::qWait(30);
            QCOMPARE(controller.selectedControl(), QStringLiteral("key01"));

            emit capture->ready();
            QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"),
                                      5000);
            port->send(QStringLiteral("key04"), ControlEventType::Press);
            QCoreApplication::processEvents();
            QTest::qWait(30);
            QCOMPARE(controller.selectedControl(), QStringLiteral("key01"));

            capture->autoCancel = false;
            controller.cancelDraft();
            QCOMPARE(controller.recordingState(), QStringLiteral("Stopping"));
            port->send(QStringLiteral("key05"), ControlEventType::Press);
            QCoreApplication::processEvents();
            QTest::qWait(30);
            QCOMPARE(controller.selectedControl(), QStringLiteral("key01"));
            emit capture->cancelled(QStringLiteral("Cancelled."));
            QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Idle"), 5000);

            capture->autoReady = true;
            capture->autoCancel = true;
            controller.recordAgain();
            QTRY_VERIFY_WITH_TIMEOUT(controller.recordingState() == QStringLiteral("Recording") &&
                                         capture->running,
                                     5000);
            capture->finish({KEY_LEFTCTRL, KEY_LEFTALT, KEY_E});
            QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Draft"), 5000);
            QCOMPARE(controller.draftChord(), QStringLiteral("Ctrl+Alt+E"));
            port->send(QStringLiteral("key05"), ControlEventType::Press);
            controller.beginEdit(QStringLiteral("key06"), 2);
            controller.selectControl(QStringLiteral("key07"));
            QCoreApplication::processEvents();
            QTest::qWait(30);
            QCOMPARE(controller.selectedControl(), QStringLiteral("key01"));
            QCOMPARE(controller.recordingState(), QStringLiteral("Draft"));

            // 4. Cancel draft preserves Blank on Layer 2 key01; re-record & Save commits without
            // activating or opening OutputDevice.
            controller.cancelDraft();
            QCOMPARE(controller.recordingState(), QStringLiteral("Idle"));
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Blank"));

            controller.recordAgain();
            QTRY_VERIFY_WITH_TIMEOUT(controller.recordingState() == QStringLiteral("Recording") &&
                                         capture->running,
                                     5000);
            capture->finish({KEY_LEFTCTRL, KEY_LEFTALT, KEY_E});
            QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
            controller.setDraftActionLabel(QStringLiteral("Break even"));
            controller.saveDraft();
            QTRY_VERIFY_WITH_TIMEOUT(controller.recordingState() == QStringLiteral("Idle") &&
                                         !controller.pending(),
                                     5000);
            QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+Alt+E"));
            QVERIFY(controller.editing());
            QVERIFY(!out->isOpen());
            QVERIFY(out->batches.isEmpty());

            // 5. Explicit Activate uses the newly saved revision and emits Layer 2 shortcut.
            controller.activateSelected();
            QTRY_VERIFY_WITH_TIMEOUT(
                controller.mode() == QStringLiteral("Active") && !controller.pending(), 5000);
            QVERIFY(out->isOpen());
            port->send(QStringLiteral("thumb"), ControlEventType::Press);
            port->send(QStringLiteral("key01"), ControlEventType::Press);
            QCOMPARE(out->batches.size(), 1);
            QCOMPARE(out->batches.last(), (OutputBatch{{KEY_LEFTCTRL, KeyTransition::Down},
                                                       {KEY_LEFTALT, KeyTransition::Down},
                                                       {KEY_E, KeyTransition::Down}}));
            port->send(QStringLiteral("key01"), ControlEventType::Release);
            port->send(QStringLiteral("thumb"), ControlEventType::Release);

            // 6. Re-enter Edit, then unplug Tartarus: releases port cleanly while keeping Edit
            // alive for mouse clicks!
            controller.editSelected();
            QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
            port->unplug(QStringLiteral("Tartarus disconnected."));
            QTRY_VERIFY_WITH_TIMEOUT(controller.errorText().contains(QStringLiteral("Edit")), 5000);
            QVERIFY(controller.editing());
            QVERIFY(!port->isAcquired());
            controller.selectControl(QStringLiteral("key03"));
            QCOMPARE(controller.selectedControl(), QStringLiteral("key03"));
        }

        // Closing editor while in Edit releases pad grabs and returns Inactive.
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(server.session().snapshot().mode, ipc::Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    void editAllowsMouseOnlyWhenUnpluggedAndReleasesGrabOnClose()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        ProfileStore store(profilesDir);
        Profile profile = makeBlankProfile(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                           QStringLiteral("Offline"));
        QVERIFY(store.save(profile, 0));

        auto portPtr = std::make_unique<FakeEditPort>();
        auto *port = portPtr.get();
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        auto outPtr = std::make_unique<FakeEditOutput>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), ipc::sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        Controller controller(std::make_unique<FakeEditorCapture>(),
                              std::make_unique<FakeEditorContext>());
        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        controller.selectProfile(profile.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);

        // Unplugged pad still permits mouse-only Edit with an honest status note.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(controller.modeReason().contains(QStringLiteral("unavailable")));
        controller.selectControl(QStringLiteral("key02"));
        QCOMPARE(controller.selectedControl(), QStringLiteral("key02"));

        // Leave Edit, reconnect pad, re-enter Edit (acquires grab), then destroy controller ->
        // grab must be released!
        controller.deactivate();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Inactive") && !controller.pending(), 5000);
        port->acquireError.reset();
        {
            Controller second(std::make_unique<FakeEditorCapture>(),
                              std::make_unique<FakeEditorContext>());
            second.startLive(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(second.connected() && !second.pending(), 5000);
            second.selectProfile(profile.id);
            QTRY_VERIFY_WITH_TIMEOUT(second.hasProfile() && !second.pending(), 5000);
            second.editSelected();
            QTRY_VERIFY_WITH_TIMEOUT(second.editing() && !second.pending(), 5000);
            QVERIFY(port->isAcquired());

            // Unplugging during Edit keeps Edit usable by mouse, surfaces disconnect, and
            // replugging automatically re-acquires bind-by-feel and clears the disconnect note.
            port->acquireError =
                Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
            port->unplug(QStringLiteral("Tartarus disconnected."));
            QTRY_VERIFY_WITH_TIMEOUT(
                second.modeReason().contains(QStringLiteral("disconnected during Edit")), 5000);
            QVERIFY(second.errorText().contains(QStringLiteral("disconnected during Edit")));
            QVERIFY(second.editing());
            QVERIFY(!port->isAcquired());

            port->acquireError.reset();
            server.session().pollReconnect();
            QTRY_VERIFY_WITH_TIMEOUT(
                second.modeReason().contains(QStringLiteral("Bind by feel ready")), 5000);
            QVERIFY(second.errorText().isEmpty());
            QVERIFY(port->isAcquired());
            port->send(QStringLiteral("key03"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(second.selectedControl(), QStringLiteral("key03"), 5000);
        }
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(server.session().snapshot().mode, ipc::Mode::Inactive);
        QVERIFY(!port->isAcquired());
    }
};

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    BindingEditorParityTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "binding_editor_test.moc"
