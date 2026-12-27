#include "profile_store.h"

#include "device_spec.h"

#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace xkeys
{

namespace
{
constexpr int profileVersion = 2;
constexpr qsizetype maxTextLength = 80;
constexpr qsizetype maxChordLength = 16;
constexpr qsizetype maxProfiles = 128;
constexpr qint64 maxProfileBytes = 256 * 1024;

bool validId(const ProfileId &id)
{
    return QUuid::fromString(id).toString(QUuid::WithoutBraces) == id;
}

bool validText(const QString &text)
{
    if (!text.isValidUtf16()) {
        return false;
    }
    const auto codepoints = text.toUcs4();
    return codepoints.size() <= maxTextLength &&
           std::ranges::none_of(codepoints, [](char32_t code) {
               return QChar::category(code) == QChar::Other_Control;
           });
}

QString bindingError(const Binding &binding)
{
    if (!validText(binding.label)) {
        return QStringLiteral("The label must contain at most 80 characters and no controls.");
    }
    if (binding.chord.isEmpty() && !binding.label.isEmpty()) {
        return QStringLiteral("A blank binding must have an empty label.");
    }
    if (binding.chord.size() > maxChordLength) {
        return QStringLiteral("A chord can contain at most 16 keycodes.");
    }

    QSet<int> seen;
    bool hasOrdinaryKey = false;
    for (const int code : binding.chord) {
        if (!isSupportedKeyCode(code)) {
            return QStringLiteral("Unsupported keyboard keycode %1.").arg(code);
        }
        if (seen.contains(code)) {
            return QStringLiteral("Duplicate keyboard keycode %1.").arg(code);
        }
        seen.insert(code);

        if (isModifierKey(code)) {
            if (hasOrdinaryKey) {
                return QStringLiteral("Modifier keys must precede ordinary keys.");
            }
        } else {
            hasOrdinaryKey = true;
        }
    }
    return {};
}

class FdGuard
{
  public:
    explicit FdGuard(int fd) : m_fd(fd) {}
    ~FdGuard()
    {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }
    FdGuard(const FdGuard &) = delete;
    FdGuard &operator=(const FdGuard &) = delete;

    int get() const { return m_fd; }
    bool valid() const { return m_fd >= 0; }

  private:
    int m_fd = -1;
};

QString atomicWritePrivateFile(const QString &path, const QByteArray &bytes)
{
    const QByteArray target = QFile::encodeName(path);
    struct stat existing{};
    if (::lstat(target.constData(), &existing) == 0) {
        if (!S_ISREG(existing.st_mode)) {
            return QStringLiteral("Target path is not a regular file.");
        }
        if (::access(target.constData(), W_OK) != 0) {
            return QString::fromLocal8Bit(std::strerror(errno));
        }
    } else if (errno != ENOENT) {
        return QString::fromLocal8Bit(std::strerror(errno));
    }

    const QByteArray tmpl = target + ".tmp.XXXXXX";
    std::vector<char> mutableTemplate(tmpl.cbegin(), tmpl.cend());
    mutableTemplate.push_back('\0');

    const FdGuard fd(::mkostemp(mutableTemplate.data(), O_CLOEXEC));
    if (!fd.valid()) {
        return QString::fromLocal8Bit(std::strerror(errno));
    }
    const auto cleanup = [&] { (void)::unlink(mutableTemplate.data()); };

    if (::fchmod(fd.get(), 0600) != 0) {
        const int err = errno;
        cleanup();
        return QString::fromLocal8Bit(std::strerror(err));
    }

    qsizetype offset = 0;
    while (offset < bytes.size()) {
        const ssize_t written = ::write(fd.get(), bytes.constData() + offset,
                                        static_cast<std::size_t>(bytes.size() - offset));
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int err = errno;
            cleanup();
            return QString::fromLocal8Bit(std::strerror(err));
        }
        offset += static_cast<qsizetype>(written);
    }

    if (::fsync(fd.get()) != 0 || ::rename(mutableTemplate.data(), target.constData()) != 0) {
        const int err = errno;
        cleanup();
        return QString::fromLocal8Bit(std::strerror(err));
    }
    return {};
}

bool isPrivatePrimaryGroup(gid_t gid)
{
    if (gid != getegid()) {
        return false;
    }
    long grBufSize = ::sysconf(_SC_GETGR_R_SIZE_MAX);
    if (grBufSize < 1024 || grBufSize > 65536) {
        grBufSize = 4096;
    }
    std::vector<char> grBuffer(static_cast<std::size_t>(grBufSize));
    struct group grEntry{};
    struct group *grResult = nullptr;
    if (::getgrgid_r(gid, &grEntry, grBuffer.data(), grBuffer.size(), &grResult) != 0 ||
        !grResult || !grResult->gr_name) {
        return false;
    }

    long pwBufSize = ::sysconf(_SC_GETPW_R_SIZE_MAX);
    if (pwBufSize < 1024 || pwBufSize > 65536) {
        pwBufSize = 4096;
    }
    std::vector<char> pwBuffer(static_cast<std::size_t>(pwBufSize));
    struct passwd pwEntry{};
    struct passwd *pwResult = nullptr;
    if (::getpwuid_r(geteuid(), &pwEntry, pwBuffer.data(), pwBuffer.size(), &pwResult) != 0 ||
        !pwResult || !pwResult->pw_name) {
        return false;
    }

    if (std::strcmp(grResult->gr_name, pwResult->pw_name) != 0) {
        return false;
    }
    if (grResult->gr_mem) {
        for (char **member = grResult->gr_mem; *member != nullptr; ++member) {
            if (std::strcmp(*member, pwResult->pw_name) != 0) {
                return false;
            }
        }
    }
    return true;
}

bool hasUnsafeWriteBits(const struct stat &metadata)
{
    if ((metadata.st_mode & S_IWOTH) != 0) {
        return true;
    }
    return (metadata.st_mode & S_IWGRP) != 0 && !isPrivatePrimaryGroup(metadata.st_gid);
}

bool createPrivateDirectoryTree(const QString &path)
{
    const QString cleaned = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    QStringList missing;
    QString probe = cleaned;
    while (!probe.isEmpty()) {
        const QFileInfo info(probe);
        if (info.isSymLink()) {
            return false;
        }
        if (info.exists()) {
            if (!info.isDir()) {
                return false;
            }
            break;
        }
        missing.prepend(probe);
        const QString parent = QFileInfo(probe).absolutePath();
        if (parent == probe) {
            return false;
        }
        probe = parent;
    }

    for (const QString &dirPath : missing) {
        const QByteArray encoded = QFile::encodeName(dirPath);
        if (::mkdir(encoded.constData(), 0700) != 0 && errno != EEXIST) {
            return false;
        }
        if (::chmod(encoded.constData(), 0700) != 0) {
            return false;
        }
    }
    return true;
}

bool hasSafeAncestors(const QString &absolutePath)
{
    QDir dir(absolutePath);
    while (dir.cdUp()) {
        const QString ancestor = dir.absolutePath();
        const QByteArray encoded = QFile::encodeName(ancestor);
        struct stat metadata{};
        if (::lstat(encoded.constData(), &metadata) != 0 || !S_ISDIR(metadata.st_mode)) {
            return false;
        }
        if (hasUnsafeWriteBits(metadata) && (metadata.st_mode & S_ISVTX) == 0) {
            return false;
        }
        if (dir.isRoot()) {
            break;
        }
    }
    return true;
}

Result<bool> inspectRoot(const QString &root)
{
    if (root.isEmpty() || root.contains(QChar::Null)) {
        return Result<bool>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Profile directory is empty."));
    }
    const QFileInfo info(root);
    if (info.isSymLink()) {
        return Result<bool>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Profile directory is a symbolic link."));
    }
    const QString cleaned = QDir::cleanPath(info.absoluteFilePath());
    if (!info.exists()) {
        // Walk up to the nearest existing ancestor and verify it is not symlinked or unsafe.
        QString probe = cleaned;
        while (!probe.isEmpty()) {
            const QFileInfo probeInfo(probe);
            if (probeInfo.isSymLink()) {
                return Result<bool>::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Profile directory ancestor is a symbolic link."));
            }
            if (probeInfo.exists()) {
                if (!probeInfo.isDir() || probeInfo.canonicalFilePath() != probe ||
                    !hasSafeAncestors(probe)) {
                    return Result<bool>::failure(
                        ErrorCode::Invalid,
                        QStringLiteral("Profile directory has an unsafe ancestor path."));
                }
                const QByteArray encoded = QFile::encodeName(probe);
                struct stat metadata{};
                if (::lstat(encoded.constData(), &metadata) != 0 || !S_ISDIR(metadata.st_mode) ||
                    (hasUnsafeWriteBits(metadata) && (metadata.st_mode & S_ISVTX) == 0)) {
                    return Result<bool>::failure(
                        ErrorCode::Invalid,
                        QStringLiteral("Profile directory has an unsafe ancestor path."));
                }
                break;
            }
            const QString parent = QFileInfo(probe).absolutePath();
            if (parent == probe) {
                break;
            }
            probe = parent;
        }
        return Result<bool>::success(false);
    }
    if (!info.isDir() || !info.isReadable() || !info.isExecutable()) {
        return Result<bool>::failure(ErrorCode::Io,
                                     QStringLiteral("Cannot read profile directory %1.").arg(root));
    }
    if (info.canonicalFilePath() != cleaned || !hasSafeAncestors(cleaned)) {
        return Result<bool>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile directory must be a canonical path with safe ancestors."));
    }
    const QByteArray encoded = QFile::encodeName(cleaned);
    struct stat metadata{};
    if (::lstat(encoded.constData(), &metadata) != 0 || !S_ISDIR(metadata.st_mode) ||
        metadata.st_uid != geteuid() || hasUnsafeWriteBits(metadata)) {
        return Result<bool>::failure(
            ErrorCode::Invalid,
            QStringLiteral(
                "Profile directory must be owned by this user and not shared-writable."));
    }
    return Result<bool>::success(true);
}

Result<void> lockStore(QLockFile &lock)
{
    const QFileInfo info(lock.fileName());
    if (info.isSymLink() || (info.exists() && !info.isFile())) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("The profile lock path is unsafe."));
    }
    lock.setStaleLockTime(0);
    if (lock.tryLock()) {
        return Result<void>::success();
    }
    if (lock.error() == QLockFile::LockFailedError) {
        return Result<void>::failure(
            ErrorCode::Conflict,
            QStringLiteral("Another profile write is in progress. Try again."));
    }
    return Result<void>::failure(ErrorCode::Io,
                                 QStringLiteral("Cannot lock the profile directory."));
}
} // namespace

