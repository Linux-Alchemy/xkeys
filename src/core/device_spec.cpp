#include "device_spec.h"

#include <algorithm>

namespace xkeys
{

DeviceId defaultDeviceId() { return QStringLiteral("razer-tartarus-v2"); }

const DeviceSpec &tartarusV2Spec()
{
    static const DeviceSpec spec = [] {
        QList<Control> controls;
        controls.reserve(28);
        for (int number = 1; number <= 19; ++number) {
            const QString label = QStringLiteral("%1").arg(number, 2, 10, QLatin1Char('0'));
            controls.append({QStringLiteral("key") + label, label, ControlKind::Button});
        }
        controls.append({
            {QStringLiteral("wheelUp"), QStringLiteral("Wheel up"), ControlKind::Impulse},
            {QStringLiteral("wheelDown"), QStringLiteral("Wheel down"), ControlKind::Impulse},
            {QStringLiteral("wheelClick"), QStringLiteral("Wheel click"), ControlKind::Button},
            {QStringLiteral("thumb"), QStringLiteral("Thumb"), ControlKind::Button},
            {QStringLiteral("dpadUp"), QStringLiteral("D-pad up"), ControlKind::Button},
            {QStringLiteral("dpadRight"), QStringLiteral("D-pad right"), ControlKind::Button},
            {QStringLiteral("dpadDown"), QStringLiteral("D-pad down"), ControlKind::Button},
            {QStringLiteral("dpadLeft"), QStringLiteral("D-pad left"), ControlKind::Button},
            {QStringLiteral("paddle"), QStringLiteral("Paddle"), ControlKind::Button},
        });
        return DeviceSpec{defaultDeviceId(), QStringLiteral("Razer Tartarus V2"),
                          std::move(controls), QStringLiteral("thumb")};
    }();
    return spec;
}

const DeviceSpec *findDeviceSpec(const DeviceId &id)
{
    const auto &tartarus = tartarusV2Spec();
    return id == tartarus.id ? &tartarus : nullptr;
}

const Control *findControl(const DeviceSpec &spec, const ControlId &id)
{
    const auto item = std::ranges::find(spec.controls, id, &Control::id);
    return item == spec.controls.cend() ? nullptr : &*item;
}

bool knownControl(const DeviceId &device, const ControlId &id)
{
    const auto *spec = findDeviceSpec(device);
    return spec != nullptr && findControl(*spec, id) != nullptr;
}

} // namespace xkeys
