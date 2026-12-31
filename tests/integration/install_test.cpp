#include "src/core/profile_store.h"
#include "src/ipc/protocol.h"
#include "src/service/session.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>
#include <sys/stat.h>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;

QString buildBinary(const QString &name)
{
    return QStringLiteral(XKEYS_BUILD_DIR) + QStringLiteral("/bin/") + name;
}

QProcessEnvironment headlessEnvironment()
{
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("WAYLAND_DISPLAY"));
    env.remove(QStringLiteral("DISPLAY"));
    env.remove(QStringLiteral("QT_QPA_PLATFORM"));
    env.remove(QStringLiteral("QT_FORCE_STDERR_LOGGING"));
    env.remove(QStringLiteral("__GLX_VENDOR_LIBRARY_NAME"));
    env.remove(QStringLiteral("QT_IM_MODULE"));
    env.remove(QStringLiteral("QT_IM_MODULES"));
    return env;
}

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
    const QString id = QStringLiteral("install-%1").arg(static_cast<int>(op));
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

mode_t fileMode(const QString &path)
{
    struct stat info{};
    if (::lstat(QFile::encodeName(path).constData(), &info) != 0) {
        return 0;
    }
    return info.st_mode & 0777;
}

class BusyPadPort final : public pad::DevicePort
{
  public:
    explicit BusyPadPort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        return Result<void>::failure(
            ErrorCode::Conflict,
            QStringLiteral("Tartarus interface 1 is already grabbed. Stop this pad's "
                           "input-remapper preset explicitly, then retry."));
    }
    Result<bool> verifyAndCheckNeutral() override { return Result<bool>::success(true); }
    Result<void> drainPending() override { return Result<void>::success(); }
    void release() override {}
    bool isAcquired() const override { return false; }
};

class DummyOutputDevice final : public pad::OutputDevice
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

class InstallTest : public QObject
{
    Q_OBJECT

  private slots:
    void cliHelpVersionAndInvalidArgsWithoutDisplay()
    {
        const auto env = headlessEnvironment();

        for (const auto &binaryName : {QStringLiteral("xkeys"), QStringLiteral("xkeysd")}) {
            for (const auto &flag : {QStringLiteral("--version"), QStringLiteral("-v")}) {
                QProcess proc;
                proc.setProcessEnvironment(env);
                proc.start(buildBinary(binaryName), {flag});
                QVERIFY2(proc.waitForFinished(timeoutMs), qPrintable(proc.errorString()));
                QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
                QCOMPARE(proc.exitCode(), 0);
                const QString stdoutText = QString::fromUtf8(proc.readAllStandardOutput());
                QVERIFY2(stdoutText.contains(QStringLiteral(XKEYS_VERSION)),
                         qPrintable(stdoutText));
                QVERIFY2(proc.readAllStandardError().isEmpty(),
                         proc.readAllStandardError().constData());
            }

            for (const auto &flag : {QStringLiteral("--help"), QStringLiteral("-h")}) {
                QProcess proc;
                proc.setProcessEnvironment(env);
                proc.start(buildBinary(binaryName), {flag});
                QVERIFY2(proc.waitForFinished(timeoutMs), qPrintable(proc.errorString()));
                QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
                QCOMPARE(proc.exitCode(), 0);
                const QString stdoutText = QString::fromUtf8(proc.readAllStandardOutput());
                QVERIFY(stdoutText.contains(QStringLiteral("--live")));
                QVERIFY(stdoutText.contains(QStringLiteral("--demo")));
                QVERIFY(stdoutText.contains(QStringLiteral("--version")));
            }

            // Mutually exclusive --demo and --live must fail closed without a display.
            QProcess conflict;
            conflict.setProcessEnvironment(env);
            conflict.start(buildBinary(binaryName),
                           {QStringLiteral("--demo"), QStringLiteral("--live")});
            QVERIFY2(conflict.waitForFinished(timeoutMs), qPrintable(conflict.errorString()));
            QCOMPARE(conflict.exitStatus(), QProcess::NormalExit);
            QCOMPARE(conflict.exitCode(), 2);
            QVERIFY(!conflict.readAllStandardError().isEmpty());
        }

        // xkeysd requires an explicit --demo or --live mode flag.
        {
            QProcess daemon;
            daemon.setProcessEnvironment(env);
            daemon.start(buildBinary(QStringLiteral("xkeysd")), {});
            QVERIFY2(daemon.waitForFinished(timeoutMs), qPrintable(daemon.errorString()));
            QCOMPARE(daemon.exitStatus(), QProcess::NormalExit);
            QCOMPARE(daemon.exitCode(), 2);
            QVERIFY(daemon.readAllStandardError().contains("requires --demo or --live"));
        }

        // Invalid xkeys CLI flags (unknown option, positional arg, relative --profiles-dir,
        // empty/relative --socket) MUST exit 2 cleanly WITHOUT a display or QT_QPA_PLATFORM.
        const QList<QStringList> invalidEditorInvocations{
            {QStringLiteral("--unknown-option")},
            {QStringLiteral("unexpected-positional")},
            {QStringLiteral("--profiles-dir"), QStringLiteral("relative/path")},
            {QStringLiteral("--socket"), QString{}},
            {QStringLiteral("--socket"), QStringLiteral("relative.sock")},
        };
        for (const auto &args : invalidEditorInvocations) {
            QProcess proc;
            proc.setProcessEnvironment(env);
            proc.start(buildBinary(QStringLiteral("xkeys")), args);
            QVERIFY2(proc.waitForFinished(timeoutMs), qPrintable(proc.errorString()));
            QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
            QCOMPARE(proc.exitCode(), 2);
            QVERIFY(!proc.readAllStandardError().isEmpty());
        }
    }

