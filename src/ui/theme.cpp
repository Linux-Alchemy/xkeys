#include "theme.h"

#include "hyprland_context.h"
#include "ipc/endpoint.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace xkeys
{

namespace
{

constexpr qint64 maxThemeBytes = 64 * 1024;
constexpr qint64 maxRoundingStdoutBytes = 16 * 1024;
constexpr qint64 maxEventLineBytes = 8 * 1024;
constexpr int minFontSize = 10;
constexpr int maxFontSize = 24;
constexpr int defaultFontSize = 12;
constexpr int maxRoundingRadius = 32;

const QHash<QString, QColor> &fallbackPalette()
{
    static const QHash<QString, QColor> palette{
        {QStringLiteral("accent"), QColor(QStringLiteral("#ffd60a"))},
        {QStringLiteral("background"), QColor(QStringLiteral("#0e0e10"))},
        {QStringLiteral("foreground"), QColor(QStringLiteral("#e6e6e9"))},
        {QStringLiteral("surface"), QColor(QStringLiteral("#18181c"))},
        {QStringLiteral("surfaceHover"), QColor(QStringLiteral("#232329"))},
        {QStringLiteral("selection"), QColor(QStringLiteral("#3a3a40"))},
        {QStringLiteral("muted"), QColor(QStringLiteral("#8a8a96"))},
        {QStringLiteral("border"), QColor(QStringLiteral("#33333a"))},
        {QStringLiteral("red"), QColor(QStringLiteral("#f7768e"))},
        {QStringLiteral("green"), QColor(QStringLiteral("#9ece6a"))},
        {QStringLiteral("yellow"), QColor(QStringLiteral("#e0af68"))},
        {QStringLiteral("orange"), QColor(QStringLiteral("#ff9e64"))},
        {QStringLiteral("blue"), QColor(QStringLiteral("#7aa2f7"))},
        {QStringLiteral("magenta"), QColor(QStringLiteral("#bb9af7"))},
        {QStringLiteral("cyan"), QColor(QStringLiteral("#7dcfff"))},
    };
    return palette;
}

const QList<QStringList> &colorAliases()
{
    static const QList<QStringList> aliases{
        {QStringLiteral("background"), QStringLiteral("bg"), QStringLiteral("color0")},
        {QStringLiteral("foreground"), QStringLiteral("fg"), QStringLiteral("color7")},
        {QStringLiteral("red"), QStringLiteral("color1")},
        {QStringLiteral("green"), QStringLiteral("color2")},
        {QStringLiteral("yellow"), QStringLiteral("color3")},
        {QStringLiteral("blue"), QStringLiteral("color4")},
        {QStringLiteral("magenta"), QStringLiteral("color5"), QStringLiteral("purple")},
        {QStringLiteral("cyan"), QStringLiteral("color6")},
        {QStringLiteral("muted"), QStringLiteral("color8"), QStringLiteral("dark_foreground")},
        {QStringLiteral("selection"), QStringLiteral("selection_background"),
         QStringLiteral("color8")},
        {QStringLiteral("orange"), QStringLiteral("yellow")},
    };
    return aliases;
}

bool isKnownColorKey(const QString &key)
{
    static const QSet<QString> known{
        QStringLiteral("accent"),
        QStringLiteral("background"),
        QStringLiteral("bg"),
        QStringLiteral("foreground"),
        QStringLiteral("fg"),
        QStringLiteral("selection"),
        QStringLiteral("selection_background"),
        QStringLiteral("selection_foreground"),
        QStringLiteral("lighter_background"),
        QStringLiteral("dark_foreground"),
        QStringLiteral("muted"),
        QStringLiteral("cursor"),
        QStringLiteral("red"),
        QStringLiteral("green"),
        QStringLiteral("yellow"),
        QStringLiteral("orange"),
        QStringLiteral("blue"),
        QStringLiteral("magenta"),
        QStringLiteral("purple"),
        QStringLiteral("cyan"),
        QStringLiteral("color0"),
        QStringLiteral("color1"),
        QStringLiteral("color2"),
        QStringLiteral("color3"),
        QStringLiteral("color4"),
        QStringLiteral("color5"),
        QStringLiteral("color6"),
        QStringLiteral("color7"),
        QStringLiteral("color8"),
        QStringLiteral("color9"),
        QStringLiteral("color10"),
        QStringLiteral("color11"),
        QStringLiteral("color12"),
        QStringLiteral("color13"),
        QStringLiteral("color14"),
        QStringLiteral("color15"),
    };
    return known.contains(key);
}

QColor blendColors(const QColor &base, const QColor &target, double weight)
{
    const double clamped = std::clamp(weight, 0.0, 1.0);
    const double inv = 1.0 - clamped;
    return QColor::fromRgbF(static_cast<float>(base.redF() * inv + target.redF() * clamped),
                            static_cast<float>(base.greenF() * inv + target.greenF() * clamped),
                            static_cast<float>(base.blueF() * inv + target.blueF() * clamped),
                            1.0F);
}

double relativeLuminance(const QColor &color)
{
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
           0.0722 * linear(color.blueF());
}

enum class ReadFileOutcome { Missing, Ok, Invalid };

ReadFileOutcome readBoundedRegularFile(const QString &path, QByteArray &outBytes, QString &reason)
{
    outBytes.clear();
    reason.clear();
    const QByteArray encoded = QFile::encodeName(path);
    const int fd = ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return ReadFileOutcome::Missing;
        }
        reason = QStringLiteral("Cannot open %1.").arg(QFileInfo(path).fileName());
        return ReadFileOutcome::Invalid;
    }

    struct stat metadata{};
    if (::fstat(fd, &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
        ::close(fd);
        reason = QStringLiteral("%1 is not a regular file.").arg(QFileInfo(path).fileName());
        return ReadFileOutcome::Invalid;
    }

    char buffer[4096];
    while (outBytes.size() <= maxThemeBytes) {
        const ssize_t chunk = ::read(fd, buffer,
                                     static_cast<std::size_t>(std::min<qint64>(
                                         sizeof(buffer), maxThemeBytes + 1 - outBytes.size())));
        if (chunk == 0) {
            break;
        }
        if (chunk < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            reason = QStringLiteral("Cannot read %1.").arg(QFileInfo(path).fileName());
            return ReadFileOutcome::Invalid;
        }
        outBytes.append(buffer, static_cast<qsizetype>(chunk));
    }
    ::close(fd);

    if (outBytes.size() > maxThemeBytes) {
        reason = QStringLiteral("%1 exceeds 64 KiB.").arg(QFileInfo(path).fileName());
        return ReadFileOutcome::Invalid;
    }
    if (outBytes.contains('\0')) {
        reason = QStringLiteral("%1 contains invalid binary data.").arg(QFileInfo(path).fileName());
        return ReadFileOutcome::Invalid;
    }
    return ReadFileOutcome::Ok;
}

std::optional<int> readShellFontSize(const QString &path)
{
    QByteArray bytes;
    QString ignored;
    if (readBoundedRegularFile(path, bytes, ignored) != ReadFileOutcome::Ok) {
        return std::nullopt;
    }

    static const QRegularExpression sectionRx(
        QStringLiteral(R"(^\s*\[\s*([A-Za-z0-9_.-]+)\s*\]\s*(?:#.*)?$)"));
    static const QRegularExpression sizeRx(
        QStringLiteral(R"(^\s*base-size\s*=\s*([0-9]+(?:\.[0-9]+)?)\s*(?:#.*)?$)"));

    QString currentSection;
    const auto lines = QString::fromUtf8(bytes).split(u'\n');
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(u'#')) {
            continue;
        }
        if (const auto sectionMatch = sectionRx.match(line); sectionMatch.hasMatch()) {
            currentSection = sectionMatch.captured(1);
            continue;
        }
        if (currentSection == QStringLiteral("font")) {
            if (const auto sizeMatch = sizeRx.match(line); sizeMatch.hasMatch()) {
                bool ok = false;
                const double value = sizeMatch.captured(1).toDouble(&ok);
                if (ok && std::isfinite(value)) {
                    const double clamped = std::clamp(value, static_cast<double>(minFontSize),
                                                      static_cast<double>(maxFontSize));
                    return static_cast<int>(std::lround(clamped));
                }
            }
        }
    }
    return std::nullopt;
}

