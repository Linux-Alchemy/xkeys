#include "core/device_spec.h"
#include "core/profile_store.h"
#include "ipc/protocol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

#include <barrier>
#include <future>
#include <linux/input-event-codes.h>
#include <sys/stat.h>

namespace
{

using namespace xkeys;

const auto firstId = QStringLiteral("abcdef00-1000-4000-8000-000000000001");
const auto secondId = QStringLiteral("abcdef00-1000-4000-8000-000000000002");
const auto firstControl = QStringLiteral("key01");
const auto basiliskId = QStringLiteral("dev:0003:1532:0085:ba111a401087");
const auto tartarusDiscoveredId = QStringLiteral("dev:0003:1532:022b:788027903903");
const auto genericSideBtn = QStringLiteral("ev:mouse:key:275");
const auto genericWheelUp = QStringLiteral("ev:mouse:rel_pos:8");

QString profilePath(const QString &directory, const ProfileId &id)
{
    return QDir(directory).filePath(id + QStringLiteral(".json"));
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush() &&
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
}

bool writeProfile(const QString &path, const Profile &profile)
{
    return writeFile(path, QJsonDocument(profileToJson(profile)).toJson(QJsonDocument::Compact));
}

template <typename T> void expectError(const Result<T> &result, ErrorCode code)
{
    QVERIFY(!result);
    QCOMPARE(result.error().code, code);
    QVERIFY(!result.error().message.isEmpty());
}

QJsonObject replaceFirstDevice(QJsonObject profile, const QJsonObject &device)
{
    auto devices = profile.value(QStringLiteral("devices")).toArray();
    devices[0] = device;
    profile.insert(QStringLiteral("devices"), devices);
    return profile;
}

QJsonObject replaceFirstLayer(QJsonObject profile, const QJsonObject &layer)
{
    auto devices = profile.value(QStringLiteral("devices")).toArray();
    auto device = devices.at(0).toObject();
    auto layers = device.value(QStringLiteral("layers")).toArray();
    layers[0] = layer;
    device.insert(QStringLiteral("layers"), layers);
    devices[0] = device;
    profile.insert(QStringLiteral("devices"), devices);
    return profile;
}

QJsonObject replaceFirstBinding(const QJsonObject &profile, const QJsonValue &binding)
{
    auto layer = profile.value(QStringLiteral("devices"))
                     .toArray()
                     .at(0)
                     .toObject()
                     .value(QStringLiteral("layers"))
                     .toArray()
                     .at(0)
                     .toObject();
    layer.insert(firstControl, binding);
    return replaceFirstLayer(profile, layer);
}

QJsonObject makeSchemaV2Json(const ProfileId &id, const QString &name, Revision revision,
                             bool thumbLayer = false)
{
    QJsonArray layers;
    for (int i = 0; i < 2; ++i) {
        QJsonObject controls;
        for (const auto &control : tartarusV2Spec().controls) {
            QJsonArray keys;
            QString label;
            if (i == 0 && control.id == firstControl) {
                label = QStringLiteral("Legacy Action");
                keys = QJsonArray{KEY_LEFTCTRL, KEY_E};
            }
            controls.insert(control.id, QJsonObject{{QStringLiteral("label"), label},
                                                    {QStringLiteral("keys"), keys}});
        }
        layers.append(controls);
    }
    return {{QStringLiteral("version"), 2},
            {QStringLiteral("device"), defaultDeviceId()},
            {QStringLiteral("id"), id},
            {QStringLiteral("name"), name},
            {QStringLiteral("revision"), revision},
            {QStringLiteral("thumbLayer"), thumbLayer},
            {QStringLiteral("layers"), layers}};
}

class RestorePermissions
{
  public:
    explicit RestorePermissions(const QString &path)
        : m_path(path), m_permissions(QFile::permissions(path))
    {
    }
    ~RestorePermissions() { QFile::setPermissions(m_path, m_permissions); }

    RestorePermissions(const RestorePermissions &) = delete;
    RestorePermissions &operator=(const RestorePermissions &) = delete;

  private:
    QString m_path;
    QFile::Permissions m_permissions;
};

} // namespace

class ProfileTest : public QObject
{
    Q_OBJECT

  private slots:
    void bothLayersStartBlank();
    void roundTripsAndPersistsEdits();
    void readsSchemaV2LosslesslyWithoutModifyingDiskAndSavesV3();
    void supportsMultiDeviceAndGenericControlsAndDeviceMutation();
    void validatesDeviceIdsAndGenericControlTokens();
    void rejectsUnsafeNamesIdsAndFiles();
    void rejectsMalformedSchema_data();
    void rejectsMalformedSchema();
    void rejectsStaleUpdatesAndRemovals();
    void serializesCompetingWriters();
    void rejectsDuplicateNames();
    void failedWritesPreserveReadableBytes();
    void rejectsMalformedAndOversizedFiles();
    void enforcesProfileAndRevisionLimits();
    void enforcesPermissionsAndRejectsFifoAndSharedRoot();
    void validatesIpcV4MetadataCreateArgsAndFrameLimit();
};

void ProfileTest::bothLayersStartBlank()
{
    const auto profile = makeBlankProfile(firstId, QStringLiteral("Example"));
    QCOMPARE(profile.id, firstId);
    QCOMPARE(profile.name, QStringLiteral("Example"));
    QCOMPARE(profile.revision, 0);
    QCOMPARE(profile.devices.size(), 1);
    const auto *primary = profile.primaryDevice();
    QVERIFY(primary != nullptr);
    QCOMPARE(primary->deviceId, defaultDeviceId());
    QCOMPARE(primary->specId, defaultDeviceId());
    QCOMPARE(primary->displayName, tartarusV2Spec().name);
    QVERIFY(!primary->thumbLayer);
    QVERIFY(validateProfile(profile));
    for (const auto &layer : primary->layers) {
        QCOMPARE(layer.size(), 28);
        for (const auto &control : tartarusV2Spec().controls) {
            QVERIFY(layer.contains(control.id));
            QVERIFY(layer.value(control.id).label.isEmpty());
            QVERIFY(layer.value(control.id).chord.isEmpty());
        }
    }
}

