#include "src/core/profile_store.h"
#include "src/core/remapper.h"
#include "src/ipc/endpoint.h"
#include "src/linux/device_discovery.h"
#include "src/service/session.h"
#include "src/ui/capture_backend.h"
#include "src/ui/controller.h"
#include "src/ui/hyprland_context.h"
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
#include <QTimer>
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

const QString kTartarusId = QStringLiteral("dev:0003:1532:022b:788027903903");
const QString kBasiliskId = QStringLiteral("dev:0003:1532:0085:ba111a401087");
const QString kKeychronId = QStringLiteral("dev:0003:3434:d030:8153578caf2e");
const QString kSideButton1 = QStringLiteral("ev:mouse:key:275");
const QString kSideButton2 = QStringLiteral("ev:mouse:key:276");
const QString kKeyboardId = QStringLiteral("synthetic-kb");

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

class FakeMultiPort final : public pad::DevicePort
{
  public:
    explicit FakeMultiPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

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

class FakeMultiOutput final : public pad::OutputDevice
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

class FakeMultiDiscovery final : public pad::DeviceDiscovery
{
  public:
    explicit FakeMultiDiscovery(QObject *parent = nullptr) : pad::DeviceDiscovery(parent) {}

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

class FakeMultiCapture final : public CaptureBackend
{
  public:
    bool available() const override { return true; }
    QString unavailableReason() const override { return {}; }
    Result<QList<KeyboardSelection>> keyboards() override
    {
        return Result<QList<KeyboardSelection>>::success({KeyboardSelection{
            .id = kKeyboardId,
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
        QTimer::singleShot(0, this, [this] {
            if (running) {
                emit ready();
            }
        });
    }
    void cancel() override
    {
        running = false;
        QTimer::singleShot(0, this, [this] { emit cancelled(QStringLiteral("Cancelled.")); });
    }
    void finish(const QList<int> &codes)
    {
        QVERIFY(running);
        running = false;
        emit completed(codes);
    }

    bool running = false;
};

class FakeMultiContext final : public ShortcutContext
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

QList<DiscoveredDevice> makeDevices()
{
    return {
        DiscoveredDevice{
            kTartarusId,
            QStringLiteral("razer-tartarus-v2"),
            QStringLiteral("Razer Tartarus V2"),
            0x1532,
            0x022b,
            DeviceTransport::Usb,
            DeviceClass::Keypad,
            AccessState::Ready,
            3,
        },
        DiscoveredDevice{
            kBasiliskId,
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
            kKeychronId,
            QString{},
            QStringLiteral("Keychron Q1 Max"),
            0x3434,
            0xd030,
            DeviceTransport::WirelessReceiver,
            DeviceClass::Keyboard,
            AccessState::Ready,
            4,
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
    QVERIFY2(item->width() >= 20.0 && item->height() >= 20.0,
             qPrintable(QStringLiteral("%1 size=%2x%3")
                            .arg(QString::fromLatin1(label))
                            .arg(item->width())
                            .arg(item->height())));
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
            const QString text = item->property("text").toString();
            if (!text.isEmpty()) {
                QVERIFY2(format.toInt() == static_cast<int>(Qt::PlainText),
                         qPrintable(QStringLiteral("Non-PlainText item: %1 [%2] (%3)")
                                        .arg(item->objectName(),
                                             QString::fromLatin1(item->metaObject()->className()),
                                             text)));
            }
        }
        pending.append(item->childItems());
    }
}

void assertButtonContentInsideBackground(QQuickItem *button, const char *label)
{
    QVERIFY2(button != nullptr && button->isVisible(), label);
    auto *background = button->property("background").value<QQuickItem *>();
    auto *content = button->property("contentItem").value<QQuickItem *>();
    QVERIFY2(background != nullptr && content != nullptr, label);
    const QRectF bgRect(background->mapToScene(QPointF(0, 0)),
                        QSizeF(background->width(), background->height()));
    const QRectF contentRect(content->mapToScene(QPointF(0, 0)),
                             QSizeF(content->width(), content->height()));
    QVERIFY2(contentRect.top() >= bgRect.top() + 5.0,
             qPrintable(QStringLiteral("%1 top clipped: content=%2 bg=%3")
                            .arg(QString::fromLatin1(label))
                            .arg(contentRect.top())
                            .arg(bgRect.top())));
    QVERIFY2(contentRect.bottom() <= bgRect.bottom() - 5.0,
             qPrintable(QStringLiteral("%1 bottom clipped: content=%2 bg=%3")
                            .arg(QString::fromLatin1(label))
                            .arg(contentRect.bottom())
                            .arg(bgRect.bottom())));
    QVERIFY2(contentRect.left() >= bgRect.left() + 5.0 &&
                 contentRect.right() <= bgRect.right() - 5.0,
             qPrintable(QStringLiteral("%1 horizontal clipped: content=[%2,%3] bg=[%4,%5]")
                            .arg(QString::fromLatin1(label))
                            .arg(contentRect.left())
                            .arg(contentRect.right())
                            .arg(bgRect.left())
                            .arg(bgRect.right())));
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

class MultiDeviceUiTest final : public QObject
{
    Q_OBJECT

  private slots:
    void fullMultiDeviceWorkspaceDialogGenericControlsAndThemes()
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

        auto portPtr = std::make_unique<FakeMultiPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeMultiOutput>();
        auto discoveryPtr = std::make_unique<FakeMultiDiscovery>();
        auto *discovery = discoveryPtr.get();
        discovery->devices = makeDevices();

        auto session =
            std::make_unique<LiveSession>(profilesDir, std::move(portPtr), std::move(outPtr),
                                          nullptr, QString{}, std::move(discoveryPtr));
        ServiceServer server(socketPath, std::move(session), ipc::sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        Theme theme(stateRoot, configRoot);
        theme.watch();
        QCOMPARE(theme.background(), QColor(QStringLiteral("#121212")));

        auto capturePtr = std::make_unique<FakeMultiCapture>();
        auto *capture = capturePtr.get();
        Controller controller(std::move(capturePtr), std::make_unique<FakeMultiContext>());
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
        controller.setWindowActive(true);

        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        controller.dismissTitle();
        QCOMPARE(controller.currentView(), QStringLiteral("devices"));
        QCOMPARE(controller.discoveredDevices().size(), 3);

        // 1. Create a 1-device Tartarus profile via NewProfileDialog -> deviceTabBar MUST be
        // hidden and Keypad visible.
        controller.showProfiles();
        clickItem(window, findItem(window, QStringLiteral("profilesNewProfileButton")));
        auto *newDialog = window->findChild<QObject *>(QStringLiteral("newProfileDialog"));
        QVERIFY(newDialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);

        auto *nameInput = findItem(window, QStringLiteral("newProfileNameInput"));
        auto *tartarusCheck =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + kTartarusId);
        auto *basiliskCheck =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + kBasiliskId);
        auto *confirmCreate = findItem(window, QStringLiteral("confirmCreateProfileButton"));
        QVERIFY(nameInput != nullptr && tartarusCheck != nullptr && basiliskCheck != nullptr &&
                confirmCreate != nullptr);
        QVERIFY(!tartarusCheck->property("checked").toBool());
        QVERIFY(!basiliskCheck->property("checked").toBool());
        QVERIFY(!confirmCreate->isEnabled());

        nameInput->setProperty("text", QStringLiteral("TopstepX"));
        QVERIFY(!confirmCreate->isEnabled());
        clickItem(window, tartarusCheck);
        QTRY_VERIFY(tartarusCheck->property("checked").toBool() && confirmCreate->isEnabled());
        assertButtonContentInsideBackground(tartarusCheck, "newProfileDeviceCheck-tartarus");
        assertButtonContentInsideBackground(basiliskCheck, "newProfileDeviceCheck-basilisk");
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("01-dark-new-profile-dialog"));

        clickItem(window, confirmCreate);
        QTRY_VERIFY_WITH_TIMEOUT(controller.currentView() == QStringLiteral("workspace") &&
                                     controller.selectedProfileName() ==
                                         QStringLiteral("TopstepX") &&
                                     !controller.pending(),
                                 5000);
        const QString singleProfileId = controller.selectedProfileId();
        auto *deviceTabBar = findItem(window, QStringLiteral("deviceTabBar"));
        auto *keypad = findItem(window, QStringLiteral("keypad"));
        auto *genericList = findItem(window, QStringLiteral("genericControlList"));
        QVERIFY(deviceTabBar != nullptr && !deviceTabBar->isVisible());
        QVERIFY(keypad != nullptr && keypad->isVisible());
        QVERIFY(genericList != nullptr && !genericList->isVisible());
        QCOMPARE(controller.selectedProfileDevices().size(), 1);
        QCOMPARE(controller.activeDeviceTabId(), kTartarusId);
        QVERIFY(!controller.selectedDeviceIsGeneric());
        QVERIFY(controller.selectedDeviceSupportsThumbLayer());
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("02-dark-single-device-tabless"));

        // 2. Create a 2-device profile (Tartarus V2 + Basilisk V2) via NewProfileDialog ->
        // deviceTabBar visible with both tabs, Keypad shown on Tartarus, GenericControlList shown
        // on Basilisk, thumbLayer toggle hidden on Basilisk.
        clickItem(window, findItem(window, QStringLiteral("newProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);
        QVERIFY(!tartarusCheck->property("checked").toBool());
        QVERIFY(!basiliskCheck->property("checked").toBool());
        nameInput->setProperty("text", QStringLiteral("Warcraft"));
        clickItem(window, tartarusCheck);
        clickItem(window, basiliskCheck);
        QTRY_VERIFY(tartarusCheck->property("checked").toBool() &&
                    basiliskCheck->property("checked").toBool());
        clickItem(window, confirmCreate);
        QTRY_VERIFY_WITH_TIMEOUT(controller.selectedProfileName() == QStringLiteral("Warcraft") &&
                                     !controller.pending(),
                                 5000);
        const QString multiProfileId = controller.selectedProfileId();
        QCOMPARE(controller.selectedProfileDevices().size(), 2);
        QTRY_VERIFY(deviceTabBar->isVisible());
        QCOMPARE(controller.activeDeviceTabId(), kTartarusId);
        QVERIFY(keypad->isVisible());
        QVERIFY(!genericList->isVisible());

        auto *tartarusTab = findItem(window, QStringLiteral("deviceTab-") + kTartarusId);
        auto *basiliskTab = findItem(window, QStringLiteral("deviceTab-") + kBasiliskId);
        QVERIFY(tartarusTab != nullptr && tartarusTab->isVisible());
        QVERIFY(basiliskTab != nullptr && basiliskTab->isVisible());

        // Enter Edit mode and verify Tartarus tab shows thumbLayerCheckbox, then save a Tartarus
        // Layer 1 binding on key01 so we can prove Basilisk edits never alter Tartarus.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        auto *thumbCheckbox = findItem(window, QStringLiteral("thumbLayerCheckbox"));
        QVERIFY(thumbCheckbox != nullptr && thumbCheckbox->isVisible());
        controller.setRecordingKeyboard(kKeyboardId);
        QTRY_COMPARE(controller.recordingKeyboardId(), kKeyboardId);

        controller.selectControl(QStringLiteral("key01"));
        controller.recordAgain();
        QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"), 5000);
        capture->finish({KEY_1});
        QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
        controller.setDraftActionLabel(QStringLiteral("Builder"));
        controller.saveDraft();
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.pending() && controller.recordingState() == QStringLiteral("Idle"), 5000);
        QCOMPARE(controller.bindingLabel(), QStringLiteral("1"));
        controller.setEditLayer(2);
        QCOMPARE(controller.editLayer(), 2);
        maybeSaveScreenshot(window, QStringLiteral("03-dark-two-device-tartarus-tab"));

        // Switch to Basilisk tab -> GenericControlList shown, Keypad & thumbLayerCheckbox hidden,
        // editLayer resets independently to 1, and physical Tartarus presses do NOT clobber
        // Basilisk's control selection!
        basiliskTab = findItem(window, QStringLiteral("deviceTab-") + kBasiliskId);
        QVERIFY(basiliskTab != nullptr);
        clickItem(window, basiliskTab);
        QCOMPARE(controller.activeDeviceTabId(), kBasiliskId);
        QCOMPARE(controller.editLayer(), 1);
        QVERIFY(controller.selectedDeviceIsGeneric());
        QVERIFY(!controller.selectedDeviceSupportsThumbLayer());
        QVERIFY(genericList->isVisible());
        QVERIFY(!keypad->isVisible());
        QVERIFY(!thumbCheckbox->isVisible());

        // 3. Per-device generic control validation, adding ev:mouse:key:275, recording & saving
        // Ctrl+Shift+B + "Interrupt" persists cleanly into Basilisk's DeviceEntry WITHOUT altering
        // Tartarus!
        QVERIFY(!controller.isValidGenericControlToken(QStringLiteral("bad-token")));
        QVERIFY(controller.isValidGenericControlToken(kSideButton1));
        QCOMPARE(controller.friendlyControlName(kSideButton1), QStringLiteral("Side Button 1"));
        QCOMPARE(controller.friendlyControlName(QStringLiteral("ev:mouse:rel_pos:8")),
                 QStringLiteral("Scroll Up"));

        auto *tokenInput = findItem(window, QStringLiteral("genericTokenInput"));
        auto *addControlBtn = findItem(window, QStringLiteral("addGenericControlButton"));
        auto *tokenError = findItem(window, QStringLiteral("genericTokenError"));
        QVERIFY(tokenInput != nullptr && addControlBtn != nullptr && tokenError != nullptr);
        tokenInput->setProperty("text", QStringLiteral("not:valid"));
        QTRY_VERIFY(tokenError->isVisible());
        QVERIFY(!addControlBtn->isEnabled());

        tokenInput->setProperty("text", kSideButton1);
        QTRY_VERIFY(!tokenError->isVisible() && addControlBtn->isEnabled());
        clickItem(window, addControlBtn);
        QCOMPARE(controller.selectedControl(), kSideButton1);
        QCOMPARE(controller.bindingLabel(), QStringLiteral("Blank"));
        // Pending newly added generic control immediately appears in GenericControlList.
        auto *sideRow = findItem(window, QStringLiteral("genericControlRow-") + kSideButton1);
        QVERIFY(sideRow != nullptr && sideRow->isVisible());
        assertButtonContentInsideBackground(sideRow, "genericControlRow-sideButton1");

        // Physical Tartarus press while Basilisk tab is active must NOT clobber Basilisk selection.
        port->send(QStringLiteral("key05"), ControlEventType::Press);
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QCOMPARE(controller.selectedControl(), kSideButton1);

        controller.recordAgain();
        QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"), 5000);
        capture->finish({KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_B});
        QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
        controller.setDraftActionLabel(QStringLiteral("Interrupt"));
        controller.saveDraft();
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.pending() && controller.recordingState() == QStringLiteral("Idle"), 5000);
        QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+Shift+B"));
        QCOMPARE(controller.actionLabel(), QStringLiteral("Interrupt"));
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("04-dark-two-device-basilisk-generic"));

        // Verify persisted Schema v3 profile on disk: Basilisk has ev:mouse:key:275 -> Ctrl+Shift+B
        // ("Interrupt") on Layer 1, and Tartarus still has key01 -> 1 ("Builder") untouched!
        ProfileStore store(profilesDir);
        const auto savedMulti = store.load(multiProfileId);
        QVERIFY(savedMulti);
        const auto *savedTartarus = savedMulti.value().findDevice(kTartarusId);
        const auto *savedBasilisk = savedMulti.value().findDevice(kBasiliskId);
        QVERIFY(savedTartarus != nullptr && savedBasilisk != nullptr);
        QCOMPARE(savedTartarus->layers[0].value(QStringLiteral("key01")),
                 (Binding{QStringLiteral("Builder"), {KEY_1}}));
        QVERIFY(!savedTartarus->layers[0].contains(kSideButton1));
        QCOMPARE(savedBasilisk->layers[0].value(kSideButton1),
                 (Binding{QStringLiteral("Interrupt"), {KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_B}}));
        QVERIFY(savedBasilisk->layers[1].isEmpty());

        // Also record a Layer 2 binding on Basilisk to prove per-device Layer 2 works, then clear
        // it and verify clearing removes the sparse generic entry cleanly.
        controller.setEditLayer(2);
        QCOMPARE(controller.editLayer(), 2);
        QVERIFY(controller.genericControls().isEmpty());
        controller.beginEdit(kSideButton2, 2);
        controller.recordAgain();
        QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"), 5000);
        capture->finish({KEY_F5});
        QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
        controller.saveDraft();
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.pending() && controller.recordingState() == QStringLiteral("Idle"), 5000);
        {
            const auto withLayer2 = store.load(multiProfileId);
            QVERIFY(withLayer2);
            QVERIFY(withLayer2.value().findDevice(kBasiliskId)->layers[1].contains(kSideButton2));
        }
        controller.clearBinding();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.pending(), 5000);
        QVERIFY(controller.selectedControl().isEmpty());
        QVERIFY(controller.genericControls().isEmpty());
        {
            const auto afterClear = store.load(multiProfileId);
            QVERIFY(afterClear);
            QVERIFY(!afterClear.value().findDevice(kBasiliskId)->layers[1].contains(kSideButton2));
            QVERIFY(afterClear.value().findDevice(kBasiliskId)->layers[0].contains(kSideButton1));
        }
        controller.setEditLayer(1);

