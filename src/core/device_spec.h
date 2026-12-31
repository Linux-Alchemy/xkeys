#pragma once

#include "types.h"

namespace xkeys
{

DeviceId defaultDeviceId();
const DeviceSpec &tartarusV2Spec();
const DeviceSpec *findDeviceSpec(const DeviceId &id);
const Control *findControl(const DeviceSpec &spec, const ControlId &id);
bool knownControl(const DeviceId &device, const ControlId &id);
bool isValidGenericControlId(const ControlId &id);
bool isImpulseGenericControlId(const ControlId &id);
bool isValidProfileDeviceId(const DeviceId &id);
bool validControlForDevice(const DeviceEntry &entry, const ControlId &id);
bool supportsThumbLayer(const DeviceEntry &entry);

} // namespace xkeys
