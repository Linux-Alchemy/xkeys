#include "service_client.h"

#include "core/profile_store.h"
#include "ipc/endpoint.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QProcess>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace xkeys
{

using namespace ipc;

namespace
{
bool refreshProfilesAfter(Operation operation)
{
    return operation == Operation::CreateProfile || operation == Operation::RenameProfile ||
           operation == Operation::SaveProfile || operation == Operation::DeleteProfile;
}

bool returnsProfile(Operation operation)
{
    return operation == Operation::CreateProfile || operation == Operation::LoadProfile ||
           operation == Operation::SaveProfile || operation == Operation::RenameProfile ||
           operation == Operation::Edit;
}
} // namespace

ServiceClient::ServiceClient(QObject *parent) : QObject(parent)
{
    m_socket.setReadBufferSize(maxFrameBytes + 1);
    m_retry.setInterval(10);
    m_deadline.setSingleShot(true);

    connect(&m_retry, &QTimer::timeout, this, &ServiceClient::tryConnect);
    connect(&m_deadline, &QTimer::timeout, this,
            [this] { fail(QStringLiteral("The service did not reply in time.")); });
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        m_retry.stop();
        if (!sameUserPeer(m_socket)) {
            fail(QStringLiteral("Refusing to connect to a service owned by another user."));
            return;
        }
        m_helloVerified = false;
        setState(State::Handshake);
        send(Operation::Hello);
    });
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        if (m_state == State::Handshake || m_state == State::Ready) {
            fail(QStringLiteral("The service disconnected."), true);
        }
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, &ServiceClient::handleSocketError);
    connect(&m_socket, &QLocalSocket::readyRead, this, &ServiceClient::readReplies);
}

ServiceClient::~ServiceClient()
{
    m_retry.stop();
    m_deadline.stop();
    m_socket.disconnect(this);
    m_socket.abort();
}

void ServiceClient::start(const QString &socketPath, const QString &profilesDir, ServiceMode mode)
{
    setState(State::Disconnected);
    clearPending();
    m_retry.stop();
    m_socket.abort();
    m_mode = mode;
    m_socketOverride = socketPath;
    m_profilesOverride = profilesDir;
    m_launched = false;
    m_helloVerified = false;

    QString error;
    const bool live = m_mode == ServiceMode::Live;
    m_endpoint = live ? serviceEndpoint(socketPath, error) : demoEndpoint(socketPath, error);
    if (m_endpoint.isEmpty()) {
        emit transportFailed(error, false, false);
        return;
    }
    m_profilesDir = live ? serviceProfilesDir(profilesDir, socketPath, error)
                         : demoProfilesDir(profilesDir, socketPath, error);
    if (m_profilesDir.isEmpty()) {
        emit transportFailed(error, false, false);
        return;
    }

    m_startClock.start();
    m_retry.setInterval(10);
    setState(State::Connecting);
    m_retry.start();
    tryConnect();
}

void ServiceClient::reconnect()
{
    if (m_state == State::Disconnected) {
        const QString socketPath = m_socketOverride;
        const QString profilesDir = m_profilesOverride;
        const ServiceMode mode = m_mode;
        start(socketPath, profilesDir, mode);
    }
}

QString ServiceClient::statusText() const
{
    switch (m_state) {
    case State::Disconnected:
        return QStringLiteral("Disconnected");
    case State::Connecting:
        return QStringLiteral("Connecting");
    case State::Handshake:
        return QStringLiteral("Checking service");
    case State::Ready:
        return QStringLiteral("Ready");
    }
    return {};
}

void ServiceClient::send(Operation operation, const QJsonObject &args)
{
    const bool alreadyPending = pending();
    m_pending = Request{QUuid::createUuid().toString(QUuid::WithoutBraces), operation, args};
    if (!alreadyPending) {
        emit pendingChanged();
    }
    m_deadline.start(timeoutMs);

    if (!sendFrame(m_socket, makeRequest(*m_pending))) {
        fail(QStringLiteral("Could not send the service request."));
    }
}

