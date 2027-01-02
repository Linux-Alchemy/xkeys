#include "src/core/profile_store.h"
#include "src/ipc/endpoint.h"
#include "src/ipc/protocol.h"
#include "src/linux/sleep_monitor.h"
#include "src/linux/tartarus_device.h"
#include "src/linux/tartarus_port.h"
#include "src/service/session.h"
#include "src/ui/controller.h"

#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <array>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;

DeviceInventory
makeValidInventory(const QString &usbParent = QStringLiteral("/sys/devices/synthetic/usb1/1-1"),
                   int baseEvent = 250)
{
    DeviceInventory inventory;
    for (int number = 0; number < 3; ++number) {
        InterfaceDescriptor item;
        item.usbParent = usbParent;
        item.path = QStringLiteral("/dev/input/event%1").arg(baseEvent + number);
        item.syspath =
            usbParent +
            QStringLiteral("/1-1:1.%1/input/input%2/event%2").arg(number).arg(baseEvent + number);
        item.vendor = 0x1532;
        item.product = 0x022b;
        item.interfaceNumber = number;
        item.interfaceClass = 3;
        item.interfaceSubclass = number == 0 ? 1 : 0;
        item.interfaceProtocol = number == 2 ? 2 : 1;
        item.events = {EV_SYN, EV_KEY};
        item.keys =
            number == 2 ? QSet<int>{BTN_LEFT, BTN_MIDDLE} : QSet<int>{KEY_A, KEY_Z, KEY_ENTER};
        if (number > 0) {
            item.events.insert(EV_REL);
            item.relativeAxes = number == 1 ? QSet<int>{REL_HWHEEL, REL_HWHEEL_HI_RES}
                                            : QSet<int>{REL_WHEEL, REL_WHEEL_HI_RES};
        }
        item.deviceNumber = static_cast<quint64>(baseEvent + number);
        item.inode = static_cast<quint64>(1000 + baseEvent + number);
        item.complete = true;
        item.readable = true;
        inventory.append(item);
    }
    return inventory;
}

