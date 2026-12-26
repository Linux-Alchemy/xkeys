#include "controller.h"

#include "ipc/endpoint.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QTextStream>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string_view>

int main(int argc, char **argv)
{
    const auto hasArgument = [argc, argv](std::string_view value) {
        return std::any_of(argv + 1, argv + argc,
                           [value](const char *argument) { return value == argument; });
    };
    const bool wantsDemo = hasArgument("--demo");
    const bool wantsHardwareTest = hasArgument("--hardware-test");
    const bool wantsLive = hasArgument("--live");
    const int argModes = static_cast<int>(wantsDemo) + static_cast<int>(wantsHardwareTest) +
                         static_cast<int>(wantsLive);
    const bool launch =
        argModes == 1 && !hasArgument("--help") && !hasArgument("-h") && !hasArgument("--help-all");
    std::unique_ptr<QCoreApplication> app;
    if (launch) {
        app = std::make_unique<QGuiApplication>(argc, argv);
    } else {
        app = std::make_unique<QCoreApplication>(argc, argv);
    }
    QCoreApplication::setApplicationName(QStringLiteral("xkeys"));
    QTextStream diagnostic(stderr);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("xkeys editor (demo, physical Test, or live)"));
    parser.addHelpOption();
    const QCommandLineOption demo(QStringLiteral("demo"),
                                  QStringLiteral("Open the synthetic demo."));
    const QCommandLineOption hardwareTest(
        QStringLiteral("hardware-test"),
        QStringLiteral("Open the physical Tartarus Test-only editor (no output injection)."));
    const QCommandLineOption live(
        QStringLiteral("live"),
        QStringLiteral("Open the physical Tartarus editor with keyboard recording, Test, and "
                       "virtual keyboard output."));
    const QCommandLineOption socket(QStringLiteral("socket"),
                                    QStringLiteral("Use a private absolute socket path."),
                                    QStringLiteral("path"));
    const QCommandLineOption profilesDir(QStringLiteral("profiles-dir"),
                                         QStringLiteral("Use an absolute profiles directory."),
                                         QStringLiteral("path"));
    const QCommandLineOption recording(
        QStringLiteral("recording"),
        QStringLiteral("Enable explicit keyboard recording in --demo or --hardware-test "
                       "(enabled by default in --live)."));
    parser.addOptions({demo, hardwareTest, live, socket, profilesDir, recording});
    parser.process(*app);

    const bool demoMode = parser.isSet(demo);
    const bool testOnlyMode = parser.isSet(hardwareTest);
    const bool liveMode = parser.isSet(live);
    const int modeCount =
        static_cast<int>(demoMode) + static_cast<int>(testOnlyMode) + static_cast<int>(liveMode);
    if (!launch || modeCount != 1 || !parser.positionalArguments().isEmpty()) {
        diagnostic << "xkeys requires --demo, --hardware-test, or --live. Use --help for usage."
                   << Qt::endl;
        return 2;
    }
    if (parser.isSet(socket) && parser.value(socket).isEmpty()) {
        diagnostic << "--socket requires a private absolute path." << Qt::endl;
        return 2;
    }

    const bool physicalMode = testOnlyMode || liveMode;
    if (parser.isSet(profilesDir)) {
        QString error;
        const QString resolved =
            physicalMode ? xkeys::ipc::serviceProfilesDir(parser.value(profilesDir), {}, error)
                         : xkeys::ipc::demoProfilesDir(parser.value(profilesDir), {}, error);
        if (parser.value(profilesDir).isEmpty() || resolved.isEmpty()) {
            diagnostic << "--profiles-dir requires an absolute path." << Qt::endl;
            return 2;
        }
    }

    QString desktopName = QStringLiteral("xkeys-demo");
    if (testOnlyMode) {
        desktopName = QStringLiteral("xkeys-test");
    } else if (liveMode) {
        desktopName = QStringLiteral("xkeys");
    }
    QGuiApplication::setDesktopFileName(desktopName);

    const bool enableRecording = liveMode || parser.isSet(recording);
    xkeys::Controller controller(xkeys::makeCaptureBackend(enableRecording),
                                 xkeys::makeShortcutContext());
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("controller"), QVariant::fromValue(&controller)}});
    engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    if (liveMode) {
        controller.startLive(parser.value(socket), parser.value(profilesDir));
    } else if (testOnlyMode) {
        controller.startHardwareTest(parser.value(socket), parser.value(profilesDir));
    } else {
        controller.startDemo(parser.value(socket), parser.value(profilesDir));
    }
    return QCoreApplication::exec();
}
