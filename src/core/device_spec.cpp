#include "device_spec.h"

#include <QStringView>

#include <algorithm>
#include <array>

namespace xkeys
{

namespace
{

constexpr int maxDiscoveredCollisionSuffix = 64;
constexpr qsizetype maxGenericRoleLength = 16;
constexpr int maxGenericControlCode = 65535;

bool isLowerAsciiLetter(QChar ch) { return ch >= u'a' && ch <= u'z'; }

bool isAsciiDigit(QChar ch) { return ch >= u'0' && ch <= u'9'; }

bool isLowerHex(QStringView view, qsizetype expectedLength)
{
    if (view.size() != expectedLength) {
        return false;
    }
    return std::ranges::all_of(
        view, [](QChar ch) { return isAsciiDigit(ch) || (ch >= u'a' && ch <= u'f'); });
}

bool parseCanonicalDecimalRange(QStringView view, int minValue, int maxValue)
{
    if (view.isEmpty() || view.first() < u'1' || view.first() > u'9' || view.size() > 6) {
        return false;
    }
    int value = 0;
    for (const QChar ch : view) {
        if (!isAsciiDigit(ch)) {
            return false;
        }
        value = value * 10 + (ch.unicode() - u'0');
        if (value > maxValue) {
            return false;
        }
    }
    return value >= minValue && value <= maxValue;
}

template <std::size_t N>
bool splitExact(QStringView view, QChar sep, std::array<QStringView, N> &parts,
                std::size_t &countOut, std::size_t minParts)
{
    qsizetype start = 0;
    std::size_t count = 0;
    while (true) {
        if (count >= N) {
            return false;
        }
        const qsizetype pos = view.indexOf(sep, start);
        if (pos < 0) {
            parts[count++] = view.sliced(start);
            break;
        }
        parts[count++] = view.sliced(start, pos - start);
        start = pos + 1;
    }
    countOut = count;
    return count >= minParts && count <= N;
}

} // namespace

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

bool parseGenericControlId(QStringView id, bool *isImpulse)
{
    std::array<QStringView, 4> parts{};
    std::size_t count = 0;
    if (!splitExact(id, u':', parts, count, 4) || count != 4) {
        return false;
    }
    if (parts[0] != QLatin1StringView("ev")) {
        return false;
    }

    const QStringView role = parts[1];
    if (role.isEmpty() || role.size() > maxGenericRoleLength || !isLowerAsciiLetter(role.first())) {
        return false;
    }
    const bool roleOk = std::ranges::all_of(role.sliced(1), [](QChar ch) {
        return isLowerAsciiLetter(ch) || isAsciiDigit(ch) || ch == u'_' || ch == u'-';
    });
    if (!roleOk) {
        return false;
    }

    const QStringView type = parts[2];
    const bool impulse =
        type == QLatin1StringView("rel_pos") || type == QLatin1StringView("rel_neg");
    if (!impulse && type != QLatin1StringView("key")) {
        return false;
    }

    if (!parseCanonicalDecimalRange(parts[3], 1, maxGenericControlCode)) {
        return false;
    }
    if (isImpulse != nullptr) {
        *isImpulse = impulse;
    }
    return true;
}

bool isValidGenericControlId(const ControlId &id) { return parseGenericControlId(id); }

bool isImpulseGenericControlId(const ControlId &id)
{
    bool impulse = false;
    return parseGenericControlId(id, &impulse) && impulse;
}

bool isValidProfileDeviceId(const DeviceId &id)
{
    if (findDeviceSpec(id) != nullptr) {
        return true;
    }

    std::array<QStringView, 6> parts{};
    std::size_t count = 0;
    if (!splitExact(QStringView(id), u':', parts, count, 5)) {
        return false;
    }
    if (parts[0] != QLatin1StringView("dev") || !isLowerHex(parts[1], 4) ||
        !isLowerHex(parts[2], 4) || !isLowerHex(parts[3], 4) || !isLowerHex(parts[4], 12)) {
        return false;
    }
    if (count == 6) {
        return parseCanonicalDecimalRange(parts[5], 2, maxDiscoveredCollisionSuffix);
    }
    return true;
}

bool sameProfileDevice(const DeviceId &deviceIdA, const DeviceId &specIdA,
                       const DeviceId &deviceIdB, const DeviceId &specIdB)
{
    if (deviceIdA == deviceIdB) {
        return true;
    }
    if (specIdA != specIdB || findDeviceSpec(specIdA) == nullptr) {
        return false;
    }
    // Only collapse a legacy bare-spec ID (deviceId == specId from Schema v2) with a discovered
    // hardware ID for that same registered spec; two distinct physical units stay distinct.
    return deviceIdA == specIdA || deviceIdB == specIdB;
}

bool validControlForDevice(const DeviceEntry &entry, const ControlId &id)
{
    if (const auto *spec = findDeviceSpec(entry.specId)) {
        return findControl(*spec, id) != nullptr;
    }
    if (entry.specId == genericSpecId) {
        return isValidGenericControlId(id);
    }
    return false;
}

bool supportsThumbLayer(const DeviceEntry &entry)
{
    const auto *spec = findDeviceSpec(entry.specId);
    return spec != nullptr && !spec->layerControl.isEmpty();
}

} // namespace xkeys