QString resolveValidatedHyprlandSocket()
{
    const QString runtimeEnv = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString signature = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (runtimeEnv.isEmpty() || signature.isEmpty() || !QDir::isAbsolutePath(runtimeEnv) ||
        runtimeEnv.contains(QChar::Null) || signature.contains(QChar::Null)) {
        return {};
    }

    static const QRegularExpression signatureRx(QStringLiteral(R"re(^[A-Za-z0-9_.-]+$)re"));
    if (signature == QStringLiteral(".") || signature == QStringLiteral("..") ||
        !signatureRx.match(signature).hasMatch()) {
        return {};
    }

    const QString cleanRuntime = QDir::cleanPath(runtimeEnv);
    struct stat runtimeStat{};
    if (::lstat(QFile::encodeName(cleanRuntime).constData(), &runtimeStat) != 0 ||
        !S_ISDIR(runtimeStat.st_mode) || runtimeStat.st_uid != ::geteuid() ||
        (runtimeStat.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        return {};
    }

    const QString socketPath =
        cleanRuntime + QStringLiteral("/hypr/") + signature + QStringLiteral("/.socket2.sock");
    if (QFile::encodeName(socketPath).size() >=
        static_cast<qsizetype>(sizeof(sockaddr_un::sun_path))) {
        return {};
    }
    return socketPath;
}

QString nearestExistingAncestor(QString path)
{
    while (!path.isEmpty() && !QFileInfo::exists(path)) {
        const QString parent = QFileInfo(path).absolutePath();
        if (parent == path) {
            break;
        }
        path = parent;
    }
    return path;
}

} // namespace

