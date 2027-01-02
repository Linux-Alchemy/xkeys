#include "protocol.h"

#include "core/device_spec.h"
#include "core/profile_store.h"
#include "core/remapper.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <linux/input-event-codes.h>

namespace xkeys::ipc
{

namespace
{
constexpr int version = 4;
constexpr qint64 maxWriteQueueBytes = maxFrameBytes * 4;
constexpr qsizetype maxIdLength = 64;
constexpr qsizetype maxReasonLength = 512;
constexpr qsizetype maxOutputEvents = 512;
constexpr std::pair<Operation, QLatin1StringView> operations[] = {
    {Operation::Hello, QLatin1StringView("hello")},
    {Operation::Stop, QLatin1StringView("stop")},
    {Operation::Profiles, QLatin1StringView("profiles")},
    {Operation::Devices, QLatin1StringView("devices")},
    {Operation::CreateProfile, QLatin1StringView("create")},
    {Operation::LoadProfile, QLatin1StringView("load")},
    {Operation::SaveProfile, QLatin1StringView("save")},
    {Operation::RenameProfile, QLatin1StringView("rename")},
    {Operation::DeleteProfile, QLatin1StringView("delete")},
    {Operation::Activate, QLatin1StringView("activate")},
    {Operation::Deactivate, QLatin1StringView("deactivate")},
    {Operation::Edit, QLatin1StringView("edit")},
    {Operation::Input, QLatin1StringView("input")},
    {Operation::Reset, QLatin1StringView("reset")},
    {Operation::EnterTest, QLatin1StringView("enterTest")},
    {Operation::ResumeTest, QLatin1StringView("resumeTest")},
};
constexpr std::pair<EventKind, QLatin1StringView> events[] = {
    {EventKind::TestInput, QLatin1StringView("testInput")},
    {EventKind::StateChanged, QLatin1StringView("stateChanged")},
    {EventKind::DeviceError, QLatin1StringView("deviceError")},
    {EventKind::EditSelect, QLatin1StringView("editSelect")},
    {EventKind::DevicesChanged, QLatin1StringView("devicesChanged")},
};

bool validId(const QJsonValue &value)
{
    const QString id = value.toString();
    return !id.isEmpty() && id.size() <= maxIdLength;
}

bool validRevision(const QJsonValue &value)
{
    const auto revision = value.toInteger(-1);
    return revision >= 0 && revision <= maxRevision;
}

bool validArgs(const Request &request)
{
    const auto &args = request.args;
    const auto id = args.value(QStringLiteral("profileId"));
    const auto name = args.value(QStringLiteral("name"));
    const auto expected = args.value(QStringLiteral("expected"));
    switch (request.operation) {
    case Operation::Hello:
    case Operation::Stop:
    case Operation::Profiles:
    case Operation::Devices:
    case Operation::Deactivate:
    case Operation::Reset:
    case Operation::ResumeTest:
        return args.isEmpty();
    case Operation::CreateProfile:
        if (!name.isString()) {
            return false;
        }
        if (args.size() == 1) {
            return true;
        }
        return args.size() == 2 &&
               createDevicesFromJson(args.value(QStringLiteral("devices"))).has_value();
    case Operation::LoadProfile:
    case Operation::Edit:
        return args.size() == 1 && id.isString();
    case Operation::SaveProfile:
        return args.size() == 2 && args.value(QStringLiteral("profile")).isObject() &&
               validRevision(expected);
    case Operation::RenameProfile:
        return args.size() == 3 && id.isString() && name.isString() && validRevision(expected);
    case Operation::DeleteProfile:
    case Operation::Activate:
    case Operation::EnterTest:
        return args.size() == 2 && id.isString() && validRevision(expected);
    case Operation::Input: {
        const auto action = args.value(QStringLiteral("action"));
        return args.size() == 2 && args.value(QStringLiteral("control")).isString() &&
               (action == QStringLiteral("press") || action == QStringLiteral("release") ||
                action == QStringLiteral("repeat") || action == QStringLiteral("tap") ||
                action == QStringLiteral("toggle"));
    }
    }
    return false;
}

int supportedKey(const QJsonValue &value)
{
    const int code = value.toInt(-1);
    return isSupportedKeyCode(code) ? code : -1;
}

QJsonArray keysToJson(const QList<int> &keys)
{
    QJsonArray result;
    for (const int key : keys) {
        result.append(key);
    }
    return result;
}

std::optional<QList<int>> keysFromJson(const QJsonValue &value)
{
    if (!value.isArray()) {
        return std::nullopt;
    }
    QSet<int> seen;
    QList<int> keys;
    const auto array = value.toArray();
    for (const auto item : array) {
        const int code = supportedKey(item);
        if (code == -1 || seen.contains(code)) {
            return std::nullopt;
        }
        seen.insert(code);
        keys.append(code);
    }
    return keys;
}

QString transitionName(KeyTransition transition)
{
    return transition == KeyTransition::Down ? QStringLiteral("down") : QStringLiteral("up");
}
} // namespace

Frame readFrame(QLocalSocket &socket, QJsonObject &object)
{
    if (!socket.canReadLine()) {
        return socket.bytesAvailable() > maxFrameBytes ? Frame::Invalid : Frame::Incomplete;
    }

    const QByteArray line = socket.readLine(maxFrameBytes + 2);
    if (!line.endsWith('\n') || line.size() > maxFrameBytes + 1) {
        return Frame::Invalid;
    }

    const QJsonDocument document = QJsonDocument::fromJson(line);
    if (!document.isObject()) {
        return Frame::Invalid;
    }

    object = document.object();
    return Frame::Object;
}

bool sendFrame(QLocalSocket &socket, const QJsonObject &object)
{
    QByteArray frame = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (frame.size() > maxFrameBytes ||
        socket.bytesToWrite() + frame.size() + 1 > maxWriteQueueBytes) {
        return false;
    }

    frame.append('\n');
    return socket.write(frame) == frame.size();
}

QString parseRequest(const QJsonObject &object, Request &request)
{
    request = {};
    const QJsonValue id = object.value(QStringLiteral("id"));
    if (!validId(id)) {
        return QStringLiteral("Invalid request ID.");
    }
    request.id = id.toString();
    if (object.value(QStringLiteral("version")) != version) {
        return QStringLiteral("Unsupported protocol version.");
    }

    const auto operation = object.value(QStringLiteral("op"));
    const auto item = std::ranges::find_if(
        operations, [&operation](const auto &entry) { return operation == entry.second; });
    if (item == std::end(operations)) {
        return QStringLiteral("Unknown operation.");
    }
    const auto args = object.value(QStringLiteral("args"));
    if (object.size() != 4 || !args.isObject()) {
        return QStringLiteral("Invalid request fields.");
    }
    request.operation = item->first;
    request.args = args.toObject();
    return validArgs(request) ? QString{} : QStringLiteral("Invalid operation arguments.");
}

QJsonObject makeRequest(const Request &request)
{
    const auto item = std::ranges::find(operations, request.operation,
                                        &std::pair<Operation, QLatin1StringView>::first);
    return {
        {QStringLiteral("version"), version},
        {QStringLiteral("id"), request.id},
        {QStringLiteral("op"), item == std::end(operations) ? QString{} : QString(item->second)},
        {QStringLiteral("args"), request.args}};
}

QJsonObject successReply(const QString &id, const QJsonObject &data)
{
    return {{QStringLiteral("version"), version},
            {QStringLiteral("id"), id},
            {QStringLiteral("ok"), true},
            {QStringLiteral("data"), data}};
}

QJsonObject errorReply(const QString &id, const QString &error)
{
    return {{QStringLiteral("version"), version},
            {QStringLiteral("id"), id},
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), error}};
}