Profile makeBlankProfile(const ProfileId &id, const QString &name, const DeviceId &device)
{
    Profile profile;
    profile.device = device;
    profile.id = id;
    profile.name = name;
    if (const auto *spec = findDeviceSpec(device)) {
        for (auto &layer : profile.layers) {
            for (const auto &control : spec->controls) {
                layer.insert(control.id, Binding{});
            }
        }
    }
    return profile;
}

Result<void> validateProfileIdentity(const DeviceId &device, const ProfileId &id,
                                     const QString &name, Revision revision)
{
    if (!findDeviceSpec(device)) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Unsupported profile device."));
    }
    if (!validId(id)) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Profile ID must be a lowercase UUID."));
    }
    if (name.isEmpty() || name != name.trimmed() || !validText(name) || name.contains(u'/') ||
        name.contains(u'\\') || name == QStringLiteral(".") || name == QStringLiteral("..")) {
        return Result<void>::failure(
            ErrorCode::Invalid, QStringLiteral("Use a trimmed profile name of 1 to 80 characters "
                                               "without path separators or control characters."));
    }
    if (revision < 0 || revision > maxRevision) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Invalid profile revision."));
    }
    return Result<void>::success();
}

Result<void> validateBinding(const Binding &binding)
{
    const QString error = bindingError(binding);
    if (!error.isEmpty()) {
        return Result<void>::failure(ErrorCode::Invalid, error);
    }
    return Result<void>::success();
}