QColor ThemeSnapshot::color(const QString &key) const
{
    if (const auto it = colors.constFind(key); it != colors.cend() && it.value().isValid()) {
        return it.value();
    }
    return fallbackPalette().value(key, fallbackPalette().value(QStringLiteral("foreground")));
}

QColor ThemeSnapshot::accentForeground() const
{
    return relativeLuminance(color(QStringLiteral("accent"))) > 0.179
               ? QColor(QStringLiteral("#111114"))
               : QColor(QStringLiteral("#f5f7fa"));
}

QString ThemeReader::defaultStateRoot()
{
    const QString env = qEnvironmentVariable("XDG_STATE_HOME");
    if (!env.isEmpty() && QDir::isAbsolutePath(env) && !env.contains(QChar::Null)) {
        return QDir::cleanPath(env);
    }
    return QDir::cleanPath(QDir::homePath() + QStringLiteral("/.local/state"));
}

QString ThemeReader::defaultConfigRoot()
{
    const QString env = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (!env.isEmpty() && QDir::isAbsolutePath(env) && !env.contains(QChar::Null)) {
        return QDir::cleanPath(env);
    }
    return QDir::cleanPath(QDir::homePath() + QStringLiteral("/.config"));
}

ThemeSnapshot ThemeReader::fallbackSnapshot(const QString &status)
{
    ThemeSnapshot snapshot;
    snapshot.colors = fallbackPalette();
    snapshot.light = false;
    snapshot.baseFontSize = defaultFontSize;
    snapshot.valid = false;
    snapshot.usingFallback = true;
    snapshot.status = status.isEmpty() ? QStringLiteral("Using fallback dark theme.") : status;
    return snapshot;
}

