#pragma once

#include "types.h"

namespace xkeys
{

DeviceId defaultDeviceId();
const DeviceSpec &tartarusV2Spec();
const DeviceSpec *findDeviceSpec(const DeviceId &id);
const Control *findControl(const DeviceSpec &spec, const ControlId &id);
bool knownControl(const DeviceId &device, const ControlId &id);
bool parseGenericControlId(QStringView id, bool *isImpulse = nullptr);
bool isValidGenericControlId(const ControlId &id);
bool isImpulseGenericControlId(const ControlId &id);
bool isValidProfileDeviceId(const DeviceId &id);
bool sameProfileDevice(const DeviceId &deviceIdA, const DeviceId &specIdA,
                       const DeviceId &deviceIdB, const DeviceId &specIdB);
bool validControlForDevice(const DeviceEntry &entry, const ControlId &id);
bool supportsThumbLayer(const DeviceEntry &entry);

} // namespace xkeys
