#pragma once

#include "device_spec.h"
#include "types.h"

#include <QJsonObject>

namespace xkeys
{

DeviceEntry makeBlankDeviceEntry(const DeviceId &deviceId, const DeviceId &specId,
                                 const QString &displayName);
Profile makeBlankProfile(const ProfileId &id, const QString &name,
                         const DeviceId &device = defaultDeviceId());
Profile makeBlankProfile(const ProfileId &id, const QString &name, QList<DeviceEntry> devices);
Result<void> validateProfileIdentity(const ProfileId &id, const QString &name, Revision revision);
Result<void> validateDeviceDescriptor(const DeviceId &deviceId, const DeviceId &specId,
                                      const QString &displayName, bool thumbLayer = false);
Result<void> validateDeviceEntry(const DeviceEntry &entry);
Result<void> validateBinding(const Binding &binding);
Result<void> validateProfile(const Profile &profile);
QJsonObject profileToJson(const Profile &profile);
Result<Profile> profileFromJson(const QJsonObject &object);

class ProfileStore
{
  public:
    explicit ProfileStore(QString root);

    Result<Profile> load(const ProfileId &id) const;
    Result<QList<Profile>> list() const;
    Result<Revision> save(const Profile &profile, Revision expected);
    Result<void> remove(const ProfileId &id, Revision expected);

  private:
    QString profilePath(const ProfileId &id) const;

    QString m_root;
};

} // namespace xkeys