bool createStaleUnixSocket(const QString &path)
{
    const QByteArray encoded = QFile::encodeName(path);
    sockaddr_un addr{};
    if (encoded.isEmpty() || static_cast<std::size_t>(encoded.size()) >= sizeof(addr.sun_path)) {
        return false;
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, encoded.constData(), static_cast<std::size_t>(encoded.size()));
    const bool ok = ::bind(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0 &&
                    ::chmod(encoded.constData(), 0600) == 0;
    ::close(fd);
    return ok;
}

class FakeRecoveryBackend final : public pad::TartarusBackend
{
  public:
    FakeRecoveryBackend() : inventory(makeValidInventory()) {}

    ~FakeRecoveryBackend() override
    {
        for (int i = 0; i < 3; ++i) {
            closePipe(i);
        }
    }

    Result<TartarusDescriptor> discover() override
    {
        ++discoverCalls;
        if (discoverError) {
            return Result<TartarusDescriptor>::failure(discoverError->code, discoverError->message);
        }
        return discoverTartarus(inventory);
    }

    Result<int> open(int source, const InterfaceDescriptor &) override
    {
        if (failOpenAt == source) {
            return Result<int>::failure(
                ErrorCode::Io, QStringLiteral("Cannot open Tartarus interface %1.").arg(source));
        }
        if (usePipes) {
            int fds[2]{-1, -1};
            if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) {
                return Result<int>::failure(ErrorCode::Io, QStringLiteral("pipe2 failed"));
            }
            readFds[static_cast<std::size_t>(source)] = fds[0];
            writeFds[static_cast<std::size_t>(source)] = fds[1];
        }
        openMask[static_cast<std::size_t>(source)] = true;
        return Result<int>::success(readFds[static_cast<std::size_t>(source)]);
    }

    Result<void> grab(int source, int interfaceNumber) override
    {
        if (failGrabAt == source) {
            return Result<void>::failure(
                ErrorCode::Conflict,
                QStringLiteral("Tartarus interface %1 is already grabbed. Stop this pad's "
                               "input-remapper preset explicitly, then retry.")
                    .arg(interfaceNumber));
        }
        grabMask[static_cast<std::size_t>(source)] = true;
        return Result<void>::success();
    }

    Result<void> validate(const TartarusDescriptor &expected) override
    {
        if (validateError) {
            return Result<void>::failure(validateError->code, validateError->message);
        }
        const auto current = discoverTartarus(inventory);
        if (!current || current.value().usbParent != expected.usbParent ||
            current.value().interfaces != expected.interfaces) {
            return Result<void>::failure(
                ErrorCode::Invalid,
                QStringLiteral("The Tartarus group changed. Release the pad and rediscover it."));
        }
        return Result<void>::success();
    }

    Result<bool> neutral(int source) override
    {
        if (failNeutralAt == source) {
            return Result<bool>::success(false);
        }
        return Result<bool>::success(neutralAll);
    }

    Result<std::optional<InputEvent>> read(int source) override
    {
        using Read = Result<std::optional<InputEvent>>;
        const auto idx = static_cast<std::size_t>(source);
        if (readFds[idx] >= 0) {
            char drain[32];
            while (::read(readFds[idx], drain, sizeof(drain)) > 0) {
            }
        }
        if (failReadAt == source) {
            return Read::failure(
                ErrorCode::Io,
                QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
        }
        if (queues[idx].empty()) {
            return Read::success(std::nullopt);
        }
        const InputEvent ev = queues[idx].front();
        queues[idx].pop_front();
        return Read::success(ev);
    }

    void close(int source) override
    {
        const auto idx = static_cast<std::size_t>(source);
        if (openMask[idx]) {
            ++closeCount;
        }
        openMask[idx] = false;
        grabMask[idx] = false;
        closePipe(source);
    }

    void wakePipe(int source)
    {
        const int fd = writeFds[static_cast<std::size_t>(source)];
        if (fd >= 0) {
            const char byte = 'x';
            const auto ignored = ::write(fd, &byte, 1);
            (void)ignored;
        }
    }

    bool anyOpen() const { return openMask[0] || openMask[1] || openMask[2]; }
    bool anyGrabbed() const { return grabMask[0] || grabMask[1] || grabMask[2]; }

    DeviceInventory inventory;
    bool usePipes = true;
    bool neutralAll = true;
    int failOpenAt = -1;
    int failGrabAt = -1;
    int failNeutralAt = -1;
    int failReadAt = -1;
    int discoverCalls = 0;
    int closeCount = 0;
    std::optional<Error> discoverError;
    std::optional<Error> validateError;
    std::array<bool, 3> openMask{false, false, false};
    std::array<bool, 3> grabMask{false, false, false};
    std::array<int, 3> readFds{-1, -1, -1};
    std::array<int, 3> writeFds{-1, -1, -1};
    std::array<std::deque<InputEvent>, 3> queues;

  private:
    void closePipe(int source)
    {
        const auto idx = static_cast<std::size_t>(source);
        if (readFds[idx] >= 0) {
            ::close(readFds[idx]);
            readFds[idx] = -1;
        }
        if (writeFds[idx] >= 0) {
            ::close(writeFds[idx]);
            writeFds[idx] = -1;
        }
    }
};

class FakeOutputDevice final : public pad::OutputDevice
{
  public:
    Result<void> open() override
    {
        ++openCalls;
        if (openError) {
            opened = false;
            return Result<void>::failure(openError->code, openError->message);
        }
        opened = true;
        return Result<void>::success();
    }

    Result<void> write(const OutputBatch &batch) override
    {
        if (!opened) {
            return Result<void>::failure(ErrorCode::Io, QStringLiteral("Output closed."));
        }
        batches.append(batch);
        return Result<void>::success();
    }

    void close() override
    {
        if (opened) {
            ++closeCalls;
        }
        opened = false;
    }

    bool isOpen() const override { return opened; }

    bool opened = false;
    int openCalls = 0;
    int closeCalls = 0;
    std::optional<Error> openError;
    QList<OutputBatch> batches;
};

class FakeSleepMonitor final : public pad::SleepMonitor
{
  public:
    explicit FakeSleepMonitor(QObject *parent = nullptr) : pad::SleepMonitor(parent) {}

    bool isActive() const override { return true; }

    void trigger(bool sleeping) { emit prepareForSleep(sleeping); }
};

QByteArray wire(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

bool writeFrame(QLocalSocket &socket, const QJsonObject &object)
{
    const QByteArray bytes = wire(object);
    return socket.write(bytes) == bytes.size() &&
           (socket.flush() || socket.bytesToWrite() == 0 || socket.waitForBytesWritten(timeoutMs));
}

QJsonObject receiveFrame(QLocalSocket &socket, int limitMs = timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    QJsonObject object;
    while (clock.elapsed() < limitMs) {
        const Frame status = readFrame(socket, object);
        if (status == Frame::Object) {
            return object;
        }
        if (status == Frame::Invalid) {
            return {};
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        socket.waitForReadyRead(20);
    }
    return {};
}

QJsonObject sendRequest(QLocalSocket &socket, Operation op, const QJsonObject &args = {},
                        const QString &customId = {})
{
    const QString id =
        customId.isEmpty() ? QStringLiteral("req-%1").arg(static_cast<int>(op)) : customId;
    if (!writeFrame(socket, makeRequest({id, op, args}))) {
        return {};
    }
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeoutMs) {
        const QJsonObject frame = receiveFrame(socket, 250);
        if (frame.isEmpty()) {
            continue;
        }
        ServerEvent ignored{};
        if (parseEvent(frame, ignored)) {
            continue;
        }
        return frame;
    }
    return {};
}

Profile createProfile(const QString &profilesDir, const QString &id, const QString &name,
                      const QList<int> &key01Chord, const QList<int> &key02Chord = {})
{
    ProfileStore store(profilesDir);
    Profile profile = makeBlankProfile(id, name);
    profile.devices[0].thumbLayer = true;
    profile.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Primary"), key01Chord};
    if (!key02Chord.isEmpty()) {
        profile.devices[0].layers[0][QStringLiteral("key02")] = {QStringLiteral("Secondary"),
                                                                 key02Chord};
    }
    profile.devices[0].layers[1][QStringLiteral("key01")] = {QStringLiteral("Layer 2"),
                                                             {KEY_LEFTSHIFT, KEY_F}};
    const auto saved = store.save(profile, 0);
    Q_ASSERT(saved);
    profile.revision = saved.value();
    return profile;
}

class RecoveryTest : public QObject
{
    Q_OBJECT

  private slots:
    void unplugAndVerifiedReconnectWithNeutralRequirement()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            createProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                          QStringLiteral("TopstepX"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E},
                          {KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_F});

        auto backendPtr = std::make_unique<FakeRecoveryBackend>();
        auto *backend = backendPtr.get();
        auto portPtr = pad::createTartarusDevicePort(std::move(backendPtr));
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();

        LiveSession session(profilesDir, std::move(portPtr), std::move(outPtr));
        QVERIFY(session.activate(alpha.id, alpha.revision));
        QCOMPARE(session.snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());

        // Hold key01 (Ctrl+Alt+E), then abruptly lose the device on interface 1.
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 1, timeoutMs);
        QCOMPARE(session.snapshot().ownedKeys, (QList<int>{KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}));

        backend->inventory.clear();
        backend->failReadAt = 1;
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Fault, timeoutMs);
        QVERIFY(!port->isAcquired());
        QVERIFY(!backend->anyOpen());
        QVERIFY(!out->isOpen());
        QVERIFY(session.snapshot().heldControls.isEmpty());
        QVERIFY(session.snapshot().ownedKeys.isEmpty());
        QCOMPARE(session.snapshot().activeId, alpha.id);
        QCOMPARE(session.snapshot().activeRevision, alpha.revision);
        QVERIFY(session.needsReconnectPolling());
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));

        backend->failReadAt = -1;
        out->batches.clear();

        // 1. Partial group arrival (only 2 of 3 interfaces) is rejected.
        auto partial = makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 260);
        partial.removeLast();
        backend->inventory = partial;
        const auto partialResult = session.recover();
        QVERIFY(!partialResult);
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // 2. Wrong replacement capabilities are rejected.
        auto wrong = makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 260);
        wrong[2].relativeAxes.clear();
        backend->inventory = wrong;
        const auto wrongResult = session.recover();
        QVERIFY(!wrongResult);
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // 3. Ambiguous replacement (two Tartarus pads) is rejected.
        auto ambiguous = makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 260);
        ambiguous.append(
            makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-3"), 270));
        backend->inventory = ambiguous;
        const auto ambiguousResult = session.recover();
        QVERIFY(!ambiguousResult);
        QCOMPARE(ambiguousResult.error().code, ErrorCode::Conflict);
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // 4. Partial open failure rolls back earlier opened interfaces cleanly.
        backend->inventory =
            makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 260);
        const int closesBefore = backend->closeCount;
        backend->failOpenAt = 2;
        const auto openFailedResult = session.recover();
        QVERIFY(!openFailedResult);
        QCOMPARE(openFailedResult.error().code, ErrorCode::Io);
        QVERIFY(!backend->anyOpen());
        QCOMPARE(backend->closeCount, closesBefore + 2);
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!out->isOpen());
        backend->failOpenAt = -1;

        // 5. Verified group present, but competing grab (-EBUSY) rolls back cleanly.
        backend->failGrabAt = 2;
        const auto busyResult = session.recover();
        QVERIFY(!busyResult);
        QCOMPARE(busyResult.error().code, ErrorCode::Conflict);
        QVERIFY(!backend->anyOpen());
        QVERIFY(!backend->anyGrabbed());
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(!out->isOpen());
        backend->failGrabAt = -1;

        // 6. Verified group present, but a key is still held -> rejected, no replay.
        backend->neutralAll = false;
        const auto nonNeutralResult = session.recover();
        QVERIFY(!nonNeutralResult);
        QCOMPARE(nonNeutralResult.error().code, ErrorCode::Conflict);
        QVERIFY(!port->isAcquired());
        QVERIFY(!backend->anyOpen());
        QVERIFY(!out->isOpen());
        QVERIFY(out->batches.isEmpty());
        QCOMPARE(session.snapshot().mode, Mode::Fault);

        // 7. Verified group + neutral, but /dev/uinput open fails -> transitions cleanly to
        // Suppressed keeping grabs intact (zero grab-flapping!) and stops reconnect polling.
        backend->neutralAll = true;
        out->openError = Error{ErrorCode::Io, QStringLiteral("Cannot open /dev/uinput.")};
        const auto uinputFailed = session.recover();
        QVERIFY(!uinputFailed);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(backend->anyOpen());
        QVERIFY(!out->isOpen());
        QVERIFY(!session.needsReconnectPolling());
        QVERIFY(
            session.snapshot().reason.contains(QStringLiteral("Virtual keyboard output failed")));
        QVERIFY(session.snapshot().reason.contains(QStringLiteral("Activate")));

        // Subsequent unplug -> reconnect from output-failed Suppressed stays Suppressed with
        // Activate/Deactivate copy (never claiming Resume Test) and keeps output closed.
        backend->failReadAt = 1;
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Fault, timeoutMs);
        backend->failReadAt = -1;
        QVERIFY(session.recover());
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(session.snapshot().reason.contains(QStringLiteral("Choose Activate or")));

        // Clear output error and explicitly Activate again, then verify normal unplug -> neutral
        // Active recovery with zero replayed chord.
        out->openError.reset();
        QVERIFY(session.activate(alpha.id, alpha.revision));
        QCOMPARE(session.snapshot().mode, Mode::Active);

        backend->failReadAt = 1;
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Fault, timeoutMs);
        backend->failReadAt = -1;
        out->batches.clear();

        QVERIFY(session.recover());
        QCOMPARE(session.snapshot().mode, Mode::Active);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        QVERIFY(out->batches.isEmpty());
        QVERIFY(!session.needsReconnectPolling());

        // Subsequent fresh press emits balanced chord cleanly.
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->queues[1].push_back({EV_KEY, KEY_1, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);
        QCOMPARE(out->batches[0], (OutputBatch{{KEY_LEFTCTRL, KeyTransition::Down},
                                               {KEY_LEFTALT, KeyTransition::Down},
                                               {KEY_E, KeyTransition::Down}}));
        QCOMPARE(out->batches[1], (OutputBatch{{KEY_E, KeyTransition::Up},
                                               {KEY_LEFTALT, KeyTransition::Up},
                                               {KEY_LEFTCTRL, KeyTransition::Up}}));
    }

    void synDroppedReleasesOwnedOutputAndReconcilesNeutrality()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha = createProfile(
            profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
            QStringLiteral("Trading"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}, {KEY_LEFTSHIFT, KEY_Z});

        auto backendPtr = std::make_unique<FakeRecoveryBackend>();
        auto *backend = backendPtr.get();
        auto portPtr = pad::createTartarusDevicePort(std::move(backendPtr));
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();

        // SYN_DROPPED during initial acquire() fails closed and rolls back.
        backend->queues[1].push_back({EV_SYN, SYN_DROPPED, 0});
        LiveSession session(profilesDir, std::move(portPtr), std::move(outPtr));
        const auto preReadyDrop = session.activate(alpha.id, alpha.revision);
        QVERIFY(!preReadyDrop);
        QCOMPARE(preReadyDrop.error().code, ErrorCode::Conflict);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // Activate cleanly.
        QVERIFY(session.activate(alpha.id, alpha.revision));
        QCOMPARE(session.snapshot().mode, Mode::Active);

        // Case A: SYN_DROPPED while key01 is held AND still physically held in kernel state.
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 1, timeoutMs);
        QCOMPARE(session.snapshot().ownedKeys, (QList<int>{KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}));

        backend->neutralAll = false;
        backend->queues[1].push_back({EV_SYN, SYN_DROPPED, 0});
        // Stale burst event after SYN_DROPPED must be drained and NEVER emitted.
        backend->queues[1].push_back({EV_KEY, KEY_2, 1});
        backend->wakePipe(1);

        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Fault, timeoutMs);
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));
        QVERIFY(!out->isOpen());
        QVERIFY(port->isAcquired()); // Grabs retained to prevent factory leakage until neutral.
        QVERIFY(session.snapshot().heldControls.isEmpty());
        QVERIFY(session.snapshot().ownedKeys.isEmpty());
        QVERIFY(session.needsReconnectPolling());

        // While still non-neutral, recover() rejects and keeps grabs + Fault.
        out->batches.clear();
        const auto stillHeld = session.recover();
        QVERIFY(!stillHeld);
        QCOMPARE(stillHeld.error().code, ErrorCode::Conflict);
        QCOMPARE(session.snapshot().mode, Mode::Fault);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(out->batches.isEmpty());

        // Once user releases the held key (neutralAll = true), release reconciles and resumes
        // Active without replaying any stale chord.
        backend->neutralAll = true;
        backend->queues[1].push_back({EV_KEY, KEY_1, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Active, timeoutMs);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        QVERIFY(out->batches.isEmpty());

        // Case B: SYN_DROPPED followed by /dev/uinput openError on recovery keeps retained grabs
        // intact and transitions cleanly to Suppressed without grab-flapping.
        backend->neutralAll = false;
        backend->queues[1].push_back({EV_SYN, SYN_DROPPED, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session.snapshot().mode, Mode::Fault, timeoutMs);
        QVERIFY(port->isAcquired());

        backend->neutralAll = true;
        out->openError = Error{ErrorCode::Io, QStringLiteral("Cannot open /dev/uinput.")};
        const auto syncOutputFail = session.recover();
        QVERIFY(!syncOutputFail);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
        QVERIFY(!session.needsReconnectPolling());
        out->openError.reset();
        QVERIFY(session.activate(alpha.id, alpha.revision));

        // Case C: SYN_DROPPED while key01 is held, but kernel state is already neutral by the
        // time sync drains -> releases owned keys, resets remapper, verifies neutral, stays Active.
        out->batches.clear();
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 1, timeoutMs);
        backend->neutralAll = true;
        backend->queues[1].push_back({EV_SYN, SYN_DROPPED, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);
        QCOMPARE(out->batches.last(), (OutputBatch{{KEY_E, KeyTransition::Up},
                                                   {KEY_LEFTALT, KeyTransition::Up},
                                                   {KEY_LEFTCTRL, KeyTransition::Up}}));
        QCOMPARE(session.snapshot().mode, Mode::Active);
        QVERIFY(session.snapshot().heldControls.isEmpty());
        QVERIFY(session.snapshot().ownedKeys.isEmpty());
        QVERIFY(out->isOpen());

        // Fresh press works cleanly afterward.
        out->batches.clear();
        backend->queues[1].push_back({EV_KEY, KEY_2, 1});
        backend->queues[1].push_back({EV_KEY, KEY_2, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);
        QCOMPARE(out->batches[0],
                 (OutputBatch{{KEY_LEFTSHIFT, KeyTransition::Down}, {KEY_Z, KeyTransition::Down}}));
        QCOMPARE(out->batches[1],
                 (OutputBatch{{KEY_Z, KeyTransition::Up}, {KEY_LEFTSHIFT, KeyTransition::Up}}));
    }

    void suspendResumeAcrossAllModesAndScreenLockUninterrupted()
    {
        // Production LogindSleepMonitor gracefully degrades when system bus is unavailable.
        {
            const QByteArray previousBus = qgetenv("DBUS_SYSTEM_BUS_ADDRESS");
            qputenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent/xkeys-no-system-dbus.sock");
            auto monitor = pad::createLogindSleepMonitor();
            QVERIFY(monitor != nullptr);
            QVERIFY(!monitor->isActive());
            if (previousBus.isNull()) {
                qunsetenv("DBUS_SYSTEM_BUS_ADDRESS");
            } else {
                qputenv("DBUS_SYSTEM_BUS_ADDRESS", previousBus);
            }
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            createProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                          QStringLiteral("TopstepX"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E});

        auto backendPtr = std::make_unique<FakeRecoveryBackend>();
        auto *backend = backendPtr.get();
        auto portPtr = pad::createTartarusDevicePort(std::move(backendPtr));
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        auto sleepPtr = std::make_unique<FakeSleepMonitor>();
        auto *sleepMonitor = sleepPtr.get();

        auto sessionPtr = std::make_unique<LiveSession>(profilesDir, std::move(portPtr),
                                                        std::move(outPtr), std::move(sleepPtr));
        auto *session = sessionPtr.get();
        ServiceServer server(socketPath, std::move(sessionPtr), sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        // 1. Inactive session stays Inactive across suspend/resume and never touches hardware.
        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(backend->discoverCalls, 0);

        // 2. Active session: screen lock / unlock (window losing active focus, editor closing,
        // or spurious resume) does NOT deactivate or suppress Active; mappings continue
        // uninterrupted.
        QVERIFY(session->activate(alpha.id, alpha.revision));
        QCOMPARE(session->snapshot().mode, Mode::Active);
        {
            Controller ui;
            ui.startLive(socketPath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(ui.connected() && !ui.pending(), 5000);
            QCOMPARE(ui.mode(), QStringLiteral("Active"));
            ui.setWindowActive(false);
            sleepMonitor->trigger(false);
            QCOMPARE(session->snapshot().mode, Mode::Active);
            QVERIFY(port->isAcquired());
            QVERIFY(out->isOpen());
            backend->queues[1].push_back({EV_KEY, KEY_1, 1});
            backend->queues[1].push_back({EV_KEY, KEY_1, 0});
            backend->wakePipe(1);
            QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);
            ui.setWindowActive(true);
        }
        // Editor disconnected; Active still emits uninterrupted.
        out->batches.clear();
        QCoreApplication::processEvents();
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->queues[1].push_back({EV_KEY, KEY_1, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);

        // 3. Active session with Layer 2 held on suspend -> releases owned keys, closes output,
        // releases grabs, resets layer/held state, transitions to Fault preserving Active intent,
        // and suppresses polling while sleeping.
        out->batches.clear();
        backend->queues[1].push_back({EV_KEY, KEY_LEFTALT, 1}); // thumb (Layer 2)
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});       // Shift+F
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 1, timeoutMs);
        QCOMPARE(session->snapshot().activeLayer, 2);

        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QVERIFY(session->snapshot().reason.contains(QStringLiteral("suspending")));
        QCOMPARE(session->snapshot().activeId, alpha.id);
        QVERIFY(session->snapshot().heldControls.isEmpty());
        QVERIFY(session->snapshot().ownedKeys.isEmpty());
        QCOMPARE(session->snapshot().activeLayer, 1);
        QVERIFY(!port->isAcquired());
        QVERIFY(!backend->anyOpen());
        QVERIFY(!out->isOpen());
        QVERIFY(!session->needsReconnectPolling());
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(),
                 (OutputBatch{{KEY_F, KeyTransition::Up}, {KEY_LEFTSHIFT, KeyTransition::Up}}));

        // Resume while pad is still waking up (absent) -> stays Fault and enables reconnect
        // polling.
        out->batches.clear();
        backend->inventory.clear();
        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QVERIFY(session->needsReconnectPolling());
        QVERIFY(!out->isOpen());

        // Pad returns with key held -> still Fault, no output, no replay.
        backend->inventory =
            makeValidInventory(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 260);
        backend->neutralAll = false;
        QVERIFY(!session->recover());
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QVERIFY(!out->isOpen());
        QVERIFY(out->batches.isEmpty());

        // Once neutral -> recover() resumes Active automatically with clean neutral state,
        // without replaying the earlier held chord, and fresh presses work cleanly.
        backend->neutralAll = true;
        QVERIFY(session->recover());
        QCOMPARE(session->snapshot().mode, Mode::Active);
        QVERIFY(session->snapshot().heldControls.isEmpty());
        QVERIFY(session->snapshot().ownedKeys.isEmpty());
        QCOMPARE(session->snapshot().activeLayer, 1);
        QVERIFY(port->isAcquired());
        QVERIFY(out->isOpen());
        QVERIFY(out->batches.isEmpty());

        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->queues[1].push_back({EV_KEY, KEY_1, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 2, timeoutMs);
        QCOMPARE(out->batches[0], (OutputBatch{{KEY_LEFTCTRL, KeyTransition::Down},
                                               {KEY_LEFTALT, KeyTransition::Down},
                                               {KEY_E, KeyTransition::Down}}));
        QCOMPARE(out->batches[1], (OutputBatch{{KEY_E, KeyTransition::Up},
                                               {KEY_LEFTALT, KeyTransition::Up},
                                               {KEY_LEFTCTRL, KeyTransition::Up}}));

        // 4. Test mode suspend/resume preserves Test intent and keeps output closed.
        QLocalSocket client;
        client.connectToServer(socketPath);
        QVERIFY(client.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(client, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(sendRequest(client, Operation::EnterTest,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(session->snapshot().mode, Mode::Test);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Test);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // 5. Suppressed mode suspend/resume recovers to Suppressed (still no output).
        client.abort();
        QTRY_COMPARE_WITH_TIMEOUT(session->snapshot().mode, Mode::Suppressed, timeoutMs);
        QVERIFY(port->isAcquired());
        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());

        // 6. Edit mode suspend/resume releases grabs cleanly and re-acquires bind-by-feel.
        QLocalSocket editor;
        editor.connectToServer(socketPath);
        QVERIFY(editor.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(editor, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(sendRequest(editor, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QCOMPARE(session->snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());

        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Edit);
        QVERIFY(!port->isAcquired());
        QVERIFY(!session->needsReconnectPolling());

        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Edit);
        QVERIFY(port->isAcquired());
        QVERIFY(!out->isOpen());
    }

    void serviceCrashClientDisconnectAndReconnectReporting()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            createProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                          QStringLiteral("TopstepX"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E});

        // 0. prepareListener() distinguishes fresh startup vs. stale-socket crash recovery, and
        // closed-editor restart surfaces the crash notice cleanly on fresh UI launch.
        {
            const QString freshPath = dir.filePath(QStringLiteral("fresh.sock"));
            QString error;
            bool recovered = true;
            QVERIFY(prepareListener(freshPath, error, &recovered));
            QVERIFY(error.isEmpty());
            QVERIFY(!recovered);

            const QString stalePath = dir.filePath(QStringLiteral("stale.sock"));
            QVERIFY(createStaleUnixSocket(stalePath));
            recovered = false;
            QVERIFY(prepareListener(stalePath, error, &recovered));
            QVERIFY(error.isEmpty());
            QVERIFY(recovered);

            const QString crashNotice = QStringLiteral(
                "The service restarted after an unexpected stop. Factory pad behaviour returned "
                "while it was down; starting Inactive.");
            auto crashedSession = std::make_unique<LiveSession>(
                profilesDir, pad::createTartarusDevicePort(std::make_unique<FakeRecoveryBackend>()),
                std::make_unique<FakeOutputDevice>(), nullptr, crashNotice);
            ServiceServer restartedServer(stalePath, std::move(crashedSession), sameUserPeer);
            QVERIFY2(restartedServer.error().isEmpty(), qPrintable(restartedServer.error()));

            Controller freshUi;
            freshUi.startLive(stalePath, profilesDir);
            QTRY_VERIFY_WITH_TIMEOUT(freshUi.connected() && !freshUi.pending(), 5000);
            QCOMPARE(freshUi.mode(), QStringLiteral("Inactive"));
            QCOMPARE(freshUi.modeReason(), crashNotice);
            QCOMPARE(freshUi.visibleErrorText(), crashNotice);
        }

        auto makeServer = [&](const QString &initialReason = {}) {
            auto backendPtr = std::make_unique<FakeRecoveryBackend>();
            auto portPtr = pad::createTartarusDevicePort(std::move(backendPtr));
            auto outPtr = std::make_unique<FakeOutputDevice>();
            auto session = std::make_unique<LiveSession>(profilesDir, std::move(portPtr),
                                                         std::move(outPtr), nullptr, initialReason);
            return std::make_unique<ServiceServer>(socketPath, std::move(session), sameUserPeer);
        };

        auto server = makeServer();
        QVERIFY2(server->error().isEmpty(), qPrintable(server->error()));

        // 1. Edit client disconnect releases grabs and returns to Inactive.
        {
            QLocalSocket editor;
            editor.connectToServer(socketPath);
            QVERIFY(editor.waitForConnected(timeoutMs));
            QCOMPARE(sendRequest(editor, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                     true);
            QCOMPARE(sendRequest(editor, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                         .value(QStringLiteral("ok"))
                         .toBool(),
                     true);
            QCOMPARE(server->session().snapshot().mode, Mode::Edit);
            editor.abort();
            QTRY_COMPARE_WITH_TIMEOUT(server->session().snapshot().mode, Mode::Inactive, timeoutMs);
        }

        // 2. Test client disconnect leaves LiveSession in Suppressed with grabs retained.
        {
            QLocalSocket tester;
            tester.connectToServer(socketPath);
            QVERIFY(tester.waitForConnected(timeoutMs));
            QCOMPARE(sendRequest(tester, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                     true);
            QCOMPARE(sendRequest(tester, Operation::EnterTest,
                                 {{QStringLiteral("profileId"), alpha.id},
                                  {QStringLiteral("expected"), alpha.revision}})
                         .value(QStringLiteral("ok"))
                         .toBool(),
                     true);
            QCOMPARE(server->session().snapshot().mode, Mode::Test);
            tester.abort();
            QTRY_COMPARE_WITH_TIMEOUT(server->session().snapshot().mode, Mode::Suppressed,
                                      timeoutMs);
        }
        QVERIFY(server->liveSession()->deactivate());

        // 3. Inactive daemon stop + reconnect must NOT emit a false "Factory pad behaviour
        // returned" error.
        Controller controller;
        controller.startLive(socketPath, profilesDir);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));

        server.reset();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.connected(), 5000);
        QVERIFY(controller.visibleErrorText().isEmpty());

        server = makeServer();
        QVERIFY2(server->error().isEmpty(), qPrintable(server->error()));
        controller.reconnectService();
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(controller.visibleErrorText().isEmpty());

        // 4. Service crash / unexpected termination while UI Controller is connected in Active:
        // clearly reported on disconnect AND on reconnect, explaining factory behaviour returned
        // and the restarted service starts Inactive.
        controller.selectProfile(alpha.id);
        QTRY_VERIFY_WITH_TIMEOUT(controller.hasProfile() && !controller.pending(), 5000);
        controller.activateSelected();
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.mode() == QStringLiteral("Active") && !controller.pending(), 5000);

        // Simulate abrupt daemon crash / socket loss.
        server.reset();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.connected(), 5000);
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(controller.visibleErrorText().contains(QStringLiteral("stopped unexpectedly")));
        QVERIFY(controller.visibleErrorText().contains(QStringLiteral("Factory pad behaviour")));

        // Start a fresh daemon instance and reconnect from the UI Controller.
        server = makeServer();
        QVERIFY2(server->error().isEmpty(), qPrintable(server->error()));
        controller.reconnectService();
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(controller.activeProfileId().isEmpty());
        QVERIFY(controller.visibleErrorText().contains(QStringLiteral("restarted")));
        QVERIFY(controller.visibleErrorText().contains(QStringLiteral("Factory pad behaviour")));
        QVERIFY(controller.visibleErrorText().contains(QStringLiteral("Inactive")));

        // Intentional Stop service followed by reconnect must NOT claim an unexpected stop.
        controller.stopService();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.connected(), 5000);
        QVERIFY(controller.visibleErrorText().isEmpty());

        server = makeServer();
        QVERIFY2(server->error().isEmpty(), qPrintable(server->error()));
        controller.reconnectService();
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected() && !controller.pending(), 5000);
        QCOMPARE(controller.mode(), QStringLiteral("Inactive"));
        QVERIFY(controller.visibleErrorText().isEmpty());
    }

    void concurrentRequestsAndDeactivateEscapeHatchFromEveryState()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile alpha =
            createProfile(profilesDir, QStringLiteral("11111111-1111-4111-8111-111111111111"),
                          QStringLiteral("Alpha"), {KEY_LEFTCTRL, KEY_E});
        const Profile beta =
            createProfile(profilesDir, QStringLiteral("22222222-2222-4222-8222-222222222222"),
                          QStringLiteral("Beta"), {KEY_LEFTALT, KEY_B});

        auto backendPtr = std::make_unique<FakeRecoveryBackend>();
        auto *backend = backendPtr.get();
        auto portPtr = pad::createTartarusDevicePort(std::move(backendPtr));
        auto *port = portPtr.get();
        auto outPtr = std::make_unique<FakeOutputDevice>();
        auto *out = outPtr.get();
        auto sleepPtr = std::make_unique<FakeSleepMonitor>();
        auto *sleepMonitor = sleepPtr.get();

        auto sessionPtr = std::make_unique<LiveSession>(profilesDir, std::move(portPtr),
                                                        std::move(outPtr), std::move(sleepPtr));
        auto *session = sessionPtr.get();
        ServiceServer server(socketPath, std::move(sessionPtr), sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QLocalSocket c1;
        QLocalSocket c2;
        c1.connectToServer(socketPath);
        c2.connectToServer(socketPath);
        QVERIFY(c1.waitForConnected(timeoutMs));
        QVERIFY(c2.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(c1, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(sendRequest(c2, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        // 1. Rapid pipelined requests on one socket serialize deterministically, rejecting stale
        // revisions without corrupting state.
        QVERIFY(writeFrame(c1, makeRequest({QStringLiteral("p1"),
                                            Operation::Activate,
                                            {{QStringLiteral("profileId"), alpha.id},
                                             {QStringLiteral("expected"), alpha.revision}}})));
        QVERIFY(writeFrame(c1, makeRequest({QStringLiteral("p2"),
                                            Operation::Activate,
                                            {{QStringLiteral("profileId"), beta.id},
                                             {QStringLiteral("expected"), 999}}})));
        QVERIFY(writeFrame(c1, makeRequest({QStringLiteral("p3"),
                                            Operation::Activate,
                                            {{QStringLiteral("profileId"), beta.id},
                                             {QStringLiteral("expected"), beta.revision}}})));

        auto readReplyById = [](QLocalSocket &socket, const QString &expectedId) -> QJsonObject {
            QElapsedTimer clock;
            clock.start();
            while (clock.elapsed() < timeoutMs) {
                const QJsonObject frame = receiveFrame(socket, 250);
                if (frame.isEmpty()) {
                    continue;
                }
                ServerEvent ignored{};
                if (parseEvent(frame, ignored)) {
                    continue;
                }
                if (frame.value(QStringLiteral("id")).toString() == expectedId) {
                    return frame;
                }
            }
            return {};
        };

        const QJsonObject r1 = readReplyById(c1, QStringLiteral("p1"));
        const QJsonObject r2 = readReplyById(c1, QStringLiteral("p2"));
        const QJsonObject r3 = readReplyById(c1, QStringLiteral("p3"));
        QCOMPARE(r1.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(r2.value(QStringLiteral("ok")).toBool(), false); // Stale revision rejected.
        QCOMPARE(r3.value(QStringLiteral("ok")).toBool(), true);  // Beta serialized cleanly.
        QCOMPARE(session->snapshot().mode, Mode::Active);
        QCOMPARE(session->snapshot().activeId, beta.id);

        // Cross-client stale revision and held-control conflicts are rejected cleanly without
        // disturbing the active profile.
        const auto crossStale = sendRequest(
            c2, Operation::Activate,
            {{QStringLiteral("profileId"), alpha.id}, {QStringLiteral("expected"), 999}});
        QCOMPARE(crossStale.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(session->snapshot().activeId, beta.id);

        // 2. Deactivate escape hatch from EVERY non-Inactive state:
        // (a) Active with a key held -> cross-client switch rejected, then Deactivate releases
        // owned output, closes output, and releases grabs.
        out->batches.clear();
        backend->queues[1].push_back({EV_KEY, KEY_1, 1});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(out->batches.size(), 1, timeoutMs);

        const auto heldSwitch = sendRequest(c2, Operation::Activate,
                                            {{QStringLiteral("profileId"), alpha.id},
                                             {QStringLiteral("expected"), alpha.revision}});
        QCOMPARE(heldSwitch.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(session->snapshot().activeId, beta.id);

        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        QCOMPARE(out->batches.size(), 2);
        QCOMPARE(out->batches.last(),
                 (OutputBatch{{KEY_B, KeyTransition::Up}, {KEY_LEFTALT, KeyTransition::Up}}));

        // (b) Test -> cross-client Activate rejected by ownership, then owner Deactivates.
        QCOMPARE(sendRequest(c1, Operation::EnterTest,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        const auto blockedByTest = sendRequest(
            c2, Operation::Activate,
            {{QStringLiteral("profileId"), beta.id}, {QStringLiteral("expected"), beta.revision}});
        QCOMPARE(blockedByTest.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(session->snapshot().mode, Mode::Test);
        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());

        // (c) Suppressed -> Deactivate.
        QLocalSocket transient;
        transient.connectToServer(socketPath);
        QVERIFY(transient.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(transient, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                 true);
        QCOMPARE(sendRequest(transient, Operation::EnterTest,
                             {{QStringLiteral("profileId"), alpha.id},
                              {QStringLiteral("expected"), alpha.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        transient.abort();
        QTRY_COMPARE_WITH_TIMEOUT(session->snapshot().mode, Mode::Suppressed, timeoutMs);
        QVERIFY(port->isAcquired());
        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());

        // (d) Fault (after SYN_DROPPED with grabs still held) -> Deactivate releases grabs &
        // clears intent.
        QVERIFY(session->activate(alpha.id, alpha.revision));
        backend->neutralAll = false;
        backend->queues[1].push_back({EV_SYN, SYN_DROPPED, 0});
        backend->wakePipe(1);
        QTRY_COMPARE_WITH_TIMEOUT(session->snapshot().mode, Mode::Fault, timeoutMs);
        QVERIFY(port->isAcquired());
        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());
        backend->neutralAll = true;
        QVERIFY(session->recover());
        QCOMPARE(session->snapshot().mode, Mode::Inactive);

        // (e) Fault (while suspended) -> Deactivate clears intent so resume stays Inactive.
        QVERIFY(session->activate(alpha.id, alpha.revision));
        sleepMonitor->trigger(true);
        QCOMPARE(session->snapshot().mode, Mode::Fault);
        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        sleepMonitor->trigger(false);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
        QVERIFY(!out->isOpen());

        // (f) Edit -> cross-client Activate rejected by ownership, then owner Deactivates.
        QCOMPARE(sendRequest(c1, Operation::Edit, {{QStringLiteral("profileId"), alpha.id}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QVERIFY(port->isAcquired());
        const auto blockedByEdit = sendRequest(
            c2, Operation::Activate,
            {{QStringLiteral("profileId"), beta.id}, {QStringLiteral("expected"), beta.revision}});
        QCOMPARE(blockedByEdit.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(session->snapshot().mode, Mode::Edit);
        QCOMPARE(sendRequest(c1, Operation::Deactivate).value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(session->snapshot().mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());
    }
};

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    RecoveryTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "recovery_test.moc"