void ProfileTest::roundTripsAndPersistsEdits()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("profiles"));
    ProfileStore store(root);

    const auto empty = store.list();
    QVERIFY(empty);
    QVERIFY(empty.value().isEmpty());
    expectError(store.load(firstId), ErrorCode::NotFound);
    QVERIFY(!QFileInfo::exists(root));

    auto profile = makeBlankProfile(firstId, QStringLiteral("First"));
    const auto created = store.save(profile, 0);
    QVERIFY2(created, created ? "" : qPrintable(created.error().message));
    QCOMPARE(created.value(), 1);
    profile.revision = created.value();
    const auto saved = store.load(firstId);
    QVERIFY(saved);
    QCOMPARE(saved.value(), profile);
    QVERIFY(QFileInfo::exists(profilePath(root, firstId)));

    // Saved JSON uses Schema v3.
    const QJsonDocument doc = QJsonDocument::fromJson(readFile(profilePath(root, firstId)));
    QCOMPARE(doc.object().value(QStringLiteral("version")), QJsonValue(3));

    profile.name = QStringLiteral("Renamed");
    profile.devices[0].thumbLayer = true;
    profile.devices[0].layers[0][firstControl] = {QStringLiteral("Ctrl+Alt+E"),
                                                  {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
    profile.devices[0].layers[1][firstControl] = {{}, {KEY_RIGHTSHIFT, KEY_F}};
    const auto decoded = profileFromJson(profileToJson(profile));
    QVERIFY(decoded);
    QCOMPARE(decoded.value(), profile);

    const auto updated = store.save(profile, profile.revision);
    QVERIFY(updated);
    QCOMPARE(updated.value(), 2);
    profile.revision = updated.value();
    const auto listed = store.list();
    QVERIFY(listed);
    QCOMPARE(listed.value(), QList<Profile>{profile});

    QVERIFY(store.remove(firstId, profile.revision));
    expectError(store.load(firstId), ErrorCode::NotFound);
    QVERIFY(!QFileInfo::exists(profilePath(root, firstId)));
}

void ProfileTest::readsSchemaV2LosslesslyWithoutModifyingDiskAndSavesV3()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    ProfileStore store(root);

    const QJsonObject v2Obj = makeSchemaV2Json(firstId, QStringLiteral("TopstepX"), 3, true);
    const QByteArray v2Bytes = QJsonDocument(v2Obj).toJson(QJsonDocument::Compact);
    const QString path = profilePath(root, firstId);
    QVERIFY(writeFile(path, v2Bytes));

    // Read via load() and list() — must be lossless and must NEVER rewrite disk bytes.
    const auto loaded = store.load(firstId);
    QVERIFY2(loaded, loaded ? "" : qPrintable(loaded.error().message));
    QCOMPARE(loaded.value().id, firstId);
    QCOMPARE(loaded.value().name, QStringLiteral("TopstepX"));
    QCOMPARE(loaded.value().revision, 3);
    QCOMPARE(loaded.value().devices.size(), 1);
    const auto &dev = loaded.value().devices.first();
    QCOMPARE(dev.deviceId, defaultDeviceId());
    QCOMPARE(dev.specId, defaultDeviceId());
    QCOMPARE(dev.displayName, tartarusV2Spec().name);
    QCOMPARE(dev.thumbLayer, true);
    QCOMPARE(dev.layers[0].value(firstControl),
             (Binding{QStringLiteral("Legacy Action"), {KEY_LEFTCTRL, KEY_E}}));
    QCOMPARE(readFile(path), v2Bytes);

    const auto listed = store.list();
    QVERIFY(listed);
    QCOMPARE(listed.value(), QList<Profile>{loaded.value()});
    QCOMPARE(readFile(path), v2Bytes);

    // Explicit save writes Schema v3 atomically.
    Profile updated = loaded.value();
    updated.name = QStringLiteral("TopstepX v3");
    const auto savedRev = store.save(updated, 3);
    QVERIFY2(savedRev, savedRev ? "" : qPrintable(savedRev.error().message));
    QCOMPARE(savedRev.value(), 4);
    const QJsonObject onDisk = QJsonDocument::fromJson(readFile(path)).object();
    QCOMPARE(onDisk.value(QStringLiteral("version")), QJsonValue(3));
    QVERIFY(onDisk.value(QStringLiteral("devices")).isArray());
    QCOMPARE(onDisk.value(QStringLiteral("devices")).toArray().size(), 1);

    // Malformed Schema v2 still fails closed.
    auto badV2 = v2Obj;
    badV2.insert(QStringLiteral("device"), QStringLiteral("unknown-pad"));
    expectError(profileFromJson(badV2), ErrorCode::Invalid);
    auto extraV2 = v2Obj;
    extraV2.insert(QStringLiteral("extra"), true);
    expectError(profileFromJson(extraV2), ErrorCode::Invalid);
}

void ProfileTest::supportsMultiDeviceAndGenericControlsAndDeviceMutation()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore store(temp.filePath(QStringLiteral("profiles")));

    DeviceEntry tartarus =
        makeBlankDeviceEntry(tartarusDiscoveredId, defaultDeviceId(), QStringLiteral("Tartarus"));
    tartarus.thumbLayer = true;
    tartarus.layers[0][firstControl] = {QStringLiteral("Kick"), {KEY_F}};

    DeviceEntry basilisk = makeBlankDeviceEntry(basiliskId, QString(genericSpecId),
                                                QStringLiteral("Razer Basilisk V2"));
    basilisk.layers[0].insert(genericSideBtn, {QStringLiteral("Interrupt"), {KEY_LEFTCTRL, KEY_1}});
    basilisk.layers[0].insert(genericWheelUp, {QStringLiteral("Target"), {KEY_TAB}});

    Profile warcraft = makeBlankProfile(firstId, QStringLiteral("Warcraft"),
                                        QList<DeviceEntry>{tartarus, basilisk});
    const auto created = store.save(warcraft, 0);
    QVERIFY2(created, created ? "" : qPrintable(created.error().message));
    warcraft.revision = created.value();

    const auto loaded = store.load(firstId);
    QVERIFY2(loaded, loaded ? "" : qPrintable(loaded.error().message));
    QCOMPARE(loaded.value(), warcraft);
    QVERIFY(loaded.value().findDevice(tartarusDiscoveredId) != nullptr);
    QVERIFY(loaded.value().findDevice(basiliskId) != nullptr);
    QCOMPARE(loaded.value().findSpec(defaultDeviceId()),
             loaded.value().findDevice(tartarusDiscoveredId));

    // Add a third device during Save.
    Profile expanded = loaded.value();
    const QString thirdDevId = QStringLiteral("dev:0003:3434:0810:112233445566");
    expanded.devices.append(makeBlankDeviceEntry(thirdDevId, QString(genericSpecId),
                                                 QStringLiteral("Keychron Q1 Max")));
    const auto rev2 = store.save(expanded, expanded.revision);
    QVERIFY2(rev2, rev2 ? "" : qPrintable(rev2.error().message));
    expanded.revision = rev2.value();
    QCOMPARE(store.load(firstId).value().devices.size(), 3);

    // Remove down to 1 device during Save.
    Profile shrunk = expanded;
    shrunk.devices.removeLast();
    shrunk.devices.removeFirst();
    QCOMPARE(shrunk.devices.size(), 1);
    const auto rev3 = store.save(shrunk, shrunk.revision);
    QVERIFY2(rev3, rev3 ? "" : qPrintable(rev3.error().message));
    shrunk.revision = rev3.value();
    QCOMPARE(store.load(firstId).value(), shrunk);

    // Removing the last remaining device fails closed with ErrorCode::Invalid.
    Profile emptyDevices = shrunk;
    emptyDevices.devices.clear();
    expectError(store.save(emptyDevices, emptyDevices.revision), ErrorCode::Invalid);

    // Max 8 devices succeeds; 9 fails closed.
    Profile eightDevices =
        makeBlankProfile(secondId, QStringLiteral("Eight"), QList<DeviceEntry>{});
    for (int i = 0; i < maxProfileDevices; ++i) {
        const QString devId = QStringLiteral("dev:0003:1532:0085:%1").arg(i, 12, 16, u'0');
        eightDevices.devices.append(
            makeBlankDeviceEntry(devId, QString(genericSpecId), QStringLiteral("Mouse %1").arg(i)));
    }
    QVERIFY(validateProfile(eightDevices));
    QVERIFY(store.save(eightDevices, 0));

    eightDevices.devices.append(
        makeBlankDeviceEntry(QStringLiteral("dev:0003:1532:0085:ffffffffffff"),
                             QString(genericSpecId), QStringLiteral("Mouse 9")));
    expectError(validateProfile(eightDevices), ErrorCode::Invalid);
}