Result<void> validateProfile(const Profile &profile)
{
    const auto identity =
        validateProfileIdentity(profile.device, profile.id, profile.name, profile.revision);
    if (!identity) {
        return identity;
    }
    const auto *spec = findDeviceSpec(profile.device);
    for (std::size_t index = 0; index < profile.layers.size(); ++index) {
        const auto &layer = profile.layers[index];
        if (layer.size() != spec->controls.size()) {
            return Result<void>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Layer %1 must contain every known control exactly once.")
                    .arg(index + 1));
        }
        for (const auto &control : spec->controls) {
            const auto binding = layer.constFind(control.id);
            if (binding == layer.cend()) {
                return Result<void>::failure(ErrorCode::Invalid,
                                             QStringLiteral("Layer %1 is missing control %2.")
                                                 .arg(index + 1)
                                                 .arg(control.id));
            }
            const QString error = bindingError(binding.value());
            if (!error.isEmpty()) {
                return Result<void>::failure(ErrorCode::Invalid,
                                             QStringLiteral("Layer %1, control %2. %3")
                                                 .arg(index + 1)
                                                 .arg(control.id, error));
            }
        }
    }
    return Result<void>::success();
}

QJsonObject profileToJson(const Profile &profile)
{
    QJsonArray layers;
    for (const auto &layer : profile.layers) {
        QJsonObject controls;
        for (auto binding = layer.cbegin(); binding != layer.cend(); ++binding) {
            QJsonArray keys;
            for (const int code : binding.value().chord) {
                keys.append(code);
            }
            controls.insert(binding.key(),
                            QJsonObject{{QStringLiteral("label"), binding.value().label},
                                        {QStringLiteral("keys"), keys}});
        }
        layers.append(controls);
    }
    return {{QStringLiteral("version"), profileVersion},
            {QStringLiteral("device"), profile.device},
            {QStringLiteral("id"), profile.id},
            {QStringLiteral("name"), profile.name},
            {QStringLiteral("revision"), profile.revision},
            {QStringLiteral("thumbLayer"), profile.thumbLayer},
            {QStringLiteral("layers"), layers}};
}

