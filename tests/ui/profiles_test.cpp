#include "src/core/profile_store.h"
#include "src/ipc/endpoint.h"
#include "src/service/session.h"
#include "src/ui/controller.h"

#include <QGuiApplication>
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

class FakeLiveUiPort final : public pad::DevicePort
{
  public:
    explicit FakeLiveUiPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        acquired = true;
        return Result<void>::success();
    }
    Result<bool> verifyAndCheckNeutral() override { return Result<bool>::success(true); }
    Result<void> drainPending() override { return Result<void>::success(); }
    void release() override { acquired = false; }
    bool isAcquired() const override { return acquired; }

    void send(const QString &controlId, ControlEventType type)
    {
        emit controlEvent(ControlEvent{controlId, type});
    }

    bool acquired = false;
};

class FakeLiveUiOutput final : public pad::OutputDevice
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

class UiProfilesActivationTest : public QObject
{
    Q_OBJECT

  private slots:
    void selectsPreviewsActivatesSurvivesEditorCloseAndDeactivates()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        ProfileStore store(profilesDir);
        Profile trading = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                           QStringLiteral("TopstepX"));
        trading.layers[0][QStringLiteral("key01")] = {QStringLiteral("Break even"),
                                                      {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        QVERIFY(store.save(trading, 0));

        Profile warcraft = makeBlankProfile(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                            QStringLiteral("Warcraft"));
        warcraft.thumbLayer = true;
        warcraft.layers[0][QStringLiteral("key01")] = {QStringLiteral("Heal"), {KEY_1}};
        QVERIFY(store.save(warcraft, 0));

        auto portPtr = std::make_unique<FakeLiveUiPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeLiveUiOutput>();
        auto *out = outPtr.get();
        TestServer server(socketPath, profilesDir, std::move(portPtr), ipc::sameUserPeer,
                          std::move(outPtr));
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QStringList warnings;
        {
            Controller controller;
            QQmlApplicationEngine engine;
            connect(&engine, &QQmlApplicationEngine::warnings, this,
                    [&warnings](const QList<QQmlError> &list) {
                        for (const auto &item : list) {
                            warnings.append(item.toString());
                        }
                    });
            engine.setInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(&controller)}});
            engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
            QVERIFY(!engine.rootObjects().isEmpty());
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
            QVERIFY(window != nullptr);

            controller.startLive(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
            QVERIFY(controller.liveMode());
            QVERIFY(controller.physicalMode());
            QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
            QCOMPARE(controller.profiles().size(), 2);

            // Selecting a profile previews read-only and never activates or opens uinput.
            controller.selectProfile(trading.id);
            QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);
            QVERIFY(controller.previewing());
            QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
            QVERIFY(!port->isAcquired());
            QVERIFY(!out->isOpen());

            // Explicit Activate enables virtual keyboard output and shows Active card.
            controller.activateSelected();
            QTRY_VERIFY_WITH_TIMEOUT(
                controller.mode() == QStringLiteral("Active") && !controller.pending(), 5000);
            QVERIFY(port->isAcquired());
            QVERIFY(out->isOpen());
            QVERIFY(!controller.previewing());

            auto *activeCard = window->findChild<QQuickItem *>(QStringLiteral("activeLiveCard"));
            QVERIFY(activeCard != nullptr);
            QVERIFY(activeCard->isVisible());

            // Physical press emits shortcut and updates live held output label.
            port->send(QStringLiteral("key01"), ControlEventType::Press);
            QTRY_COMPARE_WITH_TIMEOUT(controller.heldOutputLabel(), QStringLiteral("Ctrl+Alt+E"),
                                      5000);
            QCOMPARE(out->batches.size(), 1);
            port->send(QStringLiteral("key01"), ControlEventType::Release);
            QTRY_COMPARE_WITH_TIMEOUT(controller.heldOutputLabel(), QStringLiteral("None"), 5000);
            QCOMPARE(out->batches.size(), 2);

            // Selecting Warcraft previews it without deactivating TopstepX.
            controller.selectProfile(warcraft.id);
            QTRY_VERIFY_WITH_TIMEOUT(
                controller.selectedProfileId() == warcraft.id && !controller.pending(), 5000);
            QVERIFY(controller.previewing());
            QCOMPARE(controller.mode(), QStringLiteral("Active"));
            QCOMPARE(controller.activeProfileId(), trading.id);
        }

        // Editor window is now closed; Active mappings MUST keep working!
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(server.session().snapshot().mode, ipc::Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        out->batches.clear();
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(out->batches.size(), 2);

        // Reopen a fresh editor: sees Active without changing it, can switch to Test and
        // Deactivate.
        Controller reopened;
        reopened.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(reopened.connected() && !reopened.pending(), 5000);
        QCOMPARE(reopened.mode(), QStringLiteral("Active"));
        QCOMPARE(reopened.activeProfileId(), trading.id);

        reopened.selectProfile(trading.id);
        QTRY_VERIFY_WITH_TIMEOUT(reopened.hasProfile() && !reopened.pending(), 5000);
        reopened.enterTestSelected();
        QTRY_VERIFY_WITH_TIMEOUT(reopened.mode() == QStringLiteral("Test") && !reopened.pending(),
                                 5000);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        reopened.deactivate();
        QTRY_VERIFY_WITH_TIMEOUT(
            reopened.mode() == QStringLiteral("Inactive") && !reopened.pending(), 5000);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(reopened.modeReason().contains(QStringLiteral("Factory")));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    void rejectsLiveVsHardwareTestCapabilityMismatchOnSharedSocket()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        // 1. Live client connecting to a Test-only daemon (output == nullptr) fails closed.
        {
            TestServer testOnlyServer(socketPath, profilesDir, std::make_unique<FakeLiveUiPort>(),
                                      ipc::sameUserPeer, nullptr);
            QVERIFY2(testOnlyServer.error().isEmpty(), qPrintable(testOnlyServer.error()));

            Controller liveClient;
            liveClient.startLive(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(!liveClient.errorText().isEmpty(), 5000);
            QVERIFY(!liveClient.connected());
            QVERIFY(liveClient.errorText().contains(QStringLiteral("Test-only service")));
        }

        // 2. Hardware-test client connecting to a Live daemon fails closed.
        {
            TestServer liveServer(socketPath, profilesDir, std::make_unique<FakeLiveUiPort>(),
                                  ipc::sameUserPeer, std::make_unique<FakeLiveUiOutput>());
            QVERIFY2(liveServer.error().isEmpty(), qPrintable(liveServer.error()));

            Controller testClient;
            testClient.startHardwareTest(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(!testClient.errorText().isEmpty(), 5000);
            QVERIFY(!testClient.connected());
            QVERIFY(testClient.errorText().contains(QStringLiteral("Live service")));
        }
    }
};

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    UiProfilesActivationTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "profiles_test.moc"
