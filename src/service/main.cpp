#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "linux/evdev_group.h"
#include "linux/event_io.h"
#include "session.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QTextStream>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;

class DemoServer : public QObject
{
  public:
    DemoServer(const QString &endpoint, const QString &profilesDir) : m_session(profilesDir)
    {
        m_server.setSocketOptions(QLocalServer::UserAccessOption);
        m_server.setMaxPendingConnections(maxPeers);
        connect(&m_server, &QLocalServer::newConnection, this, &DemoServer::acceptPeers);
        if (!m_server.listen(endpoint)) {
            m_error = m_server.errorString();
        }
    }

    QString error() const { return m_error; }

  private:
    static constexpr int maxPeers = 16;

    void acceptPeers()
    {
        while (m_server.hasPendingConnections()) {
            QLocalSocket *socket = m_server.nextPendingConnection();
            if (m_peers >= maxPeers) {
                socket->abort();
                socket->deleteLater();
                continue;
            }

            ++m_peers;
            socket->setReadBufferSize(maxFrameBytes + 1);
            connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
                m_session.disconnect(*socket);
                --m_peers;
                socket->deleteLater();
            });

            auto *deadline = new QTimer(socket);
            deadline->setSingleShot(true);
            connect(deadline, &QTimer::timeout, socket, &QLocalSocket::abort);
            deadline->start(timeoutMs);

            connect(socket, &QLocalSocket::readyRead, this,
                    [this, socket, deadline, greeted = false]() mutable {
                        consume(*socket, *deadline, greeted);
                    });
        }
    }

    void consume(QLocalSocket &socket, QTimer &deadline, bool &greeted)
    {
        QJsonObject object;
        while (socket.state() == QLocalSocket::ConnectedState) {
            const Frame frame = readFrame(socket, object);
            if (frame == Frame::Invalid) {
                socket.abort();
                return;
            }
            if (frame == Frame::Incomplete) {
                if (socket.bytesAvailable() > 0 && !deadline.isActive()) {
                    deadline.start(timeoutMs);
                }
                return;
            }

            if (greeted) {
                deadline.stop();
            }
            Request request{};
            const QString error = parseRequest(object, request);
            if (request.id.isEmpty()) {
                socket.abort();
                return;
            }
            if (!error.isEmpty()) {
                if (!sendFrame(socket, errorReply(request.id, error))) {
                    socket.abort();
                }
                continue;
            }

            if (request.operation == Operation::Hello) {
                greeted = true;
                deadline.stop();
            }
            if (!greeted) {
                if (!sendFrame(socket,
                               errorReply(request.id, QStringLiteral("Send hello first.")))) {
                    socket.abort();
                }
            } else if (request.operation == Operation::Stop) {
                stop(socket, request.id);
                return;
            } else if (!sendFrame(socket, m_session.handle(socket, request))) {
                socket.abort();
            }
        }
    }

    void stop(QLocalSocket &socket, const QString &id)
    {
        m_server.close();
        if (!sendFrame(socket, successReply(id))) {
            QCoreApplication::quit();
            return;
        }

        connect(&socket, &QLocalSocket::disconnected, qApp, &QCoreApplication::quit);
        QTimer::singleShot(timeoutMs, qApp, &QCoreApplication::quit);
        socket.disconnectFromServer();
    }

    QString m_error;
    DemoSession m_session;
    int m_peers = 0;
    QLocalServer m_server;
};