Result<Profile> profileFromJson(const QJsonObject &object)
{
    if (object.value(QStringLiteral("version")) != profileVersion) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Unsupported profile schema version."));
    }
    const auto device = object.value(QStringLiteral("device"));
    const auto id = object.value(QStringLiteral("id"));
    const auto name = object.value(QStringLiteral("name"));
    const auto revision = object.value(QStringLiteral("revision"));
    const auto thumbLayer = object.value(QStringLiteral("thumbLayer"));
    const auto layers = object.value(QStringLiteral("layers"));
    if (object.size() != 7 || !device.isString() || !id.isString() || !name.isString() ||
        !revision.isDouble() || !thumbLayer.isBool() || !layers.isArray()) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Invalid profile fields."));
    }
    const auto *spec = findDeviceSpec(device.toString());
    if (!spec) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Unsupported profile device."));
    }

    Profile profile;
    profile.device = spec->id;
    profile.id = id.toString();
    profile.name = name.toString();
    profile.revision = revision.toInteger(-1);
    profile.thumbLayer = thumbLayer.toBool();
    const QJsonArray layerArray = layers.toArray();
    if (layerArray.size() != static_cast<qsizetype>(profile.layers.size())) {
        return Result<Profile>::failure(
            ErrorCode::Invalid, QStringLiteral("A profile must contain exactly two layers."));
    }

    for (std::size_t index = 0; index < profile.layers.size(); ++index) {
        const auto layer = layerArray.at(static_cast<qsizetype>(index));
        if (!layer.isObject() || layer.toObject().size() != spec->controls.size()) {
            return Result<Profile>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Layer %1 must contain every known control exactly once.")
                    .arg(index + 1));
        }
        const auto controls = layer.toObject();
        for (const auto &control : spec->controls) {
            const auto entry = controls.value(control.id).toObject();
            const auto label = entry.value(QStringLiteral("label"));
            const auto keys = entry.value(QStringLiteral("keys"));
            if (entry.size() != 2 || !label.isString() || !keys.isArray() ||
                keys.toArray().size() > maxChordLength) {
                return Result<Profile>::failure(
                    ErrorCode::Invalid, QStringLiteral("Invalid binding in layer %1, control %2.")
                                            .arg(index + 1)
                                            .arg(control.id));
            }
            Binding binding;
            binding.label = label.toString();
            const QJsonArray keyArray = keys.toArray();
            for (const auto code : keyArray) {
                binding.chord.append(code.toInt(-1));
            }
            profile.layers[index].insert(control.id, binding);
        }
    }

    const auto validation = validateProfile(profile);
    if (!validation) {
        return Result<Profile>::failure(validation.error().code, validation.error().message);
    }
    return Result<Profile>::success(std::move(profile));
}

ProfileStore::ProfileStore(QString root)
    : m_root(root.isEmpty() ? QString{} : QDir(root).absolutePath())
{
}