bool parseReply(const QJsonObject &object, const Request &request, QString &error,
                QJsonObject &data)
{
    error.clear();
    data = {};
    const auto ok = object.value(QStringLiteral("ok"));
    if (object.size() != 4 || object.value(QStringLiteral("version")) != version ||
        object.value(QStringLiteral("id")) != request.id || !ok.isBool()) {
        return false;
    }

    if (!ok.toBool()) {
        error = object.value(QStringLiteral("error")).toString();
        return !error.trimmed().isEmpty();
    }

    const auto result = object.value(QStringLiteral("data"));
    data = result.toObject();
    return result.isObject();
}

QJsonObject makeEvent(const ServerEvent &event)
{
    const auto item =
        std::ranges::find(events, event.kind, &std::pair<EventKind, QLatin1StringView>::first);
    QJsonObject data;
    if (event.kind == EventKind::DevicesChanged) {
        data.insert(QStringLiteral("devices"), discoveredDevicesToJson(event.devices));
    } else {
        data.insert(QStringLiteral("state"), snapshotToJson(event.snapshot));
        if (event.kind == EventKind::TestInput && event.resolution) {
            data.insert(QStringLiteral("resolution"), resolutionToJson(*event.resolution));
        } else if (event.kind == EventKind::DeviceError) {
            data.insert(QStringLiteral("error"), event.error);
        } else if (event.kind == EventKind::EditSelect) {
            data.insert(QStringLiteral("control"), event.controlId);
        }
    }
    return {{QStringLiteral("version"), version},
            {QStringLiteral("event"), item == std::end(events) ? QString{} : QString(item->second)},
            {QStringLiteral("data"), data}};
}

