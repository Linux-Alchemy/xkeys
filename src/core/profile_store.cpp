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
constexpr int profileVersion = 3;
constexpr int legacyProfileVersion = 2;
constexpr qsizetype maxTextLength = 80;
constexpr qsizetype maxChordLength = 16;
constexpr qsizetype maxProfiles = 128;
constexpr qint64 maxProfileBytes = 256 * 1024;

bool validId(const ProfileId &id)
{
    return QUuid::fromString(id).toString(QUuid::WithoutBraces) == id;
}

bool validText(const QString &text, qsizetype maxLength = maxTextLength)
{
    if (!text.isValidUtf16()) {
        return false;
    }
    const auto codepoints = text.toUcs4();
    return codepoints.size() <= maxLength && std::ranges::none_of(codepoints, [](char32_t code) {
               return QChar::category(code) == QChar::Other_Control;
           });
}

bool validDeviceDisplayName(const QString &name)
{
    return !name.isEmpty() && name == name.trimmed() && validText(name, maxDeviceNameLength);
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

Result<Binding> parseBindingJson(const QJsonValue &entryValue, std::size_t layerIndex,
                                 const ControlId &controlId)
{
    if (!entryValue.isObject()) {
        return Result<Binding>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Invalid binding in layer %1, control %2.")
                                            .arg(layerIndex + 1)
                                            .arg(controlId));
    }
    const QJsonObject entry = entryValue.toObject();
    const auto label = entry.value(QStringLiteral("label"));
    const auto keys = entry.value(QStringLiteral("keys"));
    if (entry.size() != 2 || !label.isString() || !keys.isArray() ||
        keys.toArray().size() > maxChordLength) {
        return Result<Binding>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Invalid binding in layer %1, control %2.")
                                            .arg(layerIndex + 1)
                                            .arg(controlId));
    }
    Binding binding;
    binding.label = label.toString();
    const QJsonArray keyArray = keys.toArray();
    binding.chord.reserve(keyArray.size());
    for (const auto code : keyArray) {
        if (!code.isDouble()) {
            return Result<Binding>::failure(
                ErrorCode::Invalid, QStringLiteral("Invalid key code in layer %1, control %2.")
                                        .arg(layerIndex + 1)
                                        .arg(controlId));
        }
        const int value = code.toInt(-1);
        if (static_cast<double>(value) != code.toDouble()) {
            return Result<Binding>::failure(
                ErrorCode::Invalid, QStringLiteral("Invalid key code in layer %1, control %2.")
                                        .arg(layerIndex + 1)
                                        .arg(controlId));
        }
        binding.chord.append(value);
    }
    const auto valid = validateBinding(binding);
    if (!valid) {
        return Result<Binding>::failure(valid.error().code, valid.error().message);
    }
    return Result<Binding>::success(std::move(binding));
}

Result<std::array<QMap<ControlId, Binding>, 2>> parseLayersJson(const QJsonArray &layerArray,
                                                                const DeviceSpec *spec)
{
    using LayersResult = Result<std::array<QMap<ControlId, Binding>, 2>>;
    std::array<QMap<ControlId, Binding>, 2> parsedLayers;
    if (layerArray.size() != static_cast<qsizetype>(parsedLayers.size())) {
        return LayersResult::failure(ErrorCode::Invalid,
                                     QStringLiteral("A device entry must contain two layers."));
    }

    for (std::size_t index = 0; index < parsedLayers.size(); ++index) {
        const auto layerValue = layerArray.at(static_cast<qsizetype>(index));
        if (!layerValue.isObject()) {
            return LayersResult::failure(
                ErrorCode::Invalid,
                QStringLiteral("Layer %1 must be a JSON object.").arg(index + 1));
        }
        const QJsonObject controls = layerValue.toObject();
        if (spec != nullptr) {
            if (controls.size() != spec->controls.size()) {
                return LayersResult::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Layer %1 must contain every known control exactly once.")
                        .arg(index + 1));
            }
            for (const auto &control : spec->controls) {
                if (!controls.contains(control.id)) {
                    return LayersResult::failure(ErrorCode::Invalid,
                                                 QStringLiteral("Layer %1 is missing control %2.")
                                                     .arg(index + 1)
                                                     .arg(control.id));
                }
                auto binding = parseBindingJson(controls.value(control.id), index, control.id);
                if (!binding) {
                    return LayersResult::failure(binding.error().code, binding.error().message);
                }
                parsedLayers[index].insert(control.id, binding.value());
            }
        } else {
            if (controls.size() > maxGenericControlsPerLayer) {
                return LayersResult::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Layer %1 exceeds the maximum of %2 generic controls.")
                        .arg(index + 1)
                        .arg(maxGenericControlsPerLayer));
            }
            for (auto it = controls.constBegin(); it != controls.constEnd(); ++it) {
                const ControlId controlId = it.key();
                if (!isValidGenericControlId(controlId)) {
                    return LayersResult::failure(
                        ErrorCode::Invalid,
                        QStringLiteral("Layer %1 contains an invalid generic control ID %2.")
                            .arg(index + 1)
                            .arg(controlId));
                }
                auto binding = parseBindingJson(it.value(), index, controlId);
                if (!binding) {
                    return LayersResult::failure(binding.error().code, binding.error().message);
                }
                parsedLayers[index].insert(controlId, binding.value());
            }
        }
    }
    return LayersResult::success(std::move(parsedLayers));
}

