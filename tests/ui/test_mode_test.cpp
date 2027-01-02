#include "src/core/profile_store.h"
#include "src/service/session.h"
#include "src/ui/controller.h"
#include "src/ui/theme.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>

namespace
{

using namespace xkeys;

class FakeUiDevicePort final : public pad::DevicePort
{
  public:
    explicit FakeUiDevicePort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        if (acquireError) {
            acquired = false;
            return Result<void>::failure(acquireError->code, acquireError->message);
        }
        acquired = true;
        return Result<void>::success();
    }

    Result<bool> verifyAndCheckNeutral() override { return Result<bool>::success(true); }
    Result<void> drainPending() override { return Result<void>::success(); }
    void release() override { acquired = false; }
    bool isAcquired() const override { return acquired; }

    void sendControl(const QString &controlId, ControlEventType type)
    {
        emit controlEvent(ControlEvent{controlId, type});
    }

    void unplug(const QString &reason)
    {
        acquired = false;
        emit deviceLost(reason);
    }

    bool acquired = false;
    std::optional<Error> acquireError;
};

class FakeUiOutputDevice final : public pad::OutputDevice
{
  public:
    Result<void> open() override
    {
        opened = true;
        return Result<void>::success();
    }
    Result<void> write(const OutputBatch &) override { return Result<void>::success(); }
    void close() override { opened = false; }
    bool isOpen() const override { return opened; }

    bool opened = false;
};

class UiTestModeTest : public QObject
{
    Q_OBJECT

  private slots:
    void drivesMapHighlightsPopupLayersAndRecovery()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        ProfileStore store(profilesDir);
        Profile profile = makeBlankProfile(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                           QStringLiteral("TopstepX"));
        profile.devices[0].thumbLayer = true;
        profile.devices[0].layers[0][QStringLiteral("key01")] = {
            QStringLiteral("Break even"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        profile.devices[0].layers[1][QStringLiteral("key01")] = {QStringLiteral("Flatten"),
                                                                 {KEY_LEFTSHIFT, KEY_F}};
        const auto saved = store.save(profile, 0);
        QVERIFY(saved);

        auto portPtr = std::make_unique<FakeUiDevicePort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeUiOutputDevice>();
        auto *out = outPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), ipc::sameUserPeer,
                             std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        Theme theme;
        Controller controller;
        QQmlApplicationEngine engine;
        QStringList warnings;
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
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);

        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QVERIFY(controller.liveMode());
        QVERIFY(!out->isOpen());
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QCOMPARE(controller.profiles().size(), 1);

        controller.selectProfile(profile.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);
        QVERIFY(controller.previewing());

        controller.enterTestSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Test") && !controller.pending(), 5000);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(!controller.previewing());

        // Bound physical press lights keypad and updates TestPopup.
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key01"), 5000);
        QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+Alt+E"));
        QVERIFY(!controller.blank());
        QCOMPARE(controller.heldControls(), QStringList{QStringLiteral("key01")});
        QCOMPARE(controller.heldOutputLabel(), QStringLiteral("Ctrl+Alt+E"));

        auto *resolved = window->findChild<QQuickItem *>(QStringLiteral("resolvedBinding"));
        QVERIFY(resolved != nullptr);
        QCOMPARE(resolved->property("text").toString(), QStringLiteral("Ctrl+Alt+E"));

        port->sendControl(QStringLiteral("key01"), ControlEventType::Release);
        QTRY_VERIFY_WITH_TIMEOUT(controller.heldControls().isEmpty(), 5000);
        QCOMPARE(controller.heldOutputLabel(), QStringLiteral("None"));

        // Blank physical press lights up and displays Blank.
        port->sendControl(QStringLiteral("key02"), ControlEventType::Press);
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key02"), 5000);
        QVERIFY(controller.blank());
        QCOMPARE(controller.bindingLabel(), QStringLiteral("Blank"));
        QCOMPARE(resolved->property("text").toString(), QStringLiteral("Blank"));
        port->sendControl(QStringLiteral("key02"), ControlEventType::Release);
        QTRY_VERIFY_WITH_TIMEOUT(controller.heldControls().isEmpty(), 5000);

        // Hold thumb switches to Layer 2 and resolves Layer 2 binding on key01.
        port->sendControl(QStringLiteral("thumb"), ControlEventType::Press);
        QTRY_COMPARE_WITH_TIMEOUT(controller.activeLayer(), 2, 5000);
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        QTRY_COMPARE_WITH_TIMEOUT(controller.bindingLabel(), QStringLiteral("Shift+F"), 5000);
        QCOMPARE(controller.selectedLayer(), 2);
        port->sendControl(QStringLiteral("key01"), ControlEventType::Release);
        port->sendControl(QStringLiteral("thumb"), ControlEventType::Release);
        QTRY_COMPARE_WITH_TIMEOUT(controller.activeLayer(), 1, 5000);