bool parseEvent(const QJsonObject &object, ServerEvent &event)
{
    event = {};
    if (object.size() != 3 || object.value(QStringLiteral("version")) != version) {
        return false;
    }
    const auto name = object.value(QStringLiteral("event"));
    const auto item =
        std::ranges::find_if(events, [&name](const auto &entry) { return name == entry.second; });
    const auto dataValue = object.value(QStringLiteral("data"));
    if (item == std::end(events) || !dataValue.isObject()) {
        return false;
    }
    const QJsonObject data = dataValue.toObject();
    event.kind = item->first;
    if (event.kind == EventKind::DevicesChanged) {
        if (data.size() != 1) {
            return false;
        }
        const auto parsedDevices = discoveredDevicesFromJson(data.value(QStringLiteral("devices")));
        if (!parsedDevices) {
            return false;
        }
        event.devices = *parsedDevices;
        return true;
    }

    const auto parsedState = snapshotFromJson(data.value(QStringLiteral("state")).toObject());
    if (!parsedState) {
        return false;
    }
    event.snapshot = *parsedState;
    switch (event.kind) {
    case EventKind::StateChanged:
        return data.size() == 1;
    case EventKind::TestInput:
        if (data.size() != 2 || event.snapshot.mode != Mode::Test) {
            return false;
        }
        event.resolution = resolutionFromJson(data.value(QStringLiteral("resolution")).toObject());
        return event.resolution.has_value();
    case EventKind::DeviceError: {
        const auto errorValue = data.value(QStringLiteral("error"));
        if (data.size() != 2 || !errorValue.isString()) {
            return false;
        }
        event.error = errorValue.toString();
        return !event.error.trimmed().isEmpty() && event.error.size() <= maxReasonLength;
    }
    case EventKind::EditSelect: {
        const auto controlValue = data.value(QStringLiteral("control"));
        if (data.size() != 2 || event.snapshot.mode != Mode::Edit || !controlValue.isString()) {
            return false;
        }
        const QString control = controlValue.toString();
        if (!knownControl(control)) {
            return false;
        }
        event.controlId = control;
        return true;
    }
    case EventKind::DevicesChanged:
        return false;
    }
    return false;
}

bool knownControl(const ControlId &id) { return xkeys::knownControl(defaultDeviceId(), id); }