QJsonArray layersToJson(const std::array<QMap<ControlId, Binding>, 2> &layers)
{
    QJsonArray result;
    for (const auto &layer : layers) {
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
        result.append(controls);
    }
    return result;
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

DeviceEntry makeBlankDeviceEntry(const DeviceId &deviceId, const DeviceId &specId,
                                 const QString &displayName)
{
    DeviceEntry entry;
    entry.deviceId = deviceId;
    entry.specId = specId;
    entry.displayName = displayName;
    entry.thumbLayer = false;
    if (const auto *spec = findDeviceSpec(specId)) {
        for (auto &layer : entry.layers) {
            for (const auto &control : spec->controls) {
                layer.insert(control.id, Binding{});
            }
        }
    }
    return entry;
}

Profile makeBlankProfile(const ProfileId &id, const QString &name, const DeviceId &device)
{
    if (const auto *spec = findDeviceSpec(device)) {
        return makeBlankProfile(id, name,
                                QList<DeviceEntry>{
                                    makeBlankDeviceEntry(spec->id, spec->id, spec->name),
                                });
    }
    return makeBlankProfile(
        id, name, QList<DeviceEntry>{makeBlankDeviceEntry(device, QString(genericSpecId), device)});
}

Profile makeBlankProfile(const ProfileId &id, const QString &name, QList<DeviceEntry> devices)
{
    Profile profile;
    profile.id = id;
    profile.name = name;
    profile.revision = 0;
    profile.devices = std::move(devices);
    return profile;
}

Result<void> validateProfileIdentity(const ProfileId &id, const QString &name, Revision revision)
{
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

Result<void> validateDeviceDescriptor(const DeviceId &deviceId, const DeviceId &specId,
                                      const QString &displayName, bool thumbLayer)
{
    if (!isValidProfileDeviceId(deviceId)) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Unsupported profile device ID."));
    }
    const auto *spec = findDeviceSpec(specId);
    const bool isGeneric = specId == genericSpecId;
    if (spec == nullptr && !isGeneric) {
        return Result<void>::failure(ErrorCode::Invalid,
                                     QStringLiteral("Unsupported device spec ID."));
    }
    if (findDeviceSpec(deviceId) != nullptr && specId != deviceId) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("A registered spec device ID must match its spec ID."));
    }
    if (!validDeviceDisplayName(displayName)) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Use a trimmed device display name of 1 to 128 characters "
                           "without control characters."));
    }
    if (isGeneric) {
        if (thumbLayer) {
            return Result<void>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Generic devices do not support a thumb layer control."));
        }
    } else if (thumbLayer && spec->layerControl.isEmpty()) {
        return Result<void>::failure(
            ErrorCode::Invalid,
            QStringLiteral("This device does not support a thumb layer control."));
    }
    return Result<void>::success();
}

