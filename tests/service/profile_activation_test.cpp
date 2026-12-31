#include "core/profile_store.h"
#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "service/session.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;

class FakeLivePort final : public pad::DevicePort
{
  public:
    explicit FakeLivePort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        ++acquireCalls;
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

    void release() override
    {
        if (acquired) {
            ++releaseCalls;
        }
        acquired = false;
    }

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
    int acquireCalls = 0;
    int releaseCalls = 0;
};

class FakeOutputDevice final : public pad::OutputDevice
{
  public:
    Result<void> open() override
    {
        ++openCalls;
        if (openError) {
            opened = false;
            return Result<void>::failure(openError->code, openError->message);
        }
        opened = true;
        return Result<void>::success();
    }

    Result<void> write(const OutputBatch &batch) override
    {
        if (!opened) {
            return Result<void>::failure(ErrorCode::Io, QStringLiteral("Output closed."));
        }
        if (failNextWrite) {
            failNextWrite = false;
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("Virtual keyboard write failed."));
        }
        batches.append(batch);
        return Result<void>::success();
    }

    void close() override
    {
        if (opened) {
            ++closeCalls;
        }
        opened = false;
    }

    bool isOpen() const override { return opened; }

    bool opened = false;
    bool failNextWrite = false;
    std::optional<Error> openError;
    int openCalls = 0;
    int closeCalls = 0;
    QList<OutputBatch> batches;
};