ThemeSnapshot ThemeReader::read(const QString &stateRoot, const QString &configRoot) const
{
    const QString effectiveState = stateRoot.isEmpty() ? defaultStateRoot() : stateRoot;
    const QString effectiveConfig = configRoot.isEmpty() ? defaultConfigRoot() : configRoot;
    const QString themeDir = QDir(effectiveState).filePath(QStringLiteral("omarchy/current/theme"));
    const QString colorsPath = QDir(themeDir).filePath(QStringLiteral("colors.toml"));

    QByteArray bytes;
    QString readReason;
    const ReadFileOutcome outcome = readBoundedRegularFile(colorsPath, bytes, readReason);
    if (outcome == ReadFileOutcome::Missing) {
        ThemeSnapshot missing =
            fallbackSnapshot(QStringLiteral("Omarchy theme not found; using fallback dark theme."));
        if (const auto userSize = readShellFontSize(
                QDir(effectiveConfig).filePath(QStringLiteral("omarchy/shell.toml")))) {
            missing.baseFontSize = *userSize;
        }
        return missing;
    }
    if (outcome == ReadFileOutcome::Invalid) {
        return fallbackSnapshot(readReason);
    }

    static const QRegularExpression sectionRx(QStringLiteral(R"re(^\s*\[[^\]]+\]\s*(?:#.*)?$)re"));
    static const QRegularExpression kvRx(QStringLiteral(
        R"re(^\s*([a-zA-Z0-9_]+)\s*=\s*(?:"([^"]*)"|'([^']*)'|(#?[^\s#]+))\s*(?:#.*)?$)re"));
    static const QRegularExpression hexRx(QStringLiteral(R"re(^#[0-9a-fA-F]{6}$)re"));

    QHash<QString, QColor> parsed;
    QHash<QString, QString> modes;
    const auto lines = QString::fromUtf8(bytes).split(u'\n');
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(u'#') || sectionRx.match(line).hasMatch()) {
            continue;
        }
        const auto match = kvRx.match(line);
        if (!match.hasMatch()) {
            return fallbackSnapshot(
                QStringLiteral("Malformed line in Omarchy colors.toml; using fallback theme."));
        }
        const QString key = match.captured(1).toLower();
        QString value = match.captured(2);
        if (value.isNull()) {
            value = match.captured(3);
        }
        if (value.isNull()) {
            value = match.captured(4);
        }

        if (hexRx.match(value).hasMatch()) {
            parsed.insert(key, QColor(value));
            continue;
        }
        if (key == QStringLiteral("mode") || key == QStringLiteral("theme_type")) {
            const QString lower = value.toLower();
            if (lower != QStringLiteral("light") && lower != QStringLiteral("dark")) {
                return fallbackSnapshot(
                    QStringLiteral("Invalid theme mode in Omarchy colors.toml."));
            }
            modes.insert(key, lower);
            continue;
        }
        if (isKnownColorKey(key)) {
            return fallbackSnapshot(
                QStringLiteral("Invalid colour value for '%1' in Omarchy colors.toml.").arg(key));
        }
    }

    for (const QStringList &names : colorAliases()) {
        for (qsizetype index = 1; index < names.size(); ++index) {
            if (!parsed.contains(names.first()) && parsed.contains(names[index])) {
                parsed.insert(names.first(), parsed.value(names[index]));
            }
        }
    }

    if (!parsed.contains(QStringLiteral("background")) ||
        !parsed.contains(QStringLiteral("foreground"))) {
        return fallbackSnapshot(
            QStringLiteral("Incomplete Omarchy colors.toml (missing background or foreground)."));
    }

    const QColor bg = parsed.value(QStringLiteral("background"));
    const QColor fg = parsed.value(QStringLiteral("foreground"));

    QString mode = modes.value(QStringLiteral("mode"), modes.value(QStringLiteral("theme_type")));
    if (mode.isEmpty() &&
        QFileInfo::exists(QDir(themeDir).filePath(QStringLiteral("light.mode")))) {
        mode = QStringLiteral("light");
    }
    if (mode.isEmpty()) {
        mode = (bg.red() + bg.green() + bg.blue() > 382) ? QStringLiteral("light")
                                                         : QStringLiteral("dark");
    }
    const bool light = mode == QStringLiteral("light");

    if (!parsed.contains(QStringLiteral("accent"))) {
        if (parsed.contains(QStringLiteral("blue"))) {
            parsed.insert(QStringLiteral("accent"), parsed.value(QStringLiteral("blue")));
        } else if (parsed.contains(QStringLiteral("cyan"))) {
            parsed.insert(QStringLiteral("accent"), parsed.value(QStringLiteral("cyan")));
        } else {
            parsed.insert(QStringLiteral("accent"),
                          fallbackPalette().value(QStringLiteral("accent")));
        }
    }

    QHash<QString, QColor> resolved = fallbackPalette();
    for (auto it = parsed.cbegin(); it != parsed.cend(); ++it) {
        resolved.insert(it.key(), it.value());
    }

    const QColor surface = parsed.contains(QStringLiteral("lighter_background"))
                               ? parsed.value(QStringLiteral("lighter_background"))
                               : blendColors(bg, fg, light ? 0.05 : 0.06);
    const QColor surfaceHover = blendColors(surface, fg, light ? 0.08 : 0.09);
    const QColor selection = parsed.contains(QStringLiteral("selection"))
                                 ? parsed.value(QStringLiteral("selection"))
                                 : blendColors(bg, fg, light ? 0.14 : 0.16);
    const QColor muted = parsed.contains(QStringLiteral("muted"))
                             ? parsed.value(QStringLiteral("muted"))
                             : blendColors(fg, bg, 0.38);
    const QColor border = blendColors(bg, fg, light ? 0.20 : 0.22);

    resolved.insert(QStringLiteral("surface"), surface);
    resolved.insert(QStringLiteral("surfaceHover"), surfaceHover);
    resolved.insert(QStringLiteral("selection"), selection);
    resolved.insert(QStringLiteral("muted"), muted);
    resolved.insert(QStringLiteral("border"), border);

    int fontSize = defaultFontSize;
    if (const auto themeSize =
            readShellFontSize(QDir(themeDir).filePath(QStringLiteral("shell.toml")))) {
        fontSize = *themeSize;
    }
    if (const auto userSize = readShellFontSize(
            QDir(effectiveConfig).filePath(QStringLiteral("omarchy/shell.toml")))) {
        fontSize = *userSize;
    }

    ThemeSnapshot snapshot;
    snapshot.colors = std::move(resolved);
    snapshot.light = light;
    snapshot.baseFontSize = fontSize;
    snapshot.valid = true;
    snapshot.usingFallback = false;
    snapshot.status.clear();
    return snapshot;
}

