#pragma once

#include "ipc/protocol.h"

#include <QElapsedTimer>
#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QVariantList>

#include <optional>
#include <utility>

namespace xkeys
{

struct ServiceReply {
    ipc::Operation operation = ipc::Operation::Hello;
    std::optional<Profile> profile;
    std::optional<ipc::Snapshot> snapshot;
    std::optional<Resolution> resolution;
    std::optional<QVariantList> profiles;
    std::optional<QList<DiscoveredDevice>> devices;
};

class ServiceClient : public QObject
{
    Q_OBJECT

  public:
    enum class State { Disconnected, Connecting, Handshake, Ready };
    enum class ServiceMode { Demo, Live };

    explicit ServiceClient(QObject *parent = nullptr);
    ~ServiceClient() override;

    void start(const QString &socketPath = {}, const QString &profilesDir = {},
               ServiceMode mode = ServiceMode::Demo);
    void reconnect();
    void send(ipc::Operation operation, const QJsonObject &args = {});
    void sendSequence(ipc::Operation first, const QJsonObject &firstArgs, ipc::Operation second,
                      const QJsonObject &secondArgs);

    State state() const { return m_state; }
    ServiceMode mode() const { return m_mode; }
    bool connected() const { return m_state == State::Ready; }
    bool pending() const { return m_pending.has_value(); }
    QString statusText() const;

  signals:
    void stateChanged();
    void pendingChanged();
    void ready();
    void transportFailed(const QString &error, bool unexpectedFromReady, bool peerDisconnected);
    void stopped();
    void replyError(ipc::Operation operation, const QString &error);
    void replyReceived(const ServiceReply &reply);
    void eventReceived(const xkeys::ipc::ServerEvent &event);

  private:
    void setState(State state);
    void fail(const QString &error, bool peerDisconnected = false);
    void tryConnect();
    void handleSocketError(QLocalSocket::LocalSocketError error);
    void readReplies();
    void clearPending();
    std::optional<ServiceReply> decodeReply(const ipc::Request &request,
                                            const QJsonObject &data) const;

    State m_state = State::Disconnected;
    ServiceMode m_mode = ServiceMode::Demo;
    QString m_socketOverride;
    QString m_profilesOverride;
    QString m_endpoint;
    QString m_profilesDir;
    std::optional<ipc::Request> m_pending;
    std::optional<std::pair<ipc::Operation, QJsonObject>> m_queued;
    bool m_launched = false;
    bool m_helloVerified = false;
    QElapsedTimer m_startClock;
    QTimer m_retry;
    QTimer m_deadline;
    QLocalSocket m_socket;
};

} // namespace xkeys
