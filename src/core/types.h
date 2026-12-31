#pragma once

#include <QLatin1StringView>
#include <QList>
#include <QMap>
#include <QString>

#include <array>
#include <linux/input-event-codes.h>
#include <optional>
#include <utility>
#include <variant>

namespace xkeys
{

inline constexpr bool isSupportedKeyCode(int code)
{
    return code > KEY_RESERVED && code < BTN_MISC && code != KEY_UNKNOWN;
}

inline constexpr bool isModifierKey(int code)
{
    switch (code) {
    case KEY_LEFTCTRL:
    case KEY_RIGHTCTRL:
    case KEY_LEFTSHIFT:
    case KEY_RIGHTSHIFT:
    case KEY_LEFTALT:
    case KEY_RIGHTALT:
    case KEY_LEFTMETA:
    case KEY_RIGHTMETA:
        return true;
    default:
        return false;
    }
}

using ControlId = QString;
using DeviceId = QString;
using ProfileId = QString;
using Revision = qint64;

inline constexpr Revision maxRevision = 9007199254740991;
inline constexpr qsizetype maxProfileDevices = 8;
inline constexpr qsizetype maxGenericControlsPerLayer = 64;
inline constexpr QLatin1StringView genericSpecId{"generic"};

enum class ErrorCode { Invalid, NotFound, Conflict, Io };

struct Error {
    ErrorCode code;
    QString message;
};

template <typename T> class Result
{
  public:
    static Result success(T value) { return Result(std::move(value)); }
    static Result failure(ErrorCode code, QString message)
    {
        return Result(Error{code, std::move(message)});
    }

    explicit operator bool() const { return m_result.index() == 0; }
    T &value() { return std::get<0>(m_result); }
    const T &value() const { return std::get<0>(m_result); }
    const Error &error() const { return std::get<1>(m_result); }

  private:
    explicit Result(T value) : m_result(std::in_place_index<0>, std::move(value)) {}
    explicit Result(Error error) : m_result(std::in_place_index<1>, std::move(error)) {}

    std::variant<T, Error> m_result;
};

template <> class Result<void>
{
  public:
    static Result success() { return Result(std::nullopt); }
    static Result failure(ErrorCode code, QString message)
    {
        return Result(Error{code, std::move(message)});
    }

    explicit operator bool() const { return !m_error.has_value(); }
    const Error &error() const { return m_error.value(); }

  private:
    explicit Result(std::optional<Error> error) : m_error(std::move(error)) {}

    std::optional<Error> m_error;
};

struct Binding {
    QString label;
    QList<int> chord;

    bool operator==(const Binding &) const = default;
};

struct DeviceEntry {
    DeviceId deviceId;
    DeviceId specId;
    QString displayName;
    bool thumbLayer = false;
    std::array<QMap<ControlId, Binding>, 2> layers;

    bool operator==(const DeviceEntry &) const = default;
};

struct Profile {
    ProfileId id;
    QString name;
    Revision revision = 0;
    QList<DeviceEntry> devices;

    const DeviceEntry *findDevice(const DeviceId &deviceId) const
    {
        for (const auto &entry : devices) {
            if (entry.deviceId == deviceId) {
                return &entry;
            }
        }
        return nullptr;
    }

    DeviceEntry *findDevice(const DeviceId &deviceId)
    {
        for (auto &entry : devices) {
            if (entry.deviceId == deviceId) {
                return &entry;
            }
        }
        return nullptr;
    }

    const DeviceEntry *findSpec(const DeviceId &specId) const
    {
        for (const auto &entry : devices) {
            if (entry.specId == specId) {
                return &entry;
            }
        }
        return nullptr;
    }

    DeviceEntry *findSpec(const DeviceId &specId)
    {
        for (auto &entry : devices) {
            if (entry.specId == specId) {
                return &entry;
            }
        }
        return nullptr;
    }

    const DeviceEntry *primaryDevice() const
    {
        return devices.isEmpty() ? nullptr : &devices.first();
    }

    DeviceEntry *primaryDevice() { return devices.isEmpty() ? nullptr : &devices.first(); }

    bool operator==(const Profile &) const = default;
};

enum class ControlKind { Button, Impulse };

struct Control {
    ControlId id;
    QString label;
    ControlKind kind = ControlKind::Button;
};

struct DeviceSpec {
    DeviceId id;
    QString name;
    QList<Control> controls;
    ControlId layerControl;
};

enum class ControlEventType { Press, Release, Repeat };

struct ControlEvent {
    ControlId control;
    ControlEventType type;
};

enum class KeyTransition { Down, Up };

struct OutputEvent {
    int code;
    KeyTransition transition;

    bool operator==(const OutputEvent &) const = default;
};

using OutputBatch = QList<OutputEvent>;

struct Resolution {
    ControlId control;
    int layer = 1;
    QString label;
    QList<int> chord;
    bool blank = false;
    bool valid = false;
    QString error;
    bool layerControl = false;
    OutputBatch output{};
};

inline constexpr qsizetype maxDeviceNameLength = 128;

enum class DeviceTransport { Usb, WirelessReceiver, Bluetooth, Other };
enum class DeviceClass { Keypad, Keyboard, Mouse, Gamepad, Touchpad, Tablet, Media, Other };
enum class AccessState { Ready, NoAccess, PartialAccess };

struct DiscoveredDevice {
    QString id;
    QString specId;
    QString name;
    quint16 vendor = 0;
    quint16 product = 0;
    DeviceTransport transport = DeviceTransport::Other;
    DeviceClass deviceClass = DeviceClass::Other;
    AccessState access = AccessState::NoAccess;
    int interfaceCount = 0;

    bool operator==(const DiscoveredDevice &) const = default;
};

} // namespace xkeys