Theme::Theme(QObject *parent)
    : QObject(parent), m_offline(true), m_snapshot(ThemeReader::fallbackSnapshot())
{
}

std::unique_ptr<Theme> Theme::createHostTheme(QObject *parent)
{
    const QString socket = resolveValidatedHyprlandSocket();
    const QString hyprctl = socket.isEmpty() ? QString{} : resolveTrustedHyprctl();
    return std::make_unique<Theme>(ThemeReader::defaultStateRoot(),
                                   ThemeReader::defaultConfigRoot(), hyprctl, socket, parent);
}

Theme::Theme(const QString &stateRoot, const QString &configRoot, const QString &hyprctl,
             const QString &hyprlandEvents, QObject *parent)
    : QObject(parent),
      m_stateRoot(stateRoot.isEmpty() ? ThemeReader::defaultStateRoot() : stateRoot),
      m_configRoot(configRoot.isEmpty() ? ThemeReader::defaultConfigRoot() : configRoot),
      m_hyprctl(hyprctl), m_eventsSocket(hyprlandEvents),
      m_snapshot(ThemeReader::fallbackSnapshot()), m_statusText(m_snapshot.status)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this,
            [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);

    m_roundingProcess.setStandardInputFile(QProcess::nullDevice());
    m_roundingProcess.setStandardErrorFile(QProcess::nullDevice());
    m_roundingTimeout.setSingleShot(true);
    m_roundingTimeout.setInterval(500);
    connect(&m_roundingTimeout, &QTimer::timeout, &m_roundingProcess, &QProcess::kill);
    connect(&m_roundingProcess, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray chunk = m_roundingProcess.readAllStandardOutput();
        if (m_roundingOverflow) {
            return;
        }
        if (m_roundingStdout.size() + chunk.size() > maxRoundingStdoutBytes) {
            m_roundingOverflow = true;
            m_roundingStdout.clear();
            m_roundingTimeout.stop();
            m_roundingProcess.kill();
            return;
        }
        m_roundingStdout.append(chunk);
    });
    connect(&m_roundingProcess, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                m_roundingTimeout.stop();
                if (error == QProcess::FailedToStart) {
                    m_roundingAgain = false;
                    m_roundingStdout.clear();
                    m_roundingOverflow = false;
                }
            });
    connect(&m_roundingProcess, &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus status) {
                m_roundingTimeout.stop();
                if (!m_roundingOverflow) {
                    const QByteArray remaining = m_roundingProcess.readAllStandardOutput();
                    if (m_roundingStdout.size() + remaining.size() > maxRoundingStdoutBytes) {
                        m_roundingOverflow = true;
                    } else {
                        m_roundingStdout.append(remaining);
                    }
                }
                const bool ok = !m_roundingOverflow && code == 0 && status == QProcess::NormalExit;
                const QByteArray payload = std::move(m_roundingStdout);
                m_roundingStdout.clear();
                m_roundingOverflow = false;

                if (ok) {
                    const auto value =
                        QJsonDocument::fromJson(payload).object().value(QStringLiteral("int"));
                    if (value.isDouble()) {
                        const int next = std::clamp(value.toInt(0), 0, maxRoundingRadius);
                        if (next != m_radius) {
                            m_radius = next;
                            emit changed();
                        }
                    }
                }
                if (m_roundingAgain) {
                    m_roundingAgain = false;
                    refreshRounding();
                }
            });

    m_events.setReadBufferSize(maxEventLineBytes * 2);
    connect(&m_events, &QLocalSocket::readyRead, this, &Theme::consumeEventBytes);
    connect(&m_events, &QLocalSocket::connected, this, [this] {
        if (!ipc::sameUserPeer(m_events)) {
            m_eventsSocket.clear();
            m_eventBuffer.clear();
            m_reconnect.stop();
            m_events.disconnect(&m_reconnect);
            m_events.abort();
            return;
        }
        m_eventBuffer.clear();
        m_reconnect.setInterval(1000);
        refreshRounding();
    });
    m_reconnect.setSingleShot(true);
    m_reconnect.setInterval(1000);
    connect(&m_events, &QLocalSocket::disconnected, &m_reconnect, qOverload<>(&QTimer::start));
    connect(&m_events, &QLocalSocket::errorOccurred, &m_reconnect, qOverload<>(&QTimer::start));
    connect(&m_reconnect, &QTimer::timeout, this, [this] {
        if (m_eventsSocket.isEmpty()) {
            return;
        }
        m_reconnect.setInterval(std::min(m_reconnect.interval() * 2, 60000));
        m_eventBuffer.clear();
        m_events.abort();
        m_events.connectToServer(m_eventsSocket, QIODevice::ReadOnly);
    });

    reload();
}

