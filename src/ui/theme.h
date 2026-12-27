#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QVariantMap>

#include <memory>

namespace xkeys
{

struct ThemeSnapshot {
    QHash<QString, QColor> colors;
    bool light = false;
    int baseFontSize = 12;
    bool valid = false;
    bool usingFallback = true;
    QString status;

    QColor color(const QString &key) const;
    QColor accentForeground() const;

    bool operator==(const ThemeSnapshot &) const = default;
};

class ThemeReader
{
  public:
    static QString defaultStateRoot();
    static QString defaultConfigRoot();
    static ThemeSnapshot fallbackSnapshot(const QString &status = {});

    ThemeSnapshot read(const QString &stateRoot, const QString &configRoot = {}) const;
};

class Theme : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Theme is provided by the application.")

    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QColor surface READ surface NOTIFY changed)
    Q_PROPERTY(QColor surfaceHover READ surfaceHover NOTIFY changed)
    Q_PROPERTY(QColor selection READ selection NOTIFY changed)
    Q_PROPERTY(QColor muted READ muted NOTIFY changed)
    Q_PROPERTY(QColor border READ border NOTIFY changed)
    Q_PROPERTY(QColor green READ green NOTIFY changed)
    Q_PROPERTY(QColor yellow READ yellow NOTIFY changed)
    Q_PROPERTY(QColor orange READ orange NOTIFY changed)
    Q_PROPERTY(QColor red READ red NOTIFY changed)
    Q_PROPERTY(QColor cyan READ cyan NOTIFY changed)
    Q_PROPERTY(QVariantMap colors READ colors NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)
    Q_PROPERTY(int textSize READ textSize NOTIFY changed)
    Q_PROPERTY(bool usingFallback READ usingFallback NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed)

  public:
    // Default constructor stays strictly offline (fallback palette only, zero host I/O) for tests.
    explicit Theme(QObject *parent = nullptr);
    static std::unique_ptr<Theme> createHostTheme(QObject *parent = nullptr);
    Theme(const QString &stateRoot, const QString &configRoot = {}, const QString &hyprctl = {},
          const QString &hyprlandEvents = {}, QObject *parent = nullptr);
    ~Theme() override;

    void watch();
    void reload();

    ThemeSnapshot snapshot() const { return m_snapshot; }
    QColor accent() const { return m_snapshot.color(QStringLiteral("accent")); }
    QColor accentForeground() const { return m_snapshot.accentForeground(); }
    QColor background() const { return m_snapshot.color(QStringLiteral("background")); }
    QColor foreground() const { return m_snapshot.color(QStringLiteral("foreground")); }
    QColor surface() const { return m_snapshot.color(QStringLiteral("surface")); }
    QColor surfaceHover() const { return m_snapshot.color(QStringLiteral("surfaceHover")); }
    QColor selection() const { return m_snapshot.color(QStringLiteral("selection")); }
    QColor muted() const { return m_snapshot.color(QStringLiteral("muted")); }
    QColor border() const { return m_snapshot.color(QStringLiteral("border")); }
    QColor green() const { return m_snapshot.color(QStringLiteral("green")); }
    QColor yellow() const { return m_snapshot.color(QStringLiteral("yellow")); }
    QColor orange() const { return m_snapshot.color(QStringLiteral("orange")); }
    QColor red() const { return m_snapshot.color(QStringLiteral("red")); }
    QColor cyan() const { return m_snapshot.color(QStringLiteral("cyan")); }
    QVariantMap colors() const;
    bool light() const { return m_snapshot.light; }
    int radius() const { return m_radius; }
    int textSize() const { return m_snapshot.baseFontSize; }
    bool usingFallback() const { return m_snapshot.usingFallback; }
    QString statusText() const { return m_statusText; }

  signals:
    void changed();

  private:
    void rearmWatcher();
    void refreshRounding();
    void consumeEventBytes();

    ThemeReader m_reader;
    QString m_stateRoot;
    QString m_configRoot;
    QString m_hyprctl;
    QString m_eventsSocket;
    bool m_offline = false;
    ThemeSnapshot m_snapshot;
    QString m_statusText;
    bool m_hasValidTheme = false;
    bool m_watching = false;
    int m_radius = 0;
    bool m_roundingAgain = false;
    QByteArray m_roundingStdout;
    bool m_roundingOverflow = false;
    QByteArray m_eventBuffer;

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QProcess m_roundingProcess;
    QTimer m_roundingTimeout;
    QLocalSocket m_events;
    QTimer m_reconnect;
};

} // namespace xkeys