void ProfileTest::validatesDeviceIdsAndGenericControlTokens()
{
    // Valid device IDs.
    QVERIFY(isValidProfileDeviceId(defaultDeviceId()));
    QVERIFY(isValidProfileDeviceId(basiliskId));
    QVERIFY(isValidProfileDeviceId(QStringLiteral("dev:0005:0094:0004:0123456789ab:2")));
    QVERIFY(isValidProfileDeviceId(QStringLiteral("dev:0005:0094:0004:0123456789ab:64")));

    // Invalid device IDs.
    for (const QString &bad : {
             QString{},
             QStringLiteral("unknown-pad"),
             QStringLiteral("demo:razer-tartarus-v2"),
             QStringLiteral("dev:003:1532:0085:0123456789ab"),
             QStringLiteral("dev:0003:1532:0085:0123456789AB"),
             QStringLiteral("dev:0003:1532:0085:0123456789a"),
             QStringLiteral("dev:0003:1532:0085:0123456789abc"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:0"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:1"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:02"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:65"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:extra"),
             QStringLiteral("dev:0003:1532:0085:0123456789ab:2:3"),
         }) {
        QVERIFY2(!isValidProfileDeviceId(bad), qPrintable(bad));
    }

    // Valid generic control IDs.
    for (const QString &good : {
             QStringLiteral("ev:mouse:key:275"),
             QStringLiteral("ev:mouse:rel_pos:8"),
             QStringLiteral("ev:kbd_0-a:rel_neg:1"),
             QStringLiteral("ev:a:key:65535"),
             QStringLiteral("ev:a234567890123456:key:1"),
         }) {
        QVERIFY2(isValidGenericControlId(good), qPrintable(good));
    }

    // Invalid generic control IDs.
    for (const QString &bad : {
             QString{},
             QStringLiteral("key01"),
             QStringLiteral("ev::key:1"),
             QStringLiteral("ev:Mouse:key:275"),
             QStringLiteral("ev:0mouse:key:275"),
             QStringLiteral("ev:a2345678901234567:key:1"),
             QStringLiteral("ev:mouse:abs:1"),
             QStringLiteral("ev:mouse:key:0"),
             QStringLiteral("ev:mouse:key:0275"),
             QStringLiteral("ev:mouse:key:65536"),
             QStringLiteral("ev:mouse:key:-1"),
             QStringLiteral("ev:mouse:key:275:extra"),
             QStringLiteral("ev:mouse:key"),
         }) {
        QVERIFY2(!isValidGenericControlId(bad), qPrintable(bad));
    }

    // Shared core predicates match fixed-spec vs. generic capabilities.
    const DeviceEntry tartarusEntry =
        makeBlankDeviceEntry(defaultDeviceId(), defaultDeviceId(), tartarusV2Spec().name);
    const DeviceEntry genericEntry =
        makeBlankDeviceEntry(basiliskId, QString(genericSpecId), QStringLiteral("Basilisk"));
    QVERIFY(validControlForDevice(tartarusEntry, firstControl));
    QVERIFY(!validControlForDevice(tartarusEntry, genericSideBtn));
    QVERIFY(supportsThumbLayer(tartarusEntry));
    QVERIFY(validControlForDevice(genericEntry, genericSideBtn));
    QVERIFY(!validControlForDevice(genericEntry, firstControl));
    QVERIFY(!supportsThumbLayer(genericEntry));

    // Generic device with >64 controls in a layer fails closed.
    DeviceEntry crowded =
        makeBlankDeviceEntry(basiliskId, QString(genericSpecId), QStringLiteral("Crowded"));
    for (int i = 1; i <= maxGenericControlsPerLayer; ++i) {
        crowded.layers[0].insert(QStringLiteral("ev:mouse:key:%1").arg(i), {QString{}, {KEY_A}});
    }
    QVERIFY(validateDeviceEntry(crowded));
    crowded.layers[0].insert(QStringLiteral("ev:mouse:key:65"), {QString{}, {KEY_B}});
    expectError(validateDeviceEntry(crowded), ErrorCode::Invalid);

    // Consistency: registered spec deviceId with "generic" specId fails closed.
    DeviceEntry mismatched =
        makeBlankDeviceEntry(defaultDeviceId(), QString(genericSpecId), QStringLiteral("Bad Mix"));
    expectError(validateDeviceEntry(mismatched), ErrorCode::Invalid);

    // Generic entry with thumbLayer == true fails closed.
    DeviceEntry genericThumb =
        makeBlankDeviceEntry(basiliskId, QString(genericSpecId), QStringLiteral("Basilisk"));
    genericThumb.thumbLayer = true;
    expectError(validateDeviceEntry(genericThumb), ErrorCode::Invalid);

    // Display name edge cases.
    for (const QString &badName : {
             QString{},
             QStringLiteral(" leading"),
             QStringLiteral("trailing "),
             QStringLiteral("has\tcontrol"),
             QString(maxDeviceNameLength + 1, u'a'),
         }) {
        DeviceEntry entry = makeBlankDeviceEntry(basiliskId, QString(genericSpecId), badName);
        expectError(validateDeviceEntry(entry), ErrorCode::Invalid);
    }
}

void ProfileTest::rejectsUnsafeNamesIdsAndFiles()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("profiles"));
    QVERIFY(QDir().mkdir(root));
    ProfileStore store(root);

    const QStringList invalidNames{QString{},
                                   QStringLiteral("  leading"),
                                   QStringLiteral("trailing "),
                                   QStringLiteral("a/b"),
                                   QStringLiteral("a\\b"),
                                   QStringLiteral("."),
                                   QStringLiteral(".."),
                                   QStringLiteral("a\tb"),
                                   QString(81, u'a')};
    for (const auto &name : invalidNames) {
        expectError(store.save(makeBlankProfile(firstId, name), 0), ErrorCode::Invalid);
    }

    for (const auto &id :
         {QStringLiteral("../outside"), firstId.toUpper(), QStringLiteral("{%1}").arg(firstId)}) {
        expectError(store.load(id), ErrorCode::Invalid);
        expectError(store.save(makeBlankProfile(id, QStringLiteral("Example")), 0),
                    ErrorCode::Invalid);
        expectError(store.remove(id, 1), ErrorCode::Invalid);
    }

    const QString target = temp.filePath(QStringLiteral("outside.json"));
    auto outside = makeBlankProfile(firstId, QStringLiteral("Outside"));
    outside.revision = 1;
    QVERIFY(writeProfile(target, outside));
    const QByteArray original = readFile(target);
    const QString link = profilePath(root, firstId);
    QVERIFY(QFile::link(target, link));
    QVERIFY(QFileInfo(link).isSymLink());
    expectError(store.load(firstId), ErrorCode::Invalid);
    expectError(store.list(), ErrorCode::Invalid);
    expectError(store.remove(firstId, 1), ErrorCode::Invalid);
    expectError(store.save(outside, 1), ErrorCode::Invalid);
    QCOMPARE(readFile(target), original);

    QVERIFY(QFile::remove(target));
    expectError(store.load(firstId), ErrorCode::Invalid);
    expectError(store.list(), ErrorCode::Invalid);
    expectError(store.save(makeBlankProfile(firstId, QStringLiteral("Safe")), 0),
                ErrorCode::Invalid);
    QVERIFY(QFileInfo(link).isSymLink());
}