Result<void> validateDeviceEntry(const DeviceEntry &entry)
{
    const auto descriptor =
        validateDeviceDescriptor(entry.deviceId, entry.specId, entry.displayName, entry.thumbLayer);
    if (!descriptor) {
        return descriptor;
    }

    const auto *spec = findDeviceSpec(entry.specId);
    for (std::size_t index = 0; index < entry.layers.size(); ++index) {
        const auto &layer = entry.layers[index];
        if (spec != nullptr) {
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
        } else {
            if (layer.size() > maxGenericControlsPerLayer) {
                return Result<void>::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Layer %1 exceeds the maximum of %2 generic controls.")
                        .arg(index + 1)
                        .arg(maxGenericControlsPerLayer));
            }
            for (auto it = layer.cbegin(); it != layer.cend(); ++it) {
                if (!isValidGenericControlId(it.key())) {
                    return Result<void>::failure(
                        ErrorCode::Invalid,
                        QStringLiteral("Layer %1 contains an invalid generic control ID %2.")
                            .arg(index + 1)
                            .arg(it.key()));
                }
                const QString error = bindingError(it.value());
                if (!error.isEmpty()) {
                    return Result<void>::failure(ErrorCode::Invalid,
                                                 QStringLiteral("Layer %1, control %2. %3")
                                                     .arg(index + 1)
                                                     .arg(it.key(), error));
                }
            }
        }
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
    const auto identity = validateProfileIdentity(profile.id, profile.name, profile.revision);
    if (!identity) {
        return identity;
    }
    if (profile.devices.isEmpty() || profile.devices.size() > maxProfileDevices) {
        return Result<void>::failure(
            ErrorCode::Invalid, QStringLiteral("A profile must contain between 1 and %1 devices.")
                                    .arg(maxProfileDevices));
    }

    for (qsizetype i = 0; i < profile.devices.size(); ++i) {
        const auto &entry = profile.devices.at(i);
        for (qsizetype j = 0; j < i; ++j) {
            const auto &other = profile.devices.at(j);
            if (sameProfileDevice(other.deviceId, other.specId, entry.deviceId, entry.specId)) {
                return Result<void>::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Duplicate device %1 in profile.").arg(entry.deviceId));
            }
        }
        const auto validEntry = validateDeviceEntry(entry);
        if (!validEntry) {
            return validEntry;
        }
    }
    return Result<void>::success();
}

QJsonObject profileToJson(const Profile &profile)
{
    QJsonArray devices;
    for (const auto &entry : profile.devices) {
        devices.append(QJsonObject{{QStringLiteral("deviceId"), entry.deviceId},
                                   {QStringLiteral("specId"), entry.specId},
                                   {QStringLiteral("displayName"), entry.displayName},
                                   {QStringLiteral("thumbLayer"), entry.thumbLayer},
                                   {QStringLiteral("layers"), layersToJson(entry.layers)}});
    }
    return {{QStringLiteral("version"), profileVersion},
            {QStringLiteral("id"), profile.id},
            {QStringLiteral("name"), profile.name},
            {QStringLiteral("revision"), profile.revision},
            {QStringLiteral("devices"), devices}};
}

