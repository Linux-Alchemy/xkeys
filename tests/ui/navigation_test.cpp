#include "src/core/profile_store.h"
#include "src/ipc/endpoint.h"
#include "src/linux/device_discovery.h"
#include "src/service/session.h"
#include "src/ui/controller.h"
#include "src/ui/theme.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>
#include <unistd.h>

namespace
{

using namespace xkeys;

constexpr auto kMatteBlackColors = R"(
accent = "#e68e0d"
cursor = "#bebebe"
foreground = "#bebebe"
background = "#121212"
selection_foreground = "#bebebe"
selection_background = "#333333"
color0 = "#333333"
color1 = "#d35f5f"
color2 = "#ffc107"
color3 = "#b91c1c"
color4 = "#e68e0d"
color5 = "#d35f5f"
color6 = "#bebebe"
color7 = "#bebebe"
color8 = "#8a8a8d"
color9 = "#b91c1c"
color10 = "#ffc107"
color11 = "#b90a0a"
color12 = "#f59e0b"
color13 = "#b91c1c"
color14 = "#eaeaea"
color15 = "#ffffff"
)";

constexpr auto kLatteColors = R"(
accent = "#1e66f5"
cursor = "#dc8a78"
foreground = "#4c4f69"
background = "#eff1f5"
selection_foreground = "#eff1f5"
selection_background = "#acb0be"
color0 = "#bcc0cc"
color1 = "#d20f39"
color2 = "#40a02b"
color3 = "#df8e1d"
color4 = "#1e66f5"
color5 = "#ea76cb"
color6 = "#179299"
color7 = "#5c5f77"
color8 = "#6c6f85"
color9 = "#d20f39"
color10 = "#40a02b"
color11 = "#df8e1d"
color12 = "#1e66f5"
color13 = "#ea76cb"
color14 = "#179299"
color15 = "#4c4f69"
)";

bool writeTextFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return file.write(bytes) == bytes.size();
}

bool swapCurrentTheme(const QString &stateRoot, const QString &targetDir)
{
    const QString currentDir = stateRoot + QStringLiteral("/omarchy/current");
    QDir().mkpath(currentDir);
    const QString linkPath = currentDir + QStringLiteral("/theme");
    const QString tmpPath = currentDir + QStringLiteral("/.theme.next");
    QFile::remove(tmpPath);
    if (::symlink(QFile::encodeName(targetDir).constData(),
                  QFile::encodeName(tmpPath).constData()) != 0) {
        return false;
    }
    return ::rename(QFile::encodeName(tmpPath).constData(),
                    QFile::encodeName(linkPath).constData()) == 0;
}

class FakeNavPort final : public pad::DevicePort
{
  public:
    explicit FakeNavPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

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

    void unplug(const QString &reason)
    {
        acquired = false;
        emit deviceLost(reason);
    }

    bool acquired = false;
    std::optional<Error> acquireError;
};

class FakeNavOutput final : public pad::OutputDevice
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

class FakeNavDiscovery final : public pad::DeviceDiscovery
{
  public:
    explicit FakeNavDiscovery(QObject *parent = nullptr) : pad::DeviceDiscovery(parent) {}

    Result<QList<DiscoveredDevice>> list() const override
    {
        return Result<QList<DiscoveredDevice>>::success(devices);
    }

    void update(QList<DiscoveredDevice> next)
    {
        devices = std::move(next);
        emit devicesChanged();
    }

    QList<DiscoveredDevice> devices;
};