void ServiceClient::sendSequence(Operation first, const QJsonObject &firstArgs, Operation second,
                                 const QJsonObject &secondArgs)
{
    m_queued = {second, secondArgs};
    send(first, firstArgs);
}

void ServiceClient::setState(State state)
{
    if (m_state != state) {
        m_state = state;
        emit stateChanged();
    }
}

void ServiceClient::fail(const QString &error, bool peerDisconnected)
{
    const bool unexpectedFromReady = m_state == State::Ready;
    m_retry.stop();
    m_helloVerified = false;
    setState(State::Disconnected);
    clearPending();
    m_socket.abort();
    emit transportFailed(error, unexpectedFromReady, peerDisconnected);
}

void ServiceClient::tryConnect()
{
    if (m_startClock.elapsed() >= timeoutMs) {
        fail(QStringLiteral("The service did not start in time."));
        return;
    }
    if (m_startClock.elapsed() >= 250 && m_retry.interval() < 50) {
        m_retry.setInterval(50);
    } else if (m_startClock.elapsed() >= 60 && m_retry.interval() < 25) {
        m_retry.setInterval(25);
    }

    if (m_socket.state() == QLocalSocket::UnconnectedState) {
        const QString error = checkSocketPath(m_endpoint);
        if (!error.isEmpty()) {
            fail(error);
            return;
        }
        m_socket.connectToServer(m_endpoint);
    }
}

void ServiceClient::handleSocketError(QLocalSocket::LocalSocketError error)
{
    if (m_state == State::Disconnected) {
        return;
    }

    if (m_state == State::Connecting && (error == QLocalSocket::ServerNotFoundError ||
                                         error == QLocalSocket::ConnectionRefusedError)) {
        if (!m_launched) {
            m_launched = true;
            const QString service =
                QCoreApplication::applicationDirPath() + QStringLiteral("/xkeysd");
            const QString modeFlag =
                m_mode == ServiceMode::Live ? QStringLiteral("--live") : QStringLiteral("--demo");
            if (!QProcess::startDetached(service,
                                         {modeFlag, QStringLiteral("--socket"), m_endpoint,
                                          QStringLiteral("--profiles-dir"), m_profilesDir})) {
                fail(QStringLiteral("Could not launch the service."));
            }
        }
        return;
    }

    if (error != QLocalSocket::PeerClosedError) {
        fail(m_socket.errorString());
    }
}