Result<Profile> profileFromJson(const QJsonObject &object)
{
    const auto versionValue = object.value(QStringLiteral("version"));
    if (versionValue == legacyProfileVersion) {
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

        auto parsedLayers = parseLayersJson(layers.toArray(), spec);
        if (!parsedLayers) {
            return Result<Profile>::failure(parsedLayers.error().code,
                                            parsedLayers.error().message);
        }

        DeviceEntry entry;
        entry.deviceId = spec->id;
        entry.specId = spec->id;
        entry.displayName = spec->name;
        entry.thumbLayer = thumbLayer.toBool();
        entry.layers = std::move(parsedLayers.value());

        Profile profile;
        profile.id = id.toString();
        profile.name = name.toString();
        profile.revision = revision.toInteger(-1);
        const auto identity = validateProfileIdentity(profile.id, profile.name, profile.revision);
        if (!identity) {
            return Result<Profile>::failure(identity.error().code, identity.error().message);
        }
        const auto descriptor = validateDeviceDescriptor(entry.deviceId, entry.specId,
                                                         entry.displayName, entry.thumbLayer);
        if (!descriptor) {
            return Result<Profile>::failure(descriptor.error().code, descriptor.error().message);
        }
        profile.devices.append(std::move(entry));
        return Result<Profile>::success(std::move(profile));
    }

    if (versionValue != profileVersion) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Unsupported profile schema version."));
    }

    const auto id = object.value(QStringLiteral("id"));
    const auto name = object.value(QStringLiteral("name"));
    const auto revision = object.value(QStringLiteral("revision"));
    const auto devicesValue = object.value(QStringLiteral("devices"));
    if (object.size() != 5 || !id.isString() || !name.isString() || !revision.isDouble() ||
        !devicesValue.isArray()) {
        return Result<Profile>::failure(ErrorCode::Invalid,
                                        QStringLiteral("Invalid profile fields."));
    }

    const QJsonArray devicesArray = devicesValue.toArray();
    if (devicesArray.isEmpty() || devicesArray.size() > maxProfileDevices) {
        return Result<Profile>::failure(
            ErrorCode::Invalid, QStringLiteral("A profile must contain between 1 and %1 devices.")
                                    .arg(maxProfileDevices));
    }

    Profile profile;
    profile.id = id.toString();
    profile.name = name.toString();
    profile.revision = revision.toInteger(-1);
    const auto identity = validateProfileIdentity(profile.id, profile.name, profile.revision);
    if (!identity) {
        return Result<Profile>::failure(identity.error().code, identity.error().message);
    }
    profile.devices.reserve(devicesArray.size());

    for (const auto deviceValue : devicesArray) {
        if (!deviceValue.isObject()) {
            return Result<Profile>::failure(ErrorCode::Invalid,
                                            QStringLiteral("Invalid profile device entry."));
        }
        const QJsonObject devObj = deviceValue.toObject();
        const auto deviceIdVal = devObj.value(QStringLiteral("deviceId"));
        const auto specIdVal = devObj.value(QStringLiteral("specId"));
        const auto displayNameVal = devObj.value(QStringLiteral("displayName"));
        const auto thumbLayerVal = devObj.value(QStringLiteral("thumbLayer"));
        const auto layersVal = devObj.value(QStringLiteral("layers"));
        if (devObj.size() != 5 || !deviceIdVal.isString() || !specIdVal.isString() ||
            !displayNameVal.isString() || !thumbLayerVal.isBool() || !layersVal.isArray()) {
            return Result<Profile>::failure(ErrorCode::Invalid,
                                            QStringLiteral("Invalid profile device entry fields."));
        }

        const DeviceId deviceId = deviceIdVal.toString();
        const DeviceId specId = specIdVal.toString();
        const QString displayName = displayNameVal.toString();
        const bool thumbLayer = thumbLayerVal.toBool();
        for (const auto &existing : profile.devices) {
            if (sameProfileDevice(existing.deviceId, existing.specId, deviceId, specId)) {
                return Result<Profile>::failure(
                    ErrorCode::Invalid,
                    QStringLiteral("Duplicate device %1 in profile.").arg(deviceId));
            }
        }
        const auto descriptor = validateDeviceDescriptor(deviceId, specId, displayName, thumbLayer);
        if (!descriptor) {
            return Result<Profile>::failure(descriptor.error().code, descriptor.error().message);
        }

        const auto *spec = findDeviceSpec(specId);
        auto parsedLayers = parseLayersJson(layersVal.toArray(), spec);
        if (!parsedLayers) {
            return Result<Profile>::failure(parsedLayers.error().code,
                                            parsedLayers.error().message);
        }

        DeviceEntry entry;
        entry.deviceId = deviceId;
        entry.specId = specId;
        entry.displayName = displayName;
        entry.thumbLayer = thumbLayer;
        entry.layers = std::move(parsedLayers.value());
        profile.devices.append(std::move(entry));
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

namespace
{

struct ProfileHeader {
    ProfileId id;
    QString name;
    Revision revision = 0;
};

Result<QJsonObject> readPrivateJsonObject(const QString &path, const ProfileId &id,
                                          const QString &fileName)
{
    const QByteArray encoded = QFile::encodeName(path);
    const FdGuard fd(::open(encoded.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!fd.valid()) {
        const int openErr = errno;
        if (openErr == ENOENT) {
            return Result<QJsonObject>::failure(
                ErrorCode::NotFound, QStringLiteral("Profile %1 was not found.").arg(id));
        }
        if (openErr == ELOOP) {
            return Result<QJsonObject>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Profile file %1 must be a regular file.").arg(fileName));
        }
        return Result<QJsonObject>::failure(
            ErrorCode::Io, QStringLiteral("Cannot open profile %1. %2")
                               .arg(fileName, QString::fromLocal8Bit(std::strerror(openErr))));
    }

    struct stat metadata{};
    if (::fstat(fd.get(), &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
        return Result<QJsonObject>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must be a regular file.").arg(fileName));
    }
    if (metadata.st_uid != geteuid() || hasUnsafeWriteBits(metadata)) {
        return Result<QJsonObject>::failure(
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
            return Result<QJsonObject>::failure(
                ErrorCode::Io, QStringLiteral("Cannot read profile %1. %2")
                                   .arg(fileName, QString::fromLocal8Bit(std::strerror(errno))));
        }
        bytes.append(buffer, static_cast<qsizetype>(chunk));
    }
    if (bytes.size() > maxProfileBytes) {
        return Result<QJsonObject>::failure(
            ErrorCode::Invalid, QStringLiteral("Profile file %1 exceeds 256 KiB.").arg(fileName));
    }

    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        return Result<QJsonObject>::failure(ErrorCode::Invalid,
                                            QStringLiteral("Invalid JSON in profile file %1. %2")
                                                .arg(fileName, error.errorString()));
    }
    if (!document.isObject()) {
        return Result<QJsonObject>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must contain a JSON object.").arg(fileName));
    }
    return Result<QJsonObject>::success(document.object());
}

Result<Profile> loadProfileFile(const QString &path, const ProfileId &id)
{
    const QString fileName = QFileInfo(path).fileName();
    auto json = readPrivateJsonObject(path, id, fileName);
    if (!json) {
        return Result<Profile>::failure(json.error().code, json.error().message);
    }
    auto profile = profileFromJson(json.value());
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

Result<ProfileHeader> loadProfileHeader(const QString &path, const ProfileId &id)
{
    const QString fileName = QFileInfo(path).fileName();
    auto json = readPrivateJsonObject(path, id, fileName);
    if (!json) {
        return Result<ProfileHeader>::failure(json.error().code, json.error().message);
    }
    const QJsonObject &object = json.value();
    const auto versionValue = object.value(QStringLiteral("version"));
    if (versionValue != legacyProfileVersion && versionValue != profileVersion) {
        return Result<ProfileHeader>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1. Unsupported profile schema version.").arg(fileName));
    }
    const auto idVal = object.value(QStringLiteral("id"));
    const auto nameVal = object.value(QStringLiteral("name"));
    const auto revVal = object.value(QStringLiteral("revision"));
    if (!idVal.isString() || !nameVal.isString() || !revVal.isDouble()) {
        return Result<ProfileHeader>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1. Invalid profile fields.").arg(fileName));
    }
    ProfileHeader header{idVal.toString(), nameVal.toString(), revVal.toInteger(-1)};
    const auto identity = validateProfileIdentity(header.id, header.name, header.revision);
    if (!identity) {
        return Result<ProfileHeader>::failure(
            identity.error().code,
            QStringLiteral("Profile file %1. %2").arg(fileName, identity.error().message));
    }
    if (header.id != id || header.revision == 0) {
        return Result<ProfileHeader>::failure(
            ErrorCode::Invalid,
            QStringLiteral("Profile file %1 must match its ID and have a saved revision.")
                .arg(fileName));
    }
    return Result<ProfileHeader>::success(std::move(header));
}

} // namespace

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
    return loadProfileFile(profilePath(id), id);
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

        auto profile = loadProfileFile(profilePath(id), id);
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

    QList<ProfileHeader> headers;
    using Flag = QDirListing::IteratorFlag;
    for (const auto &entry :
         QDirListing(m_root, {QStringLiteral("*.json")},
                     Flag::CaseSensitive | Flag::IncludeHidden | Flag::IncludeBrokenSymlinks)) {
        if (headers.size() == maxProfiles) {
            return Result<Revision>::failure(
                ErrorCode::Invalid, QStringLiteral("The profile directory exceeds 128 profiles."));
        }
        const auto filename = entry.fileName();
        const auto id = filename.chopped(5);
        if (!validId(id)) {
            return Result<Revision>::failure(
                ErrorCode::Invalid,
                QStringLiteral("Profile file %1 must use a lowercase UUID filename.")
                    .arg(filename));
        }
        auto header = loadProfileHeader(profilePath(id), id);
        if (!header) {
            return Result<Revision>::failure(header.error().code, header.error().message);
        }
        headers.append(std::move(header.value()));
    }

    const auto current = std::ranges::find(headers, profile.id, &ProfileHeader::id);
    if ((current == headers.cend() && expected != 0) ||
        (current != headers.cend() && current->revision != expected)) {
        return Result<Revision>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The saved profile changed. Reload it and try again."));
    }
    if (expected == 0 && headers.size() == maxProfiles) {
        return Result<Revision>::failure(
            ErrorCode::Conflict,
            QStringLiteral("The profile directory already contains 128 profiles."));
    }
    for (const auto &other : headers) {
        if (other.id != profile.id && other.name.compare(profile.name, Qt::CaseInsensitive) == 0) {
            return Result<Revision>::failure(
                ErrorCode::Conflict, QStringLiteral("A profile with that name already exists."));
        }
    }

    Profile updated = profile;
    updated.revision = expected + 1;
    const QByteArray bytes = QJsonDocument(profileToJson(updated)).toJson(QJsonDocument::Compact);
    if (bytes.size() > maxProfileBytes) {
        return Result<Revision>::failure(
            ErrorCode::Invalid,
            QStringLiteral("The serialized profile exceeds the 256 KiB size limit."));
    }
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
