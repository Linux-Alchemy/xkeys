#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "linux/device_discovery.h"
#include "linux/evdev_group.h"
#include "linux/pad_capture_cli.h"
#include "linux/sleep_monitor.h"
#include "linux/tartarus_port.h"
#include "linux/uinput_output.h"
#include "session.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLocalSocket>
#include <QLockFile>
#include <QSocketNotifier>
#include <QTextStream>
#include <QUuid>

#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace
{
using namespace xkeys;
using namespace xkeys::ipc;

volatile std::sig_atomic_t shutdownWriteFd = -1;

void handleShutdownSignal(int)
{
    const int savedErrno = errno;
    const int fd = static_cast<int>(shutdownWriteFd);
    if (fd >= 0) {
        const char byte = 1;
        const auto ignored = ::write(fd, &byte, 1);
        (void)ignored;
    }
    errno = savedErrno;
}

class ShutdownSignalWatcher final : public QObject
{
  public:
    explicit ShutdownSignalWatcher(ServiceServer &server, QObject *parent = nullptr)
        : QObject(parent), m_server(server)
    {
        std::array<int, 2> fds{-1, -1};
        if (::pipe2(fds.data(), O_NONBLOCK | O_CLOEXEC) != 0) {
            return;
        }
        m_readFd = fds[0];
        m_writeFd = fds[1];
        shutdownWriteFd = m_writeFd;

        struct sigaction action{};
        action.sa_handler = handleShutdownSignal;
        if (sigemptyset(&action.sa_mask) != 0) {
            cleanup();
            return;
        }
        for (const int sig : {SIGTERM, SIGINT, SIGHUP}) {
            if (sigaction(sig, &action, nullptr) != 0) {
                cleanup();
                return;
            }
            m_installedSignals.push_back(sig);
        }

        m_notifier = new QSocketNotifier(m_readFd, QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated, this, [this] {
            char drain[16];
            while (::read(m_readFd, drain, sizeof(drain)) > 0) {
            }
            m_notifier->setEnabled(false);
            m_server.shutdown();
        });
    }

    ~ShutdownSignalWatcher() override { cleanup(); }

  private:
    void cleanup()
    {
        if (m_notifier) {
            m_notifier->setEnabled(false);
            m_notifier->disconnect(this);
            m_notifier = nullptr;
        }
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        (void)sigemptyset(&dfl.sa_mask);
        for (const int sig : m_installedSignals) {
            (void)sigaction(sig, &dfl, nullptr);
        }
        m_installedSignals.clear();
        shutdownWriteFd = -1;
        if (m_readFd >= 0) {
            ::close(m_readFd);
            m_readFd = -1;
        }
        if (m_writeFd >= 0) {
            ::close(m_writeFd);
            m_writeFd = -1;
        }
    }

    ServiceServer &m_server;
    int m_readFd = -1;
    int m_writeFd = -1;
    std::vector<int> m_installedSignals;
    QSocketNotifier *m_notifier = nullptr;
};

QString requestStop(const QString &path)
{
    QLocalSocket socket;
    socket.setReadBufferSize(maxFrameBytes + 1);
    socket.connectToServer(path);
    if (!socket.waitForConnected(timeoutMs)) {
        return QStringLiteral("Cannot connect to the service: %1").arg(socket.errorString());
    }
    if (!sameUserPeer(socket)) {
        socket.abort();
        return QStringLiteral("Refusing to send stop to a service owned by another user.");
    }

    constexpr int maxSkippedEvents = 64;
    for (const Operation operation : {Operation::Hello, Operation::Stop}) {
        const Request request{QUuid::createUuid().toString(QUuid::WithoutBraces), operation, {}};
        if (!sendFrame(socket, makeRequest(request))) {
            return QStringLiteral("Cannot send the stop request.");
        }
        socket.flush();

        QElapsedTimer timer;
        timer.start();
        QJsonObject object;
        bool acknowledged = false;
        int skippedEvents = 0;
        while (timer.elapsed() < timeoutMs) {
            const Frame frame = readFrame(socket, object);
            if (frame == Frame::Invalid) {
                return QStringLiteral("Received an invalid reply from the service.");
            }
            if (frame == Frame::Object) {
                ServerEvent event{};
                if (operation == Operation::Stop && parseEvent(object, event)) {
                    if (++skippedEvents > maxSkippedEvents) {
                        return QStringLiteral("The service did not acknowledge stop in time.");
                    }
                    continue;
                }
                QString error;
                QJsonObject data;
                if (!parseReply(object, request, error, data)) {
                    return QStringLiteral("Received an unexpected reply from the service.");
                }
                if (!error.isEmpty()) {
                    return error;
                }
                acknowledged = true;
                break;
            }
            const int remaining = static_cast<int>(timeoutMs - timer.elapsed());
            if (remaining <= 0 || !socket.waitForReadyRead(remaining)) {
                return QStringLiteral("The service did not acknowledge stop in time.");
            }
        }
        if (!acknowledged) {
            return QStringLiteral("The service did not acknowledge stop in time.");
        }
    }
    return {};
}

bool validCaptureLabel(const QString &value)
{
    if (value.isEmpty() || value.size() > 64) {
        return false;
    }
    return std::ranges::all_of(value, [](QChar character) {
        return (character >= u'a' && character <= u'z') ||
               (character >= u'A' && character <= u'Z') ||
               (character >= u'0' && character <= u'9') || character == u'_' || character == u'-';
    });
}

int parseCaptureRequest(const QStringList &arguments, bool &isWorker, QString &label,
                        int &durationMs, QTextStream &diagnostic)
{
    const bool hasCapture = arguments.contains(QStringLiteral("--capture-pad"));
    const bool hasWorker = arguments.contains(QStringLiteral("--capture-pad-worker"));
    if (!hasCapture && !hasWorker) {
        return -1;
    }
    if (hasCapture && hasWorker) {
        diagnostic << "Choose either --capture-pad or --capture-pad-worker." << Qt::endl;
        return 2;
    }
    isWorker = hasWorker;
    int seconds = 8;
    bool seenSeconds = false;
    for (qsizetype index = 1; index < arguments.size(); ++index) {
        const QString &arg = arguments[index];
        if (arg == QStringLiteral("--capture-pad") ||
            arg == QStringLiteral("--capture-pad-worker")) {
            continue;
        }
        if (arg == QStringLiteral("--label") && index + 1 < arguments.size() && label.isEmpty()) {
            label = arguments[++index];
            continue;
        }
        if (arg == QStringLiteral("--seconds") && index + 1 < arguments.size() && !seenSeconds) {
            bool ok = false;
            seconds = arguments[++index].toInt(&ok);
            seenSeconds = true;
            if (!ok || seconds < 2 || seconds > 15) {
                diagnostic << "--seconds must be an integer between 2 and 15." << Qt::endl;
                return 2;
            }
            continue;
        }
        diagnostic << "Unsupported --capture-pad arguments. Use --label NAME [--seconds 2..15]."
                   << Qt::endl;
        return 2;
    }
    if (!validCaptureLabel(label)) {
        diagnostic << "--label requires 1..64 ASCII letters, digits, '_' or '-'." << Qt::endl;
        return 2;
    }
    durationMs = seconds * 1000;
    return 0;
}
} // namespace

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
    QTextStream diagnostic(stderr);
    bool captureWorker = false;
    QString captureLabel;
    int captureDurationMs = 0;
    const int captureParse = parseCaptureRequest(rawArguments, captureWorker, captureLabel,
                                                 captureDurationMs, diagnostic);
    if (captureParse > 0) {
        return captureParse;
    }
    if (captureParse == 0) {
        return captureWorker ? xkeys::pad::runWorker(captureLabel, captureDurationMs)
                             : xkeys::pad::capture(captureLabel, captureDurationMs);
    }

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("xkeysd"));
    QCoreApplication::setApplicationVersion(QStringLiteral(XKEYS_VERSION));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("xkeys profile and remapping service"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption demo(QStringLiteral("demo"),
                                  QStringLiteral("Run the simulated service with no hardware."));
    const QCommandLineOption live(
        QStringLiteral("live"),
        QStringLiteral("Run the physical Tartarus service with Test mode, Edit bind-by-feel, and "
                       "virtual keyboard output."));
    const QCommandLineOption stop(QStringLiteral("stop"),
                                  QStringLiteral("Stop the running service."));
    const QCommandLineOption socket(QStringLiteral("socket"),
                                    QStringLiteral("Private local socket path."),
                                    QStringLiteral("path"));
    const QCommandLineOption profilesDir(QStringLiteral("profiles-dir"),
                                         QStringLiteral("Profile storage directory."),
                                         QStringLiteral("path"));
    const QCommandLineOption capturePad(
        QStringLiteral("capture-pad"),
        QStringLiteral("Run one bounded raw Tartarus observation sample (requires --label)."));
    const QCommandLineOption label(QStringLiteral("label"),
                                   QStringLiteral("Control label for --capture-pad."),
                                   QStringLiteral("name"));
    const QCommandLineOption seconds(QStringLiteral("seconds"),
                                     QStringLiteral("Capture window in seconds (2-15)."),
                                     QStringLiteral("seconds"));
    parser.addOptions({demo, live, stop, socket, profilesDir, capturePad, label, seconds});
    parser.process(app);

    if (parser.isSet(label) || parser.isSet(seconds)) {
        diagnostic << "--label and --seconds require --capture-pad." << Qt::endl;
        return 2;
    }

    const bool demoMode = parser.isSet(demo);
    const bool liveMode = parser.isSet(live);
    const int modeCount = static_cast<int>(demoMode) + static_cast<int>(liveMode);
    if (modeCount != 1 || !parser.positionalArguments().isEmpty()) {
        diagnostic << "xkeysd requires --demo or --live. Use --help for usage." << Qt::endl;
        return 2;
    }

    if (!xkeys::linux_input::isRegularUser()) {
        diagnostic << "Run xkeysd as the normal desktop user." << Qt::endl;
        return 2;
    }

    if (parser.isSet(socket) && parser.value(socket).isEmpty()) {
        diagnostic << "--socket requires a private absolute path." << Qt::endl;
        return 2;
    }
    QString error;
    const QString endpoint = liveMode ? serviceEndpoint(parser.value(socket), error)
                                      : demoEndpoint(parser.value(socket), error);
    if (endpoint.isEmpty()) {
        diagnostic << error << Qt::endl;
        return 2;
    }

    if (parser.isSet(profilesDir) && parser.value(profilesDir).isEmpty()) {
        diagnostic << "--profiles-dir requires an absolute path." << Qt::endl;
        return 2;
    }
    const QString storage =
        liveMode ? serviceProfilesDir(parser.value(profilesDir), parser.value(socket), error)
                 : demoProfilesDir(parser.value(profilesDir), parser.value(socket), error);
    if (storage.isEmpty()) {
        diagnostic << error << Qt::endl;
        return 2;
    }

    if (parser.isSet(stop)) {
        error = requestStop(endpoint);
        if (!error.isEmpty()) {
            diagnostic << error << Qt::endl;
            return 1;
        }
        return 0;
    }

    const QString lockPath = endpoint + QStringLiteral(".lock");
    const QFileInfo lockInfo(lockPath);
    if (lockInfo.isSymLink() || (lockInfo.exists() && !lockInfo.isFile())) {
        diagnostic << "The service lock path is occupied by an unsafe file." << Qt::endl;
        return 1;
    }
    QLockFile lock(lockPath);
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) {
        diagnostic << (liveMode
                           ? "Cannot lock the service socket. A service may already be running."
                           : "Cannot lock the demo socket. A service may already be running.")
                   << Qt::endl;
        return 1;
    }
    bool recoveredStaleSocket = false;
    if (!prepareListener(endpoint, error, &recoveredStaleSocket)) {
        diagnostic << error << Qt::endl;
        return 1;
    }

    std::unique_ptr<Session> session;
    if (liveMode) {
        const QString initialReason =
            recoveredStaleSocket
                ? QStringLiteral("The service restarted after an unexpected stop. Factory pad "
                                 "behaviour returned while it was down; starting Inactive.")
                : QString{};
        session = std::make_unique<LiveSession>(
            storage, xkeys::pad::createLinuxDevicePort(), xkeys::pad::createLinuxOutputDevice(),
            xkeys::pad::createLogindSleepMonitor(), initialReason,
            xkeys::pad::createUdevDeviceDiscovery());
    } else {
        session = std::make_unique<DemoSession>(storage);
    }

    ServiceServer server(endpoint, std::move(session), sameUserPeer);
    if (!server.error().isEmpty()) {
        diagnostic << server.error() << Qt::endl;
        return 1;
    }
    ShutdownSignalWatcher shutdownWatcher(server);
    QObject::connect(&server, &ServiceServer::stopped, &app, &QCoreApplication::quit);
    return QCoreApplication::exec();
}
