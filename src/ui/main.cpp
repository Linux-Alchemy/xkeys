#include "controller.h"

#include "ipc/endpoint.h"
#include "linux/evdev_group.h"
#include "theme.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QStringList>
#include <QTextStream>

#include <csignal>

int main(int argc, char **argv)
{
    xkeys::linux_input::disableCoreDumps();
    struct sigaction ignorePipe{};
    ignorePipe.sa_handler = SIG_IGN;
    (void)sigemptyset(&ignorePipe.sa_mask);
    (void)sigaction(SIGPIPE, &ignorePipe, nullptr);

    QStringList rawArguments;
    rawArguments.reserve(argc);
    for (int index = 0; index < argc; ++index) {
        rawArguments.append(QString::fromLocal8Bit(argv[index]));
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("xkeys editor (live by default, or --demo)"));
    const QCommandLineOption helpOption = parser.addHelpOption();
    const QCommandLineOption versionOption = parser.addVersionOption();
    const QCommandLineOption demo(QStringLiteral("demo"),
                                  QStringLiteral("Open the synthetic demo."));
    const QCommandLineOption live(
        QStringLiteral("live"),
        QStringLiteral("Open the physical Tartarus editor with keyboard recording, Test, and "
                       "virtual keyboard output (default)."));
    const QCommandLineOption socket(QStringLiteral("socket"),
                                    QStringLiteral("Use a private absolute socket path."),
                                    QStringLiteral("path"));
    const QCommandLineOption profilesDir(QStringLiteral("profiles-dir"),
                                         QStringLiteral("Use an absolute profiles directory."),
                                         QStringLiteral("path"));
    const QCommandLineOption recording(
        QStringLiteral("recording"), QStringLiteral("Enable explicit keyboard recording in --demo "
                                                    "(enabled by default in --live)."));
    parser.addOptions({demo, live, socket, profilesDir, recording});

    QTextStream diagnostic(stderr);
    if (!parser.parse(rawArguments)) {
        diagnostic << parser.errorText() << Qt::endl;
        return 2;
    }

    if (parser.isSet(versionOption)) {
        QTextStream out(stdout);
        out << QStringLiteral("xkeys ") << QStringLiteral(XKEYS_VERSION) << Qt::endl;
        return 0;
    }
    if (parser.isSet(helpOption)) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName(QStringLiteral("xkeys"));
        QCoreApplication::setApplicationVersion(QStringLiteral(XKEYS_VERSION));
        QTextStream out(stdout);
        out << parser.helpText();
        return 0;
    }

    const bool demoMode = parser.isSet(demo);
    const bool liveMode = !demoMode;
    if ((demoMode && parser.isSet(live)) || !parser.positionalArguments().isEmpty()) {
        diagnostic << "Choose either --live or --demo (not both), with no positional arguments. "
                      "Use --help for usage."
                   << Qt::endl;
        return 2;
    }
    if (!xkeys::linux_input::isRegularUser()) {
        diagnostic << "Run xkeys as the normal desktop user." << Qt::endl;
        return 2;
    }
    if (parser.isSet(socket) &&
        (parser.value(socket).isEmpty() || !QDir::isAbsolutePath(parser.value(socket)))) {
        diagnostic << "--socket requires a private absolute path." << Qt::endl;
        return 2;
    }
    if (parser.isSet(profilesDir)) {
        QString error;
        const QString resolved =
            liveMode ? xkeys::ipc::serviceProfilesDir(parser.value(profilesDir), {}, error)
                     : xkeys::ipc::demoProfilesDir(parser.value(profilesDir), {}, error);
        if (parser.value(profilesDir).isEmpty() || resolved.isEmpty()) {
            diagnostic << "--profiles-dir requires an absolute path." << Qt::endl;
            return 2;
        }
    }

    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("xkeys"));
    QCoreApplication::setApplicationVersion(QStringLiteral(XKEYS_VERSION));
    QGuiApplication::setDesktopFileName(liveMode ? QStringLiteral("xkeys")
                                                 : QStringLiteral("xkeys-demo"));
    QQuickStyle::setStyle(QStringLiteral("Material"));

    auto theme = xkeys::Theme::createHostTheme();
    theme->watch();

    const bool enableRecording = liveMode || parser.isSet(recording);
    xkeys::Controller controller(xkeys::makeCaptureBackend(enableRecording),
                                 xkeys::makeShortcutContext());
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("controller"), QVariant::fromValue(&controller)},
                                 {QStringLiteral("theme"), QVariant::fromValue(theme.get())}});
    engine.loadFromModule(QStringLiteral("XKeys"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    if (liveMode) {
        controller.startLive(parser.value(socket), parser.value(profilesDir));
    } else {
        controller.startDemo(parser.value(socket), parser.value(profilesDir));
    }
    return QCoreApplication::exec();
}