Theme::~Theme()
{
    m_debounce.stop();
    m_reconnect.stop();
    m_roundingTimeout.stop();
    m_watcher.disconnect();
    m_events.disconnect();
    m_events.abort();
    m_roundingProcess.disconnect();
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingProcess.kill();
        m_roundingProcess.waitForFinished(500);
    }
}

void Theme::watch()
{
    if (m_offline || m_watching) {
        return;
    }
    m_watching = true;
    rearmWatcher();
    refreshRounding();
    if (!m_eventsSocket.isEmpty()) {
        m_events.connectToServer(m_eventsSocket, QIODevice::ReadOnly);
    }
}

void Theme::reload()
{
    if (m_offline) {
        return;
    }
    if (m_watching) {
        rearmWatcher();
    }

    const ThemeSnapshot next = m_reader.read(m_stateRoot, m_configRoot);
    if (next.valid) {
        const bool snapshotChanged = next != m_snapshot || !m_statusText.isEmpty();
        m_snapshot = next;
        m_hasValidTheme = true;
        m_statusText.clear();
        if (snapshotChanged) {
            emit changed();
        }
        return;
    }

    // Preserve the last valid palette when a transient, partial, or malformed update arrives.
    if (m_hasValidTheme) {
        const QString preservedStatus =
            QStringLiteral("Theme update ignored (%1); keeping previous theme.").arg(next.status);
        if (m_statusText != preservedStatus) {
            m_statusText = preservedStatus;
            emit changed();
        }
        return;
    }

    const bool fallbackChanged = next != m_snapshot || m_statusText != next.status;
    m_snapshot = next;
    m_statusText = next.status;
    if (fallbackChanged) {
        emit changed();
    }
}