QString modeName(Mode mode)
{
    switch (mode) {
    case Mode::Inactive:
        return QStringLiteral("Inactive");
    case Mode::Edit:
        return QStringLiteral("Edit");
    case Mode::Active:
        return QStringLiteral("Active");
    case Mode::Test:
        return QStringLiteral("Test");
    case Mode::Suppressed:
        return QStringLiteral("Suppressed");
    case Mode::Fault:
        return QStringLiteral("Fault");
    }
    return {};
}

QJsonObject snapshotToJson(const Snapshot &snapshot)
{
    QJsonArray output;
    for (const auto &event : snapshot.output) {
        output.append(
            QJsonObject{{QStringLiteral("code"), event.code},
                        {QStringLiteral("transition"), transitionName(event.transition)}});
    }
    QJsonObject object{
        {QStringLiteral("mode"), modeName(snapshot.mode)},
        {QStringLiteral("activeId"), snapshot.activeId},
        {QStringLiteral("activeName"), snapshot.activeName},
        {QStringLiteral("activeRevision"), snapshot.activeRevision},
        {QStringLiteral("editProfileId"), snapshot.editProfileId},
        {QStringLiteral("activeLayer"), snapshot.activeLayer},
        {QStringLiteral("heldControls"), QJsonArray::fromStringList(snapshot.heldControls)},
        {QStringLiteral("ownedKeys"), keysToJson(snapshot.ownedKeys)},
        {QStringLiteral("output"), output}};
    if (!snapshot.reason.isEmpty()) {
        object.insert(QStringLiteral("reason"), snapshot.reason);
    }
    return object;
}