QString ProfileStore::profilePath(const ProfileId &id) const
{
    return QDir(m_root).filePath(id + QStringLiteral(".json"));
}

Result<Profile> ProfileStore::load(const ProfileId &id) const
{
    if (!validId(id)) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Profile ID must be a lowercase UUID."));
    }
    const auto root = inspectRoot(m_root);
    if (!root) {
        return Result<Profile>::failure(root.error().code, root.error().message);
    }

    const QString path = profilePath(id);
    const QString fileName = QFileInfo(path).fileName();
    const QByteArray encoded = QFile::encodeName(path);
    const FdGuard fd(::open(encoded.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!fd.valid()) {
        const int openErr = errno;
        if (openErr == ENOENT) {
            return Result<Profile>::failure(ErrorCode::NotFound,
                                            QStringLiteral("Profile %1 was not found.").arg(id));
        }
        if (openErr == ELOOP) {
            return Result<Profile>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Profile file %1 must be a regular file.").arg(fileName));
        }
        return Result<Profile>::failure(
            ErrorCode::Io, QStringLiteral("Cannot open profile %1. %2")
                               .arg(fileName, QString::fromLocal8Bit(std::strerror(openErr))));
    }

    struct stat metadata{};
    if (::fstat(fd.get(), &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
        return Result<Profile>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must be a regular file.").arg(fileName));
    }
    if (metadata.st_uid != geteuid() || hasUnsafeWriteBits(metadata)) {
        return Result<Profile>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must be owned by this user and not shared-writable.")
                .arg(fileName));
    }

    QByteArray bytes;
    bytes.reserve(static_cast<qsizetype>(std::min<qint64>(metadata.st_size, maxProfileBytes + 1)));
    char buffer[4096];
    while (bytes.size() <= maxProfileBytes) {
        const ssize_t chunk = ::read(fd.get(), buffer,
                                     static_cast<std::size_t>(std::min<qint64>(
                                         sizeof(buffer), maxProfileBytes + 1 - bytes.size())));
        if (chunk == 0) {
            break;
        }
        if (chunk < 0) {
            if (errno == EINTR) {
                continue;
            }
            return Result<Profile>::failure(
                ErrorCode::Io, QStringLiteral("Cannot read profile %1. %2")
                                   .arg(fileName, QString::fromLocal8Bit(std::strerror(errno))));
        }
        bytes.append(buffer, static_cast<qsizetype>(chunk));
    }
    if (bytes.size() > maxProfileBytes) {
        return Result<Profile>::failure(
            ErrorCode::Invalid, QStringLiteral("Profile file %1 exceeds 256 KiB.").arg(fileName));
    }

    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Invalid JSON in profile file %1. %2")
                                            .arg(fileName, error.errorString()));
    }
    if (!document.isObject()) {
        return Result<Profile>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must contain a JSON object.").arg(fileName));
    }

    auto profile = profileFromJson(document.object());
    if (!profile) {
        return Result<Profile>::failure(
            profile.error().code,
            QStringLiteral("Profile file %1. %2").arg(fileName, profile.error().message));
    }
    if (profile.value().id != id || profile.value().revision == 0) {
        return Result<Profile>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must match its ID and have a saved revision.")
                .arg(fileName));
    }
    return profile;
}

Result<QList<Profile>> ProfileStore::list() const
{
    using Profiles = Result<QList<Profile>>;
    const auto root = inspectRoot(m_root);
    if (!root) {
        return Profiles::failure(root.error().code, root.error().message);
    }
    if (!root.value()) {
        return Profiles::success({});
    }

    QList<Profile> profiles;
    using Flag = QDirListing::IteratorFlag;
    for (const auto &entry :
         QDirListing(m_root, {QStringLiteral("*.json")},
                     Flag::CaseSensitive | Flag::IncludeHidden | Flag::IncludeBrokenSymlinks)) {
        if (profiles.size() == maxProfiles) {
            return Profiles::failure(ErrorCode::Invalid,
                                     QStringLiteral("The profile directory exceeds 128 profiles."));
        }
        const auto filename = entry.fileName();
        const auto id = filename.chopped(5);
        if (!validId(id)) {
            return Profiles::failure(
                ErrorCode::Invalid,
                QStringLiteral("Profile file %1 must use a lowercase UUID filename.")
                    .arg(filename));
        }

        auto profile = load(id);
        if (!profile) {
            return Profiles::failure(profile.error().code, profile.error().message);
        }
        profiles.append(std::move(profile.value()));
    }
    std::ranges::sort(profiles, {}, &Profile::id);
    return Profiles::success(std::move(profiles));
}

