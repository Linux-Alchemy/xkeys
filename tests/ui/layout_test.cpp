#include "src/core/profile_store.h"
#include "src/ipc/endpoint.h"
#include "src/service/session.h"
#include "src/ui/controller.h"
#include "src/ui/theme.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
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

class FakeLayoutPort final : public pad::DevicePort
{
  public:
    explicit FakeLayoutPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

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

    void sendUnknownError(const QString &message) { emit decodeError(message); }

    bool acquired = false;
};

class FakeLayoutOutput final : public pad::OutputDevice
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

void maybeSaveScreenshot(QQuickWindow *window, const QString &name)
{
    const QString outDir = qEnvironmentVariable("XKEYS_SCREENSHOT_DIR");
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

class UiLayoutTest : public QObject
{
    Q_OBJECT

  private slots:
    void emptyStateModeHighlightsLabelsThemesAndResize()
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
        Profile profile = makeBlankProfile(QStringLiteral("33333333-3333-4333-8333-333333333333"),
                                           QStringLiteral("TradingDesk"));
        auto &device = profile.devices[0];
        device.thumbLayer = true;
        device.layers[0][QStringLiteral("key01")] = {QStringLiteral("Break even"),
                                                     {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        device.layers[0][QStringLiteral("key02")] = {
            QStringLiteral(
                "Flatten All Open Trading Positions Immediately On All Connected Accounts"),
            {KEY_LEFTSHIFT, KEY_F12}};
        device.layers[0][QStringLiteral("key05")] = {QString(), {KEY_SPACE}};
        device.layers[0][QStringLiteral("thumb")] = {QStringLiteral("Hidden Thumb Label"),
                                                     {KEY_SPACE}};
        device.layers[0][QStringLiteral("dpadUp")] = {QStringLiteral("Zoom In"),
                                                      {KEY_LEFTCTRL, KEY_EQUAL}};
        device.layers[1][QStringLiteral("key01")] = {QStringLiteral("Reverse Position"),
                                                     {KEY_LEFTCTRL, KEY_LEFTALT, KEY_R}};
        QVERIFY(store.save(profile, 0));

        auto portPtr = std::make_unique<FakeLayoutPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeLayoutOutput>();
        auto *out = outPtr.get();
        auto server = std::make_unique<ServiceServer>(socketPath, profilesDir, std::move(portPtr),
                                                      ipc::sameUserPeer, std::move(outPtr));
        QVERIFY2(server->error().isEmpty(), qPrintable(server->error()));

        const QString fakeHyprctl = dir.filePath(QStringLiteral("fake-hyprctl"));
        QVERIFY(writeTextFile(fakeHyprctl,
                              "#!/bin/sh\n"
                              "printf '{\"option\":\"decoration:rounding\",\"int\":0}\\n'\n"));
        QVERIFY(QFile::setPermissions(fakeHyprctl,
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QString hyprEvents = dir.filePath(QStringLiteral("hypr.sock"));
        QLocalServer hyprServer;
        hyprServer.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(hyprServer.listen(hyprEvents));

        Theme theme(stateRoot, configRoot, fakeHyprctl, hyprEvents);
        theme.watch();
        QTRY_VERIFY_WITH_TIMEOUT(hyprServer.hasPendingConnections(), 3000);
        std::unique_ptr<QLocalSocket> hyprPeer(hyprServer.nextPendingConnection());
        QVERIFY(hyprPeer != nullptr);
        QCOMPARE(theme.background(), QColor(QStringLiteral("#121212")));
        QCOMPARE(theme.accent(), QColor(QStringLiteral("#e68e0d")));
        QVERIFY(!theme.light());
        QVERIFY(!theme.usingFallback());

        Controller controller;
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlApplicationEngine::warnings, this,
                [&warnings](const QList<QQmlError> &list) {
                    for (const auto &item : list) {
                        warnings.append(item.toString());
                    }
                });
        engine.setInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&controller)},
            {QStringLiteral("theme"), QVariant::fromValue(&theme)},
        });
        engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        QCOMPARE(window->color(), QColor(QStringLiteral("#121212")));

        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        controller.dismissTitle();

        // 1. Clean initial landing before any profile is selected: Devices view visible, keypad
        // hidden, no redundant banner.
        auto *devicesView = findItem(window, QStringLiteral("devicesView"));
        auto *emptyCard = findItem(window, QStringLiteral("emptyStateCard"));
        auto *keypad = findItem(window, QStringLiteral("keypad"));
        auto *banner = findItem(window, QStringLiteral("activeProfileBanner"));
        QVERIFY(devicesView != nullptr && devicesView->isVisible());
        QVERIFY(emptyCard != nullptr && !emptyCard->isVisible());
        QVERIFY(keypad != nullptr && !keypad->isVisible());
        QVERIFY(banner != nullptr && banner->property("text").toString().isEmpty());
        maybeSaveScreenshot(window, QStringLiteral("01-dark-empty"));

        // 2. Select profile -> read-only preview with keypad visible, no mode button highlighted.
        controller.selectProfile(profile.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);
        QVERIFY(!emptyCard->isVisible());
        QVERIFY(keypad->isVisible());

        auto *activateBtn = findItem(window, QStringLiteral("activateButton"));
        auto *testBtn = findItem(window, QStringLiteral("testButton"));
        auto *editBtn = findItem(window, QStringLiteral("editProfileButton"));
        auto *deactivateBtn = findItem(window, QStringLiteral("deactivateButton"));
        QVERIFY(activateBtn != nullptr && !activateBtn->property("highlighted").toBool());
        QVERIFY(testBtn != nullptr && !testBtn->property("highlighted").toBool());
        QVERIFY(editBtn != nullptr && !editBtn->property("highlighted").toBool());
        QVERIFY(deactivateBtn != nullptr && !deactivateBtn->property("highlighted").toBool());

        // Action labels remain available for tooltips, Edit panel, and Test popup, while the
        // keypad tile itself displays only the key number and saved shortcut.
        auto *key01 = findItem(window, QStringLiteral("pad-key01"));
        auto *key02 = findItem(window, QStringLiteral("pad-key02"));
        auto *key05 = findItem(window, QStringLiteral("pad-key05"));
        QVERIFY(key01 != nullptr);
        QCOMPARE(key01->property("actionLabel").toString(), QStringLiteral("Break even"));
        QCOMPARE(key01->property("savedShortcut").toString(), QStringLiteral("Ctrl+Alt+E"));
        QVERIFY(
            key01->property("tooltipSummary").toString().contains(QStringLiteral("Break even")));
        const auto tileTexts = [](QQuickItem *tile) {
            QStringList texts;
            QList<QQuickItem *> pending{tile};
            while (!pending.isEmpty()) {
                QQuickItem *item = pending.takeLast();
                if (item->isVisible() && item->metaObject()->indexOfProperty("text") >= 0 &&
                    item != tile) {
                    const QString value = item->property("text").toString();
                    if (!value.isEmpty()) {
                        texts.append(value);
                    }
                }
                pending.append(item->childItems());
            }
            return texts;
        };
        const QStringList key01Texts = tileTexts(key01);
        QVERIFY(key01Texts.contains(QStringLiteral("Ctrl+Alt+E")));
        QVERIFY(!key01Texts.contains(QStringLiteral("Break even")));
        QVERIFY(key02 != nullptr);
        QCOMPARE(key02->property("actionLabel").toString(),
                 QStringLiteral("Flatten All Open Trading Positions Immediately On All Connected "
                                "Accounts"));
        QVERIFY(key05 != nullptr);
        QCOMPARE(key05->property("actionLabel").toString(), QString());
        QCOMPARE(key05->property("savedShortcut").toString(), QStringLiteral("Space"));

        // 3. Enter Edit mode -> Edit button highlighted, others unhighlighted, selection distinct.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        QVERIFY(editBtn->property("highlighted").toBool());
        QVERIFY(!activateBtn->property("highlighted").toBool());
        QVERIFY(!testBtn->property("highlighted").toBool());
        QVERIFY(!deactivateBtn->property("highlighted").toBool());

        // Keyboard focus ring remains distinct from accent fill on highlighted buttons.
        auto *layerOneBtn = findItem(window, QStringLiteral("editLayerOneButton"));
        QVERIFY(layerOneBtn != nullptr && layerOneBtn->property("highlighted").toBool());
        layerOneBtn->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(layerOneBtn->hasActiveFocus());
        auto *layerOneBg = layerOneBtn->property("background").value<QQuickItem *>();
        QVERIFY(layerOneBg != nullptr);
        QObject *layerOneBorder = layerOneBg->property("border").value<QObject *>();
        QVERIFY(layerOneBorder != nullptr);
        QCOMPARE(layerOneBorder->property("color").value<QColor>(), theme.foreground());
        QVERIFY(layerOneBorder->property("color").value<QColor>() != theme.accent());

        // Dedicated thumb layer control suppresses any stale stored action label.
        controller.selectControl(QStringLiteral("thumb"));
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("thumb"), 5000);
        QVERIFY(controller.actionLabel().isEmpty());
        QVERIFY(controller.draftActionLabel().isEmpty());

        controller.selectControl(QStringLiteral("key01"));
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key01"), 5000);
        QCOMPARE(controller.actionLabel(), QStringLiteral("Break even"));
        QVERIFY(key01->property("isSelected").toBool());
        QVERIFY(!key01->property("isHeld").toBool());
        maybeSaveScreenshot(window, QStringLiteral("02-dark-edit"));

        // Layer 2 switch updates action label cleanly.
        controller.setEditLayer(2);
        QTRY_COMPARE_WITH_TIMEOUT(controller.editLayer(), 2, 5000);
        QCOMPARE(key01->property("actionLabel").toString(), QStringLiteral("Reverse Position"));
        QCOMPARE(key01->property("savedShortcut").toString(), QStringLiteral("Ctrl+Alt+R"));
        controller.setEditLayer(1);
        QTRY_COMPARE_WITH_TIMEOUT(controller.editLayer(), 1, 5000);

        // 4. Enter Test mode -> Test button highlighted, physical hold fills tile distinctly,
        // TestPopup displays actionLabel and shortcut, Blank shows Blank, and unknown events
        // surface as errors without inventing controls.
        controller.enterTestSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Test") && !controller.pending(), 5000);
        QVERIFY(testBtn->property("highlighted").toBool());
        QVERIFY(!activateBtn->property("highlighted").toBool());
        QVERIFY(!editBtn->property("highlighted").toBool());
        QVERIFY(!deactivateBtn->property("highlighted").toBool());

        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QTRY_VERIFY_WITH_TIMEOUT(key01->property("isHeld").toBool(), 5000);
        auto *resolvedAction = findItem(window, QStringLiteral("resolvedActionLabel"));
        auto *resolvedBinding = findItem(window, QStringLiteral("resolvedBinding"));
        QVERIFY(resolvedAction != nullptr && resolvedAction->isVisible());
        QCOMPARE(resolvedAction->property("text").toString(), QStringLiteral("Break even"));
        QVERIFY(resolvedBinding != nullptr);
        QCOMPARE(resolvedBinding->property("text").toString(), QStringLiteral("Ctrl+Alt+E"));
        maybeSaveScreenshot(window, QStringLiteral("03-dark-test-held"));

        port->send(QStringLiteral("key01"), ControlEventType::Release);
        QTRY_VERIFY_WITH_TIMEOUT(!key01->property("isHeld").toBool(), 5000);

        // Blank physical press lights up tile and shows Blank with no action label.
        auto *key03 = findItem(window, QStringLiteral("pad-key03"));
        QVERIFY(key03 != nullptr);
        port->send(QStringLiteral("key03"), ControlEventType::Press);
        QTRY_VERIFY_WITH_TIMEOUT(key03->property("isHeld").toBool(), 5000);
        QCOMPARE(resolvedBinding->property("text").toString(), QStringLiteral("Blank"));
        QVERIFY(!resolvedAction->isVisible());
        port->send(QStringLiteral("key03"), ControlEventType::Release);
        QTRY_VERIFY_WITH_TIMEOUT(!key03->property("isHeld").toBool(), 5000);

        // Unknown hardware event surfaces an error rather than inventing a control.
        const QString lastSelected = controller.selectedControl();
        port->sendUnknownError(QStringLiteral("Unmapped event code 255 on interface 0."));
        auto *errorMessage = findItem(window, QStringLiteral("errorMessage"));
        QTRY_VERIFY_WITH_TIMEOUT(
            errorMessage != nullptr && errorMessage->isVisible() &&
                errorMessage->property("text").toString().contains(QStringLiteral("Unmapped")),
            5000);
        QCOMPARE(controller.selectedControl(), lastSelected);

        // 5. Enter Active mode -> Activate highlighted; live theme reload dark -> light updates
        // window color while leaving Active session, port grab, and virtual keyboard untouched!
        controller.activateSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Active") && !controller.pending(), 5000);
        QVERIFY(activateBtn->property("highlighted").toBool());
        QVERIFY(!testBtn->property("highlighted").toBool());
        QVERIFY(!editBtn->property("highlighted").toBool());
        QVERIFY(!deactivateBtn->property("highlighted").toBool());
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        maybeSaveScreenshot(window, QStringLiteral("04-dark-active"));

        QVERIFY(swapCurrentTheme(stateRoot, lightDir));
        QTRY_COMPARE_WITH_TIMEOUT(window->color(), QColor(QStringLiteral("#eff1f5")), 3000);
        QVERIFY(theme.light());
        QCOMPARE(controller.mode(), QStringLiteral("Active"));
        QCOMPARE(controller.activeProfileId(), profile.id);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        maybeSaveScreenshot(window, QStringLiteral("05-light-active"));

        // Capture Light theme in Edit mode too so contrasting themes can be visually checked.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        controller.selectControl(QStringLiteral("key02"));
        QTRY_COMPARE_WITH_TIMEOUT(controller.selectedControl(), QStringLiteral("key02"), 5000);
        maybeSaveScreenshot(window, QStringLiteral("06-light-edit"));

        // Exercise non-zero Hyprland rounding (10 px) + themed modal dialog open/close.
        QVERIFY(writeTextFile(fakeHyprctl,
                              "#!/bin/sh\n"
                              "printf '{\"option\":\"decoration:rounding\",\"int\":10}\\n'\n"));
        hyprPeer->write("configreloaded>>\n");
        hyprPeer->flush();
        QTRY_COMPARE_WITH_TIMEOUT(theme.radius(), 10, 3000);

        auto *newDialog = window->findChild<QObject *>(QStringLiteral("newProfileDialog"));
        QVERIFY(newDialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(newDialog, "open"));
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);
        maybeSaveScreenshot(window, QStringLiteral("06b-light-dialog-rounded"));
        QVERIFY(QMetaObject::invokeMethod(newDialog, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(!newDialog->property("visible").toBool(), 2000);

        // 6. Test larger Omarchy shell font size + minimum window size (880x680) without clipping.
        QVERIFY(writeTextFile(configRoot + QStringLiteral("/omarchy/shell.toml"),
                              "[font]\nbase-size = 15\n"));
        QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 15, 3000);

        window->resize(window->minimumSize());
        QTRY_VERIFY_WITH_TIMEOUT(window->width() == 880 && window->height() == 680, 2000);
        QCoreApplication::processEvents();
        QTest::qWait(40);

        for (const auto *name :
             {"profileSelector", "activateButton", "testButton", "editProfileButton",
              "deactivateButton", "stopButton", "keypad", "pad-key01", "pad-key19", "pad-thumb",
              "pad-paddle", "pad-dpadUp", "pad-dpadDown", "pad-dpadLeft", "pad-dpadRight",
              "pad-wheelUp", "pad-wheelClick", "pad-wheelDown", "bindingEditor"}) {
            assertInsideWindow(window, findItem(window, QString::fromLatin1(name)), name);
        }
        maybeSaveScreenshot(window, QStringLiteral("07-light-edit-minsize-15px"));

        // 7. Unexpected service loss -> deduplicated disconnected state (single disconnected card,
        // empty banner, and generic disconnect error suppressed from the bottom error line).
        server.reset();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.connected(), 5000);
        auto *disconnectedCard = findItem(window, QStringLiteral("disconnectedCard"));
        QVERIFY(disconnectedCard != nullptr && disconnectedCard->isVisible());
        QVERIFY(!keypad->isVisible());
        QVERIFY(banner->property("text").toString().isEmpty());
        QCOMPARE(controller.errorText(), QStringLiteral("The service disconnected."));
        QVERIFY(controller.visibleErrorText().isEmpty());
        QVERIFY(errorMessage != nullptr && !errorMessage->isVisible());
        maybeSaveScreenshot(window, QStringLiteral("08-light-disconnected"));

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }
};

} // namespace

int main(int argc, char **argv)
{
    QQuickStyle::setStyle(QStringLiteral("Material"));
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    UiLayoutTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "layout_test.moc"
