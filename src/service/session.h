#pragma once

#include "core/profile_store.h"
#include "core/remapper.h"
#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "linux/device_discovery.h"
#include "linux/sleep_monitor.h"
#include "linux/tartarus_port.h"
#include "linux/uinput_output.h"

#include <QLocalServer>
#include <QObject>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

class QLocalSocket;

namespace xkeys
{

class Session : public QObject
{
    Q_OBJECT

  public:
    explicit Session(QObject *parent = nullptr) : QObject(parent) {}
    ~Session() override = default;

    virtual QJsonObject handle(const QLocalSocket &peer, const ipc::Request &request) = 0;
    virtual void disconnect(const QLocalSocket &peer) = 0;
    virtual ipc::Snapshot snapshot() const = 0;
    virtual const QLocalSocket *owner() const = 0;
    virtual bool pushesEvents() const { return false; }
    virtual bool needsReconnectPolling() const { return false; }
    virtual void pollReconnect() {}
    virtual void shutdown() {}

  signals:
    void eventReady(const xkeys::ipc::ServerEvent &event);
};

class DemoSession final : public Session
{
    Q_OBJECT

  public:
    explicit DemoSession(const QString &profilesDir, QObject *parent = nullptr);
    QJsonObject handle(const QLocalSocket &peer, const ipc::Request &request) override;
    void disconnect(const QLocalSocket &peer) override;
    ipc::Snapshot snapshot() const override;
    const QLocalSocket *owner() const override { return m_owner; }

  private:
    QJsonObject mutate(const ipc::Request &request);
    QJsonObject stateData() const;
    QJsonObject useProfile(const ipc::Request &request);
    QJsonObject input(const ipc::Request &request);

    QString m_profilesDir;
    ProfileStore m_store;
    Remapper m_remapper;
    ipc::Snapshot m_state;
    const QLocalSocket *m_owner = nullptr;
};

class LiveSession final : public Session
{
    Q_OBJECT

  public:
    LiveSession(const QString &profilesDir, std::unique_ptr<pad::DevicePort> port,
                std::unique_ptr<pad::OutputDevice> output = nullptr,
                std::unique_ptr<pad::SleepMonitor> sleepMonitor = nullptr,
                QString initialReason = {},
                std::unique_ptr<pad::DeviceDiscovery> discovery = nullptr,
                QObject *parent = nullptr);
    ~LiveSession() override;

    QJsonObject handle(const QLocalSocket &peer, const ipc::Request &request) override;
    void disconnect(const QLocalSocket &peer) override;

    Result<void> activate(const ProfileId &profileId, Revision expected);
    Result<void> enterTest(const ProfileId &profileId, Revision expected);
    Result<void> resumeTest();
    Result<void> recover();
    Result<void> deactivate();
    ipc::Snapshot snapshot() const override;
    const QLocalSocket *owner() const override { return m_owner; }
    bool pushesEvents() const override { return true; }
    bool needsReconnectPolling() const override;
    void pollReconnect() override;
    void shutdown() override;

  private:
    // Verifies neutrality when already acquired or acquires the pad.
    // Returns true if newly acquired during this call, false if already acquired.
    Result<bool> ensurePadNeutralOrAcquire(const QString &heldConflictMessage);
    QJsonObject mutate(const ipc::Request &request);
    QJsonObject stateData() const;
    QJsonObject editProfile(const ipc::Request &request);
    void releaseOwnedOutput();
    void handleOutputWriteFailure(const QString &reason, const QList<int> &preOwned,
                                  const OutputBatch &failedBatch);
    void onControlEvent(const ControlEvent &event);
    void onDecodeError(const QString &reason);
    void onSyncDropped(const QString &reason);
    void onDeviceLost(const QString &reason);
    void onPrepareForSleep(bool sleeping);
    void onDevicesChanged();
    void emitStateChanged();

    QString m_profilesDir;
    ProfileStore m_store;
    std::unique_ptr<pad::DevicePort> m_port;
    std::unique_ptr<pad::OutputDevice> m_output;
    std::unique_ptr<pad::SleepMonitor> m_sleepMonitor;
    std::unique_ptr<pad::DeviceDiscovery> m_discovery;
    Remapper m_remapper;
    std::optional<Profile> m_activeProfile;
    ipc::Mode m_activeIntent = ipc::Mode::Inactive;
    bool m_suspended = false;
    bool m_editNeedsTartarus = false;
    ipc::Snapshot m_state;
    const QLocalSocket *m_owner = nullptr;
};

using PeerAuthorizer = std::function<bool(const QLocalSocket &)>;

class ServiceServer final : public QObject
{
    Q_OBJECT

  public:
    ServiceServer(const QString &endpoint, std::unique_ptr<Session> session,
                  PeerAuthorizer authorizer = ipc::sameUserPeer, QObject *parent = nullptr);
    ServiceServer(const QString &endpoint, const QString &profilesDir,
                  std::unique_ptr<pad::DevicePort> port,
                  PeerAuthorizer authorizer = ipc::sameUserPeer,
                  std::unique_ptr<pad::OutputDevice> output = nullptr, QObject *parent = nullptr);
    ~ServiceServer() override;

    QString error() const { return m_error; }
    Session &session() { return *m_session; }
    LiveSession *liveSession() { return qobject_cast<LiveSession *>(m_session.get()); }
    void shutdown();

  signals:
    void stopped();

  private:
    struct Peer {
        QLocalSocket *socket = nullptr;
        QTimer *deadline = nullptr;
        bool greeted = false;
        bool subscribedDevices = false;
    };

    static constexpr int maxPeers = 16;

    void acceptPeers();
    void consume(QLocalSocket &socket);
    void broadcast(const ipc::ServerEvent &event, const QLocalSocket *exclude = nullptr);
    void updateReconnectTimer();
    void stop(QLocalSocket &socket, const QString &id);
    void emitStoppedOnce();

    QString m_error;
    std::unique_ptr<Session> m_session;
    PeerAuthorizer m_authorizer;
    QList<Peer> m_peers;
    QLocalServer m_server;
    QTimer m_reconnectTimer;
    bool m_stopping = false;
    bool m_stoppedEmitted = false;
};

} // namespace xkeys