void ProfileTest::rejectsMalformedSchema_data()
{
    QTest::addColumn<QJsonObject>("object");
    const auto valid = profileToJson(makeBlankProfile(firstId, QStringLiteral("Example")));
    auto object = valid;
    object.insert(QStringLiteral("version"), 1);
    QTest::newRow("legacy version 1") << object;
    object = valid;
    object.insert(QStringLiteral("version"), 4);
    QTest::newRow("unknown version 4") << object;
    object = valid;
    object.insert(QStringLiteral("version"), QStringLiteral("3"));
    QTest::newRow("version string") << object;
    object = valid;
    object.remove(QStringLiteral("devices"));
    QTest::newRow("missing devices") << object;
    object = valid;
    object.insert(QStringLiteral("devices"), QJsonArray{});
    QTest::newRow("empty devices") << object;
    object = valid;
    object.insert(QStringLiteral("devices"), QStringLiteral("razer-tartarus-v2"));
    QTest::newRow("non-array devices") << object;
    object = valid;
    {
        auto devices = valid.value(QStringLiteral("devices")).toArray();
        devices.append(devices.at(0));
        object.insert(QStringLiteral("devices"), devices);
        QTest::newRow("duplicate deviceId") << object;
    }
    object = valid;
    {
        auto devices = valid.value(QStringLiteral("devices")).toArray();
        auto discoveredTartarus = devices.at(0).toObject();
        discoveredTartarus.insert(QStringLiteral("deviceId"),
                                  QStringLiteral("dev:0003:1532:022b:788027903903"));
        devices.append(discoveredTartarus);
        object.insert(QStringLiteral("devices"), devices);
        QTest::newRow("legacy spec and discovered hardware duplicate") << object;
    }
    object = valid;
    {
        QJsonArray nineDevices;
        for (int i = 0; i < maxProfileDevices + 1; ++i) {
            nineDevices.append(QJsonObject{
                {QStringLiteral("deviceId"),
                 QStringLiteral("dev:0003:1532:0085:%1").arg(i, 12, 16, u'0')},
                {QStringLiteral("specId"), QString(genericSpecId)},
                {QStringLiteral("displayName"), QStringLiteral("Mouse %1").arg(i)},
                {QStringLiteral("thumbLayer"), false},
                {QStringLiteral("layers"), QJsonArray{QJsonObject{}, QJsonObject{}}},
            });
        }
        object.insert(QStringLiteral("devices"), nineDevices);
        QTest::newRow("9 devices exceeds limit") << object;
    }
    {
        const QJsonObject genericBase{
            {QStringLiteral("deviceId"), basiliskId},
            {QStringLiteral("specId"), QString(genericSpecId)},
            {QStringLiteral("displayName"), QStringLiteral("Razer Basilisk V2")},
            {QStringLiteral("thumbLayer"), false},
            {QStringLiteral("layers"), QJsonArray{QJsonObject{}, QJsonObject{}}},
        };
        auto genericThumb = genericBase;
        genericThumb.insert(QStringLiteral("thumbLayer"), true);
        QTest::newRow("generic entry with thumbLayer true")
            << replaceFirstDevice(valid, genericThumb);

        auto genericBadControl = genericBase;
        genericBadControl.insert(
            QStringLiteral("layers"),
            QJsonArray{QJsonObject{{QStringLiteral("ev:mouse:key:0"),
                                    QJsonObject{{QStringLiteral("label"), QString{}},
                                                {QStringLiteral("keys"), QJsonArray{KEY_A}}}}},
                       QJsonObject{}});
        QTest::newRow("generic entry with invalid control ID")
            << replaceFirstDevice(valid, genericBadControl);

        auto genericCrowded = genericBase;
        QJsonObject sixtyFiveControls;
        for (int i = 1; i <= maxGenericControlsPerLayer + 1; ++i) {
            sixtyFiveControls.insert(QStringLiteral("ev:mouse:key:%1").arg(i),
                                     QJsonObject{{QStringLiteral("label"), QString{}},
                                                 {QStringLiteral("keys"), QJsonArray{KEY_A}}});
        }
        genericCrowded.insert(QStringLiteral("layers"),
                              QJsonArray{sixtyFiveControls, QJsonObject{}});
        QTest::newRow("generic entry with 65 controls")
            << replaceFirstDevice(valid, genericCrowded);
    }
    object = valid;
    object.insert(QStringLiteral("revision"), 1.25);
    QTest::newRow("fractional revision") << object;
    object = valid;
    object.insert(QStringLiteral("revision"), maxRevision + 1);
    QTest::newRow("revision above JSON safe limit") << object;
    object = valid;
    object.insert(QStringLiteral("unexpected"), true);
    QTest::newRow("extra profile field") << object;

    const auto baseDev = valid.value(QStringLiteral("devices")).toArray().at(0).toObject();
    auto badDev = baseDev;
    badDev.insert(QStringLiteral("deviceId"), QStringLiteral("unknown-pad"));
    QTest::newRow("unknown deviceId") << replaceFirstDevice(valid, badDev);
    badDev = baseDev;
    badDev.insert(QStringLiteral("specId"), QStringLiteral("unknown-spec"));
    QTest::newRow("unknown specId") << replaceFirstDevice(valid, badDev);
    badDev = baseDev;
    badDev.insert(QStringLiteral("specId"), QStringLiteral("generic"));
    QTest::newRow("spec deviceId mismatched with generic specId")
        << replaceFirstDevice(valid, badDev);
    badDev = baseDev;
    badDev.insert(QStringLiteral("thumbLayer"), 1);
    QTest::newRow("non-boolean thumb flag") << replaceFirstDevice(valid, badDev);
    badDev = baseDev;
    badDev.insert(QStringLiteral("layers"), QJsonArray{});
    QTest::newRow("missing layers") << replaceFirstDevice(valid, badDev);
    badDev = baseDev;
    badDev.insert(QStringLiteral("extra"), true);
    QTest::newRow("extra device field") << replaceFirstDevice(valid, badDev);

    auto layer = baseDev.value(QStringLiteral("layers")).toArray().at(0).toObject();
    const auto control = layer.take(firstControl);
    QTest::newRow("missing control") << replaceFirstLayer(valid, layer);
    layer.insert(QStringLiteral("extra"), control);
    QTest::newRow("unknown control") << replaceFirstLayer(valid, layer);
    QTest::newRow("array in place of binding") << replaceFirstBinding(valid, QJsonArray{});

    const auto binding = [&](const QJsonArray &keys, const QString &label = {}) {
        return replaceFirstBinding(
            valid, QJsonObject{{QStringLiteral("label"), label}, {QStringLiteral("keys"), keys}});
    };
    QTest::newRow("string keycode") << binding({QStringLiteral("1")});
    QTest::newRow("fractional keycode") << binding({1.5});
    QTest::newRow("duplicate keycode") << binding({KEY_LEFTALT, KEY_LEFTALT, KEY_E});
    QTest::newRow("mouse keycode") << binding({BTN_LEFT});
    QTest::newRow("unknown keycode") << binding({KEY_UNKNOWN});
    QTest::newRow("reserved keycode") << binding({KEY_RESERVED});
    QTest::newRow("modifier follows ordinary key") << binding({KEY_E, KEY_RIGHTCTRL});
    QTest::newRow("blank with label") << binding({}, QStringLiteral("Blank"));
    QTest::newRow("label contains control") << binding({KEY_E}, QStringLiteral("E\n"));
    QTest::newRow("label too long") << binding({KEY_E}, QString(81, u'a'));
    QJsonArray longChord;
    for (int code = 1; code <= 17; ++code) {
        longChord.append(code);
    }
    QTest::newRow("chord too long") << binding(longChord);
    QTest::newRow("extra binding field")
        << replaceFirstBinding(valid, QJsonObject{{QStringLiteral("label"), QString{}},
                                                  {QStringLiteral("keys"), QJsonArray{}},
                                                  {QStringLiteral("extra"), 0}});
}

