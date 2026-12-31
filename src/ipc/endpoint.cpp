#include "endpoint.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>

#include <cerrno>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace xkeys::ipc
{

namespace
{
bool hasSafeAncestors(const QString &path)
{
    QDir dir(path);
    while (dir.cdUp()) {
        const QByteArray encoded = QFile::encodeName(dir.absolutePath());
        struct stat metadata{};
        if (::lstat(encoded.constData(), &metadata) != 0 || !S_ISDIR(metadata.st_mode)) {
            return false;
        }
        const bool writableByOthers = (metadata.st_mode & (S_IWGRP | S_IWOTH)) != 0;
        if (writableByOthers && (metadata.st_mode & S_ISVTX) == 0) {
            return false;
        }
        if (dir.isRoot()) {
            break;
        }
    }
    return true;
}

bool isPrivateDirectory(const QString &path)
{
    const QFileInfo info(path);
    constexpr auto sharedPermissions = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                                       QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
    return info.isDir() && info.canonicalFilePath() == path && info.ownerId() == geteuid() &&
           !(info.permissions() & sharedPermissions) && hasSafeAncestors(path);
}

QString resolveEndpoint(const QString &overridePath, const QString &subdir, const QString &label,
                        QString &error)
{
    QString path = overridePath;
    if (path.isEmpty()) {
        const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (!isPrivateDirectory(runtime)) {
            error = QStringLiteral("A private runtime directory is required for %1.").arg(label);
            return {};
        }

        const QDir dir(runtime);
        const QString targetDir = dir.filePath(subdir);
        if (!QFileInfo::exists(targetDir) &&
            !dir.mkdir(subdir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) &&
            !QFileInfo::exists(targetDir)) {
            error = QStringLiteral("Cannot create the %1 runtime directory.").arg(label);
            return {};
        }
        path = QDir(targetDir).filePath(QStringLiteral("service.sock"));
    }

    if (!QDir::isAbsolutePath(path) || QDir::cleanPath(path) != path ||
        path.contains(QChar::Null) ||
        QFile::encodeName(path).size() >= static_cast<qsizetype>(sizeof(sockaddr_un::sun_path))) {
        error = QStringLiteral("The %1 socket needs a short, clean absolute path.").arg(label);
        return {};
    }

    if (!isPrivateDirectory(QFileInfo(path).absolutePath())) {
        error = QStringLiteral("The %1 socket directory must be private and owned by this user.")
                    .arg(label);
        return {};
    }

    error = checkSocketPath(path);
    return error.isEmpty() ? path : QString{};
}

QString resolveProfilesDir(const QString &overridePath, const QString &socketOverride,
                           const QString &defaultRelative, const QString &label, QString &error)
{
    error.clear();
    if (!overridePath.isEmpty()) {
        if (!overridePath.startsWith(u'/') || overridePath.contains(QChar::Null)) {
            error = QStringLiteral("--profiles-dir requires an absolute path.");
            return {};
        }
        return QDir::cleanPath(overridePath);
    }
    if (!socketOverride.isEmpty()) {
        return QDir(QFileInfo(socketOverride).absolutePath()).filePath(QStringLiteral("profiles"));
    }
    const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (config.isEmpty() || !QDir::isAbsolutePath(config)) {
        error = QStringLiteral("Cannot locate the %1 profiles directory.").arg(label);
        return {};
    }
    return QDir(config).filePath(defaultRelative);
}
} // namespace

QString demoEndpoint(const QString &overridePath, QString &error)
{
    return resolveEndpoint(overridePath, QStringLiteral("xkeys-demo"), QStringLiteral("the demo"),
                           error);
}

QString demoProfilesDir(const QString &overridePath, const QString &socketOverride, QString &error)
{
    return resolveProfilesDir(overridePath, socketOverride, QStringLiteral("xkeys/demo/profiles"),
                              QStringLiteral("demo"), error);
}

QString serviceEndpoint(const QString &overridePath, QString &error)
{
    return resolveEndpoint(overridePath, QStringLiteral("xkeys"), QStringLiteral("the service"),
                           error);
}

QString serviceProfilesDir(const QString &overridePath, const QString &socketOverride,
                           QString &error)
{
    return resolveProfilesDir(overridePath, socketOverride, QStringLiteral("xkeys/profiles"),
                              QStringLiteral("service"), error);
}

QString checkSocketPath(const QString &path)
{
    const QByteArray name = QFile::encodeName(path);
    struct stat metadata{};
    if (lstat(name.constData(), &metadata) != 0) {
        return errno == ENOENT ? QString{} : QStringLiteral("Cannot inspect the socket path.");
    }

    if (!S_ISSOCK(metadata.st_mode) || metadata.st_uid != geteuid() ||
        (metadata.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        return QStringLiteral("The socket path is occupied by an unsafe file.");
    }

    return {};
}

bool prepareListener(const QString &path, QString &error, bool *recoveredStaleSocket)
{
    if (recoveredStaleSocket) {
        *recoveredStaleSocket = false;
    }
    error = checkSocketPath(path);
    if (!error.isEmpty()) {
        return false;
    }
    if (!QFileInfo::exists(path)) {
        return true;
    }

    // The caller holds the service lock. Probe an existing socket before removing it.
    QLocalSocket probe;
    probe.connectToServer(path);
    if (probe.waitForConnected(150) || probe.error() != QLocalSocket::ConnectionRefusedError) {
        error = QStringLiteral("The socket is already in use.");
        return false;
    }

    if (!QLocalServer::removeServer(path)) {
        error = QStringLiteral("Cannot remove the stale socket.");
        return false;
    }
    if (recoveredStaleSocket) {
        *recoveredStaleSocket = true;
    }
    return true;
}

bool sameUserPeer(const QLocalSocket &socket)
{
    const qintptr descriptor = socket.socketDescriptor();
    if (descriptor < 0) {
        return false;
    }
    struct ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (getsockopt(static_cast<int>(descriptor), SOL_SOCKET, SO_PEERCRED, &credentials, &length) !=
            0 ||
        length != sizeof(credentials)) {
        return false;
    }
    return credentials.pid > 0 && credentials.uid == geteuid();
}

} // namespace xkeys::ipc