QVariantMap Theme::colors() const
{
    QVariantMap map;
    for (auto it = m_snapshot.colors.cbegin(); it != m_snapshot.colors.cend(); ++it) {
        map.insert(it.key(), it.value());
    }
    return map;
}

void Theme::consumeEventBytes()
{
    while (m_events.bytesAvailable() > 0) {
        const QByteArray chunk = m_events.read(maxEventLineBytes);
        if (chunk.isEmpty()) {
            break;
        }
        m_eventBuffer.append(chunk);
        qsizetype newline = m_eventBuffer.indexOf('\n');
        while (newline >= 0) {
            const QByteArray line = m_eventBuffer.left(newline);
            m_eventBuffer.remove(0, newline + 1);
            if (line.startsWith("configreloaded>>")) {
                refreshRounding();
            }
            newline = m_eventBuffer.indexOf('\n');
        }
        if (m_eventBuffer.size() > maxEventLineBytes) {
            m_eventBuffer.clear();
            m_events.abort();
            return;
        }
    }
}

void Theme::rearmWatcher()
{
    const QStringList current = m_watcher.files() + m_watcher.directories();
    if (!current.isEmpty()) {
        m_watcher.removePaths(current);
    }

    const QString omarchyState = QDir(m_stateRoot).filePath(QStringLiteral("omarchy"));
    const QString currentDir = QDir(omarchyState).filePath(QStringLiteral("current"));
    const QString themeDir = QDir(currentDir).filePath(QStringLiteral("theme"));
    const QString colorsFile = QDir(themeDir).filePath(QStringLiteral("colors.toml"));
    const QString lightModeFile = QDir(themeDir).filePath(QStringLiteral("light.mode"));
    const QString themeShellFile = QDir(themeDir).filePath(QStringLiteral("shell.toml"));
    const QString omarchyConfig = QDir(m_configRoot).filePath(QStringLiteral("omarchy"));
    const QString userShellFile = QDir(omarchyConfig).filePath(QStringLiteral("shell.toml"));

    QStringList candidates{
        omarchyState,  currentDir,     themeDir,      colorsFile,
        lightModeFile, themeShellFile, omarchyConfig, userShellFile,
    };
    if (!QFileInfo::exists(themeDir)) {
        candidates.prepend(nearestExistingAncestor(themeDir));
    }
    if (!QFileInfo::exists(omarchyConfig)) {
        candidates.prepend(nearestExistingAncestor(omarchyConfig));
    }
    candidates.removeDuplicates();
    for (const QString &path : candidates) {
        if (!path.isEmpty() && QFileInfo::exists(path)) {
            m_watcher.addPath(path);
        }
    }
}

void Theme::refreshRounding()
{
    if (m_offline || m_hyprctl.isEmpty()) {
        return;
    }
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingAgain = true;
        return;
    }
    m_roundingStdout.clear();
    m_roundingOverflow = false;
    m_roundingProcess.start(m_hyprctl, {QStringLiteral("-j"), QStringLiteral("getoption"),
                                        QStringLiteral("decoration:rounding")});
    m_roundingTimeout.start();
}

} // namespace xkeys