void ProfileTest::rejectsMalformedSchema()
{
    QFETCH(QJsonObject, object);
    expectError(profileFromJson(object), ErrorCode::Invalid);
}

void ProfileTest::rejectsStaleUpdatesAndRemovals()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore first(temp.path());
    ProfileStore second(temp.path());
    auto original = makeBlankProfile(firstId, QStringLiteral("Example"));
    QVERIFY(first.save(original, 0));

    const auto secondSnapshot = second.load(firstId);
    QVERIFY(secondSnapshot);
    const auto firstSnapshot = first.load(firstId);
    QVERIFY(firstSnapshot);
    auto update = firstSnapshot.value();
    update.name = QStringLiteral("Latest");
    QVERIFY(first.save(update, update.revision));

    expectError(second.save(secondSnapshot.value(), secondSnapshot.value().revision),
                ErrorCode::Conflict);
    expectError(second.save(secondSnapshot.value(), 2), ErrorCode::Conflict);
    expectError(second.remove(firstId, secondSnapshot.value().revision), ErrorCode::Conflict);

    const auto latest = first.load(firstId);
    QVERIFY(latest);
    QCOMPARE(latest.value().name, QStringLiteral("Latest"));
    QCOMPARE(latest.value().revision, 2);
    QVERIFY(first.remove(firstId, 2));
    expectError(second.save(secondSnapshot.value(), 1), ErrorCode::Conflict);
    expectError(second.remove(firstId, 1), ErrorCode::NotFound);
}

void ProfileTest::serializesCompetingWriters()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore first(temp.path());
    ProfileStore second(temp.path());
    auto profile = makeBlankProfile(firstId, QStringLiteral("Original"));
    QVERIFY(first.save(profile, 0));
    profile.revision = 1;

    std::barrier ready(2);
    auto write = [&](ProfileStore &store, const QString &name) {
        Profile edit = profile;
        edit.name = name;
        ready.arrive_and_wait();
        return store.save(edit, profile.revision);
    };
    auto pending =
        std::async(std::launch::async, [&] { return write(first, QStringLiteral("First")); });
    const auto secondResult = write(second, QStringLiteral("Second"));
    const auto firstResult = pending.get();

    QVERIFY(static_cast<bool>(firstResult) != static_cast<bool>(secondResult));
    expectError(firstResult ? secondResult : firstResult, ErrorCode::Conflict);
    const auto saved = first.load(firstId);
    QVERIFY(saved);
    QCOMPARE(saved.value().revision, 2);
    QCOMPARE(saved.value().name, firstResult ? QStringLiteral("First") : QStringLiteral("Second"));
}

void ProfileTest::rejectsDuplicateNames()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore store(temp.path());

    auto first = makeBlankProfile(firstId, QStringLiteral("Example"));
    auto second = makeBlankProfile(secondId, QStringLiteral("eXAMPLE"));
    QVERIFY(store.save(first, 0));
    expectError(store.save(second, 0), ErrorCode::Conflict);
    expectError(store.load(secondId), ErrorCode::NotFound);

    second.name = QStringLiteral("Other");
    QVERIFY(store.save(second, 0));
    second.revision = 1;
    second.name = QStringLiteral("EXAMPLE");
    expectError(store.save(second, 1), ErrorCode::Conflict);

    const auto unchanged = store.load(secondId);
    QVERIFY(unchanged);
    QCOMPARE(unchanged.value().name, QStringLiteral("Other"));
    QCOMPARE(unchanged.value().revision, 1);
}