std::optional<Snapshot> snapshotFromJson(const QJsonObject &object)
{
    const auto mode = object.value(QStringLiteral("mode"));
    const auto id = object.value(QStringLiteral("activeId"));
    const auto name = object.value(QStringLiteral("activeName"));
    const auto revision = object.value(QStringLiteral("activeRevision"));
    const auto editId = object.value(QStringLiteral("editProfileId"));
    const auto layer = object.value(QStringLiteral("activeLayer"));
    const auto held = object.value(QStringLiteral("heldControls"));
    const auto keys = keysFromJson(object.value(QStringLiteral("ownedKeys")));
    const auto output = object.value(QStringLiteral("output"));
    const bool hasReason = object.contains(QStringLiteral("reason"));
    const auto reason = object.value(QStringLiteral("reason"));
    const qsizetype expectedSize = hasReason ? 10 : 9;
    if (object.size() != expectedSize || !id.isString() || !name.isString() ||
        !validRevision(revision) || !editId.isString() || (layer != 1 && layer != 2) ||
        !held.isArray() || !keys || !output.isArray() ||
        output.toArray().size() > maxOutputEvents) {
        return std::nullopt;
    }
    if (hasReason && (!reason.isString() || reason.toString().trimmed().isEmpty() ||
                      reason.toString().size() > maxReasonLength)) {
        return std::nullopt;
    }

    auto validActiveIdentity = [&] {
        const Revision rev = revision.toInteger(-1);
        return rev > 0 &&
               static_cast<bool>(validateProfileIdentity(id.toString(), name.toString(), rev));
    };
    auto emptyActiveIdentity = [&] {
        return id.toString().isEmpty() && name.toString().isEmpty() && revision == 0;
    };

    Snapshot result;
    if (mode == modeName(Mode::Active) || mode == modeName(Mode::Test)) {
        result.mode = mode == modeName(Mode::Active) ? Mode::Active : Mode::Test;
        if (!validActiveIdentity() || !editId.toString().isEmpty()) {
            return std::nullopt;
        }
    } else if (mode == modeName(Mode::Suppressed) || mode == modeName(Mode::Fault)) {
        result.mode = mode == modeName(Mode::Suppressed) ? Mode::Suppressed : Mode::Fault;
        const bool identityOk = result.mode == Mode::Suppressed
                                    ? validActiveIdentity()
                                    : (validActiveIdentity() || emptyActiveIdentity());
        if (!identityOk || !editId.toString().isEmpty() || layer != 1 ||
            !held.toArray().isEmpty() || !keys->isEmpty() || !output.toArray().isEmpty()) {
            return std::nullopt;
        }
    } else {
        if (!emptyActiveIdentity() || layer != 1 || !held.toArray().isEmpty() || !keys->isEmpty()) {
            return std::nullopt;
        }
        if (mode == modeName(Mode::Edit)) {
            result.mode = Mode::Edit;
            if (QUuid::fromString(editId.toString()).toString(QUuid::WithoutBraces) != editId ||
                !output.toArray().isEmpty()) {
                return std::nullopt;
            }
        } else if (mode != modeName(Mode::Inactive) || !editId.toString().isEmpty()) {
            return std::nullopt;
        }
    }

    result.activeId = id.toString();
    result.activeName = name.toString();
    result.activeRevision = revision.toInteger();
    result.editProfileId = editId.toString();
    result.activeLayer = layer.toInt();
    result.reason = hasReason ? reason.toString() : QString{};
    const auto &spec = tartarusV2Spec();
    const auto heldArray = held.toArray();
    for (const auto item : heldArray) {
        const auto controlId = item.toString();
        const auto *control = findControl(spec, controlId);
        if (!control || result.heldControls.contains(controlId) ||
            control->kind == ControlKind::Impulse) {
            return std::nullopt;
        }
        result.heldControls.append(controlId);
    }
    if ((result.activeLayer == 2 &&
         (spec.layerControl.isEmpty() || !result.heldControls.contains(spec.layerControl))) ||
        (result.heldControls.isEmpty() && !keys->isEmpty())) {
        return std::nullopt;
    }
    result.ownedKeys = *keys;

    const auto outputArray = output.toArray();
    for (const auto item : outputArray) {
        const auto event = item.toObject();
        const int code = supportedKey(event.value(QStringLiteral("code")));
        const auto transition = event.value(QStringLiteral("transition"));
        const bool down = transition == transitionName(KeyTransition::Down);
        if (event.size() != 2 || code == -1 ||
            (!down && transition != transitionName(KeyTransition::Up)) ||
            (down && result.mode != Mode::Active && result.mode != Mode::Test)) {
            return std::nullopt;
        }
        result.output.append({code, down ? KeyTransition::Down : KeyTransition::Up});
    }
    // Rewind this batch from the reported final keyboard state. Each key must
    // alternate Down and Up, and its final transition must match ownership.
    QSet<int> owned(keys->begin(), keys->end());
    for (auto it = result.output.crbegin(); it != result.output.crend(); ++it) {
        if (it->transition == KeyTransition::Down) {
            if (!owned.remove(it->code)) {
                return std::nullopt;
            }
        } else {
            if (owned.contains(it->code)) {
                return std::nullopt;
            }
            owned.insert(it->code);
        }
    }
    return result;
}

QJsonObject resolutionToJson(const Resolution &resolution)
{
    return {{QStringLiteral("control"), resolution.control},
            {QStringLiteral("layer"), resolution.layer},
            {QStringLiteral("label"), resolution.label},
            {QStringLiteral("chord"), keysToJson(resolution.chord)},
            {QStringLiteral("blank"), resolution.blank},
            {QStringLiteral("layerControl"), resolution.layerControl}};
}

std::optional<Resolution> resolutionFromJson(const QJsonObject &object)
{
    const auto control = object.value(QStringLiteral("control")).toString();
    const auto layer = object.value(QStringLiteral("layer"));
    const auto label = object.value(QStringLiteral("label")).toString();
    const auto keys = keysFromJson(object.value(QStringLiteral("chord")));
    const auto blank = object.value(QStringLiteral("blank"));
    const auto layerControl = object.value(QStringLiteral("layerControl"));
    if (object.size() != 6 || !knownControl(control) || (layer != 1 && layer != 2) || !keys ||
        keys->size() > 16 || !blank.isBool() || !layerControl.isBool()) {
        return std::nullopt;
    }
    const auto &spec = tartarusV2Spec();
    if (layerControl.toBool()) {
        if (spec.layerControl.isEmpty() || control != spec.layerControl || blank.toBool() ||
            !keys->isEmpty() || label != QStringLiteral("Layer %1").arg(layer.toInt())) {
            return std::nullopt;
        }
    } else if (blank.toBool() != keys->isEmpty() || label != chordLabel(*keys)) {
        return std::nullopt;
    }

    return Resolution{control, layer.toInt(),         label, *keys, blank.toBool(), true,
                      {},      layerControl.toBool(), {}};
}