        // 5. Offline device badge shown when Basilisk is unplugged while profile stays open.
        auto withoutBasilisk = makeDevices();
        withoutBasilisk.removeIf([](const DiscoveredDevice &dev) { return dev.id == kBasiliskId; });
        discovery->update(withoutBasilisk);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.selectedDeviceConnected(), 5000);
        auto *basiliskOfflinePill =
            findItem(window, QStringLiteral("deviceTabOffline-") + kBasiliskId);
        auto *genericBadge = findItem(window, QStringLiteral("genericDeviceStatusBadge"));
        QVERIFY(basiliskOfflinePill != nullptr && basiliskOfflinePill->isVisible());
        QVERIFY(genericBadge != nullptr && genericBadge->isVisible());
        maybeSaveScreenshot(window, QStringLiteral("06-dark-offline-device-tab"));

        // Reconnect Basilisk cleanly.
        discovery->update(makeDevices());
        QTRY_VERIFY_WITH_TIMEOUT(controller.selectedDeviceConnected(), 5000);
        basiliskOfflinePill = findItem(window, QStringLiteral("deviceTabOffline-") + kBasiliskId);
        QVERIFY(basiliskOfflinePill != nullptr && !basiliskOfflinePill->isVisible());

        // 4. Edit-mode device expansion & removal:
        // First test ManageDevicesDialog on the 1-device profile (TopstepX):
        controller.openProfile(singleProfileId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileId() == singleProfileId && !controller.pending(), 5000);
        QVERIFY(!deviceTabBar->isVisible());
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);

        // Attempting to remove the last remaining device fails closed with an error.
        controller.removeDeviceFromEditDraft(kTartarusId);
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(controller.selectedProfileDevices().size(), 1);

        // Open ManageDevicesDialog, verify last-remaining device cannot be unchecked, check
        // Basilisk V2, and save -> deviceTabBar appears!
        auto *manageBtn = findItem(window, QStringLiteral("manageDevicesButton"));
        QVERIFY(manageBtn != nullptr && manageBtn->isVisible() && manageBtn->isEnabled());
        clickItem(window, manageBtn);
        auto *manageDialog = window->findChild<QObject *>(QStringLiteral("manageDevicesDialog"));
        QVERIFY(manageDialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(manageDialog->property("visible").toBool(), 2000);

        auto *manageTartarus = findItem(window, QStringLiteral("manageDeviceCheck-") + kTartarusId);
        auto *manageBasilisk = findItem(window, QStringLiteral("manageDeviceCheck-") + kBasiliskId);
        auto *confirmManage = findItem(window, QStringLiteral("confirmManageDevicesButton"));
        QVERIFY(manageTartarus != nullptr && manageBasilisk != nullptr && confirmManage != nullptr);
        QVERIFY(manageTartarus->property("checked").toBool());
        QVERIFY(!manageTartarus->isEnabled()); // Cannot uncheck last remaining device.
        QVERIFY(!manageBasilisk->property("checked").toBool());
        clickItem(window, manageBasilisk);
        QTRY_VERIFY(manageBasilisk->property("checked").toBool() && manageTartarus->isEnabled());
        assertButtonContentInsideBackground(manageTartarus, "manageDeviceCheck-tartarus");
        assertButtonContentInsideBackground(manageBasilisk, "manageDeviceCheck-basilisk");
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("05-dark-manage-devices-dialog"));

        clickItem(window, confirmManage);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileDevices().size() == 2 && !controller.pending(), 5000);
        QVERIFY(deviceTabBar->isVisible());

        // Switch to Basilisk tab, select a control, then remove Basilisk via
        // removeDeviceFromEditDraft -> cleanly switches back to Tartarus, clears selectedControl,
        // and hides deviceTabBar!
        controller.setActiveDeviceTab(kBasiliskId);
        QCOMPARE(controller.activeDeviceTabId(), kBasiliskId);
        controller.beginEdit(kSideButton1, 1);
        QCOMPARE(controller.selectedControl(), kSideButton1);

        controller.removeDeviceFromEditDraft(kBasiliskId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileDevices().size() == 1 && !controller.pending(), 5000);
        QCOMPARE(controller.activeDeviceTabId(), kTartarusId);
        QVERIFY(controller.selectedControl().isEmpty());
        QVERIFY(!deviceTabBar->isVisible());
        QVERIFY(keypad->isVisible());

        // Also test direct addDeviceToEditDraft expands to 2 devices cleanly.
        controller.addDeviceToEditDraft(kKeychronId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileDevices().size() == 2 && !controller.pending(), 5000);
        QVERIFY(deviceTabBar->isVisible());
        controller.removeDeviceFromEditDraft(kKeychronId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileDevices().size() == 1 && !controller.pending(), 5000);
        QVERIFY(!deviceTabBar->isVisible());

        // 6. Switch live to Catppuccin Latte light theme + 15 px font + 880x680 minimum size:
        // verify zero clipping on both 1-device and 2-device generic views with PlainText
        // everywhere.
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

        assertInsideWindow(window, keypad, "light-single-keypad");
        assertInsideWindow(window, findItem(window, QStringLiteral("bindingEditor")),
                           "light-single-bindingEditor");
        assertInsideWindow(window, manageBtn, "light-single-manageDevicesButton");
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("08-light-single-device-minsize-15px"));

        // Open 2-device Warcraft profile in light theme, enter Edit, switch to Basilisk tab.
        controller.openProfile(multiProfileId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileId() == multiProfileId && !controller.pending(), 5000);
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        controller.setActiveDeviceTab(kBasiliskId);
        QCoreApplication::processEvents();
        QTest::qWait(40);

        assertInsideWindow(window, deviceTabBar, "light-multi-deviceTabBar");
        assertInsideWindow(window, genericList, "light-multi-genericControlList");
        assertInsideWindow(window, findItem(window, QStringLiteral("bindingEditor")),
                           "light-multi-bindingEditor");
        assertInsideWindow(window, findItem(window, QStringLiteral("addGenericControlSection")),
                           "light-multi-addGenericControlSection");
        assertAllVisibleTextPlain(window);
        maybeSaveScreenshot(window, QStringLiteral("07-light-two-device-basilisk-minsize-15px"));

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }

    void auditRegressionCoverage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const QString stateRoot = dir.filePath(QStringLiteral("state"));
        const QString configRoot = dir.filePath(QStringLiteral("config"));
        const QString darkDir = dir.filePath(QStringLiteral("themes/matte-black"));

        QVERIFY(writeTextFile(darkDir + QStringLiteral("/colors.toml"), kMatteBlackColors));
        QVERIFY(swapCurrentTheme(stateRoot, darkDir));

        auto portPtr = std::make_unique<FakeMultiPort>();
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeMultiOutput>();
        auto discoveryPtr = std::make_unique<FakeMultiDiscovery>();
        auto *discovery = discoveryPtr.get();
        discovery->devices = makeDevices();

        auto session =
            std::make_unique<LiveSession>(profilesDir, std::move(portPtr), std::move(outPtr),
                                          nullptr, QString{}, std::move(discoveryPtr));
        ServiceServer server(socketPath, std::move(session), ipc::sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        Theme theme(stateRoot, configRoot);
        theme.watch();

        auto capturePtr = std::make_unique<FakeMultiCapture>();
        auto *capture = capturePtr.get();
        Controller controller(std::move(capturePtr), std::make_unique<FakeMultiContext>());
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
        controller.setWindowActive(true);

        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        controller.dismissTitle();
        controller.showProfiles();

        // A. NewProfileDialog: toggle + cancel + reopen preserves declarative .checked binding;
        //    0-device submit disabled; hot-unplug prunes checked device; 8-device cap enforced;
        //    untrimmed name trims and succeeds.
        auto *newDialog = window->findChild<QObject *>(QStringLiteral("newProfileDialog"));
        QVERIFY(newDialog != nullptr);
        clickItem(window, findItem(window, QStringLiteral("profilesNewProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);

        auto *tartarusCheck =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + kTartarusId);
        auto *basiliskCheck =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + kBasiliskId);
        auto *nameInput = findItem(window, QStringLiteral("newProfileNameInput"));
        auto *confirmCreate = findItem(window, QStringLiteral("confirmCreateProfileButton"));
        QVERIFY(tartarusCheck != nullptr && basiliskCheck != nullptr && nameInput != nullptr &&
                confirmCreate != nullptr);

        // Toggle Basilisk ON, cancel, reopen -> neither device is auto-selected!
        clickItem(window, basiliskCheck);
        QTRY_VERIFY(basiliskCheck->property("checked").toBool());
        clickItem(window, findItem(window, QStringLiteral("cancelCreateProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!newDialog->property("visible").toBool(), 2000);

        clickItem(window, findItem(window, QStringLiteral("profilesNewProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);
        tartarusCheck = findItem(window, QStringLiteral("newProfileDeviceCheck-") + kTartarusId);
        basiliskCheck = findItem(window, QStringLiteral("newProfileDeviceCheck-") + kBasiliskId);
        QVERIFY(tartarusCheck != nullptr && !tartarusCheck->property("checked").toBool());
        QVERIFY(basiliskCheck != nullptr && !basiliskCheck->property("checked").toBool());

        // 0-device submit disabled even with a valid name.
        nameInput->setProperty("text", QStringLiteral("  Trimmed Multi  "));
        QVERIFY(!confirmCreate->isEnabled());

        // Check Basilisk, then hot-unplug Basilisk while dialog is open -> pruned cleanly!
        clickItem(window, basiliskCheck);
        QTRY_VERIFY(basiliskCheck->property("checked").toBool() && confirmCreate->isEnabled());
        auto withoutBasilisk = makeDevices();
        withoutBasilisk.removeIf([](const DiscoveredDevice &d) { return d.id == kBasiliskId; });
        discovery->update(withoutBasilisk);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.discoveredDevices().size() == 2 && !confirmCreate->isEnabled(), 5000);

        // 8-device cap enforced with 9 discovered devices.
        QList<DiscoveredDevice> nineDevices = makeDevices();
        for (int i = 0; i < 6; ++i) {
            nineDevices.append(DiscoveredDevice{
                QStringLiteral("dev:0003:1234:000%1:00000000000%1").arg(i + 1),
                QString{},
                QStringLiteral("Extra Device %1").arg(i + 1),
                0x1234,
                static_cast<quint16>(i + 1),
                DeviceTransport::Usb,
                DeviceClass::Mouse,
                AccessState::Ready,
                1,
            });
        }
        discovery->update(nineDevices);
        QTRY_COMPARE_WITH_TIMEOUT(controller.discoveredDevices().size(), 9, 5000);
        for (int i = 0; i < 8; ++i) {
            auto *row =
                findItem(window, QStringLiteral("newProfileDeviceCheck-") + nineDevices[i].id);
            QVERIFY(row != nullptr);
            if (!row->property("checked").toBool()) {
                QVERIFY(QMetaObject::invokeMethod(row, "clicked"));
                QTRY_VERIFY(row->property("checked").toBool());
            }
        }
        auto *ninthRow =
            findItem(window, QStringLiteral("newProfileDeviceCheck-") + nineDevices[8].id);
        QVERIFY(ninthRow != nullptr);
        QVERIFY(!ninthRow->property("checked").toBool());
        QVERIFY(!ninthRow->isEnabled());

        // Restore 3 devices, reopen, select Tartarus + Basilisk, submit untrimmed name -> trims!
        clickItem(window, findItem(window, QStringLiteral("cancelCreateProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!newDialog->property("visible").toBool(), 2000);
        discovery->update(makeDevices());
        QTRY_COMPARE_WITH_TIMEOUT(controller.discoveredDevices().size(), 3, 5000);

        clickItem(window, findItem(window, QStringLiteral("profilesNewProfileButton")));
        QTRY_VERIFY_WITH_TIMEOUT(newDialog->property("visible").toBool(), 2000);
        nameInput->setProperty("text", QStringLiteral("  Trimmed Multi  "));
        tartarusCheck = findItem(window, QStringLiteral("newProfileDeviceCheck-") + kTartarusId);
        basiliskCheck = findItem(window, QStringLiteral("newProfileDeviceCheck-") + kBasiliskId);
        QVERIFY(tartarusCheck != nullptr && basiliskCheck != nullptr);
        clickItem(window, tartarusCheck);
        clickItem(window, basiliskCheck);
        QTRY_VERIFY(tartarusCheck->property("checked").toBool() &&
                    basiliskCheck->property("checked").toBool() && confirmCreate->isEnabled());
        clickItem(window, confirmCreate);
        QTRY_VERIFY_WITH_TIMEOUT(controller.selectedProfileName() ==
                                         QStringLiteral("Trimmed Multi") &&
                                     !controller.pending(),
                                 5000);
        const QString trimmedMultiId = controller.selectedProfileId();
        QCOMPARE(controller.selectedProfileDevices().size(), 2);

        // B. ProfilesView multi-device badges & DeviceProfilesView listing 2-device profile under
        //    Basilisk (and opening it from Basilisk DeviceProfilesView lands on Basilisk tab).
        controller.showProfiles();
        auto *profileCard = findItem(window, QStringLiteral("profileCard-") + trimmedMultiId);
        QVERIFY(profileCard != nullptr && profileCard->isVisible());
        {
            QStringList badgeTexts;
            QList<QQuickItem *> stack{profileCard};
            while (!stack.isEmpty()) {
                QQuickItem *node = stack.takeLast();
                if (node->isVisible() && node->metaObject()->indexOfProperty("text") >= 0) {
                    badgeTexts.append(node->property("text").toString());
                }
                stack.append(node->childItems());
            }
            QVERIFY(badgeTexts.contains(QStringLiteral("Razer Tartarus V2")));
            QVERIFY(badgeTexts.contains(QStringLiteral("Razer Basilisk V2")));
        }

        controller.openDevice(kBasiliskId);
        QCOMPARE(controller.currentView(), QStringLiteral("deviceProfiles"));
        QCOMPARE(controller.inspectedDeviceProfiles().size(), 1);
        auto *basiliskProfileCard =
            findItem(window, QStringLiteral("deviceProfileCard-") + trimmedMultiId);
        QVERIFY(basiliskProfileCard != nullptr && basiliskProfileCard->isVisible());
        clickItem(window, basiliskProfileCard);
        QTRY_VERIFY_WITH_TIMEOUT(controller.currentView() == QStringLiteral("workspace") &&
                                     controller.selectedProfileId() == trimmedMultiId &&
                                     !controller.pending(),
                                 5000);
        QCOMPARE(controller.activeDeviceTabId(), kBasiliskId);

        // C. Atomic generic clearBinding() on SaveProfile failure + 2-generic tab switch input
        //    reset + exiting Edit resets tokenInput.
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        controller.setRecordingKeyboard(kKeyboardId);
        controller.beginEdit(kSideButton1, 1);
        controller.recordAgain();
        QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"), 5000);
        capture->finish({KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_B});
        QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
        controller.saveDraft();
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.pending() && controller.recordingState() == QStringLiteral("Idle"), 5000);

        // Bump revision externally so SaveProfile fails on clearBinding -> m_editControl MUST stay
        // selected (no optimistic desync!).
        ProfileStore store(profilesDir);
        const auto ext = store.load(trimmedMultiId);
        QVERIFY(ext);
        QVERIFY(store.save(ext.value(), ext.value().revision));
        controller.clearBinding();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.pending() && !controller.errorText().isEmpty(), 5000);
        QCOMPARE(controller.selectedControl(), kSideButton1);
        QCOMPARE(controller.bindingLabel(), QStringLiteral("Ctrl+Shift+B"));

        // Reload fresh revision, re-enter Edit, switch to Tartarus tab, enable thumbLayer, and
        // record Layer 2 key01 -> F6.
        controller.openProfile(trimmedMultiId);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.pending(), 5000);
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        controller.setActiveDeviceTab(kTartarusId);
        controller.setThumbLayer(true);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.pending(), 5000);
        controller.setEditLayer(2);
        controller.beginEdit(QStringLiteral("key01"), 2);
        controller.recordAgain();
        QTRY_COMPARE_WITH_TIMEOUT(controller.recordingState(), QStringLiteral("Recording"), 5000);
        capture->finish({KEY_F6});
        QTRY_VERIFY_WITH_TIMEOUT(controller.canSaveDraft(), 5000);
        controller.setDraftActionLabel(QStringLiteral("Tartarus L2"));
        controller.saveDraft();
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.pending() && controller.recordingState() == QStringLiteral("Idle"), 5000);

        controller.addDeviceToEditDraft(kKeychronId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.selectedProfileDevices().size() == 3 && !controller.pending(), 5000);
        // Attempting to add duplicate legacy Tartarus spec ID fails closed!
        controller.addDeviceToEditDraft(QStringLiteral("razer-tartarus-v2"));
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(controller.selectedProfileDevices().size(), 3);

        // Type invalid token & choose preset on Basilisk, then switch to Keychron -> resets!
        controller.setActiveDeviceTab(kBasiliskId);
        auto *tokenInput = findItem(window, QStringLiteral("genericTokenInput"));
        auto *presetSelector = findItem(window, QStringLiteral("genericPresetSelector"));
        auto *tokenError = findItem(window, QStringLiteral("genericTokenError"));
        QVERIFY(tokenInput != nullptr && presetSelector != nullptr && tokenError != nullptr);
        presetSelector->setProperty("currentIndex", 2);
        tokenInput->setProperty("text", QStringLiteral("bad:tok"));
        QTRY_VERIFY(tokenError->isVisible());

        controller.setActiveDeviceTab(kKeychronId);
        QTRY_COMPARE(tokenInput->property("text").toString(), QString());
        QCOMPARE(presetSelector->property("currentIndex").toInt(), 0);
        QVERIFY(!tokenError->isVisible());

        // Also typing on Keychron then leaving Edit resets tokenInput.
        tokenInput->setProperty("text", QStringLiteral("ev:mouse:key:275"));

        // D. Test mode on 2-device profile: holding Tartarus thumb shifts Tartarus to Layer 2
        //    while Basilisk tab stays on Layer 1, and Tartarus press does NOT bleed into Basilisk's
        //    TestPopup!
        controller.enterTestSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Test") && !controller.pending(), 5000);
        QCOMPARE(tokenInput->property("text").toString(), QString());

        controller.setActiveDeviceTab(kTartarusId);
        port->send(QStringLiteral("thumb"), ControlEventType::Press);
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QTRY_COMPARE_WITH_TIMEOUT(controller.activeLayer(), 2, 5000);
        QCOMPARE(controller.selectedControl(), QStringLiteral("key01"));
        QCOMPARE(controller.bindingLabel(), QStringLiteral("F6"));
        QCOMPARE(controller.actionLabel(), QStringLiteral("Tartarus L2"));

        // Switch to Basilisk while Tartarus thumb + key01 are held -> Basilisk stays on Layer 1
        // and TestPopup does NOT show Tartarus's control/binding!
        controller.setActiveDeviceTab(kBasiliskId);
        auto *genericList = findItem(window, QStringLiteral("genericControlList"));
        QVERIFY(genericList != nullptr && genericList->isVisible());
        QCOMPARE(genericList->property("displayLayer").toInt(), 1);
        QCOMPARE(controller.selectedLayer(), 1);
        QCOMPARE(controller.genericControls().size(), 1);
        QCOMPARE(controller.genericControls().first().toMap().value(QStringLiteral("controlId")),
                 kSideButton1);
        QVERIFY(controller.selectedControl().isEmpty());
        QVERIFY(controller.bindingLabel().isEmpty());
        QVERIFY(controller.actionLabel().isEmpty());

        // Pressing Tartarus key01 again while viewing Basilisk tab must NOT bleed into Basilisk.
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        port->send(QStringLiteral("key01"), ControlEventType::Press);
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QCOMPARE(genericList->property("displayLayer").toInt(), 1);
        QVERIFY(controller.selectedControl().isEmpty());
        QVERIFY(controller.bindingLabel().isEmpty());
        port->send(QStringLiteral("key01"), ControlEventType::Release);
        port->send(QStringLiteral("thumb"), ControlEventType::Release);

        controller.deactivate();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Inactive") && !controller.pending(), 5000);

        // E. Offline v3 Tartarus + empty discoveredDevices in ManageDevicesDialog -> single offline
        //    Tartarus row (NO phantom duplicate) + attempting duplicate Tartarus fails closed.
        controller.createProfileForDevices(QStringLiteral("Solo Tartarus"), {kTartarusId});
        QTRY_VERIFY_WITH_TIMEOUT(controller.selectedProfileName() ==
                                         QStringLiteral("Solo Tartarus") &&
                                     !controller.pending(),
                                 5000);
        controller.editSelected();
        QTRY_VERIFY_WITH_TIMEOUT(controller.editing() && !controller.pending(), 5000);
        discovery->update({});
        QTRY_VERIFY_WITH_TIMEOUT(controller.discoveredDevices().isEmpty(), 5000);

        QCOMPARE(controller.manageableProfileDevices().size(), 1);
        const QVariantMap onlyRow = controller.manageableProfileDevices().first().toMap();
        QCOMPARE(onlyRow.value(QStringLiteral("deviceId")).toString(), kTartarusId);
        QVERIFY(!onlyRow.value(QStringLiteral("connected")).toBool());

        clickItem(window, findItem(window, QStringLiteral("manageDevicesButton")));
        auto *manageDialog = window->findChild<QObject *>(QStringLiteral("manageDevicesDialog"));
        QVERIFY(manageDialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(manageDialog->property("visible").toBool(), 2000);
        QVERIFY(findItem(window, QStringLiteral("manageDeviceCheck-") + kTartarusId) != nullptr);
        QVERIFY(findItem(window, QStringLiteral("manageDeviceCheck-razer-tartarus-v2")) == nullptr);
        QVERIFY(QMetaObject::invokeMethod(manageDialog, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(!manageDialog->property("visible").toBool(), 2000);

        controller.addDeviceToEditDraft(QStringLiteral("razer-tartarus-v2"));
        QVERIFY(!controller.errorText().isEmpty());
        QCOMPARE(controller.selectedProfileDevices().size(), 1);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
    }
};

} // namespace

int main(int argc, char **argv)
{
    QQuickStyle::setStyle(QStringLiteral("Material"));
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    MultiDeviceUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "multi_device_ui_test.moc"