void ProfileTest::failedWritesPreserveReadableBytes()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore store(temp.path());
    auto edited = makeBlankProfile(firstId, QStringLiteral("Original"));
    QVERIFY(store.save(edited, 0));
    edited.revision = 1;
    edited.name = QStringLiteral("New name");

    const QString path = profilePath(temp.path(), firstId);
    const QByteArray original = readFile(path);
    QVERIFY(!original.isEmpty());

    {
        const RestorePermissions restore(temp.path());
        QVERIFY(QFile::setPermissions(temp.path(), QFile::ReadOwner | QFile::ExeOwner));
        QVERIFY(!QFileInfo(temp.path()).isWritable());
        expectError(store.save(edited, 1), ErrorCode::Io);
        QCOMPARE(readFile(path), original);
    }
    {
        const RestorePermissions restore(path);
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner));
        QVERIFY(!QFileInfo(path).isWritable());
        const auto failed = store.save(edited, 1);
        expectError(failed, ErrorCode::Io);
        QVERIFY(failed.error().message.startsWith(QStringLiteral("Cannot save profile")));
        QCOMPARE(readFile(path), original);
    }

    const auto unchanged = store.load(firstId);
    QVERIFY(unchanged);
    QCOMPARE(unchanged.value().name, QStringLiteral("Original"));
    QCOMPARE(unchanged.value().revision, 1);
    QCOMPARE(readFile(path), original);
    QVERIFY(store.save(edited, 1));
}

void ProfileTest::rejectsMalformedAndOversizedFiles()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore store(temp.path());

    const QString path = profilePath(temp.path(), firstId);
    QVERIFY(writeFile(path, QByteArray("{")));
    const auto malformed = store.list();
    expectError(malformed, ErrorCode::Invalid);
    QVERIFY(malformed.error().message.contains(firstId));

    QVERIFY(writeFile(path, QByteArray(256 * 1024 + 1, ' ')));
    expectError(store.load(firstId), ErrorCode::Invalid);

    auto mismatched = makeBlankProfile(secondId, QStringLiteral("Mismatch"));
    mismatched.revision = 1;
    QVERIFY(writeProfile(path, mismatched));
    expectError(store.load(firstId), ErrorCode::Invalid);

    QVERIFY(QFile::remove(path));
    QVERIFY(writeFile(temp.filePath(QStringLiteral("invalid.json")), QByteArray("{}")));
    expectError(store.list(), ErrorCode::Invalid);
}

void ProfileTest::enforcesProfileAndRevisionLimits()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileStore store(temp.path());

    auto profile = makeBlankProfile(firstId, QStringLiteral("At revision limit"));
    profile.revision = maxRevision;
    const QString path = profilePath(temp.path(), firstId);
    QVERIFY(writeProfile(path, profile));
    const auto loaded = store.load(firstId);
    QVERIFY(loaded);
    QCOMPARE(loaded.value().revision, maxRevision);
    expectError(store.save(profile, maxRevision), ErrorCode::Conflict);

    for (int index = 0; index < 127; ++index) {
        const auto id = QStringLiteral("abcdef00-2000-4000-8000-%1").arg(index, 12, 10, u'0');
        auto other = makeBlankProfile(id, QStringLiteral("Profile %1").arg(index));
        other.revision = 1;
        QVERIFY(writeProfile(profilePath(temp.path(), id), other));
    }
    const auto full = store.list();
    QVERIFY(full);
    QCOMPARE(full.value().size(), 128);
    auto extra = makeBlankProfile(secondId, QStringLiteral("Extra"));
    expectError(store.save(extra, 0), ErrorCode::Conflict);
    extra.revision = 1;
    QVERIFY(writeProfile(profilePath(temp.path(), secondId), extra));
    expectError(store.list(), ErrorCode::Invalid);
}

void ProfileTest::enforcesPermissionsAndRejectsFifoAndSharedRoot()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString nestedParent = temp.filePath(QStringLiteral("nested"));
    const QString nested = QDir(nestedParent).filePath(QStringLiteral("xkeys/private-profiles"));
    ProfileStore store(nested);

    // Lightweight identity and binding validators match full profile checks.
    QVERIFY(validateProfileIdentity(firstId, QStringLiteral("Valid"), 1));
    QVERIFY(!validateProfileIdentity(QStringLiteral("bad"), QStringLiteral("x"), 1));
    QVERIFY(validateBinding({QStringLiteral("Action"), {KEY_LEFTCTRL, KEY_E}}));
    QVERIFY(!validateBinding({QStringLiteral("Blank with label"), {}}));

    // Every newly created directory level is 0700 and saved profile files are 0600.
    const auto profile = makeBlankProfile(firstId, QStringLiteral("Private"));
    QVERIFY(store.save(profile, 0));
    for (const QString &dirPath :
         {nestedParent, QDir(nestedParent).filePath(QStringLiteral("xkeys")), nested}) {
        struct stat dirStat{};
        QCOMPARE(::lstat(QFile::encodeName(dirPath).constData(), &dirStat), 0);
        QCOMPARE(dirStat.st_mode & 0777, mode_t{0700});
    }
    struct stat fileStat{};
    QCOMPARE(::lstat(QFile::encodeName(profilePath(nested, firstId)).constData(), &fileStat), 0);
    QCOMPARE(fileStat.st_mode & 0777, mode_t{0600});

    // A FIFO at a profile path must fail non-blocking as Invalid rather than hanging.
    const QString fifoPath = profilePath(nested, secondId);
    QCOMPARE(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600), 0);
    expectError(store.load(secondId), ErrorCode::Invalid);
    QVERIFY(QFile::remove(fifoPath));

    // A world-writable profile root must be rejected.
    {
        RestorePermissions guard(nested);
        QCOMPARE(::chmod(QFile::encodeName(nested).constData(), 0777), 0);
        expectError(store.load(firstId), ErrorCode::Invalid);
        expectError(store.list(), ErrorCode::Invalid);
    }
}