QJsonObject metadataToJson(const Profile &profile)
{
    QJsonArray devices;
    for (const auto &entry : profile.devices) {
        devices.append(QJsonObject{{QStringLiteral("deviceId"), entry.deviceId},
                                   {QStringLiteral("specId"), entry.specId},
                                   {QStringLiteral("displayName"), entry.displayName},
                                   {QStringLiteral("thumbLayer"), entry.thumbLayer}});
    }
    return {{QStringLiteral("id"), profile.id},
            {QStringLiteral("name"), profile.name},
            {QStringLiteral("revision"), profile.revision},
            {QStringLiteral("devices"), devices}};
}

bool validMetadata(const QJsonObject &object)
{
    const auto idVal = object.value(QStringLiteral("id"));
    const auto nameVal = object.value(QStringLiteral("name"));
    const auto revVal = object.value(QStringLiteral("revision"));
    const auto devicesVal = object.value(QStringLiteral("devices"));
    const auto revision = revVal.toInteger(-1);
    if (object.size() != 4 || !idVal.isString() || !nameVal.isString() || !revVal.isDouble() ||
        static_cast<double>(revision) != revVal.toDouble() || revision <= 0 ||
        !devicesVal.isArray()) {
        return false;
    }
    if (!validateProfileIdentity(idVal.toString(), nameVal.toString(), revision)) {
        return false;
    }
    const QJsonArray devices = devicesVal.toArray();
    if (devices.isEmpty() || devices.size() > maxProfileDevices) {
        return false;
    }
    QList<std::pair<DeviceId, DeviceId>> seenDevices;
    seenDevices.reserve(devices.size());
    for (const auto item : devices) {
        if (!item.isObject()) {
            return false;
        }
        const QJsonObject dev = item.toObject();
        const auto deviceIdVal = dev.value(QStringLiteral("deviceId"));
        const auto specIdVal = dev.value(QStringLiteral("specId"));
        const auto displayNameVal = dev.value(QStringLiteral("displayName"));
        const auto thumbLayerVal = dev.value(QStringLiteral("thumbLayer"));
        if (dev.size() != 4 || !deviceIdVal.isString() || !specIdVal.isString() ||
            !displayNameVal.isString() || !thumbLayerVal.isBool()) {
            return false;
        }
        const DeviceId deviceId = deviceIdVal.toString();
        const DeviceId specId = specIdVal.toString();
        const bool duplicate = std::ranges::any_of(seenDevices, [&](const auto &seen) {
            return sameProfileDevice(seen.first, seen.second, deviceId, specId);
        });
        if (duplicate || !validateDeviceDescriptor(deviceId, specId, displayNameVal.toString(),
                                                   thumbLayerVal.toBool())) {
            return false;
        }
        seenDevices.append({deviceId, specId});
    }
    return true;
}

