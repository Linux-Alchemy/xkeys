#include "src/ui/theme.h"

#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

namespace
{

using namespace xkeys;

bool writeText(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(bytes) == bytes.size() && file.flush();
}

QString writeRoundingScript(const QTemporaryDir &dir, const QString &valueFile)
{
    const QString scriptPath = dir.filePath(QStringLiteral("fake-hyprctl"));
    const QByteArray script =
        QByteArrayLiteral("#!/bin/sh\n"
                          "if [ \"$1\" = \"-j\" ] && [ \"$2\" = \"getoption\" ] && [ \"$3\" = "
                          "\"decoration:rounding\" ]; then\n"
                          "  val=$(cat \"") +
        valueFile.toUtf8() +
        QByteArrayLiteral("\")\n"
                          "  printf '{\"option\":\"decoration:rounding\",\"int\":%s}\\n' \"$val\"\n"
                          "  exit 0\n"
                          "fi\n"
                          "exit 1\n");
    if (!writeText(scriptPath, script)) {
        return {};
    }
    if (!QFile::setPermissions(scriptPath,
                               QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) {
        return {};
    }
    return scriptPath;
}

class ThemeTest : public QObject
{
    Q_OBJECT

  private slots:
    void missingThemeSuppliesLegibleFallbackAndHonestStatus()
    {
        QTemporaryDir stateDir;
        QTemporaryDir configDir;
        QVERIFY(stateDir.isValid());
        QVERIFY(configDir.isValid());

        ThemeReader reader;
        const ThemeSnapshot snapshot = reader.read(stateDir.path(), configDir.path());
        QVERIFY(!snapshot.valid);
        QVERIFY(snapshot.usingFallback);
        QVERIFY(!snapshot.light);
        QVERIFY(!snapshot.status.isEmpty());
        QCOMPARE(snapshot.color(QStringLiteral("background")), QColor(QStringLiteral("#0e0e10")));
        QCOMPARE(snapshot.color(QStringLiteral("accent")), QColor(QStringLiteral("#ffd60a")));
        QCOMPARE(snapshot.accentForeground(), QColor(QStringLiteral("#111114")));
        QCOMPARE(snapshot.baseFontSize, 12);
    }

    void parsesDarkLightQuotedBareCommentedAndAliasedFixtures()
    {
        QTemporaryDir stateDir;
        QTemporaryDir configDir;
        QVERIFY(stateDir.isValid());
        QVERIFY(configDir.isValid());

        const QString colorsPath =
            stateDir.filePath(QStringLiteral("omarchy/current/theme/colors.toml"));
        // Matte-black style dark theme with quoted, bare, and trailing-comment values + aliases.
        QVERIFY(writeText(colorsPath, "# Omarchy matte-black fixture\n"
                                      "bg = \"#121212\" # background alias\n"
                                      "fg = '#e6e6e6'\n"
                                      "accent = #f5c211 # bright yellow accent\n"
                                      "color1 = \"#e06c75\"\n"
                                      "color2 = \"#98c379\"\n"
                                      "selection_background = \"#2c2c30\"\n"));
        QVERIFY(writeText(configDir.filePath(QStringLiteral("omarchy/shell.toml")),
                          "[font]\n"
                          "base-size = 15\n"));

        ThemeReader reader;
        const ThemeSnapshot dark = reader.read(stateDir.path(), configDir.path());
        QVERIFY(dark.valid);
        QVERIFY(!dark.usingFallback);
        QVERIFY(!dark.light);
        QVERIFY(dark.status.isEmpty());
        QCOMPARE(dark.color(QStringLiteral("background")), QColor(QStringLiteral("#121212")));
        QCOMPARE(dark.color(QStringLiteral("foreground")), QColor(QStringLiteral("#e6e6e6")));
        QCOMPARE(dark.color(QStringLiteral("accent")), QColor(QStringLiteral("#f5c211")));
        QCOMPARE(dark.color(QStringLiteral("red")), QColor(QStringLiteral("#e06c75")));
        QCOMPARE(dark.color(QStringLiteral("green")), QColor(QStringLiteral("#98c379")));
        QCOMPARE(dark.color(QStringLiteral("selection")), QColor(QStringLiteral("#2c2c30")));
        QCOMPARE(dark.accentForeground(), QColor(QStringLiteral("#111114")));
        QCOMPARE(dark.baseFontSize, 15);

        // Light theme (Catppuccin Latte style) with dark accent -> white accentForeground.
        QVERIFY(writeText(colorsPath, "background = \"#eff1f5\"\n"
                                      "foreground = \"#4c4f69\"\n"
                                      "accent = \"#1e66f5\"\n"
                                      "mode = \"light\"\n"));
        // Huge base-size clamps safely in double before rounding (never wraps negative).
        QVERIFY(writeText(configDir.filePath(QStringLiteral("omarchy/shell.toml")),
                          "[font]\n"
                          "base-size = 3000000000\n"));
        const ThemeSnapshot light = reader.read(stateDir.path(), configDir.path());
        QVERIFY(light.valid);
        QVERIFY(light.light);
        QCOMPARE(light.color(QStringLiteral("background")), QColor(QStringLiteral("#eff1f5")));
        QCOMPARE(light.accentForeground(), QColor(QStringLiteral("#f5f7fa")));
        QCOMPARE(light.baseFontSize, 24);
    }

    void defaultStateRootRespectsXdgEnvAndFallback()
    {
        const bool hadEnv = qEnvironmentVariableIsSet("XDG_STATE_HOME");
        const QByteArray original = qgetenv("XDG_STATE_HOME");
        const auto restore = qScopeGuard([hadEnv, original] {
            if (hadEnv) {
                qputenv("XDG_STATE_HOME", original);
            } else {
                qunsetenv("XDG_STATE_HOME");
            }
        });

        QTemporaryDir customState;
        QVERIFY(customState.isValid());
        qputenv("XDG_STATE_HOME", customState.path().toUtf8());
        QCOMPARE(ThemeReader::defaultStateRoot(), QDir::cleanPath(customState.path()));

        // Relative or empty XDG_STATE_HOME falls back to ~/.local/state.
        qputenv("XDG_STATE_HOME", "relative/state");
        QCOMPARE(ThemeReader::defaultStateRoot(),
                 QDir::cleanPath(QDir::homePath() + QStringLiteral("/.local/state")));

        qunsetenv("XDG_STATE_HOME");
        QCOMPARE(ThemeReader::defaultStateRoot(),
                 QDir::cleanPath(QDir::homePath() + QStringLiteral("/.local/state")));
    }

    void rejectsPartialAndMalformedFixturesAndPreservesLastValidSnapshot()
    {
        QTemporaryDir stateDir;
        QTemporaryDir configDir;
        QVERIFY(stateDir.isValid());
        QVERIFY(configDir.isValid());

        const QString colorsPath =
            stateDir.filePath(QStringLiteral("omarchy/current/theme/colors.toml"));
        QVERIFY(writeText(colorsPath, "background = \"#101214\"\n"
                                      "foreground = \"#eceff4\"\n"
                                      "accent = \"#88c0d0\"\n"));

        Theme theme(stateDir.path(), configDir.path());
        QVERIFY(!theme.usingFallback());
        QCOMPARE(theme.background(), QColor(QStringLiteral("#101214")));
        QCOMPARE(theme.accent(), QColor(QStringLiteral("#88c0d0")));
        QVERIFY(theme.statusText().isEmpty());

        // Partial update (missing foreground) preserves the previous valid snapshot.
        QVERIFY(writeText(colorsPath, "background = \"#ffffff\"\n"));
        theme.reload();
        QCOMPARE(theme.background(), QColor(QStringLiteral("#101214")));
        QCOMPARE(theme.accent(), QColor(QStringLiteral("#88c0d0")));
        QVERIFY(!theme.usingFallback());
        QVERIFY(theme.statusText().contains(QStringLiteral("keeping previous theme")));

        // Malformed syntax also preserves the last valid snapshot.
        QVERIFY(writeText(colorsPath, "not valid toml at all\n"));
        theme.reload();
        QCOMPARE(theme.background(), QColor(QStringLiteral("#101214")));
        QVERIFY(theme.statusText().contains(QStringLiteral("keeping previous theme")));

        // Invalid colour hex on a known colour key also preserves the last valid snapshot.
        QVERIFY(writeText(colorsPath, "background = \"not-a-hex\"\n"
                                      "foreground = \"#eceff4\"\n"));
        theme.reload();
        QCOMPARE(theme.background(), QColor(QStringLiteral("#101214")));
        QVERIFY(theme.statusText().contains(QStringLiteral("keeping previous theme")));
    }

    void watchesSymlinkDirectoryReplacementAndHyprlandRoundingReload()
    {
        QTemporaryDir stateDir;
        QTemporaryDir configDir;
        QTemporaryDir hyprDir;
        QVERIFY(stateDir.isValid());
        QVERIFY(configDir.isValid());
        QVERIFY(hyprDir.isValid());

        // Two theme directories swapped via symlink (how omarchy-theme-set switches themes).
        const QString themeA = stateDir.filePath(QStringLiteral("themes/dark"));
        const QString themeB = stateDir.filePath(QStringLiteral("themes/light"));
        QVERIFY(writeText(QDir(themeA).filePath(QStringLiteral("colors.toml")),
                          "background = \"#111111\"\n"
                          "foreground = \"#eeeeee\"\n"
                          "accent = \"#ffd60a\"\n"));
        QVERIFY(writeText(QDir(themeB).filePath(QStringLiteral("colors.toml")),
                          "background = \"#f5f5f7\"\n"
                          "foreground = \"#1d1d1f\"\n"
                          "accent = \"#0071e3\"\n"));
        QVERIFY(writeText(QDir(themeB).filePath(QStringLiteral("light.mode")), ""));

        const QString currentDir = stateDir.filePath(QStringLiteral("omarchy/current"));
        QVERIFY(QDir().mkpath(currentDir));
        const QString themeLink = QDir(currentDir).filePath(QStringLiteral("theme"));
        QCOMPARE(::symlink(QFile::encodeName(themeA).constData(),
                           QFile::encodeName(themeLink).constData()),
                 0);

        const QString roundingFile = hyprDir.filePath(QStringLiteral("rounding.txt"));
        QVERIFY(writeText(roundingFile, "0\n"));
        const QString fakeHyprctl = writeRoundingScript(hyprDir, roundingFile);
        QVERIFY(!fakeHyprctl.isEmpty());

        const QString eventSocket = hyprDir.filePath(QStringLiteral("events.sock"));
        QLocalServer eventServer;
        eventServer.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(eventServer.listen(eventSocket));

        Theme theme(stateDir.path(), configDir.path(), fakeHyprctl, eventSocket);
        theme.watch();

        QCOMPARE(theme.background(), QColor(QStringLiteral("#111111")));
        QVERIFY(!theme.light());
        QTRY_VERIFY_WITH_TIMEOUT(eventServer.hasPendingConnections(), 3000);
        std::unique_ptr<QLocalSocket> eventPeer(eventServer.nextPendingConnection());
        QVERIFY(eventPeer != nullptr);

        // Replace symlink atomically (simulating omarchy-theme-set).
        const QString tmpLink = QDir(currentDir).filePath(QStringLiteral("theme.next"));
        QCOMPARE(::symlink(QFile::encodeName(themeB).constData(),
                           QFile::encodeName(tmpLink).constData()),
                 0);
        QCOMPARE(::rename(QFile::encodeName(tmpLink).constData(),
                          QFile::encodeName(themeLink).constData()),
                 0);

        QTRY_COMPARE_WITH_TIMEOUT(theme.background(), QColor(QStringLiteral("#f5f5f7")), 3000);
        QVERIFY(theme.light());
        QCOMPARE(theme.accent(), QColor(QStringLiteral("#0071e3")));
        QCOMPARE(theme.accentForeground(), QColor(QStringLiteral("#f5f7fa")));

        // Push Hyprland configreloaded>> event -> radius updates without polling.
        QVERIFY(writeText(roundingFile, "10\n"));
        eventPeer->write("configreloaded>>\n");
        eventPeer->flush();
        QTRY_COMPARE_WITH_TIMEOUT(theme.radius(), 10, 3000);

        // Watcher-driven malformed update preserves last valid snapshot.
        QVERIFY(writeText(QDir(themeB).filePath(QStringLiteral("colors.toml")),
                          "malformed line without equals\n"));
        QTRY_VERIFY_WITH_TIMEOUT(
            theme.statusText().contains(QStringLiteral("keeping previous theme")), 3000);
        QCOMPARE(theme.background(), QColor(QStringLiteral("#f5f5f7")));

        // Parent directory replacement (swap entire omarchy/current directory) reloads cleanly.
        const QString nextCurrent = stateDir.filePath(QStringLiteral("omarchy/current.next"));
        const QString oldCurrent = stateDir.filePath(QStringLiteral("omarchy/current.old"));
        QVERIFY(writeText(QDir(nextCurrent).filePath(QStringLiteral("theme/colors.toml")),
                          "background = \"#1a1b26\"\n"
                          "foreground = \"#c0caf5\"\n"
                          "accent = \"#7aa2f7\"\n"));
        QCOMPARE(::rename(QFile::encodeName(currentDir).constData(),
                          QFile::encodeName(oldCurrent).constData()),
                 0);
        QCOMPARE(::rename(QFile::encodeName(nextCurrent).constData(),
                          QFile::encodeName(currentDir).constData()),
                 0);
        QTRY_COMPARE_WITH_TIMEOUT(theme.background(), QColor(QStringLiteral("#1a1b26")), 3000);
        QVERIFY(!theme.light());
        QVERIFY(theme.statusText().isEmpty());

        // Oversized non-newline event stream aborts cleanly rather than growing unboundedly.
        eventPeer->write(QByteArray(16 * 1024, 'x'));
        eventPeer->flush();
        QTRY_COMPARE_WITH_TIMEOUT(eventPeer->state(), QLocalSocket::UnconnectedState, 3000);
    }
};

} // namespace

QTEST_GUILESS_MAIN(ThemeTest)
#include "theme_test.moc"