void ServiceClient::readReplies()
{
    QJsonObject object;
    while (m_socket.state() == QLocalSocket::ConnectedState) {
        const Frame frame = readFrame(m_socket, object);
        if (frame == Frame::Incomplete) {
            return;
        }
        if (frame == Frame::Invalid) {
            fail(QStringLiteral("Unexpected reply from the service."));
            return;
        }

        ServerEvent serverEvent{};
        if (m_mode == ServiceMode::Live && m_helloVerified && parseEvent(object, serverEvent)) {
            emit eventReceived(serverEvent);
            continue;
        }

        QString error;
        QJsonObject data;
        if (!m_pending || !parseReply(object, *m_pending, error, data) ||
            (m_mode == ServiceMode::Demo && m_socket.bytesAvailable() != 0)) {
            fail(QStringLiteral("Unexpected reply from the service."));
            return;
        }

        const auto request = *m_pending;
        const Operation operation = request.operation;
        if (!error.isEmpty()) {
            if (m_state == State::Handshake) {
                fail(error);
                return;
            }
            clearPending();
            emit replyError(operation, error);
            continue;
        }
        if (operation == Operation::Hello) {
            const auto path = data.value(QStringLiteral("profilesDir")).toString();
            if (path.startsWith(u'/') && !path.contains(QChar::Null) && path != m_profilesDir) {
                fail(QStringLiteral("The service uses a different profiles directory. Stop it or "
                                    "use a separate socket."));
                return;
            }
            if (m_mode == ServiceMode::Live) {
                const auto cap = data.value(QStringLiteral("outputEnabled"));
                if (!cap.isBool()) {
                    fail(QStringLiteral("Unexpected handshake capability from the service."));
                    return;
                }
                if (!cap.toBool()) {
                    fail(QStringLiteral("A service without output capability is already running on "
                                        "this socket. Stop it before starting --live."));
                    return;
                }
            }
            m_helloVerified = true;
        }
        const auto decoded = decodeReply(request, data);
        if (!decoded) {
            fail(QStringLiteral("Unexpected reply data from the service."));
            return;
        }

        emit replyReceived(*decoded);

        if (operation == Operation::Hello || refreshProfilesAfter(operation)) {
            send(Operation::Profiles);
        } else if (operation == Operation::Profiles && m_state == State::Handshake) {
            send(Operation::Devices);
        } else if (m_queued) {
            const auto next = std::move(*m_queued);
            m_queued.reset();
            send(next.first, next.second);
        } else {
            if (operation == Operation::Devices && m_state == State::Handshake) {
                setState(State::Ready);
                emit ready();
            } else if (operation == Operation::Stop) {
                clearPending();
                setState(State::Disconnected);
                emit stopped();
                m_socket.disconnectFromServer();
                return;
            }
            clearPending();
        }
    }
}

void ServiceClient::clearPending()
{
    m_deadline.stop();
    m_queued.reset();
    if (m_pending) {
        m_pending.reset();
        emit pendingChanged();
    }
}

