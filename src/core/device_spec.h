#pragma once

#include "types.h"

namespace xkeys
{

DeviceId defaultDeviceId();
const DeviceSpec &tartarusV2Spec();
const DeviceSpec *findDeviceSpec(const DeviceId &id);
const Control *findControl(const DeviceSpec &spec, const ControlId &id);
bool knownControl(const DeviceId &device, const ControlId &id);

} // namespace xkeys