QList<DiscoveredDevice> makeSampleDevices()
{
    return {
        DiscoveredDevice{
            QStringLiteral("dev:0005:0094:0004:79e92c193599"),
            QString{},
            QStringLiteral("Bose QuietComfort Earbuds"),
            0x0094,
            0x0004,
            DeviceTransport::Bluetooth,
            DeviceClass::Media,
            AccessState::NoAccess,
            2,
        },
        DiscoveredDevice{
            QStringLiteral("dev:0003:3434:d030:8153578caf2e"),
            QString{},
            QStringLiteral("Keychron Link"),
            0x3434,
            0xd030,
            DeviceTransport::WirelessReceiver,
            DeviceClass::Keyboard,
            AccessState::Ready,
            4,
        },
        DiscoveredDevice{
            QStringLiteral("dev:0003:1532:0085:ba111a401087"),
            QString{},
            QStringLiteral("Razer Basilisk V2"),
            0x1532,
            0x0085,
            DeviceTransport::Usb,
            DeviceClass::Mouse,
            AccessState::Ready,
            3,
        },
        DiscoveredDevice{
            QStringLiteral("dev:0003:1532:101b:ec7e5760003d"),
            QString{},
            QStringLiteral("Razer Inc BlackShark V3 Pro PS"),
            0x1532,
            0x101b,
            DeviceTransport::Usb,
            DeviceClass::Media,
            AccessState::NoAccess,
            4,
        },
        DiscoveredDevice{
            QStringLiteral("dev:0003:1532:022b:788027903903"),
            QStringLiteral("razer-tartarus-v2"),
            QStringLiteral("Razer Tartarus V2"),
            0x1532,
            0x022b,
            DeviceTransport::Usb,
            DeviceClass::Keypad,
            AccessState::Ready,
            3,
        },
    };
}

QQuickItem *findItem(QQuickWindow *window, const QString &name)
{
    if (!window || !window->contentItem()) {
        return nullptr;
    }
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (item->objectName() == name) {
            return item;
        }
        pending.append(item->childItems());
    }
    return nullptr;
}

void assertInsideWindow(QQuickWindow *window, QQuickItem *item, const char *label)
{
    if (window == nullptr || item == nullptr) {
        QFAIL(label);
        return;
    }
    QVERIFY2(item->isVisible(), label);
    QVERIFY2(item->width() >= 20.0 && item->height() >= 20.0, label);
    const QPointF topLeft = item->mapToScene(QPointF(0, 0));
    const QPointF bottomRight = item->mapToScene(QPointF(item->width(), item->height()));
    QVERIFY2(topLeft.x() >= -1.0 && topLeft.y() >= -1.0, label);
    QVERIFY2(bottomRight.x() <= window->width() + 1.0 && bottomRight.y() <= window->height() + 1.0,
             label);
}

void assertAllVisibleTextPlain(QQuickWindow *window)
{
    QList<QQuickItem *> pending{window->contentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        const QVariant format = item->property("textFormat");
        if (format.isValid() && item->isVisible()) {
            // Qt::PlainText == 0 (Text.PlainText in QML)
            QVERIFY2(format.toInt() == static_cast<int>(Qt::PlainText),
                     qPrintable(QStringLiteral("Non-PlainText item: %1 (%2)")
                                    .arg(item->objectName(), item->property("text").toString())));
        }
        pending.append(item->childItems());
    }
}

void maybeSaveScreenshot(QQuickWindow *window, const QString &name)
{
    const QString outDir = qEnvironmentVariable("XKEYS_SAVE_SCREENSHOTS");
    if (outDir.isEmpty() || !window) {
        return;
    }
    QDir().mkpath(outDir);
    QCoreApplication::processEvents();
    QTest::qWait(40);
    const QImage image = window->grabWindow();
    QVERIFY2(!image.isNull(), qPrintable(QStringLiteral("grabWindow failed for ") + name));
    QVERIFY2(image.save(outDir + QLatin1Char('/') + name + QStringLiteral(".png")),
             qPrintable(QStringLiteral("save failed for ") + name));
}

void clickItem(QQuickWindow *window, QQuickItem *item)
{
    QVERIFY(window != nullptr);
    QVERIFY(item != nullptr);
    QTRY_VERIFY(item->isVisible() && item->isEnabled() && item->width() > 0 && item->height() > 0);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    const QPoint pos =
        item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0)).toPoint();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pos);
}

class UiNavigationTest final : public QObject
{
    Q_OBJECT