std::optional<QList<DeviceEntry>> createDevicesFromJson(const QJsonValue &value)
{
    if (!value.isArray()) {
        return std::nullopt;
    }
    const QJsonArray array = value.toArray();
    if (array.isEmpty() || array.size() > maxProfileDevices) {
        return std::nullopt;
    }
    QList<DeviceEntry> entries;
    entries.reserve(array.size());
    for (const auto item : array) {
        if (!item.isObject()) {
            return std::nullopt;
        }
        const QJsonObject dev = item.toObject();
        const auto deviceIdVal = dev.value(QStringLiteral("deviceId"));
        const auto specIdVal = dev.value(QStringLiteral("specId"));
        const auto displayNameVal = dev.value(QStringLiteral("displayName"));
        if (dev.size() != 3 || !deviceIdVal.isString() || !specIdVal.isString() ||
            !displayNameVal.isString()) {
            return std::nullopt;
        }
        const DeviceId deviceId = deviceIdVal.toString();
        const DeviceId specId = specIdVal.toString();
        const QString displayName = displayNameVal.toString();
        const bool duplicate = std::ranges::any_of(entries, [&](const DeviceEntry &existing) {
            return sameProfileDevice(existing.deviceId, existing.specId, deviceId, specId);
        });
        if (duplicate || !validateDeviceDescriptor(deviceId, specId, displayName, false)) {
            return std::nullopt;
        }
        entries.append(makeBlankDeviceEntry(deviceId, specId, displayName));
    }
    return entries;
}

QString transportName(DeviceTransport transport)
{
    switch (transport) {
    case DeviceTransport::Usb:
        return QStringLiteral("usb");
    case DeviceTransport::WirelessReceiver:
        return QStringLiteral("wirelessReceiver");
    case DeviceTransport::Bluetooth:
        return QStringLiteral("bluetooth");
    case DeviceTransport::Other:
        return QStringLiteral("other");
    }
    return {};
}

QString deviceClassName(DeviceClass deviceClass)
{
    switch (deviceClass) {
    case DeviceClass::Keypad:
        return QStringLiteral("keypad");
    case DeviceClass::Keyboard:
        return QStringLiteral("keyboard");
    case DeviceClass::Mouse:
        return QStringLiteral("mouse");
    case DeviceClass::Gamepad:
        return QStringLiteral("gamepad");
    case DeviceClass::Touchpad:
        return QStringLiteral("touchpad");
    case DeviceClass::Tablet:
        return QStringLiteral("tablet");
    case DeviceClass::Media:
        return QStringLiteral("media");
    case DeviceClass::Other:
        return QStringLiteral("other");
    }
    return {};
}

QString accessStateName(AccessState access)
{
    switch (access) {
    case AccessState::Ready:
        return QStringLiteral("ready");
    case AccessState::NoAccess:
        return QStringLiteral("noAccess");
    case AccessState::PartialAccess:
        return QStringLiteral("partialAccess");
    }
    return {};
}

QJsonObject discoveredDeviceToJson(const DiscoveredDevice &device)
{
    return {{QStringLiteral("id"), device.id},
            {QStringLiteral("specId"), device.specId},
            {QStringLiteral("name"), device.name},
            {QStringLiteral("vendor"), static_cast<int>(device.vendor)},
            {QStringLiteral("product"), static_cast<int>(device.product)},
            {QStringLiteral("transport"), transportName(device.transport)},
            {QStringLiteral("deviceClass"), deviceClassName(device.deviceClass)},
            {QStringLiteral("access"), accessStateName(device.access)},
            {QStringLiteral("interfaceCount"), device.interfaceCount}};
}