        // Unplug reports Fault honestly and clears held state; reconnect recovers to Test.
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->unplug(
            QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
        QTRY_COMPARE_WITH_TIMEOUT(controller.mode(), QStringLiteral("Fault"), 5000);
        QVERIFY(controller.errorText().contains(QStringLiteral("disconnected")));

        port->acquireError.reset();
        server.session().pollReconnect();
        QTRY_COMPARE_WITH_TIMEOUT(controller.mode(), QStringLiteral("Test"), 5000);
        QVERIFY(controller.errorText().isEmpty());

        // Deactivate releases grabs and restores factory behaviour banner.
        controller.deactivate();
        QTRY_COMPARE_WITH_TIMEOUT(controller.mode(), QStringLiteral("Inactive"), 5000);
        QVERIFY(!port->isAcquired());
        QVERIFY(controller.modeReason().contains(QStringLiteral("Factory")));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    void handlesServerEventDuringHandshakeWithoutDisconnecting()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fakePath = dir.filePath(QStringLiteral("handshake.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        QLocalServer fakeServer;
        fakeServer.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(fakeServer.listen(fakePath));

        Controller client;
        client.startLive(fakePath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(fakeServer.hasPendingConnections(), 5000);
        std::unique_ptr<QLocalSocket> peer(fakeServer.nextPendingConnection());
        QTRY_VERIFY_WITH_TIMEOUT(peer->canReadLine(), 5000);

        const auto helloReq = QJsonDocument::fromJson(peer->readLine()).object();
        ipc::Snapshot suppressed;
        suppressed.mode = ipc::Mode::Suppressed;
        suppressed.activeId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        suppressed.activeName = QStringLiteral("TopstepX");
        suppressed.activeRevision = 1;
        suppressed.reason = QStringLiteral("Suppressed.");

        const auto sendJson = [&](const QJsonObject &obj) {
            peer->write(QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n');
            peer->flush();
        };

        // Reply to Hello, then immediately push an async StateChanged event BEFORE Profiles reply.
        sendJson(ipc::successReply(helloReq.value(QStringLiteral("id")).toString(),
                                   {{QStringLiteral("state"), ipc::snapshotToJson(suppressed)},
                                    {QStringLiteral("profilesDir"), profilesDir},
                                    {QStringLiteral("outputEnabled"), true}}));
        QTRY_VERIFY_WITH_TIMEOUT(peer->canReadLine(), 5000);
        const auto profilesReq = QJsonDocument::fromJson(peer->readLine()).object();
        QCOMPARE(profilesReq.value(QStringLiteral("op")).toString(), QStringLiteral("profiles"));

        sendJson(ipc::makeEvent(
            ipc::ServerEvent{ipc::EventKind::StateChanged, suppressed, std::nullopt, {}, {}}));
        sendJson(ipc::successReply(profilesReq.value(QStringLiteral("id")).toString(),
                                   {{QStringLiteral("profiles"), QJsonArray{}}}));

        QTRY_VERIFY_WITH_TIMEOUT(peer->canReadLine(), 5000);
        const auto devicesReq = QJsonDocument::fromJson(peer->readLine()).object();
        QCOMPARE(devicesReq.value(QStringLiteral("op")).toString(), QStringLiteral("devices"));
        sendJson(ipc::successReply(devicesReq.value(QStringLiteral("id")).toString(),
                                   {{QStringLiteral("devices"), QJsonArray{}}}));

        QTRY_VERIFY_WITH_TIMEOUT(client.connected() && !client.pending(), 5000);
        QCOMPARE(client.mode(), QStringLiteral("Suppressed"));
        QVERIFY(client.errorText().isEmpty());
    }

    void rejectsAsyncServerEventBeforeHelloVerified()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fakePath = dir.filePath(QStringLiteral("prehello.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        QLocalServer fakeServer;
        fakeServer.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(fakeServer.listen(fakePath));

        Controller client;
        client.startLive(fakePath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(fakeServer.hasPendingConnections(), 5000);
        std::unique_ptr<QLocalSocket> peer(fakeServer.nextPendingConnection());
        QTRY_VERIFY_WITH_TIMEOUT(peer->canReadLine(), 5000);
        (void)peer->readLine();

        ipc::Snapshot spoofed;
        spoofed.mode = ipc::Mode::Active;
        spoofed.activeId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        spoofed.activeName = QStringLiteral("Spoofed");
        spoofed.activeRevision = 1;
        peer->write(QJsonDocument(ipc::makeEvent(ipc::ServerEvent{
                                      ipc::EventKind::StateChanged, spoofed, std::nullopt, {}, {}}))
                        .toJson(QJsonDocument::Compact) +
                    '\n');
        peer->flush();

        QTRY_VERIFY_WITH_TIMEOUT(!client.errorText().isEmpty(), 5000);
        QVERIFY(!client.connected());
        QCOMPARE(client.mode(), QStringLiteral("Inactive"));
    }
};

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    UiTestModeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_mode_test.moc"