  private slots:
    void titleScreenAutoDismissesAndClickOrKeySkipsAndRefocusNeverReplays()
    {
        // 1. Auto-dismisses after ~3 s and refocus never replays TitleScreen.
        {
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

            QCOMPARE(controller.currentView(), QStringLiteral("title"));
            auto *titleScreen = findItem(window, QStringLiteral("titleScreen"));
            auto *progressTrack = findItem(window, QStringLiteral("titleProgressTrack"));
            auto *loadingLabel = findItem(window, QStringLiteral("titleLoadingLabel"));
            QVERIFY(titleScreen != nullptr && titleScreen->isVisible());
            QVERIFY(progressTrack != nullptr && progressTrack->isVisible());
            QVERIFY(loadingLabel != nullptr && loadingLabel->isVisible());
            QVERIFY(
                loadingLabel->property("text").toString().startsWith(QStringLiteral("Loading")));

            QTRY_COMPARE_WITH_TIMEOUT(controller.currentView(), QStringLiteral("devices"), 5000);
            QVERIFY(!titleScreen->isVisible());

            // Simulating omarchy-launch-or-focus deactivation/reactivation must NEVER replay title.
            controller.setWindowActive(false);
            controller.setWindowActive(true);
            QCoreApplication::processEvents();
            QCOMPARE(controller.currentView(), QStringLiteral("devices"));
            QVERIFY(!titleScreen->isVisible());
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
        }

        // 2. Immediate mouse click skips TitleScreen well before the 3 s timer.
        {
            Theme theme;
            Controller controller;
            QQmlApplicationEngine engine;
            engine.setInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(&controller)},
                 {QStringLiteral("theme"), QVariant::fromValue(&theme)}});
            engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
            QVERIFY(window != nullptr);
            QVERIFY(QTest::qWaitForWindowExposed(window));
            QCOMPARE(controller.currentView(), QStringLiteral("title"));
            auto *titleScreen = findItem(window, QStringLiteral("titleScreen"));
            QVERIFY(titleScreen != nullptr && titleScreen->isVisible());
            clickItem(window, titleScreen);
            QCOMPARE(controller.currentView(), QStringLiteral("devices"));
        }

        // 3. Immediate keypress skips TitleScreen well before the 3 s timer.
        {
            Theme theme;
            Controller controller;
            QQmlApplicationEngine engine;
            engine.setInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(&controller)},
                 {QStringLiteral("theme"), QVariant::fromValue(&theme)}});
            engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
            QVERIFY(window != nullptr);
            QVERIFY(QTest::qWaitForWindowExposed(window));
            QCOMPARE(controller.currentView(), QStringLiteral("title"));
            auto *titleScreen = findItem(window, QStringLiteral("titleScreen"));
            QVERIFY(titleScreen != nullptr && titleScreen->isVisible());
            QVERIFY(titleScreen->hasFocus());
            QTest::keyClick(window, Qt::Key_Space);
            QCOMPARE(controller.currentView(), QStringLiteral("devices"));
        }
    }

    void fullNavigationDevicesProfilesWorkspaceLiveUpdatesAndThemes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const QString stateRoot = dir.filePath(QStringLiteral("state"));
        const QString configRoot = dir.filePath(QStringLiteral("config"));
        const QString darkDir = dir.filePath(QStringLiteral("themes/matte-black"));
        const QString lightDir = dir.filePath(QStringLiteral("themes/catppuccin-latte"));

        QVERIFY(writeTextFile(darkDir + QStringLiteral("/colors.toml"), kMatteBlackColors));
        QVERIFY(writeTextFile(lightDir + QStringLiteral("/colors.toml"), kLatteColors));
        QVERIFY(writeTextFile(lightDir + QStringLiteral("/light.mode"), ""));
        QVERIFY(swapCurrentTheme(stateRoot, darkDir));

        ProfileStore store(profilesDir);
        Profile trading = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                           QStringLiteral("TopstepX"));
        trading.devices[0].layers[0][QStringLiteral("key01")] = {
            QStringLiteral("Break even"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        QVERIFY(store.save(trading, 0));

        Profile warcraft = makeBlankProfile(QStringLiteral("22222222-2222-4222-8222-222222222222"),
                                            QStringLiteral("Warcraft"));
        warcraft.devices[0].thumbLayer = true;
        warcraft.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Interrupt"),
                                                                  {KEY_F}};
        QVERIFY(store.save(warcraft, 0));

        auto portPtr = std::make_unique<FakeNavPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeNavOutput>();
        auto *out = outPtr.get();
        auto discoveryPtr = std::make_unique<FakeNavDiscovery>();
        auto *discovery = discoveryPtr.get();
        discovery->devices = makeSampleDevices();

        auto session =
            std::make_unique<LiveSession>(profilesDir, std::move(portPtr), std::move(outPtr),
                                          nullptr, QString{}, std::move(discoveryPtr));
        ServiceServer server(socketPath, std::move(session), ipc::sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        Theme theme(stateRoot, configRoot);
        theme.watch();
        QCOMPARE(theme.background(), QColor(QStringLiteral("#121212")));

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
        QVERIFY(QTest::qWaitForWindowExposed(window));

        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QCOMPARE(controller.discoveredDevices().size(), 5);

        // Capture dark TitleScreen before dismissing.
        QCOMPARE(controller.currentView(), QStringLiteral("title"));
        maybeSaveScreenshot(window, QStringLiteral("01-dark-title"));
        controller.dismissTitle();
        QCOMPARE(controller.currentView(), QStringLiteral("devices"));

        // Top-left nav has ONLY Devices and Profiles (no Editor jump-back button).
        auto *navDevices = findItem(window, QStringLiteral("navDevicesButton"));
        auto *navProfiles = findItem(window, QStringLiteral("navProfilesButton"));
        QVERIFY(navDevices != nullptr && navDevices->isVisible());
        QVERIFY(navProfiles != nullptr && navProfiles->isVisible());
        QVERIFY(findItem(window, QStringLiteral("navEditorButton")) == nullptr);
        QVERIFY(navDevices->property("highlighted").toBool());
        QVERIFY(!navProfiles->property("highlighted").toBool());

        // DevicesView renders all 5 discovered devices.
        auto *devicesView = findItem(window, QStringLiteral("devicesView"));
        QVERIFY(devicesView != nullptr && devicesView->isVisible());
        auto *tartarusCard =
            findItem(window, QStringLiteral("deviceCard-dev:0003:1532:022b:788027903903"));
        auto *basiliskCard =
            findItem(window, QStringLiteral("deviceCard-dev:0003:1532:0085:ba111a401087"));
        auto *linkCard =
            findItem(window, QStringLiteral("deviceCard-dev:0003:3434:d030:8153578caf2e"));
        auto *blackSharkCard =
            findItem(window, QStringLiteral("deviceCard-dev:0003:1532:101b:ec7e5760003d"));
        auto *boseCard =
            findItem(window, QStringLiteral("deviceCard-dev:0005:0094:0004:79e92c193599"));
        QVERIFY(tartarusCard != nullptr && tartarusCard->isVisible());
        QVERIFY(basiliskCard != nullptr && basiliskCard->isVisible());
        QVERIFY(linkCard != nullptr && linkCard->isVisible());
        QVERIFY(blackSharkCard != nullptr && blackSharkCard->isVisible());
        QVERIFY(boseCard != nullptr && boseCard->isVisible());
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("02-dark-devices"));

        // Live DevicesChanged updates DevicesView and treats HTML-like names strictly as PlainText.
        auto updatedDevices = makeSampleDevices();
        updatedDevices.append(DiscoveredDevice{
            QStringLiteral("dev:0003:dead:beef:000000000001"),
            QString{},
            QStringLiteral("<b>Evil</b> Mouse"),
            0xdead,
            0xbeef,
            DeviceTransport::Usb,
            DeviceClass::Mouse,
            AccessState::PartialAccess,
            2,
        });
        discovery->update(updatedDevices);
        QTRY_COMPARE_WITH_TIMEOUT(controller.discoveredDevices().size(), 6, 5000);
        auto *evilCard =
            findItem(window, QStringLiteral("deviceCard-dev:0003:dead:beef:000000000001"));
        QVERIFY(evilCard != nullptr && evilCard->isVisible());
        assertAllVisibleTextPlain(window);

        // Restore clean 5 devices for drill-down and screenshots.
        discovery->update(makeSampleDevices());
        QTRY_COMPARE_WITH_TIMEOUT(controller.discoveredDevices().size(), 5, 5000);

        // Drill into Razer Basilisk V2 (non-Tartarus) -> honest V2.2 notice, zero profiles yet,
        // and New profile IS enabled and opens NewProfileDialog pre-checked for Basilisk.
        const QString basiliskId = QStringLiteral("dev:0003:1532:0085:ba111a401087");
        controller.openDevice(basiliskId);
        QCOMPARE(controller.currentView(), QStringLiteral("deviceProfiles"));
        QVERIFY(controller.inspectedDeviceProfiles().isEmpty());
        auto *unsupported = findItem(window, QStringLiteral("deviceUnsupportedNotice"));
        QVERIFY(unsupported != nullptr && unsupported->isVisible());
        auto *devNewBtn = findItem(window, QStringLiteral("deviceNewProfileButton"));
        QVERIFY(devNewBtn != nullptr && devNewBtn->isEnabled());
        clickItem(window, devNewBtn);
        auto *newDialog = window->findChild<QObject *>(QStringLiteral("newProfileDialog"));
        QVERIFY(newDialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);
        auto *basiliskCheck =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + basiliskId);
        QVERIFY(basiliskCheck != nullptr && basiliskCheck->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(newDialog, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(!newDialog->property("visible").toBool(), 2000);

        // Drill into Razer Tartarus V2 -> lists both Tartarus profiles.
        controller.openDevice(QStringLiteral("dev:0003:1532:022b:788027903903"));
        QCOMPARE(controller.currentView(), QStringLiteral("deviceProfiles"));
        QCOMPARE(controller.inspectedDeviceProfiles().size(), 2);
        QVERIFY(devNewBtn->isEnabled());
        maybeSaveScreenshot(window, QStringLiteral("03-dark-device-profiles"));

        // Click TopstepX -> opens Workspace in read-only preview, NEVER auto-activating.
        controller.openProfile(trading.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.currentView() == QStringLiteral("workspace") &&
                                     controller.selectedProfileId() == trading.id &&
                                     !controller.pending(),
                                 5000);
        QVERIFY(controller.previewing());
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        maybeSaveScreenshot(window, QStringLiteral("04-dark-workspace"));

        // Entering Edit then navigating to Devices defers view switch until Deactivate completes
        // and releases Edit grabs cleanly.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        QVERIFY(port->isAcquired());
        controller.showDevices();
        QCOMPARE(controller.currentView(), QStringLiteral("workspace"));
        QTRY_VERIFY_WITH_TIMEOUT(!controller.editing() && !controller.pending(), 5000);
        QCOMPARE(controller.currentView(), QStringLiteral("devices"));
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(!port->isAcquired());

        // Activate TopstepX, then navigate to Profiles and Devices -> Active MUST stay live
        // and global active-profile banner stays visible across both views!
        controller.openProfile(trading.id);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.currentView() == QStringLiteral("workspace") && !controller.pending(), 5000);
        controller.activateSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Active") && !controller.pending(), 5000);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        clickItem(window, navProfiles);
        QCOMPARE(controller.currentView(), QStringLiteral("profiles"));
        QCOMPARE(controller.mode(), QStringLiteral("Active"));
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        auto *profilesView = findItem(window, QStringLiteral("profilesView"));
        QVERIFY(profilesView != nullptr && profilesView->isVisible());
        auto *globalBanner = findItem(window, QStringLiteral("globalActiveBanner"));
        QVERIFY(globalBanner != nullptr && globalBanner->isVisible());
        maybeSaveScreenshot(window, QStringLiteral("05-dark-profiles-active"));

        clickItem(window, navDevices);
        QCOMPARE(controller.currentView(), QStringLiteral("devices"));
        QCOMPARE(controller.mode(), QStringLiteral("Active"));
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        QVERIFY(globalBanner->isVisible());

        // Switch live to Catppuccin Latte light theme + 15 px font + 880x680 minimum size:
        // verify zero clipping across Devices, DeviceProfiles, Profiles, and Workspace.
        QVERIFY(swapCurrentTheme(stateRoot, lightDir));
        QTRY_COMPARE_WITH_TIMEOUT(window->color(), QColor(QStringLiteral("#eff1f5")), 3000);
        QVERIFY(theme.light());
        QVERIFY(writeTextFile(configRoot + QStringLiteral("/omarchy/shell.toml"),
                              "[font]\nbase-size = 15\n"));
        QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 15, 3000);

        window->resize(window->minimumSize());
        QTRY_VERIFY_WITH_TIMEOUT(window->width() == 880 && window->height() == 680, 2000);
        QCoreApplication::processEvents();
        QTest::qWait(40);

        assertInsideWindow(window, navDevices, "navDevicesButton");
        assertInsideWindow(window, navProfiles, "navProfilesButton");
        assertInsideWindow(window, globalBanner, "globalActiveBanner");
        assertInsideWindow(window, devicesView, "devicesView");
        maybeSaveScreenshot(window, QStringLiteral("06-light-devices-minsize-15px"));

        controller.openDevice(QStringLiteral("dev:0003:1532:022b:788027903903"));
        QCoreApplication::processEvents();
        assertInsideWindow(window, findItem(window, QStringLiteral("deviceProfilesView")),
                           "deviceProfilesView");
        QVERIFY(globalBanner->isVisible());
        maybeSaveScreenshot(window, QStringLiteral("07-light-device-profiles"));

        // Fault badge color on DeviceProfilesView must use theme.orange (NOT theme.green).
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->unplug(QStringLiteral("Tartarus disconnected."));
        QTRY_COMPARE_WITH_TIMEOUT(controller.mode(), QStringLiteral("Fault"), 5000);
        auto *faultStatus = findItem(window, QStringLiteral("deviceProfileStatus-") + trading.id);
        QVERIFY(faultStatus != nullptr && faultStatus->isVisible());
        QCOMPARE(faultStatus->property("text").toString(), QStringLiteral("Fault"));
        QCOMPARE(faultStatus->property("color").value<QColor>(), theme.orange());
        QVERIFY(faultStatus->property("color").value<QColor>() != theme.green());

        // Recover back to Active cleanly.
        port->acquireError.reset();
        server.session().pollReconnect();
        QTRY_COMPARE_WITH_TIMEOUT(controller.mode(), QStringLiteral("Active"), 5000);

        // Live unplugging of the inspected device returns DeviceProfilesView -> DevicesView.
        auto withoutTartarus = makeSampleDevices();
        withoutTartarus.removeIf([](const DiscoveredDevice &d) {
            return d.id == QStringLiteral("dev:0003:1532:022b:788027903903");
        });
        discovery->update(withoutTartarus);
        QTRY_COMPARE_WITH_TIMEOUT(controller.currentView(), QStringLiteral("devices"), 5000);
        QVERIFY(controller.inspectedDeviceId().isEmpty());
        discovery->update(makeSampleDevices());
        QTRY_COMPARE_WITH_TIMEOUT(controller.discoveredDevices().size(), 5, 5000);

        controller.showProfiles();
        QCoreApplication::processEvents();
        assertInsideWindow(window, profilesView, "profilesView");
        maybeSaveScreenshot(window, QStringLiteral("08-light-profiles"));

        controller.openProfile(trading.id);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.currentView() == QStringLiteral("workspace") && !controller.pending(), 5000);
        QCoreApplication::processEvents();
        assertInsideWindow(window, findItem(window, QStringLiteral("keypad")), "keypad");
        assertInsideWindow(window, findItem(window, QStringLiteral("stopButton")), "stopButton");
        maybeSaveScreenshot(window, QStringLiteral("09-light-workspace-minsize-15px"));

        // Deleting an inactive profile (Warcraft) from Workspace while TopstepX is Active
        // must return cleanly to "profiles" rather than stranding on a blank keypad.
        controller.openProfile(warcraft.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.selectedProfileId() == warcraft.id &&
                                     controller.currentView() == QStringLiteral("workspace") &&
                                     !controller.pending(),
                                 5000);
        controller.deleteSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.profiles().size() == 1 && !controller.pending(), 5000);
        QCOMPARE(controller.currentView(), QStringLiteral("profiles"));
        QCOMPARE(controller.mode(), QStringLiteral("Active"));
        QCOMPARE(controller.activeProfileId(), trading.id);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }
};

} // namespace

int main(int argc, char **argv)
{
    QQuickStyle::setStyle(QStringLiteral("Material"));
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    UiNavigationTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "navigation_test.moc"