std::optional<DiscoveredDevice> discoveredDeviceFromJson(const QJsonObject &object)
{
    constexpr int maxInterfacesPerDevice = 256;
    if (object.size() != 9) {
        return std::nullopt;
    }

    const auto idVal = object.value(QStringLiteral("id"));
    const auto specVal = object.value(QStringLiteral("specId"));
    const auto nameVal = object.value(QStringLiteral("name"));
    const auto vendorVal = object.value(QStringLiteral("vendor"));
    const auto productVal = object.value(QStringLiteral("product"));
    const auto transportVal = object.value(QStringLiteral("transport"));
    const auto classVal = object.value(QStringLiteral("deviceClass"));
    const auto accessVal = object.value(QStringLiteral("access"));
    const auto countVal = object.value(QStringLiteral("interfaceCount"));

    if (!validId(idVal) || !specVal.isString() || !nameVal.isString() || !vendorVal.isDouble() ||
        !productVal.isDouble() || !transportVal.isString() || !classVal.isString() ||
        !accessVal.isString() || !countVal.isDouble()) {
        return std::nullopt;
    }

    const QString id = idVal.toString();
    if (std::ranges::any_of(id, [](QChar ch) {
            return ch.isNull() || ch < u' ' || ch == QChar(0x7f) || ch.isSpace();
        })) {
        return std::nullopt;
    }

    const QString specId = specVal.toString();
    if (!specId.isEmpty() && findDeviceSpec(specId) == nullptr) {
        return std::nullopt;
    }

    const QString name = nameVal.toString();
    if (name.trimmed().isEmpty() || name.size() > maxDeviceNameLength ||
        std::ranges::any_of(
            name, [](QChar ch) { return ch.isNull() || ch < u' ' || ch == QChar(0x7f); })) {
        return std::nullopt;
    }

    const qint64 vendor = vendorVal.toInteger(-1);
    const qint64 product = productVal.toInteger(-1);
    const qint64 count = countVal.toInteger(-1);
    if (vendor < 0 || vendor > 0xffff || static_cast<double>(vendor) != vendorVal.toDouble() ||
        product < 0 || product > 0xffff || static_cast<double>(product) != productVal.toDouble() ||
        count < 1 || count > maxInterfacesPerDevice ||
        static_cast<double>(count) != countVal.toDouble()) {
        return std::nullopt;
    }

    std::optional<DeviceTransport> transport;
    for (const DeviceTransport candidate : {DeviceTransport::Usb, DeviceTransport::WirelessReceiver,
                                            DeviceTransport::Bluetooth, DeviceTransport::Other}) {
        if (transportVal.toString() == transportName(candidate)) {
            transport = candidate;
            break;
        }
    }
    if (!transport) {
        return std::nullopt;
    }

    std::optional<DeviceClass> deviceClass;
    for (const DeviceClass candidate :
         {DeviceClass::Keypad, DeviceClass::Keyboard, DeviceClass::Mouse, DeviceClass::Gamepad,
          DeviceClass::Touchpad, DeviceClass::Tablet, DeviceClass::Media, DeviceClass::Other}) {
        if (classVal.toString() == deviceClassName(candidate)) {
            deviceClass = candidate;
            break;
        }
    }
    if (!deviceClass) {
        return std::nullopt;
    }

    std::optional<AccessState> access;
    for (const AccessState candidate :
         {AccessState::Ready, AccessState::NoAccess, AccessState::PartialAccess}) {
        if (accessVal.toString() == accessStateName(candidate)) {
            access = candidate;
            break;
        }
    }
    if (!access) {
        return std::nullopt;
    }

    return DiscoveredDevice{
        idVal.toString(),
        specId,
        name,
        static_cast<quint16>(vendor),
        static_cast<quint16>(product),
        *transport,
        *deviceClass,
        *access,
        static_cast<int>(count),
    };
}

QJsonArray discoveredDevicesToJson(const QList<DiscoveredDevice> &devices)
{
    QJsonArray array;
    const qsizetype limit = std::min(devices.size(), maxDiscoveredDevices);
    for (qsizetype index = 0; index < limit; ++index) {
        array.append(discoveredDeviceToJson(devices.at(index)));
    }
    return array;
}

std::optional<QList<DiscoveredDevice>> discoveredDevicesFromJson(const QJsonValue &value)
{
    if (!value.isArray()) {
        return std::nullopt;
    }
    const QJsonArray array = value.toArray();
    if (array.size() > maxDiscoveredDevices) {
        return std::nullopt;
    }
    QList<DiscoveredDevice> result;
    result.reserve(array.size());
    QSet<QString> seenIds;
    for (const auto item : array) {
        if (!item.isObject()) {
            return std::nullopt;
        }
        auto parsed = discoveredDeviceFromJson(item.toObject());
        if (!parsed || seenIds.contains(parsed->id)) {
            return std::nullopt;
        }
        seenIds.insert(parsed->id);
        result.append(std::move(*parsed));
    }
    return result;
}

} // namespace xkeys::ipc