QString requestStop(const QString &path)
{
    QLocalSocket socket;
    socket.setReadBufferSize(maxFrameBytes + 1);
    socket.connectToServer(path);
    if (!socket.waitForConnected(timeoutMs)) {
        return QStringLiteral("Cannot connect to the service: %1").arg(socket.errorString());
    }

    for (const Operation operation : {Operation::Hello, Operation::Stop}) {
        const Request request{QUuid::createUuid().toString(QUuid::WithoutBraces), operation, {}};
        if (!sendFrame(socket, makeRequest(request))) {
            return QStringLiteral("Cannot send the stop request.");
        }
        socket.flush();

        QElapsedTimer clock;
        clock.start();
        QJsonObject object;
        while (true) {
            const Frame frame = readFrame(socket, object);
            if (frame == Frame::Invalid) {
                return QStringLiteral("Invalid reply from the service.");
            }
            if (frame == Frame::Object) {
                ServerEvent ignored{};
                if (parseEvent(object, ignored)) {
                    continue;
                }
                break;
            }

            const qint64 remaining = timeoutMs - clock.elapsed();
            if (remaining <= 0 || !socket.waitForReadyRead(static_cast<int>(remaining))) {
                return QStringLiteral("The service did not acknowledge the request.");
            }
        }

        QString error;
        QJsonObject data;
        if (!parseReply(object, request, error, data)) {
            return QStringLiteral("Invalid reply from the service.");
        }
        if (!error.isEmpty()) {
            return error;
        }
        const auto state = data.value(QStringLiteral("state")).toObject();
        const auto profilesDir = data.value(QStringLiteral("profilesDir")).toString();
        const bool hasOutputCap = data.contains(QStringLiteral("outputEnabled"));
        const bool validHelloSize =
            data.size() == 2 || (data.size() == 3 && hasOutputCap &&
                                 data.value(QStringLiteral("outputEnabled")).isBool());
        if ((operation == Operation::Hello &&
             (!validHelloSize || !snapshotFromJson(state) || !QDir::isAbsolutePath(profilesDir))) ||
            (operation == Operation::Stop && !data.isEmpty())) {
            return QStringLiteral("Invalid reply data from the service.");
        }
    }
    return {};
}

bool validCaptureLabel(const QString &name)
{
    return !name.isEmpty() && name.size() <= 64 && name.front() != u'-' &&
           std::ranges::all_of(name, [](QChar ch) {
               return (ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') ||
                      (ch >= u'0' && ch <= u'9') || ch == u'-' || ch == u'_';
           });
}

int runCaptureMode(int argc, char **argv)
{
    QTextStream diagnostic(stderr);
    QStringList args;
    args.reserve(argc);
    for (int index = 0; index < argc; ++index) {
        args.append(QString::fromLocal8Bit(argv[index]));
    }
    QCommandLineParser parser;
    const QCommandLineOption capturePad(QStringLiteral("capture-pad"));
    const QCommandLineOption captureWorker(QStringLiteral("capture-pad-worker"));
    const QCommandLineOption label(QStringLiteral("label"), {}, QStringLiteral("name"));
    const QCommandLineOption seconds(QStringLiteral("seconds"), {}, QStringLiteral("seconds"),
                                     QStringLiteral("8"));
    parser.addOptions({capturePad, captureWorker, label, seconds});
    if (!parser.parse(args) || !parser.positionalArguments().isEmpty() ||
        (parser.isSet(capturePad) == parser.isSet(captureWorker))) {
        diagnostic << "Use only --capture-pad --label NAME [--seconds 2..15]." << Qt::endl;
        return 2;
    }
    const auto name = parser.value(label);
    bool durationValid = false;
    const int duration = parser.value(seconds).toInt(&durationValid);
    if (!validCaptureLabel(name) || !durationValid || duration < 2 || duration > 15) {
        diagnostic << "Use only --capture-pad --label NAME [--seconds 2..15]." << Qt::endl;
        return 2;
    }
    return parser.isSet(captureWorker) ? xkeys::pad::runWorker(name, duration * 1000)
                                       : xkeys::pad::capture(name, duration * 1000);
}

} // namespace

