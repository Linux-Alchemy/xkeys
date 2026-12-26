#pragma once

#include "core/profile_store.h"
#include "core/remapper.h"
#include "ipc/protocol.h"
#include "linux/event_io.h"

#include <QLocalServer>
#include <QObject>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

class QLocalSocket;

namespace xkeys
{

class DemoSession
{
  public:
    explicit DemoSession(const QString &profilesDir);
    QJsonObject handle(const QLocalSocket &peer, const ipc::Request &request);
    void disconnect(const QLocalSocket &peer);

  private:
    QJsonObject mutate(const ipc::Request &request);
    QJsonObject stateData() const;
    QJsonObject profilesReply(const QString &id) const;
    QJsonObject saveProfile(const QString &id, Profile profile, Revision expected);
    QJsonObject useProfile(const ipc::Request &request);
    QJsonObject input(const ipc::Request &request);

    QString m_profilesDir;
    ProfileStore m_store;
    Remapper m_remapper;
    ipc::Snapshot m_state;
    const QLocalSocket *m_owner = nullptr;
};

class TestSession : public QObject
{
    Q_OBJECT

  public:
    TestSession(const QString &profilesDir, std::unique_ptr<pad::DevicePort> port,
                std::unique_ptr<pad::OutputDevice> output = nullptr, QObject *parent = nullptr);
    ~TestSession() override;

    QJsonObject handle(const QLocalSocket &peer, const ipc::Request &request);
    void disconnect(const QLocalSocket &peer);

    Result<void> activate(const ProfileId &profileId, Revision expected);
    Result<void> enterTest(const ProfileId &profileId, Revision expected);
    Result<void> resumeTest();
    Result<void> deactivate();
    ipc::Snapshot snapshot() const;
    const QLocalSocket *owner() const { return m_owner; }
    void pollReconnect();

  signals:
    void eventReady(const xkeys::ipc::ServerEvent &event);

  private:
    QJsonObject mutate(const ipc::Request &request);
    QJsonObject stateData() const;
    QJsonObject profilesReply(const QString &id) const;
    QJsonObject saveProfile(const QString &id, Profile profile, Revision expected);
    QJsonObject editProfile(const ipc::Request &request);
    void releaseOwnedOutput();
    void handleOutputWriteFailure(const QString &reason, const QList<int> &preOwned,
                                  const OutputBatch &failedBatch);
    void onControlEvent(const ControlEvent &event);
    void onDecodeError(const QString &reason);
    void onDeviceLost(const QString &reason);
    void emitStateChanged();

    QString m_profilesDir;
    ProfileStore m_store;
    std::unique_ptr<pad::DevicePort> m_port;
    std::unique_ptr<pad::OutputDevice> m_output;
    Remapper m_remapper;
    std::optional<Profile> m_activeProfile;
    ipc::Mode m_activeIntent = ipc::Mode::Inactive;
    ipc::Snapshot m_state;
    const QLocalSocket *m_owner = nullptr;
};

using PeerAuthorizer = std::function<bool(const QLocalSocket &)>;

class TestServer : public QObject
{
    Q_OBJECT

  public:
    TestServer(const QString &endpoint, const QString &profilesDir,
               std::unique_ptr<pad::DevicePort> port, PeerAuthorizer authorizer = {},
               std::unique_ptr<pad::OutputDevice> output = nullptr, QObject *parent = nullptr);
    ~TestServer() override;

    QString error() const { return m_error; }
    TestSession &session() { return m_session; }

  signals:
    void stopped();

  private:
    struct Peer {
        QLocalSocket *socket = nullptr;
        QTimer *deadline = nullptr;
        bool greeted = false;
    };

    static constexpr int maxPeers = 16;

    void acceptPeers();
    void consume(QLocalSocket &socket);
    void broadcast(const ipc::ServerEvent &event, const QLocalSocket *exclude = nullptr);
    void updateReconnectTimer();
    void stop(QLocalSocket &socket, const QString &id);

    QString m_error;
    TestSession m_session;
    PeerAuthorizer m_authorizer;
    QList<Peer> m_peers;
    QLocalServer m_server;
    QTimer m_reconnectTimer;
};

} // namespace xkeys