void ProfileTest::validatesIpcV4MetadataCreateArgsAndFrameLimit()
{
    QCOMPARE(ipc::maxFrameBytes, qint64{1024 * 1024});

    DeviceEntry tartarus =
        makeBlankDeviceEntry(defaultDeviceId(), defaultDeviceId(), tartarusV2Spec().name);
    tartarus.thumbLayer = true;
    DeviceEntry basilisk = makeBlankDeviceEntry(basiliskId, QString(genericSpecId),
                                                QStringLiteral("Razer Basilisk V2"));
    Profile profile = makeBlankProfile(firstId, QStringLiteral("Warcraft"),
                                       QList<DeviceEntry>{tartarus, basilisk});
    profile.revision = 2;

    const QJsonObject meta = ipc::metadataToJson(profile);
    QVERIFY(ipc::validMetadata(meta));
    QCOMPARE(meta.value(QStringLiteral("devices")).toArray().size(), 2);

    // Distinct physical units sharing a registered spec stay distinct; legacy bare-spec collapses.
    QVERIFY(!sameProfileDevice(QStringLiteral("dev:0003:1532:022b:111111111111"), defaultDeviceId(),
                               QStringLiteral("dev:0003:1532:022b:222222222222"),
                               defaultDeviceId()));
    QVERIFY(sameProfileDevice(defaultDeviceId(), defaultDeviceId(),
                              QStringLiteral("dev:0003:1532:022b:111111111111"),
                              defaultDeviceId()));

    // Reject legacy v3 metadata shape and malformed v4 metadata.
    QJsonObject v3Meta{{QStringLiteral("id"), firstId},
                       {QStringLiteral("device"), defaultDeviceId()},
                       {QStringLiteral("name"), QStringLiteral("Old")},
                       {QStringLiteral("revision"), 1},
                       {QStringLiteral("thumbLayer"), false}};
    QVERIFY(!ipc::validMetadata(v3Meta));

    auto emptyDevicesMeta = meta;
    emptyDevicesMeta.insert(QStringLiteral("devices"), QJsonArray{});
    QVERIFY(!ipc::validMetadata(emptyDevicesMeta));

    auto dupDevicesMeta = meta;
    QJsonArray dupArr = meta.value(QStringLiteral("devices")).toArray();
    dupArr[1] = dupArr[0];
    dupDevicesMeta.insert(QStringLiteral("devices"), dupArr);
    QVERIFY(!ipc::validMetadata(dupDevicesMeta));

    auto nineDevicesMeta = meta;
    QJsonArray nineMetaArr;
    for (int i = 0; i < maxProfileDevices + 1; ++i) {
        nineMetaArr.append(QJsonObject{
            {QStringLiteral("deviceId"),
             QStringLiteral("dev:0003:1532:0085:%1").arg(i, 12, 16, u'0')},
            {QStringLiteral("specId"), QString(genericSpecId)},
            {QStringLiteral("displayName"), QStringLiteral("Mouse %1").arg(i)},
            {QStringLiteral("thumbLayer"), false},
        });
    }
    nineDevicesMeta.insert(QStringLiteral("devices"), nineMetaArr);
    QVERIFY(!ipc::validMetadata(nineDevicesMeta));

    auto badThumbMeta = meta;
    QJsonArray thumbArr = meta.value(QStringLiteral("devices")).toArray();
    QJsonObject badGenericMeta = thumbArr[1].toObject();
    badGenericMeta.insert(QStringLiteral("thumbLayer"), true);
    thumbArr[1] = badGenericMeta;
    badThumbMeta.insert(QStringLiteral("devices"), thumbArr);
    QVERIFY(!ipc::validMetadata(badThumbMeta));

    // IPC v4 version enforcement and CreateProfile request parsing.
    const QJsonObject reqV4 = ipc::makeRequest(
        {QStringLiteral("req-1"),
         ipc::Operation::CreateProfile,
         {{QStringLiteral("name"), QStringLiteral("Warcraft")},
          {QStringLiteral("devices"),
           QJsonArray{
               QJsonObject{{QStringLiteral("deviceId"), defaultDeviceId()},
                           {QStringLiteral("specId"), defaultDeviceId()},
                           {QStringLiteral("displayName"), tartarusV2Spec().name}},
               QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                           {QStringLiteral("specId"), QString(genericSpecId)},
                           {QStringLiteral("displayName"), QStringLiteral("Razer Basilisk V2")}},
           }}}});
    QCOMPARE(reqV4.value(QStringLiteral("version")), QJsonValue(4));

    ipc::Request parsed{};
    QCOMPARE(ipc::parseRequest(reqV4, parsed), QString{});
    QCOMPARE(parsed.operation, ipc::Operation::CreateProfile);

    // Reject IPC v3 and v5 wire versions fail-closed.
    auto reqV3 = reqV4;
    reqV3.insert(QStringLiteral("version"), 3);
    QVERIFY(!ipc::parseRequest(reqV3, parsed).isEmpty());

    auto reqV5 = reqV4;
    reqV5.insert(QStringLiteral("version"), 5);
    QVERIFY(!ipc::parseRequest(reqV5, parsed).isEmpty());

    // Reject CreateProfile with empty, duplicate, 9-device, or malformed descriptors.
    auto emptyCreate = reqV4;
    emptyCreate.insert(QStringLiteral("args"),
                       QJsonObject{{QStringLiteral("name"), QStringLiteral("Bad")},
                                   {QStringLiteral("devices"), QJsonArray{}}});
    QVERIFY(!ipc::parseRequest(emptyCreate, parsed).isEmpty());

    auto dupCreate = reqV4;
    dupCreate.insert(
        QStringLiteral("args"),
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Dup")},
                    {QStringLiteral("devices"),
                     QJsonArray{
                         QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                                     {QStringLiteral("specId"), QString(genericSpecId)},
                                     {QStringLiteral("displayName"), QStringLiteral("Mouse")}},
                         QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                                     {QStringLiteral("specId"), QString(genericSpecId)},
                                     {QStringLiteral("displayName"), QStringLiteral("Mouse 2")}},
                     }}});
    QVERIFY(!ipc::parseRequest(dupCreate, parsed).isEmpty());

    QJsonArray nineCreateDevs;
    for (int i = 0; i < maxProfileDevices + 1; ++i) {
        nineCreateDevs.append(QJsonObject{
            {QStringLiteral("deviceId"),
             QStringLiteral("dev:0003:1532:0085:%1").arg(i, 12, 16, u'0')},
            {QStringLiteral("specId"), QString(genericSpecId)},
            {QStringLiteral("displayName"), QStringLiteral("Mouse %1").arg(i)},
        });
    }
    auto nineCreate = reqV4;
    nineCreate.insert(QStringLiteral("args"),
                      QJsonObject{{QStringLiteral("name"), QStringLiteral("Nine")},
                                  {QStringLiteral("devices"), nineCreateDevs}});
    QVERIFY(!ipc::parseRequest(nineCreate, parsed).isEmpty());

    const QList<QJsonObject> badDescriptors{
        QJsonObject{{QStringLiteral("deviceId"), QStringLiteral("bad-device-id")},
                    {QStringLiteral("specId"), QString(genericSpecId)},
                    {QStringLiteral("displayName"), QStringLiteral("Mouse")}},
        QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                    {QStringLiteral("specId"), QStringLiteral("unknown-spec")},
                    {QStringLiteral("displayName"), QStringLiteral("Mouse")}},
        QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                    {QStringLiteral("specId"), QString(genericSpecId)},
                    {QStringLiteral("displayName"), QStringLiteral(" Leading space")}},
        QJsonObject{{QStringLiteral("deviceId"), basiliskId},
                    {QStringLiteral("specId"), QString(genericSpecId)},
                    {QStringLiteral("displayName"), QStringLiteral("Mouse")},
                    {QStringLiteral("extra"), true}},
    };
    for (const auto &badDesc : badDescriptors) {
        auto badReq = reqV4;
        badReq.insert(QStringLiteral("args"),
                      QJsonObject{{QStringLiteral("name"), QStringLiteral("BadDesc")},
                                  {QStringLiteral("devices"), QJsonArray{badDesc}}});
        QVERIFY(!ipc::parseRequest(badReq, parsed).isEmpty());
    }

    // 1-arg CreateProfile (default Tartarus V2) remains valid.
    const QJsonObject simpleCreate =
        ipc::makeRequest({QStringLiteral("req-2"),
                          ipc::Operation::CreateProfile,
                          {{QStringLiteral("name"), QStringLiteral("Simple")}}});
    QCOMPARE(ipc::parseRequest(simpleCreate, parsed), QString{});

    // Near-256 KiB valid profile whose SaveProfile IPC envelope exceeds 256 KiB must still
    // save to disk and fit strictly inside ipc::maxFrameBytes (1 MiB).
    const QString utf8Char = QString::fromUtf8("\xF0\x9F\x8E\xAE"); // U+1F3AE (4 UTF-8 bytes)
    const QString utf8Label60 = utf8Char.repeated(60);              // 60 codepoints (<= 80), 240 B
    const QList<int> chord16{KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_LEFTALT, KEY_LEFTMETA, KEY_A, KEY_B,
                             KEY_C,        KEY_D,         KEY_E,       KEY_F,        KEY_G, KEY_H,
                             KEY_I,        KEY_J,         KEY_K,       KEY_L};
    Profile largeProfile =
        makeBlankProfile(firstId, QStringLiteral("MaxProfile"), QList<DeviceEntry>{});
    for (int d = 0; d < maxProfileDevices; ++d) {
        largeProfile.devices.append(makeBlankDeviceEntry(
            QStringLiteral("dev:0003:1532:0085:%1").arg(d, 12, 16, u'0'), QString(genericSpecId),
            QStringLiteral("Generic Device %1").arg(d)));
    }
    constexpr qint64 maxDiskProfileBytes = 256 * 1024;
    int addedBindings = 0;
    bool filled = false;
    for (int d = 0; d < maxProfileDevices && !filled; ++d) {
        for (int layer = 0; layer < 2 && !filled; ++layer) {
            for (int c = 1; c <= maxGenericControlsPerLayer; ++c) {
                const QString ctrl = QStringLiteral("ev:mouse:key:%1").arg(c);
                largeProfile.devices[d].layers[static_cast<std::size_t>(layer)].insert(
                    ctrl, {utf8Label60, chord16});
                ++addedBindings;
                if (addedBindings < 780) {
                    continue;
                }
                const qint64 currentBytes = QJsonDocument(profileToJson(largeProfile))
                                                .toJson(QJsonDocument::Compact)
                                                .size();
                if (currentBytes > maxDiskProfileBytes - 350) {
                    if (currentBytes > maxDiskProfileBytes) {
                        largeProfile.devices[d].layers[static_cast<std::size_t>(layer)].remove(
                            ctrl);
                    }
                    filled = true;
                    break;
                }
            }
        }
    }
    // Pad labels on early bindings so the raw profile JSON lands within 16 bytes of 256 KiB.
    for (int c = 1; c <= 16; ++c) {
        QString &padLabel =
            largeProfile.devices[0].layers[0][QStringLiteral("ev:mouse:key:%1").arg(c)].label;
        const qint64 currentBytes =
            QJsonDocument(profileToJson(largeProfile)).toJson(QJsonDocument::Compact).size();
        const qint64 remaining = (maxDiskProfileBytes - 8) - currentBytes;
        if (remaining <= 0) {
            break;
        }
        const qsizetype headroom = std::min<qsizetype>(80 - padLabel.toUcs4().size(), remaining);
        if (headroom > 0) {
            padLabel.append(QString(headroom, u'x'));
        }
    }
    const qint64 rawProfileBytes =
        QJsonDocument(profileToJson(largeProfile)).toJson(QJsonDocument::Compact).size();
    QVERIFY(rawProfileBytes > maxDiskProfileBytes - 64);
    QVERIFY(rawProfileBytes <= maxDiskProfileBytes);
    QTemporaryDir largeDir;
    QVERIFY(largeDir.isValid());
    QVERIFY(ProfileStore(largeDir.path()).save(largeProfile, 0));

    const QJsonObject saveReq =
        ipc::makeRequest({QStringLiteral("save-max"),
                          ipc::Operation::SaveProfile,
                          {{QStringLiteral("profile"), profileToJson(largeProfile)},
                           {QStringLiteral("expected"), 0}}});
    const QByteArray saveFrame = QJsonDocument(saveReq).toJson(QJsonDocument::Compact);
    QVERIFY(saveFrame.size() > maxDiskProfileBytes);
    QVERIFY(saveFrame.size() <= ipc::maxFrameBytes);

    // Worst-case 128 profiles x 8 devices with max-length 4-byte UTF-8 names fits strictly
    // inside ipc::maxFrameBytes.
    const QString utf8Name76 = utf8Char.repeated(76);
    const QString utf8Device128 = utf8Char.repeated(maxDeviceNameLength);
    QJsonArray worstProfiles;
    for (int p = 0; p < 128; ++p) {
        const QString pid = QStringLiteral("abcdef00-3000-4000-8000-%1").arg(p, 12, 10, u'0');
        QList<DeviceEntry> devs;
        devs.reserve(maxProfileDevices);
        for (int d = 0; d < maxProfileDevices; ++d) {
            devs.append(
                makeBlankDeviceEntry(QStringLiteral("dev:0003:1532:0085:%1").arg(d, 12, 16, u'0'),
                                     QString(genericSpecId), utf8Device128));
        }
        Profile item = makeBlankProfile(pid, utf8Name76 + QStringLiteral("%1").arg(p, 4, 10, u'0'),
                                        std::move(devs));
        item.revision = maxRevision;
        const QJsonObject itemMeta = ipc::metadataToJson(item);
        QVERIFY(ipc::validMetadata(itemMeta));
        worstProfiles.append(itemMeta);
    }
    const QJsonObject worstReply = ipc::successReply(QStringLiteral("list-max"),
                                                     {{QStringLiteral("profiles"), worstProfiles}});
    const QByteArray worstFrame = QJsonDocument(worstReply).toJson(QJsonDocument::Compact);
    QVERIFY(worstFrame.size() > 500 * 1024);
    QVERIFY(worstFrame.size() <= ipc::maxFrameBytes);
}

QTEST_GUILESS_MAIN(ProfileTest)
#include "profile_test.moc"