int main(int argc, char **argv)
{
    const auto hasArg = [argc, argv](std::string_view flag) {
        return std::any_of(argv + 1, argv + argc,
                           [flag](const char *value) { return flag == value; });
    };
    const bool wantsHelp = hasArg("--help") || hasArg("-h") || hasArg("--help-all");
    if (!wantsHelp && (hasArg("--capture-pad") || hasArg("--capture-pad-worker"))) {
        return runCaptureMode(argc, argv);
    }

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("xkeysd"));
    QTextStream diagnostic(stderr);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("xkeys demo service, physical Test service, and explicit pad observation"));
    parser.addHelpOption();
    const QCommandLineOption demo(QStringLiteral("demo"),
                                  QStringLiteral("Run the synthetic demo."));
    const QCommandLineOption hardwareTest(
        QStringLiteral("hardware-test"),
        QStringLiteral("Run the physical Tartarus Test-only service (no output injection)."));
    const QCommandLineOption live(
        QStringLiteral("live"),
        QStringLiteral("Run the physical Tartarus service with Test and virtual keyboard output."));
    const QCommandLineOption stop(QStringLiteral("stop"), QStringLiteral("Stop the service."));
    const QCommandLineOption socket(QStringLiteral("socket"),
                                    QStringLiteral("Use a private absolute socket path."),
                                    QStringLiteral("path"));
    const QCommandLineOption profilesDir(QStringLiteral("profiles-dir"),
                                         QStringLiteral("Use an absolute profiles directory."),
                                         QStringLiteral("path"));
    const QCommandLineOption capturePad(
        QStringLiteral("capture-pad"),
        QStringLiteral("Observe one physical Tartarus control; no output injection."));
    const QCommandLineOption label(
        QStringLiteral("label"),
        QStringLiteral(
            "Physical control being observed (1-64 letters, digits, underscores or hyphens)."),
        QStringLiteral("name"));
    const QCommandLineOption seconds(QStringLiteral("seconds"),
                                     QStringLiteral("Capture duration, 2-15 seconds (default 8)."),
                                     QStringLiteral("seconds"), QStringLiteral("8"));
    parser.addOptions(
        {demo, hardwareTest, live, stop, socket, profilesDir, capturePad, label, seconds});
    parser.process(app);

    if (parser.isSet(label) || parser.isSet(seconds)) {
        diagnostic << "--label and --seconds require --capture-pad." << Qt::endl;
        return 2;
    }

    const bool demoMode = parser.isSet(demo);
    const bool testOnlyMode = parser.isSet(hardwareTest);
    const bool liveMode = parser.isSet(live);
    const int modeCount =
        static_cast<int>(demoMode) + static_cast<int>(testOnlyMode) + static_cast<int>(liveMode);
    if (modeCount != 1 || !parser.positionalArguments().isEmpty()) {
        diagnostic << "xkeysd requires --demo, --hardware-test, or --live. Use --help for usage."
                   << Qt::endl;
        return 2;
    }

    const bool physicalMode = testOnlyMode || liveMode;
    if (physicalMode && !xkeys::linux_input::isRegularUser()) {
        diagnostic << "Run the physical service as the normal desktop user." << Qt::endl;
        return 2;
    }

    if (parser.isSet(socket) && parser.value(socket).isEmpty()) {
        diagnostic << "--socket requires a private absolute path." << Qt::endl;
        return 2;
    }
    QString error;
    const QString endpoint = physicalMode ? serviceEndpoint(parser.value(socket), error)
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
        physicalMode ? serviceProfilesDir(parser.value(profilesDir), parser.value(socket), error)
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
        diagnostic << (physicalMode
                           ? "Cannot lock the service socket. A service may already be running."
                           : "Cannot lock the demo socket. A service may already be running.")
                   << Qt::endl;
        return 1;
    }
    if (!prepareListener(endpoint, error)) {
        diagnostic << error << Qt::endl;
        return 1;
    }

    if (physicalMode) {
        auto output = liveMode ? xkeys::pad::createLinuxOutputDevice() : nullptr;
        TestServer server(endpoint, storage, xkeys::pad::createLinuxDevicePort(), sameUserPeer,
                          std::move(output));
        if (!server.error().isEmpty()) {
            diagnostic << server.error() << Qt::endl;
            return 1;
        }
        QObject::connect(&server, &TestServer::stopped, &app, &QCoreApplication::quit);
        return QCoreApplication::exec();
    }

    DemoServer server(endpoint, storage);
    if (!server.error().isEmpty()) {
        diagnostic << server.error() << Qt::endl;
        return 1;
    }
    return QCoreApplication::exec();
}