    void stagedInstallPrefixOverrideAndHardenedUninstall()
    {
        const QString defaultManifestPath =
            QStringLiteral(XKEYS_BUILD_DIR) + QStringLiteral("/install_manifest.txt");
        const QString componentManifestPath =
            QStringLiteral(XKEYS_BUILD_DIR) + QStringLiteral("/install_manifest_xkeys.txt");
        const bool hadDefaultManifest = QFileInfo::exists(defaultManifestPath);
        QByteArray priorDefaultManifest;
        if (hadDefaultManifest) {
            QFile prior(defaultManifestPath);
            QVERIFY(prior.open(QIODevice::ReadOnly));
            priorDefaultManifest = prior.readAll();
        }
        const auto cleanupComponentManifest =
            qScopeGuard([&componentManifestPath] { QFile::remove(componentManifestPath); });

        auto verifyStagedInstall = [&](const QString &overridePrefix) {
            QTemporaryDir stageDir;
            QVERIFY(stageDir.isValid());
            const QString destRoot = stageDir.filePath(QStringLiteral("root"));
            const QString userProfilePath =
                stageDir.filePath(QStringLiteral("user-config/xkeys/profiles/personal.json"));
            QVERIFY(QDir().mkpath(QFileInfo(userProfilePath).absolutePath()));
            {
                QFile profileFile(userProfilePath);
                QVERIFY(profileFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
                QCOMPARE(profileFile.write("{\"saved\":true}\n"), 15);
            }

            // Stage install using --component xkeys into temporary DESTDIR (never touches host
            // paths or build/*/install_manifest.txt).
            auto installEnv = headlessEnvironment();
            installEnv.insert(QStringLiteral("DESTDIR"), destRoot);

            QStringList installArgs{QStringLiteral("--install"), QStringLiteral(XKEYS_BUILD_DIR),
                                    QStringLiteral("--component"), QStringLiteral("xkeys")};
            if (!overridePrefix.isEmpty()) {
                installArgs << QStringLiteral("--prefix") << overridePrefix;
            }
            QProcess installProc;
            installProc.setProcessEnvironment(installEnv);
            installProc.start(QStringLiteral(XKEYS_CMAKE_COMMAND), installArgs);
            QVERIFY2(installProc.waitForFinished(15000), qPrintable(installProc.errorString()));
            QVERIFY2(installProc.exitStatus() == QProcess::NormalExit &&
                         installProc.exitCode() == 0,
                     installProc.readAllStandardError().constData());

            // Verify build/*/install_manifest.txt was NOT clobbered.
            QCOMPARE(QFileInfo::exists(defaultManifestPath), hadDefaultManifest);
            if (hadDefaultManifest) {
                QFile current(defaultManifestPath);
                QVERIFY(current.open(QIODevice::ReadOnly));
                QCOMPARE(current.readAll(), priorDefaultManifest);
            }
            QVERIFY(QFileInfo::exists(componentManifestPath));

            const QString effectivePrefix =
                overridePrefix.isEmpty() ? QStringLiteral(XKEYS_INSTALL_PREFIX) : overridePrefix;
            const QString prefixRoot = destRoot + effectivePrefix;
            const QString expectedBinDir = QStringLiteral(XKEYS_INSTALL_BINDIR);
            const QString expectedDataDir = QStringLiteral(XKEYS_INSTALL_DATADIR);
            const QString expectedFullBinDir =
                QDir::cleanPath(effectivePrefix + QLatin1Char('/') + expectedBinDir);

            const QSet<QString> expectedRelativeFiles{
                expectedBinDir + QStringLiteral("/xkeys"),
                expectedBinDir + QStringLiteral("/xkeysd"),
                expectedBinDir + QStringLiteral("/xkeys-record"),
                expectedDataDir + QStringLiteral("/applications/xkeys.desktop"),
                expectedDataDir + QStringLiteral("/systemd/user/xkeysd.service"),
            };

            QSet<QString> actualRelativeFiles;
            QDirIterator it(prefixRoot, QDir::Files | QDir::System, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                actualRelativeFiles.insert(QDir(prefixRoot).relativeFilePath(it.next()));
            }
            QCOMPARE(actualRelativeFiles, expectedRelativeFiles);

            // Verify permissions on binaries (0755) and metadata files (0644).
            for (const auto &bin : {QStringLiteral("/xkeys"), QStringLiteral("/xkeysd"),
                                    QStringLiteral("/xkeys-record")}) {
                const QString path = prefixRoot + QLatin1Char('/') + expectedBinDir + bin;
                QCOMPARE(fileMode(path), mode_t(0755));
            }
            const QString desktopPath = prefixRoot + QLatin1Char('/') + expectedDataDir +
                                        QStringLiteral("/applications/xkeys.desktop");
            const QString servicePath = prefixRoot + QLatin1Char('/') + expectedDataDir +
                                        QStringLiteral("/systemd/user/xkeysd.service");
            QCOMPARE(fileMode(desktopPath), mode_t(0644));
            QCOMPARE(fileMode(servicePath), mode_t(0644));

            // Verify desktop entry contents (quoted Exec reflecting effective prefix).
            {
                QFile desktopFile(desktopPath);
                QVERIFY(desktopFile.open(QIODevice::ReadOnly));
                const QString desktop = QString::fromUtf8(desktopFile.readAll());
                QVERIFY(desktop.contains(QStringLiteral("[Desktop Entry]")));
                QVERIFY(desktop.contains(QStringLiteral("Type=Application\n")));
                QVERIFY(desktop.contains(QStringLiteral("Name=xkeys\n")));
                QVERIFY(desktop.contains(
                    QStringLiteral("Exec=\"%1/xkeys\"\n").arg(expectedFullBinDir)));
                QVERIFY(desktop.contains(QStringLiteral("StartupWMClass=xkeys\n")));
                QVERIFY(desktop.contains(QStringLiteral("Terminal=false\n")));
                QVERIFY(desktop.contains(QStringLiteral("Categories=Utility;Settings;\n")));
            }

            // Verify systemd user service contents (unprivileged, quoted ExecStart, no ExecStop).
            {
                QFile serviceFile(servicePath);
                QVERIFY(serviceFile.open(QIODevice::ReadOnly));
                const QString unit = QString::fromUtf8(serviceFile.readAll());
                QVERIFY(unit.contains(QStringLiteral("PartOf=graphical-session.target\n")));
                QVERIFY(unit.contains(QStringLiteral("After=graphical-session.target\n")));
                QVERIFY(unit.contains(QStringLiteral("WantedBy=graphical-session.target\n")));
                QVERIFY(unit.contains(
                    QStringLiteral("ExecStart=\"%1/xkeysd\" --live\n").arg(expectedFullBinDir)));
                QVERIFY(unit.contains(QStringLiteral("TimeoutStopSec=10\n")));
                QVERIFY(unit.contains(QStringLiteral("Restart=on-failure\n")));
                QVERIFY(unit.contains(QStringLiteral("RestartSec=2\n")));
                QVERIFY(!unit.contains(QStringLiteral("ExecStop=")));
                QVERIFY(!unit.contains(QStringLiteral("User=")));
                QVERIFY(!unit.contains(QStringLiteral("Group=")));
                QVERIFY(!unit.contains(QStringLiteral("root")));
                QVERIFY(!unit.contains(QStringLiteral("sudo")));
                QVERIFY(!unit.contains(QStringLiteral("AmbientCapabilities")));
                QVERIFY(!unit.contains(QStringLiteral("CapabilityBoundingSet")));
            }

            // Run staged binaries directly from DESTDIR to verify version output without display.
            for (const auto &bin : {QStringLiteral("/xkeys"), QStringLiteral("/xkeysd")}) {
                QProcess staged;
                staged.setProcessEnvironment(headlessEnvironment());
                staged.start(prefixRoot + QLatin1Char('/') + expectedBinDir + bin,
                             {QStringLiteral("--version")});
                QVERIFY2(staged.waitForFinished(timeoutMs), qPrintable(staged.errorString()));
                QCOMPARE(staged.exitStatus(), QProcess::NormalExit);
                QCOMPARE(staged.exitCode(), 0);
                QVERIFY(QString::fromUtf8(staged.readAllStandardOutput())
                            .contains(QStringLiteral(XKEYS_VERSION)));
            }

            // Negative test: tampered / traversal manifest must fail in Pass 1 and leave valid
            // staged files completely untouched.
            const QString validBinEntry = expectedFullBinDir + QStringLiteral("/xkeys");
            const QString stagedXkeysBin =
                prefixRoot + QLatin1Char('/') + expectedBinDir + QStringLiteral("/xkeys");
            for (const auto &badEntry :
                 {expectedFullBinDir + QStringLiteral("/../bin/xkeys"),
                  QStringLiteral("/tmp/unrelated/xkeys"), QStringLiteral("relative/bin/xkeys")}) {
                const QString badManifest = stageDir.filePath(QStringLiteral("bad_manifest.txt"));
                {
                    QFile f(badManifest);
                    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
                    f.write((validBinEntry + QLatin1Char('\n') + badEntry + QLatin1Char('\n'))
                                .toUtf8());
                }
                QProcess badUninstall;
                badUninstall.setProcessEnvironment(installEnv);
                badUninstall.start(QStringLiteral(XKEYS_CMAKE_COMMAND),
                                   {QStringLiteral("-DMANIFEST=%1").arg(badManifest),
                                    QStringLiteral("-P"),
                                    QStringLiteral("%1/cmake/uninstall.cmake")
                                        .arg(QStringLiteral(XKEYS_SOURCE_DIR))});
                QVERIFY2(badUninstall.waitForFinished(15000),
                         qPrintable(badUninstall.errorString()));
                QCOMPARE(badUninstall.exitStatus(), QProcess::NormalExit);
                QVERIFY(badUninstall.exitCode() != 0);
                QVERIFY2(QFileInfo::exists(stagedXkeysBin),
                         "Tampered manifest must not partially delete earlier valid entries.");
            }

            // Run safe uninstall against DESTDIR and verify all 5 installed files are removed
            // while personal profiles remain untouched.
            QProcess uninstallProc;
            uninstallProc.setProcessEnvironment(installEnv);
            uninstallProc.start(
                QStringLiteral(XKEYS_CMAKE_COMMAND),
                {QStringLiteral("-DMANIFEST=%1").arg(componentManifestPath), QStringLiteral("-P"),
                 QStringLiteral("%1/cmake/uninstall.cmake").arg(QStringLiteral(XKEYS_SOURCE_DIR))});
            QVERIFY2(uninstallProc.waitForFinished(15000), qPrintable(uninstallProc.errorString()));
            QVERIFY2(uninstallProc.exitStatus() == QProcess::NormalExit &&
                         uninstallProc.exitCode() == 0,
                     uninstallProc.readAllStandardError().constData());

            QStringList remainingFiles;
            QDirIterator afterIt(destRoot, QDir::Files | QDir::System,
                                 QDirIterator::Subdirectories);
            while (afterIt.hasNext()) {
                remainingFiles.append(afterIt.next());
            }
            QVERIFY2(remainingFiles.isEmpty(), qPrintable(remainingFiles.join(QLatin1Char('\n'))));

            QFile preservedProfile(userProfilePath);
            QVERIFY(preservedProfile.exists());
            QVERIFY(preservedProfile.open(QIODevice::ReadOnly));
            QCOMPARE(preservedProfile.readAll(), QByteArray("{\"saved\":true}\n"));
        };

        // Test both default configured prefix and overridden --prefix.
        verifyStagedInstall({});
        verifyStagedInstall(QStringLiteral("/opt/xkeys-custom"));
    }

    void liveServiceRestartStartsInactiveAndReportsCompetingGrab()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));

        ProfileStore store(profilesDir);
        Profile saved = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                         QStringLiteral("TopstepX"));
        saved.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Break even"),
                                                               {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        const auto rev = store.save(saved, 0);
        QVERIFY(rev);
        saved.revision = rev.value();

        // Start and restart real xkeysd --live twice: every fresh start MUST begin strictly
        // Inactive with saved profiles available and zero active profile / pad grabs.
        for (int attempt = 0; attempt < 2; ++attempt) {
            QProcess daemon;
            daemon.setProcessEnvironment(headlessEnvironment());
            daemon.start(buildBinary(QStringLiteral("xkeysd")),
                         {QStringLiteral("--live"), QStringLiteral("--socket"), socketPath,
                          QStringLiteral("--profiles-dir"), profilesDir});
            QVERIFY2(daemon.waitForStarted(timeoutMs), qPrintable(daemon.errorString()));
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(socketPath), timeoutMs);

            QLocalSocket client;
            client.connectToServer(socketPath);
            QVERIFY(client.waitForConnected(timeoutMs));

            const auto hello = sendRequest(client, Operation::Hello);
            QCOMPARE(hello.value(QStringLiteral("ok")).toBool(), true);
            const auto snap = snapshotFromJson(hello.value(QStringLiteral("data"))
                                                   .toObject()
                                                   .value(QStringLiteral("state"))
                                                   .toObject());
            QVERIFY(snap);
            QCOMPARE(snap->mode, Mode::Inactive);
            QVERIFY(snap->activeId.isEmpty());
            QVERIFY(snap->heldControls.isEmpty());
            QVERIFY(snap->ownedKeys.isEmpty());

            const auto list = sendRequest(client, Operation::Profiles);
            QCOMPARE(list.value(QStringLiteral("ok")).toBool(), true);
            const auto profiles = list.value(QStringLiteral("data"))
                                      .toObject()
                                      .value(QStringLiteral("profiles"))
                                      .toArray();
            QCOMPARE(profiles.size(), 1);
            QCOMPARE(profiles.first().toObject().value(QStringLiteral("id")).toString(), saved.id);

            client.abort();

            QProcess stop;
            stop.setProcessEnvironment(headlessEnvironment());
            stop.start(buildBinary(QStringLiteral("xkeysd")),
                       {QStringLiteral("--live"), QStringLiteral("--stop"),
                        QStringLiteral("--socket"), socketPath});
            QVERIFY2(stop.waitForFinished(timeoutMs), qPrintable(stop.errorString()));
            QCOMPARE(stop.exitStatus(), QProcess::NormalExit);
            QCOMPARE(stop.exitCode(), 0);
            QVERIFY(daemon.waitForFinished(timeoutMs));
            QCOMPARE(daemon.exitStatus(), QProcess::NormalExit);
            QCOMPARE(daemon.exitCode(), 0);
        }

        // Competing grab (e.g. input-remapper holding the pad) fails closed cleanly with an
        // actionable hint and leaves LiveSession Inactive with output closed.
        auto outPtr = std::make_unique<DummyOutputDevice>();
        auto *out = outPtr.get();
        LiveSession session(profilesDir, std::make_unique<BusyPadPort>(), std::move(outPtr));
        const auto blocked = session.activate(saved.id, saved.revision);
        QVERIFY(!blocked);
        QCOMPARE(blocked.error().code, ErrorCode::Conflict);
        QVERIFY(blocked.error().message.contains(QStringLiteral("already grabbed")));
        QVERIFY(blocked.error().message.contains(QStringLiteral("input-remapper")));
        QCOMPARE(session.snapshot().mode, Mode::Inactive);
        QVERIFY(!out->isOpen());
    }
};

} // namespace

QTEST_GUILESS_MAIN(InstallTest)
#include "install_test.moc"
