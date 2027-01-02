#pragma once

#include "core/types.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

class QLocalSocket;

namespace xkeys::ipc
{

inline constexpr qint64 maxFrameBytes = 1024 * 1024;
inline constexpr int timeoutMs = 3000;
inline constexpr qsizetype maxDiscoveredDevices = 64;

enum class Frame { Incomplete, Object, Invalid };
enum class Operation {
    Hello,
    Stop,
    Profiles,
    Devices,
    CreateProfile,
    LoadProfile,
    SaveProfile,
    RenameProfile,
    DeleteProfile,
    Activate,
    Deactivate,
    Edit,
    Input,
    Reset,
    EnterTest,
    ResumeTest
};

struct Request {
    QString id;
    Operation operation;
    QJsonObject args;
};

enum class Mode { Inactive, Edit, Active, Test, Suppressed, Fault };

struct Snapshot {
    Mode mode = Mode::Inactive;
    ProfileId activeId;
    QString activeName;
    Revision activeRevision = 0;
    ProfileId editProfileId;
    int activeLayer = 1;
    QStringList heldControls;
    QList<int> ownedKeys;
    OutputBatch output;
    QString reason;

    bool operator==(const Snapshot &) const = default;
};

enum class EventKind { TestInput, StateChanged, DeviceError, EditSelect, DevicesChanged };

struct ServerEvent {
    EventKind kind = EventKind::StateChanged;
    Snapshot snapshot;
    std::optional<Resolution> resolution;
    QString error;
    ControlId controlId;
    QList<DiscoveredDevice> devices{};
};

Frame readFrame(QLocalSocket &socket, QJsonObject &object);
bool sendFrame(QLocalSocket &socket, const QJsonObject &object);
QString parseRequest(const QJsonObject &object, Request &request);
QJsonObject makeRequest(const Request &request);
QJsonObject successReply(const QString &id, const QJsonObject &data = {});
QJsonObject errorReply(const QString &id, const QString &error);
bool parseReply(const QJsonObject &object, const Request &request, QString &error,
                QJsonObject &data);
QJsonObject makeEvent(const ServerEvent &event);
bool parseEvent(const QJsonObject &object, ServerEvent &event);

bool knownControl(const ControlId &id);
QString modeName(Mode mode);
QJsonObject snapshotToJson(const Snapshot &snapshot);
std::optional<Snapshot> snapshotFromJson(const QJsonObject &object);
QJsonObject resolutionToJson(const Resolution &resolution);
std::optional<Resolution> resolutionFromJson(const QJsonObject &object);
QJsonObject metadataToJson(const Profile &profile);
bool validMetadata(const QJsonObject &object);
std::optional<QList<DeviceEntry>> createDevicesFromJson(const QJsonValue &value);
QString transportName(DeviceTransport transport);
QString deviceClassName(DeviceClass deviceClass);
QString accessStateName(AccessState access);
QJsonObject discoveredDeviceToJson(const DiscoveredDevice &device);
std::optional<DiscoveredDevice> discoveredDeviceFromJson(const QJsonObject &object);
QJsonArray discoveredDevicesToJson(const QList<DiscoveredDevice> &devices);
std::optional<QList<DiscoveredDevice>> discoveredDevicesFromJson(const QJsonValue &value);

} // namespace xkeys::ipc
