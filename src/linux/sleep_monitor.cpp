#include "sleep_monitor.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusUnixFileDescriptor>

namespace xkeys::pad
{
namespace
{

constexpr int inhibitTimeoutMs = 2000;

QString logindService() { return QStringLiteral("org.freedesktop.login1"); }
QString logindPath() { return QStringLiteral("/org/freedesktop/login1"); }
QString logindInterface() { return QStringLiteral("org.freedesktop.login1.Manager"); }

class LogindSleepMonitor final : public SleepMonitor
{
    Q_OBJECT

  public:
    explicit LogindSleepMonitor(QObject *parent = nullptr) : SleepMonitor(parent)
    {
        QDBusConnection bus = QDBusConnection::systemBus();
        if (!bus.isConnected()) {
            return;
        }
        m_active =
            bus.connect(logindService(), logindPath(), logindInterface(),
                        QStringLiteral("PrepareForSleep"), this, SLOT(onPrepareForSleep(bool)));
        if (m_active) {
            acquireInhibitor();
        }
    }

    ~LogindSleepMonitor() override
    {
        releaseInhibitor();
        if (m_active) {
            QDBusConnection bus = QDBusConnection::systemBus();
            if (bus.isConnected()) {
                bus.disconnect(logindService(), logindPath(), logindInterface(),
                               QStringLiteral("PrepareForSleep"), this,
                               SLOT(onPrepareForSleep(bool)));
            }
            m_active = false;
        }
    }

    bool isActive() const override { return m_active; }

  private slots:
    void onPrepareForSleep(bool sleeping)
    {
        m_sleeping = sleeping;
        if (sleeping) {
            // Emit synchronously first so LiveSession flushes virtual key-ups and releases grabs
            // before we close the systemd-logind delay inhibitor file descriptor.
            emit prepareForSleep(true);
            releaseInhibitor();
            return;
        }
        emit prepareForSleep(false);
        acquireInhibitor();
    }

    void onInhibitFinished(QDBusPendingCallWatcher *watcher)
    {
        if (m_inhibitWatcher == watcher) {
            m_inhibitWatcher = nullptr;
        }
        const QDBusPendingReply<QDBusUnixFileDescriptor> reply(*watcher);
        watcher->deleteLater();
        if (!m_active || m_sleeping || !reply.isValid()) {
            return;
        }
        const QDBusUnixFileDescriptor fd = reply.value();
        if (fd.isValid()) {
            m_inhibitFd = fd;
        }
    }

  private:
    void acquireInhibitor()
    {
        if (!m_active || m_sleeping || m_inhibitFd.isValid() || m_inhibitWatcher) {
            return;
        }
        QDBusConnection bus = QDBusConnection::systemBus();
        if (!bus.isConnected()) {
            return;
        }
        QDBusMessage call = QDBusMessage::createMethodCall(
            logindService(), logindPath(), logindInterface(), QStringLiteral("Inhibit"));
        call << QStringLiteral("sleep") << QStringLiteral("xkeys")
             << QStringLiteral("Release virtual keyboard output before suspend")
             << QStringLiteral("delay");
        const QDBusPendingCall pending = bus.asyncCall(call, inhibitTimeoutMs);
        m_inhibitWatcher = new QDBusPendingCallWatcher(pending, this);
        connect(m_inhibitWatcher, &QDBusPendingCallWatcher::finished, this,
                &LogindSleepMonitor::onInhibitFinished);
    }

    void releaseInhibitor()
    {
        if (m_inhibitWatcher) {
            m_inhibitWatcher->disconnect(this);
            m_inhibitWatcher->deleteLater();
            m_inhibitWatcher = nullptr;
        }
        m_inhibitFd = {};
    }

    bool m_active = false;
    bool m_sleeping = false;
    QDBusUnixFileDescriptor m_inhibitFd;
    QDBusPendingCallWatcher *m_inhibitWatcher = nullptr;
};

} // namespace

std::unique_ptr<SleepMonitor> createLogindSleepMonitor(QObject *parent)
{
    return std::make_unique<LogindSleepMonitor>(parent);
}

} // namespace xkeys::pad

#include "sleep_monitor.moc"