QByteArray wire(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

bool writeFrame(QLocalSocket &socket, const QJsonObject &object)
{
    const QByteArray bytes = wire(object);
    return socket.write(bytes) == bytes.size() &&
           (socket.flush() || socket.bytesToWrite() == 0 || socket.waitForBytesWritten(timeoutMs));
}

QJsonObject receiveFrame(QLocalSocket &socket, int limitMs = timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    QJsonObject object;
    while (clock.elapsed() < limitMs) {
        const Frame status = readFrame(socket, object);
        if (status == Frame::Object) {
            return object;
        }
        if (status == Frame::Invalid) {
            return {};
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        socket.waitForReadyRead(20);
    }
    return {};
}

QJsonObject sendRequest(QLocalSocket &socket, Operation op, const QJsonObject &args = {})
{
    const QString id = QStringLiteral("req-%1").arg(static_cast<int>(op));
    if (!writeFrame(socket, makeRequest({id, op, args}))) {
        return {};
    }
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeoutMs) {
        const QJsonObject frame = receiveFrame(socket, 250);
        if (frame.isEmpty()) {
            continue;
        }
        ServerEvent ignored{};
        if (parseEvent(frame, ignored)) {
            continue;
        }
        return frame;
    }
    return {};
}

Profile saveProfile(const QString &profilesDir, const QString &id, const QString &name,
                    bool thumbLayer, const QList<int> &key01L1, const QList<int> &key01L2 = {})
{
    ProfileStore store(profilesDir);
    Profile profile = makeBlankProfile(id, name);
    profile.devices[0].thumbLayer = thumbLayer;
    profile.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Action 1"), key01L1};
    if (!key01L2.isEmpty()) {
        profile.devices[0].layers[1][QStringLiteral("key01")] = {QStringLiteral("Action 2"),
                                                                 key01L2};
    }
    const auto rev = store.save(profile, 0);
    Q_ASSERT(rev);
    profile.revision = rev.value();
    return profile;
}

class ProfileActivationTest : public QObject
{
    Q_OBJECT

  private slots:
    void emitsBalancedChordsHandlesWriteFailureUnplugAndDeactivate()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            saveProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                        QStringLiteral("TopstepX"), true, {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E},
                        {KEY_LEFTSHIFT, KEY_F});

        auto portPtr = std::make_unique<FakeLivePort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        LiveSession session(profilesDir, std::move(portPtr), std::move(outPtr));

        // 1. Test mode never opens OutputDevice.
        QVERIFY(session.enterTest(alpha.id, alpha.revision));
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(out->openCalls, 0);
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QVERIFY(out->batches.isEmpty());
        QVERIFY(session.deactivate());

        // 2. OutputDevice::open failure rolls back newly acquired pad grabs and stays Inactive.
        out->openError = Error{ErrorCode::Io, QStringLiteral("Cannot open /dev/uinput.")};
        const auto openFailed = session.activate(alpha.id, alpha.revision);
        QVERIFY(!openFailed);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(session.snapshot().mode, Mode::Inactive);
        out->openError.reset();

        // 3. Activate opens OutputDevice, grabs pad, and emits ordered Layer 1 & Layer 2 chords.
        QVERIFY(session.activate(alpha.id, alpha.revision));
        QCOMPARE(session.snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(out->batches.size(), 1);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_LEFTCTRL, KeyTransition::Down},
                                                   {KEY_LEFTALT, KeyTransition::Down},
                                                   {KEY_E, KeyTransition::Down}}));

        // Blank key emits nothing.
        port->send(QStringLiteral("key02"), ControlEventType::Press);
        port->send(QStringLiteral("key02"), ControlEventType::Release);
        QCOMPARE(out->batches.size(), 1);

        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));

        // Thumb + key01 -> Layer 2 binding; thumb released first keeps Shift+F until key01 up.
        port->send(QStringLiteral("thumb"), ControlEventType::Press);
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(out->batches.last(),
                 (OutputBatch{{KEY_LEFTSHIFT, KeyTransition::Down}, {KEY_F, KeyTransition::Down}}));
        port->send(QStringLiteral("thumb"), ControlEventType::Release);
        QCOMPARE(session.snapshot().activeLayer, 1);
        QCOMPARE(session.snapshot().ownedKeys, (QList<int>{KEY_LEFTSHIFT, KEY_F}));
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(out->batches.last(),
                 (OutputBatch{{KEY_F, KeyTransition::Up}, {KEY_LEFTSHIFT, KeyTransition::Up}}));

        // 4. Write failure attempts owned-key cleanup, destroys output device, and suppresses pad.
        out->batches.clear();
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(out->batches.size(), 1);
        out->failNextWrite = true;
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        // Cleanup attempted release of owned keys before closing the failed output device.
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));

        // Unplug -> reconnect after write failure stays Suppressed and does NOT re-open uinput.
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->unplug(QStringLiteral("Tartarus disconnected after write failure."));
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        port->acquireError.reset();
        session.pollReconnect();
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // Non-neutral Suppressed -> Activate fails Conflict while keeping pad grabbed and closed.
        port->neutral = false;
        const auto nonNeutralSuppressed = session.activate(alpha.id, alpha.revision);
        QVERIFY(!nonNeutralSuppressed);
        QCOMPARE(nonNeutralSuppressed.error().code, ErrorCode::Conflict);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        port->neutral = true;

        // Re-activate cleanly, then fail write during Reset: must attempt cleanup and suppress.
        QVERIFY(session.activate(alpha.id, alpha.revision));
        out->batches.clear();
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(out->batches.size(), 1);
        out->failNextWrite = true;
        QLocalSocket peer;
        const auto resetReply =
            session.handle(peer, Request{QStringLiteral("reset-fail"), Operation::Reset, {}});
        QCOMPARE(resetReply.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(session.snapshot().ownedKeys.isEmpty());
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));

        // Re-activate cleanly, then simulate unplug while a key is held.
        QVERIFY(session.activate(alpha.id, alpha.revision));
        out->batches.clear();
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->unplug(QStringLiteral("Tartarus disconnected."));
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(session.snapshot().heldControls.isEmpty());
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));

        // Reconnect while neutral resumes Active even with zero connected clients.
        port->acquireError.reset();
        session.pollReconnect();
        QCOMPARE(session.snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        // Switching Active -> Test closes OutputDevice cleanly.
        QVERIFY(session.enterTest(alpha.id, alpha.revision));
        QCOMPARE(session.snapshot().mode, Mode::Test);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // Deactivate releases grabs and reports factory behaviour.
        QVERIFY(session.deactivate());
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(session.snapshot().mode, Mode::Inactive);
        QVERIFY(session.snapshot().reason.contains(QStringLiteral("Factory")));
    }

    void preservesActiveAcrossEditorCloseAndEnforcesRevisionsAndConflicts()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            saveProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                        QStringLiteral("Alpha"), false, {KEY_LEFTCTRL, KEY_E});
        const Profile beta =
            saveProfile(profilesDir, QStringLiteral("22222222-2222-4222-8222-222222222222"),
                        QStringLiteral("Beta"), false, {KEY_LEFTALT, KEY_B});

        auto portPtr = std::make_unique<FakeLivePort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QLocalSocket editor1;
        editor1.connectToServer(socketPath);
        QVERIFY(editor1.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(editor1, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        // Selecting (LoadProfile) never activates or grabs.
        QCOMPARE(
            sendRequest(editor1, Operation::LoadProfile, {{QStringLiteral("profileId"), alpha.id}})
                .value(QStringLiteral("ok"))
                .toBool(),
            true);
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // Stale revision rejected before acquiring pad.
        const auto stale = sendRequest(
            editor1, Operation::Activate,
            {{QStringLiteral("profileId"), alpha.id}, {QStringLiteral("expected"), 99}});
        QCOMPARE(stale.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);

        // Non-neutral Inactive -> Activate fails Conflict, releases pad, and never opens output.
        port->neutral = false;
        const auto nonNeutralInactive = sendRequest(editor1, Operation::Activate,
                                                    {{QStringLiteral("profileId"), alpha.id},
                                                     {QStringLiteral("expected"), alpha.revision}});
        QCOMPARE(nonNeutralInactive.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(out->openCalls, 0);
        port->neutral = true;

        // Live Edit + SaveProfile persists the new revision without activating or opening output.
        QCOMPARE(sendRequest(editor1, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        Profile editedAlpha = alpha;
        editedAlpha.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Saved action"),
                                                                     {KEY_LEFTCTRL, KEY_E}};
        const auto savedReply =
            sendRequest(editor1, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(editedAlpha)},
                         {QStringLiteral("expected"), alpha.revision}});
        QCOMPARE(savedReply.value(QStringLiteral("ok")).toBool(), true);
        const Revision alphaRev = savedReply.value(QStringLiteral("data"))
                                      .toObject()
                                      .value(QStringLiteral("profile"))
                                      .toObject()
                                      .value(QStringLiteral("revision"))
                                      .toInteger();
        QCOMPARE(alphaRev, alpha.revision + 1);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // Stale SaveProfile fails without overwriting the saved revision on disk.
        editedAlpha.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Stale action"),
                                                                     {KEY_F1}};
        const auto staleSave = sendRequest(editor1, Operation::SaveProfile,
                                           {{QStringLiteral("profile"), profileToJson(editedAlpha)},
                                            {QStringLiteral("expected"), alpha.revision}});
        QCOMPARE(staleSave.value(QStringLiteral("ok")).toBool(), false);
        const auto reloadedAfterStale = ProfileStore(profilesDir).load(alpha.id);
        QVERIFY(reloadedAfterStale);
        QCOMPARE(reloadedAfterStale.value().revision, alphaRev);
        QCOMPARE(
            reloadedAfterStale.value().devices[0].layers[0].value(QStringLiteral("key01")).label,
            QStringLiteral("Saved action"));

        // Explicit Activate succeeds with the current saved revision.
        QCOMPARE(sendRequest(editor1, Operation::Activate,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alphaRev}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        QCOMPARE(server.session().snapshot().activeRevision, alphaRev);

        // SaveProfile while Active fails without altering activeRevision or saved revision on disk.
        const auto saveWhileActive =
            sendRequest(editor1, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(editedAlpha)},
                         {QStringLiteral("expected"), alphaRev}});
        QCOMPARE(saveWhileActive.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        QCOMPARE(server.session().snapshot().activeRevision, alphaRev);
        const auto reloadedWhileActive = ProfileStore(profilesDir).load(alpha.id);
        QVERIFY(reloadedWhileActive);
        QCOMPARE(reloadedWhileActive.value().revision, alphaRev);

        // Reject activation switch while a control is held, preserving Alpha active.
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        const auto heldSwitch = sendRequest(
            editor1, Operation::Activate,
            {{QStringLiteral("profileId"), beta.id}, {QStringLiteral("expected"), beta.revision}});
        QCOMPARE(heldSwitch.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(server.session().snapshot().activeId, alpha.id);
        port->send(QStringLiteral("key01"), ControlEventType::Release);

        // Close editor1 while Active -> service stays Active and keeps emitting shortcuts!
        editor1.abort();
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        out->batches.clear();
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(out->batches.size(), 2);

        // Reopen a fresh editor2: sees Active without changing it, can switch to Edit.
        QLocalSocket editor2;
        editor2.connectToServer(socketPath);
        QVERIFY(editor2.waitForConnected(timeoutMs));
        const auto hello2 = sendRequest(editor2, Operation::Hello);
        const auto snap2 = snapshotFromJson(hello2.value(QStringLiteral("data"))
                                                .toObject()
                                                .value(QStringLiteral("state"))
                                                .toObject());
        QVERIFY(snap2);
        QCOMPARE(snap2->mode, Mode::Active);
        QCOMPARE(snap2->activeId, alpha.id);

        // Edit closes output, keeps pad grabbed for bind-by-feel, and claims exclusive edit lease.
        QLocalSocket editor3;
        editor3.connectToServer(socketPath);
        QVERIFY(editor3.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(editor3, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        // Non-neutral Active -> Edit rejects Conflict without dropping Active or closing output.
        port->neutral = false;
        const auto nonNeutralEdit =
            sendRequest(editor2, Operation::Edit, {{QStringLiteral("profileId"), beta.id}});
        QCOMPARE(nonNeutralEdit.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        port->neutral = true;

        QCOMPARE(sendRequest(editor2, Operation::Edit, {{QStringLiteral("profileId"), beta.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        // Drain editor3 StateChanged(Edit).
        ServerEvent ev{};
        QVERIFY(parseEvent(receiveFrame(editor3), ev));
        QCOMPARE(ev.snapshot.mode, Mode::Edit);

        // Physical press in Edit emits EditSelect ONLY to editor2 (owner), never output or editor3.
        out->batches.clear();
        port->send(QStringLiteral("key05"), ControlEventType::Press);
        QVERIFY(out->batches.isEmpty());
        ServerEvent editEv{};
        QVERIFY(parseEvent(receiveFrame(editor2), editEv));
        QCOMPARE(editEv.kind, EventKind::EditSelect);
        QCOMPARE(editEv.controlId, QStringLiteral("key05"));
        QVERIFY(receiveFrame(editor3, 60).isEmpty());

        // Second client cannot Activate while editor2 owns Edit.
        const auto conflict = sendRequest(
            editor3, Operation::Activate,
            {{QStringLiteral("profileId"), alpha.id}, {QStringLiteral("expected"), alphaRev}});
        QCOMPARE(conflict.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(
            conflict.value(QStringLiteral("error")).toString().contains(QStringLiteral("Another")));

        // Deleting the edited profile releases pad grabs and broadcasts StateChanged(Inactive).
        QCOMPARE(sendRequest(editor2, Operation::DeleteProfile,
                             {{QStringLiteral("profileId"), beta.id},
                              {QStringLiteral("expected"), beta.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QVERIFY(!port->isAcquired());
        QVERIFY(parseEvent(receiveFrame(editor3), ev));
        QCOMPARE(ev.kind, EventKind::StateChanged);
        QCOMPARE(ev.snapshot.mode, Mode::Inactive);
    }

    void enforcesEditTransitionsAndProtocolValidation()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            saveProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                        QStringLiteral("Alpha"), false, {KEY_LEFTCTRL, KEY_E});
        const Profile beta =
            saveProfile(profilesDir, QStringLiteral("22222222-2222-4222-8222-222222222222"),
                        QStringLiteral("Beta"), false, {KEY_LEFTALT, KEY_B});

        auto portPtr = std::make_unique<FakeLivePort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QLocalSocket client;
        client.connectToServer(socketPath);
        QVERIFY(client.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(client, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        // 1. Non-neutral Inactive -> Edit fails closed without acquiring pad.
        port->neutral = false;
        QCOMPARE(sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 false);
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        port->neutral = true;

        // 2. Competing grab (-EBUSY -> Conflict) Inactive -> Edit fails closed with stop hint.
        port->acquireError =
            Error{ErrorCode::Conflict,
                  QStringLiteral("Tartarus interface 1 is already grabbed. Stop input-remapper.")};
        const auto busyEdit =
            sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}});
        QCOMPARE(busyEdit.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(
            busyEdit.value(QStringLiteral("error")).toString().contains(QStringLiteral("grabbed")));
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        port->acquireError.reset();

        // 3. Test -> Edit: non-neutral rejects preserving Test; neutral enters Edit keeping grab.
        QCOMPARE(sendRequest(client, Operation::EnterTest,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Test);
        port->neutral = false;
        QCOMPARE(sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 false);
        QCOMPARE(server.session().snapshot().mode, Mode::Test);
        QVERIFY(port->isAcquired());
        port->neutral = true;
        QCOMPARE(sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // 4. Edit -> Edit (switch profile): non-neutral rejects preserving alpha; neutral switches.
        port->neutral = false;
        QCOMPARE(sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), beta.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 false);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QCOMPARE(server.session().snapshot().editProfileId, alpha.id);
        port->neutral = true;
        QCOMPARE(sendRequest(client, Operation::Edit, {{QStringLiteral("profileId"), beta.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QCOMPARE(server.session().snapshot().editProfileId, beta.id);
        QVERIFY(port->isAcquired());

        // 5. Suppressed -> Edit: disconnect from Test -> Suppressed; non-neutral keeps Suppressed,
        // neutral enters Edit keeping grab.
        QCOMPARE(sendRequest(client, Operation::EnterTest,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        client.abort();
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(server.session().snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());

        QLocalSocket client2;
        client2.connectToServer(socketPath);
        QVERIFY(client2.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(client2, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);
        port->neutral = false;
        QCOMPARE(sendRequest(client2, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 false);
        QCOMPARE(server.session().snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        port->neutral = true;
        QCOMPARE(sendRequest(client2, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());

        // 6. Fault -> Edit: entering Edit clears Active reconnect intent so reconnect never resumes
        // output silently.
        QCOMPARE(sendRequest(client2, Operation::Activate,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->unplug(QStringLiteral("Tartarus disconnected."));
        QCOMPARE(server.session().snapshot().mode, Mode::Fault);
        QCOMPARE(sendRequest(client2, Operation::Edit, {{QStringLiteral("profileId"), beta.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        port->acquireError.reset();
        server.session().pollReconnect();
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(!out->isOpen());

        // 7. Protocol parseEvent(EditSelect) rejects non-Edit mode, unknown control, and extra
        // fields.
        Snapshot editSnap{};
        editSnap.mode = Mode::Edit;
        editSnap.editProfileId = beta.id;
        Snapshot activeSnap{};
        activeSnap.mode = Mode::Active;
        activeSnap.activeId = alpha.id;
        activeSnap.activeName = alpha.name;
        activeSnap.activeRevision = alpha.revision;

        ServerEvent parsed{};
        QVERIFY(!parseEvent(
            makeEvent(ServerEvent{
                EventKind::EditSelect, activeSnap, std::nullopt, {}, QStringLiteral("key01")}),
            parsed));
        QVERIFY(!parseEvent(
            makeEvent(ServerEvent{
                EventKind::EditSelect, editSnap, std::nullopt, {}, QStringLiteral("bogus99")}),
            parsed));
        QJsonObject extra = makeEvent(ServerEvent{
            EventKind::EditSelect, editSnap, std::nullopt, {}, QStringLiteral("key01")});
        auto data = extra.value(QStringLiteral("data")).toObject();
        data.insert(QStringLiteral("extra"), true);
        extra.insert(QStringLiteral("data"), data);
        QVERIFY(!parseEvent(extra, parsed));
    }

    void multiDeviceProfileCreationEditAndNonTartarusActivationGuard()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        auto portPtr = std::make_unique<FakeLivePort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), ipc::sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QLocalSocket client;
        client.connectToServer(socketPath);
        QVERIFY(client.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(client, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        const QString basiliskId = QStringLiteral("dev:0003:1532:0085:ba111a401087");
        const QJsonObject basiliskDesc{
            {QStringLiteral("deviceId"), basiliskId},
            {QStringLiteral("specId"), QString(genericSpecId)},
            {QStringLiteral("displayName"), QStringLiteral("Razer Basilisk V2")}};
        const QJsonObject tartarusDesc{{QStringLiteral("deviceId"), defaultDeviceId()},
                                       {QStringLiteral("specId"), defaultDeviceId()},
                                       {QStringLiteral("displayName"), tartarusV2Spec().name}};

        // 1. Create a generic-only profile via IPC v4 CreateProfile.
        const auto mouseReply =
            sendRequest(client, Operation::CreateProfile,
                        {{QStringLiteral("name"), QStringLiteral("MouseOnly")},
                         {QStringLiteral("devices"), QJsonArray{basiliskDesc}}});
        QCOMPARE(mouseReply.value(QStringLiteral("ok")).toBool(), true);
        auto mouseProfile = profileFromJson(mouseReply.value(QStringLiteral("data"))
                                                .toObject()
                                                .value(QStringLiteral("profile"))
                                                .toObject());
        QVERIFY(mouseProfile);
        QCOMPARE(mouseProfile.value().devices.size(), 1);
        QCOMPARE(mouseProfile.value().devices.first().deviceId, basiliskId);

        // 2. Edit & Save on a generic-only profile works without grabbing Tartarus.
        const auto editMouse = sendRequest(
            client, Operation::Edit, {{QStringLiteral("profileId"), mouseProfile.value().id}});
        QCOMPARE(editMouse.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(!port->isAcquired());
        QVERIFY(!server.session().needsReconnectPolling());

        mouseProfile.value().devices[0].layers[0].insert(QStringLiteral("ev:mouse:key:275"),
                                                         {QStringLiteral("Kick"), {KEY_F}});
        const auto saveMouse =
            sendRequest(client, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(mouseProfile.value())},
                         {QStringLiteral("expected"), mouseProfile.value().revision}});
        QCOMPARE(saveMouse.value(QStringLiteral("ok")).toBool(), true);
        mouseProfile.value().revision = 2;

        // 2b. Adding Tartarus during Edit acquires m_port and updates state reason; removing
        // Tartarus during Edit releases m_port and stops reconnect polling.
        Profile withTartarus = mouseProfile.value();
        withTartarus.devices.append(
            makeBlankDeviceEntry(defaultDeviceId(), defaultDeviceId(), tartarusV2Spec().name));
        const auto saveAddedTartarus =
            sendRequest(client, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(withTartarus)},
                         {QStringLiteral("expected"), withTartarus.revision}});
        QCOMPARE(saveAddedTartarus.value(QStringLiteral("ok")).toBool(), true);
        withTartarus.revision = 3;
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());
        QVERIFY(server.session().snapshot().reason.contains(QStringLiteral("Bind by feel ready")));

        Profile withoutTartarus = withTartarus;
        withoutTartarus.devices.removeLast();
        const auto saveRemovedTartarus =
            sendRequest(client, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(withoutTartarus)},
                         {QStringLiteral("expected"), withoutTartarus.revision}});
        QCOMPARE(saveRemovedTartarus.value(QStringLiteral("ok")).toBool(), true);
        mouseProfile.value() = withoutTartarus;
        mouseProfile.value().revision = 4;
        QCOMPARE(server.session().snapshot().mode, Mode::Edit);
        QVERIFY(!port->isAcquired());
        QVERIFY(!server.session().needsReconnectPolling());
        QVERIFY(server.session().snapshot().reason.contains(
            QStringLiteral("currently available for Razer Tartarus V2")));

        // 2c. Adding Tartarus when pad is absent enables reconnect polling cleanly, and removing
        // it again stops reconnect polling.
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        Profile withMissingTartarus = mouseProfile.value();
        withMissingTartarus.devices.append(
            makeBlankDeviceEntry(defaultDeviceId(), defaultDeviceId(), tartarusV2Spec().name));
        const auto saveMissing =
            sendRequest(client, Operation::SaveProfile,
                        {{QStringLiteral("profile"), profileToJson(withMissingTartarus)},
                         {QStringLiteral("expected"), withMissingTartarus.revision}});
        QCOMPARE(saveMissing.value(QStringLiteral("ok")).toBool(), true);
        withMissingTartarus.revision = 5;
        QVERIFY(!port->isAcquired());
        QVERIFY(server.session().needsReconnectPolling());
        QVERIFY(server.session().snapshot().reason.contains(
            QStringLiteral("Bind by feel unavailable")));

        Profile backToMouse = withMissingTartarus;
        backToMouse.devices.removeLast();
        const auto saveBack = sendRequest(client, Operation::SaveProfile,
                                          {{QStringLiteral("profile"), profileToJson(backToMouse)},
                                           {QStringLiteral("expected"), backToMouse.revision}});
        QCOMPARE(saveBack.value(QStringLiteral("ok")).toBool(), true);
        mouseProfile.value() = backToMouse;
        mouseProfile.value().revision = 6;
        QVERIFY(!port->isAcquired());
        QVERIFY(!server.session().needsReconnectPolling());
        port->acquireError.reset();

        // 3. Activate and EnterTest on a non-Tartarus profile fail cleanly with explicit error.
        QCOMPARE(sendRequest(client, Operation::Deactivate).value(QStringLiteral("ok")).toBool(),
                 true);
        const auto activateMouse =
            sendRequest(client, Operation::Activate,
                        {{QStringLiteral("profileId"), mouseProfile.value().id},
                         {QStringLiteral("expected"), mouseProfile.value().revision}});
        QCOMPARE(activateMouse.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(activateMouse.value(QStringLiteral("error"))
                    .toString()
                    .contains(QStringLiteral("non-Tartarus")));
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        const auto testMouse =
            sendRequest(client, Operation::EnterTest,
                        {{QStringLiteral("profileId"), mouseProfile.value().id},
                         {QStringLiteral("expected"), mouseProfile.value().revision}});
        QCOMPARE(testMouse.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(testMouse.value(QStringLiteral("error"))
                    .toString()
                    .contains(QStringLiteral("non-Tartarus")));
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());

        // 4. Create a 2-device profile (Tartarus + Basilisk) and activate the Tartarus entry.
        const auto comboReply =
            sendRequest(client, Operation::CreateProfile,
                        {{QStringLiteral("name"), QStringLiteral("Warcraft")},
                         {QStringLiteral("devices"), QJsonArray{tartarusDesc, basiliskDesc}}});
        QCOMPARE(comboReply.value(QStringLiteral("ok")).toBool(), true);
        auto combo = profileFromJson(comboReply.value(QStringLiteral("data"))
                                         .toObject()
                                         .value(QStringLiteral("profile"))
                                         .toObject());
        QVERIFY(combo);
        QCOMPARE(combo.value().devices.size(), 2);

        const auto activateCombo =
            sendRequest(client, Operation::Activate,
                        {{QStringLiteral("profileId"), combo.value().id},
                         {QStringLiteral("expected"), combo.value().revision}});
        QCOMPARE(activateCombo.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(server.session().snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
    }
};

} // namespace

QTEST_GUILESS_MAIN(ProfileActivationTest)
#include "profile_activation_test.moc"