Result<Revision> ProfileStore::save(const Profile &profile, Revision expected)
{
    const auto validation = validateProfile(profile);
    if (!validation) {
        return Result<Revision>::failure(validation.error().code, validation.error().message);
    }
    if (profile.revision != expected || expected == maxRevision) {
        return Result<Revision>::failure(
            ErrorCode::Conflict, QStringLiteral("The profile revision cannot be advanced."));
    }

    const auto root = inspectRoot(m_root);
    if (!root) {
        return Result<Revision>::failure(root.error().code, root.error().message);
    }
    if (!root.value()) {
        if (expected != 0) {
            return Result<Revision>::failure(ErrorCode::Conflict,
                                             QStringLiteral("The saved profile no longer exists."));
        }
        if (!createPrivateDirectoryTree(m_root)) {
            return Result<Revision>::failure(
                ErrorCode::Io, QStringLiteral("Cannot create the profile directory."));
        }
    }

    QLockFile lock(QDir(m_root).filePath(QStringLiteral(".profiles.lock")));
    const auto locked = lockStore(lock);
    if (!locked) {
        return Result<Revision>::failure(locked.error().code, locked.error().message);
    }

    const auto profiles = list();
    if (!profiles) {
        return Result<Revision>::failure(profiles.error().code, profiles.error().message);
    }
    const auto current = std::ranges::find(profiles.value(), profile.id, &Profile::id);
    if ((current == profiles.value().cend() && expected != 0) ||
        (current != profiles.value().cend() && current->revision != expected)) {
        return Result<Revision>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The saved profile changed. Reload it and try again."));
    }
    if (current != profiles.value().cend() && current->device != profile.device) {
        return Result<Revision>::failure(
            ErrorCode::Invalid, QStringLiteral("A saved profile cannot change its device type."));
    }
    if (expected == 0 && profiles.value().size() == maxProfiles) {
        return Result<Revision>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The profile directory already contains 128 profiles."));
    }
    for (const auto &other : profiles.value()) {
        if (other.id != profile.id && other.name.compare(profile.name, Qt::CaseInsensitive) == 0) {
            return Result<Revision>::failure(
                ErrorCode::Conflict, QStringLiteral("A profile with that name already exists."));
        }
    }

    Profile updated = profile;
    updated.revision = expected + 1;
    const QByteArray bytes = QJsonDocument(profileToJson(updated)).toJson(QJsonDocument::Compact);
    const QString writeError = atomicWritePrivateFile(profilePath(profile.id), bytes);
    if (!writeError.isEmpty()) {
        return Result<Revision>::failure(
            ErrorCode::Io,
            QStringLiteral("Cannot save profile %1. %2").arg(profile.id, writeError));
    }
    return Result<Revision>::success(updated.revision);
}

Result<void> ProfileStore::remove(const ProfileId &id, Revision expected)
{
    if (!validId(id) || expected <= 0 || expected > maxRevision) {
        return Result<void>::failure(
            ErrorCode::Invalid, QStringLiteral("Removal requires a valid ID and saved revision."));
    }
    const auto root = inspectRoot(m_root);
    if (!root) {
        return Result<void>::failure(root.error().code, root.error().message);
    }
    if (!root.value()) {
        return Result<void>::failure(ErrorCode::NotFound,
                                     QStringLiteral("The profile was not found."));
    }

    QLockFile lock(QDir(m_root).filePath(QStringLiteral(".profiles.lock")));
    const auto locked = lockStore(lock);
    if (!locked) {
        return locked;
    }
    const auto current = load(id);
    if (!current) {
        return Result<void>::failure(current.error().code, current.error().message);
    }
    if (current.value().revision != expected) {
        return Result<void>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The saved profile changed. Reload it and try again."));
    }

    QFile file(profilePath(id));
    if (!file.remove()) {
        return Result<void>::failure(
            ErrorCode::Io,
            QStringLiteral("Cannot remove profile %1. %2").arg(id, file.errorString()));
    }
    return Result<void>::success();
}

} // namespace xkeys