std::optional<ServiceReply> ServiceClient::decodeReply(const Request &request,
                                                       const QJsonObject &data) const
{
    ServiceReply reply;
    reply.operation = request.operation;
    const auto operation = request.operation;
    if (operation == Operation::Profiles) {
        const auto profiles = data.value(QStringLiteral("profiles"));
        if (data.size() != 1 || !profiles.isArray() || profiles.toArray().size() > 128) {
            return std::nullopt;
        }
        QVariantList entries;
        QSet<QString> ids;
        const auto list = profiles.toArray();
        for (const auto item : list) {
            const auto metadata = item.toObject();
            const auto id = metadata.value(QStringLiteral("id")).toString();
            if (!validMetadata(metadata) || ids.contains(id)) {
                return std::nullopt;
            }
            ids.insert(id);
            entries.append(metadata.toVariantMap());
        }
        reply.profiles = std::move(entries);
        return reply;
    }
    if (operation == Operation::Devices) {
        if (data.size() != 1) {
            return std::nullopt;
        }
        auto parsed = discoveredDevicesFromJson(data.value(QStringLiteral("devices")));
        if (!parsed) {
            return std::nullopt;
        }
        reply.devices = std::move(*parsed);
        return reply;
    }
    if (operation == Operation::Stop) {
        return data.isEmpty() ? std::optional<ServiceReply>(std::move(reply)) : std::nullopt;
    }

    const auto requestedId = request.args.value(QStringLiteral("profileId")).toString();
    const auto expected = request.args.value(QStringLiteral("expected")).toInteger();
    const bool hasProfileData = returnsProfile(operation);
    const bool hasStateData = !hasProfileData || operation == Operation::Edit;
    const qsizetype expectedSize = [&]() -> qsizetype {
        if (operation == Operation::Hello) {
            return m_mode == ServiceMode::Demo ? 2 : 3;
        }
        return (operation == Operation::Edit || operation == Operation::Input) ? 2 : 1;
    }();
    if (data.size() != expectedSize ||
        (operation == Operation::Hello &&
         data.value(QStringLiteral("profilesDir")) != m_profilesDir)) {
        return std::nullopt;
    }

    if (hasProfileData) {
        auto parsed = profileFromJson(data.value(QStringLiteral("profile")).toObject());
        if (!parsed || parsed.value().revision == 0) {
            return std::nullopt;
        }
        reply.profile = std::move(parsed.value());
        if (!requestedId.isEmpty() && reply.profile->id != requestedId) {
            return std::nullopt;
        }
        if (operation == Operation::CreateProfile) {
            Profile blank;
            if (request.args.contains(QStringLiteral("devices"))) {
                const auto devices =
                    createDevicesFromJson(request.args.value(QStringLiteral("devices")));
                if (!devices) {
                    return std::nullopt;
                }
                blank = makeBlankProfile(reply.profile->id,
                                         request.args.value(QStringLiteral("name")).toString(),
                                         *devices);
            } else {
                blank = makeBlankProfile(reply.profile->id,
                                         request.args.value(QStringLiteral("name")).toString());
            }
            blank.revision = 1;
            if (*reply.profile != blank) {
                return std::nullopt;
            }
        } else if (operation == Operation::SaveProfile) {
            auto sent = request.args.value(QStringLiteral("profile")).toObject();
            sent.insert(QStringLiteral("revision"), expected + 1);
            if (profileToJson(*reply.profile) != sent) {
                return std::nullopt;
            }
        } else if (operation == Operation::RenameProfile &&
                   (reply.profile->revision != expected + 1 ||
                    reply.profile->name != request.args.value(QStringLiteral("name")).toString())) {
            return std::nullopt;
        }
    }

    if (hasStateData) {
        reply.snapshot = snapshotFromJson(data.value(QStringLiteral("state")).toObject());
        if (!reply.snapshot) {
            return std::nullopt;
        }
        switch (operation) {
        case Operation::Activate:
            if (reply.snapshot->mode != Mode::Active || reply.snapshot->activeId != requestedId ||
                reply.snapshot->activeRevision != expected || reply.snapshot->activeLayer != 1 ||
                !reply.snapshot->heldControls.isEmpty() || !reply.snapshot->output.isEmpty()) {
                return std::nullopt;
            }
            break;
        case Operation::EnterTest:
            if (reply.snapshot->mode != Mode::Test || reply.snapshot->activeId != requestedId ||
                reply.snapshot->activeRevision != expected || reply.snapshot->activeLayer != 1 ||
                !reply.snapshot->heldControls.isEmpty() || !reply.snapshot->output.isEmpty()) {
                return std::nullopt;
            }
            break;
        case Operation::ResumeTest:
            if (reply.snapshot->mode != Mode::Test || reply.snapshot->activeLayer != 1 ||
                !reply.snapshot->heldControls.isEmpty() || !reply.snapshot->output.isEmpty()) {
                return std::nullopt;
            }
            break;
        case Operation::Edit:
            if (reply.snapshot->mode != Mode::Edit ||
                reply.snapshot->editProfileId != reply.profile->id) {
                return std::nullopt;
            }
            break;
        case Operation::Deactivate:
            if (reply.snapshot->mode != Mode::Inactive) {
                return std::nullopt;
            }
            break;
        case Operation::Reset:
            if (!reply.snapshot->heldControls.isEmpty() || reply.snapshot->activeLayer != 1 ||
                std::ranges::any_of(reply.snapshot->output, [](const auto &event) {
                    return event.transition != KeyTransition::Up;
                })) {
                return std::nullopt;
            }
            break;
        case Operation::DeleteProfile:
            if (reply.snapshot->activeId == requestedId ||
                reply.snapshot->editProfileId == requestedId) {
                return std::nullopt;
            }
            break;
        default:
            break;
        }
    }

    if (operation == Operation::Input) {
        reply.resolution = resolutionFromJson(data.value(QStringLiteral("resolution")).toObject());
        if (!reply.resolution || reply.snapshot->mode != Mode::Active ||
            reply.resolution->control != request.args.value(QStringLiteral("control")).toString()) {
            return std::nullopt;
        }
    }
    return reply;
}

} // namespace xkeys
