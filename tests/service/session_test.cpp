#include "core/profile_store.h"
#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "service/session.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <array>
#include <deque>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <unistd.h>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;

TartarusDescriptor makeDescriptor()
{
    TartarusDescriptor descriptor;
    descriptor.usbParent = QStringLiteral("/sys/devices/synthetic/usb1/1-1");
    for (int number = 0; number < 3; ++number) {
        InterfaceDescriptor item;
        item.usbParent = descriptor.usbParent;
        item.path = QStringLiteral("/dev/input/event%1").arg(250 + number);
        item.syspath =
            descriptor.usbParent +
            QStringLiteral("/1-1:1.%1/input/input%2/event%2").arg(number).arg(250 + number);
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
        item.deviceNumber = static_cast<quint64>(250 + number);
        item.inode = static_cast<quint64>(1000 + number);
        item.complete = true;
        item.readable = true;
        descriptor.interfaces.append(item);
    }
    return descriptor;
}

class FakeTartarusBackend final : public pad::TartarusBackend
{
  public:
    FakeTartarusBackend() : descriptor(makeDescriptor()) {}

    ~FakeTartarusBackend() override
    {
        for (int i = 0; i < 3; ++i) {
            closePipe(i);
        }
    }

    Result<TartarusDescriptor> discover() override
    {
        if (discoverError) {
            return Result<TartarusDescriptor>::failure(discoverError->code, discoverError->message);
        }
        return Result<TartarusDescriptor>::success(descriptor);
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

    Result<void> validate(const TartarusDescriptor &) override
    {
        if (validateError) {
            return Result<void>::failure(validateError->code, validateError->message);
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

    int topologyFd() const override { return topologyPipe[0]; }

    void drainTopologyEvents() override
    {
        if (topologyPipe[0] >= 0) {
            char buffer[16];
            while (::read(topologyPipe[0], buffer, sizeof(buffer)) > 0) {
            }
        }
    }

    void wakeTopology()
    {
        if (topologyPipe[1] >= 0) {
            const char byte = 't';
            const auto ignored = ::write(topologyPipe[1], &byte, 1);
            (void)ignored;
        }
    }

    void enableTopologyPipe()
    {
        closeTopologyPipe();
        if (::pipe(topologyPipe.data()) == 0) {
            fcntl(topologyPipe[0], F_SETFL, O_NONBLOCK);
            fcntl(topologyPipe[1], F_SETFL, O_NONBLOCK);
        }
    }

    void closeTopologyPipe()
    {
        for (int &fd : topologyPipe) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }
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

    TartarusDescriptor descriptor;
    bool usePipes = false;
    bool neutralAll = true;
    int failOpenAt = -1;
    int failGrabAt = -1;
    int failNeutralAt = -1;
    int failReadAt = -1;
    int closeCount = 0;
    std::optional<Error> discoverError;
    std::optional<Error> validateError;
    std::array<bool, 3> openMask{false, false, false};
    std::array<bool, 3> grabMask{false, false, false};
    std::array<int, 3> readFds{-1, -1, -1};
    std::array<int, 3> writeFds{-1, -1, -1};
    std::array<int, 2> topologyPipe{-1, -1};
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

class FakeDevicePort final : public pad::DevicePort
{
  public:
    explicit FakeDevicePort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        ++acquireCalls;
        if (acquireError) {
            acquired = false;
            return Result<void>::failure(acquireError->code, acquireError->message);
        }
        acquired = true;
        return Result<void>::success();
    }

    Result<bool> verifyAndCheckNeutral() override
    {
        ++verifyCalls;
        if (!acquired) {
            return Result<bool>::failure(ErrorCode::Io,
                                         QStringLiteral("Tartarus is not acquired."));
        }
        if (verifyError) {
            const auto err = *verifyError;
            acquired = false;
            emit deviceLost(err.message);
            return Result<bool>::failure(err.code, err.message);
        }
        return Result<bool>::success(neutral);
    }

    Result<void> drainPending() override
    {
        ++drainCalls;
        if (!acquired) {
            return Result<void>::failure(ErrorCode::Io,
                                         QStringLiteral("Tartarus is not acquired."));
        }
        return Result<void>::success();
    }

    void release() override
    {
        if (acquired) {
            ++releaseCalls;
        }
        acquired = false;
    }

    bool isAcquired() const override { return acquired; }

    void sendControl(const QString &controlId, ControlEventType type)
    {
        emit controlEvent(ControlEvent{controlId, type});
    }

    void sendDecodeError(const QString &reason) { emit decodeError(reason); }

    void loseDevice(const QString &reason)
    {
        acquired = false;
        emit deviceLost(reason);
    }

    bool acquired = false;
    bool neutral = true;
    std::optional<Error> acquireError;
    std::optional<Error> verifyError;
    int acquireCalls = 0;
    int releaseCalls = 0;
    int verifyCalls = 0;
    int drainCalls = 0;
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

QJsonObject sendRequest(QLocalSocket &socket, Operation op, const QJsonObject &args = {})
{
    const QString id = QStringLiteral("req-%1").arg(static_cast<int>(op));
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

Profile createTestProfile(const QString &profilesDir)
{
    ProfileStore store(profilesDir);
    Profile profile = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                       QStringLiteral("Trading"));
    profile.devices[0].thumbLayer = true;
    profile.devices[0].layers[0][QStringLiteral("key01")] = {QStringLiteral("Break even"),
                                                             {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
    profile.devices[0].layers[1][QStringLiteral("key01")] = {QStringLiteral("Flatten"),
                                                             {KEY_LEFTSHIFT, KEY_F}};
    profile.devices[0].layers[0][QStringLiteral("wheelUp")] = {QStringLiteral("Zoom"), {KEY_EQUAL}};
    const auto saved = store.save(profile, 0);
    Q_ASSERT(saved);
    profile.revision = saved.value();
    return profile;
}

class SessionTest : public QObject
{
    Q_OBJECT

  private slots:
    void rollsBackPartialAcquisitionAndSafelyTearsDownNotifierOnUnplug()
    {
        // 1. Partial open failure rolls back earlier interfaces.
        {
            auto backendPtr = std::make_unique<FakeTartarusBackend>();
            auto *backend = backendPtr.get();
            backend->failOpenAt = 2;
            auto port = pad::createTartarusDevicePort(std::move(backendPtr));
            const auto failed = port->acquire();
            QVERIFY(!failed);
            QVERIFY(!port->isAcquired());
            QVERIFY(!backend->anyOpen());
            QCOMPARE(backend->closeCount, 2);
        }

        // 2. Partial grab conflict (EBUSY) rolls back all 3 interfaces.
        {
            auto backendPtr = std::make_unique<FakeTartarusBackend>();
            auto *backend = backendPtr.get();
            backend->failGrabAt = 2;
            auto port = pad::createTartarusDevicePort(std::move(backendPtr));
            const auto failed = port->acquire();
            QVERIFY(!failed);
            QCOMPARE(failed.error().code, ErrorCode::Conflict);
            QVERIFY(failed.error().message.contains(QStringLiteral("input-remapper")));
            QVERIFY(!port->isAcquired());
            QVERIFY(!backend->anyOpen());
            QCOMPARE(backend->closeCount, 3);
        }

        // 3. Non-neutral interface at acquire rolls back all 3 interfaces.
        {
            auto backendPtr = std::make_unique<FakeTartarusBackend>();
            auto *backend = backendPtr.get();
            backend->failNeutralAt = 1;
            auto port = pad::createTartarusDevicePort(std::move(backendPtr));
            const auto failed = port->acquire();
            QVERIFY(!failed);
            QCOMPARE(failed.error().code, ErrorCode::Conflict);
            QVERIFY(!port->isAcquired());
            QVERIFY(!backend->anyOpen());
            QCOMPARE(backend->closeCount, 3);
        }

        // 4. Real QSocketNotifier::activated delivers decoded events and safely handles
        // unplug inside the activated callback (deferred notifier deletion, ASan-checked).
        {
            auto backendPtr = std::make_unique<FakeTartarusBackend>();
            auto *backend = backendPtr.get();
            backend->usePipes = true;
            auto port = pad::createTartarusDevicePort(std::move(backendPtr));
            QVERIFY(port->acquire());
            QVERIFY(port->isAcquired());

            QList<ControlEvent> received;
            QStringList decodeErrors;
            QStringList lostReasons;
            connect(port.get(), &pad::DevicePort::controlEvent, this,
                    [&received](const ControlEvent &ev) { received.append(ev); });
            connect(port.get(), &pad::DevicePort::decodeError, this,
                    [&decodeErrors](const QString &err) { decodeErrors.append(err); });
            connect(port.get(), &pad::DevicePort::deviceLost, this,
                    [&lostReasons](const QString &reason) { lostReasons.append(reason); });

            // Queue bound key press, autorepeat (ignored), LED echo (ignored), and release on if1.
            backend->queues[1].push_back({EV_KEY, KEY_1, 1});
            backend->queues[1].push_back({EV_KEY, KEY_1, 2});
            backend->queues[1].push_back({EV_LED, LED_CAPSL, 1});
            backend->queues[1].push_back({EV_KEY, KEY_1, 0});
            backend->wakePipe(1);
            QTRY_COMPARE_WITH_TIMEOUT(received.size(), 2, timeoutMs);
            QCOMPARE(received[0].control, QStringLiteral("key01"));
            QCOMPARE(received[0].type, ControlEventType::Press);
            QCOMPARE(received[1].type, ControlEventType::Release);

            // Queue high-res wheel (ignored) + normal wheel up on if2.
            backend->queues[2].push_back({EV_REL, REL_WHEEL_HI_RES, 120});
            backend->queues[2].push_back({EV_REL, REL_WHEEL, 1});
            backend->wakePipe(2);
            QTRY_COMPARE_WITH_TIMEOUT(received.size(), 3, timeoutMs);
            QCOMPARE(received[2].control, QStringLiteral("wheelUp"));

            // Unexpected key on if0 surfaces decodeError without dropping grabs.
            backend->queues[0].push_back({EV_KEY, KEY_1, 1});
            backend->wakePipe(0);
            QTRY_COMPARE_WITH_TIMEOUT(decodeErrors.size(), 1, timeoutMs);
            QVERIFY(port->isAcquired());

            // Simulate unplug during QSocketNotifier::activated on if1.
            backend->failReadAt = 1;
            backend->wakePipe(1);
            QTRY_COMPARE_WITH_TIMEOUT(lostReasons.size(), 1, timeoutMs);
            QVERIFY(!port->isAcquired());
            QVERIFY(!backend->anyOpen());
            QCoreApplication::processEvents();
            backend->closeTopologyPipe();
        }

        // 5. Event-driven topologyFd notification triggers validate() -> deviceLost immediately.
        {
            auto backendPtr = std::make_unique<FakeTartarusBackend>();
            auto *backend = backendPtr.get();
            backend->enableTopologyPipe();
            auto port = pad::createTartarusDevicePort(std::move(backendPtr));
            QVERIFY(port->acquire());

            QStringList lostReasons;
            connect(port.get(), &pad::DevicePort::deviceLost, this,
                    [&lostReasons](const QString &reason) { lostReasons.append(reason); });

            backend->validateError = Error{ErrorCode::Invalid, QStringLiteral("Topology changed.")};
            backend->wakeTopology();
            QTRY_COMPARE_WITH_TIMEOUT(lostReasons.size(), 1, timeoutMs);
            QVERIFY(!port->isAcquired());
            QVERIFY(!backend->anyOpen());
            backend->closeTopologyPipe();
        }
    }

    void acquiresResolvesLayersBlankWheelAndRejectsUnknown()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile saved = createTestProfile(profilesDir);

        auto portPtr = std::make_unique<FakeDevicePort>();
        auto *port = portPtr.get();
        LiveSession session(profilesDir, std::move(portPtr));

        QList<ServerEvent> events;
        connect(&session, &LiveSession::eventReady, this,
                [&events](const ServerEvent &event) { events.append(event); });

        QVERIFY(session.enterTest(saved.id, saved.revision));
        QVERIFY(port->isAcquired());
        QCOMPARE(session.snapshot().mode, Mode::Test);
        QCOMPARE(session.snapshot().activeId, saved.id);
        QVERIFY(session.snapshot().output.isEmpty());

        // Bound press + release.
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.last().kind, EventKind::TestInput);
        QVERIFY(events.last().resolution.has_value());
        QCOMPARE(events.last().resolution->control, QStringLiteral("key01"));
        QCOMPARE(events.last().resolution->label, QStringLiteral("Ctrl+Alt+E"));
        QVERIFY(!events.last().resolution->blank);
        QCOMPARE(events.last().snapshot.heldControls, QStringList{QStringLiteral("key01")});
        QVERIFY(events.last().snapshot.output.isEmpty());

        port->sendControl(QStringLiteral("key01"), ControlEventType::Release);
        QCOMPARE(events.size(), 2);
        QVERIFY(events.last().snapshot.heldControls.isEmpty());

        // Blank press highlights and reports Blank.
        port->sendControl(QStringLiteral("key02"), ControlEventType::Press);
        QCOMPARE(events.size(), 3);
        QCOMPARE(events.last().resolution->control, QStringLiteral("key02"));
        QVERIFY(events.last().resolution->blank);
        QCOMPARE(events.last().resolution->label, QStringLiteral("Blank"));
        port->sendControl(QStringLiteral("key02"), ControlEventType::Release);
        QCOMPARE(events.size(), 4);

        // Thumb switches to Layer 2; key01 resolves Layer 2 binding; thumb released first keeps
        // hold.
        port->sendControl(QStringLiteral("thumb"), ControlEventType::Press);
        QCOMPARE(events.last().snapshot.activeLayer, 2);
        QVERIFY(events.last().resolution->layerControl);
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        QCOMPARE(events.last().resolution->layer, 2);
        QCOMPARE(events.last().resolution->label, QStringLiteral("Shift+F"));
        port->sendControl(QStringLiteral("thumb"), ControlEventType::Release);
        QCOMPARE(events.last().snapshot.activeLayer, 1);
        QCOMPARE(events.last().snapshot.heldControls, QStringList{QStringLiteral("key01")});
        port->sendControl(QStringLiteral("key01"), ControlEventType::Release);
        QVERIFY(events.last().snapshot.heldControls.isEmpty());

        // Wheel impulse leaves no held controls.
        port->sendControl(QStringLiteral("wheelUp"), ControlEventType::Press);
        QCOMPARE(events.last().resolution->control, QStringLiteral("wheelUp"));
        QVERIFY(events.last().snapshot.heldControls.isEmpty());

        // Unknown decode error surfaces as DeviceError without dropping grabs.
        const int beforeError = events.size();
        port->sendDecodeError(QStringLiteral("Unexpected input event on Tartarus interface 0."));
        QCOMPARE(events.size(), beforeError + 1);
        QCOMPARE(events.last().kind, EventKind::DeviceError);
        QVERIFY(events.last().error.contains(QStringLiteral("interface 0")));
        QVERIFY(port->isAcquired());

        // Deactivate releases grabs and explicitly reports factory behaviour returned.
        QVERIFY(session.deactivate());
        QVERIFY(!port->isAcquired());
        QCOMPARE(session.snapshot().mode, Mode::Inactive);
        QVERIFY(session.snapshot().reason.contains(QStringLiteral("Factory")));
    }

    void preservesSuppressionOnFailedSwitchAndIsolatesDemo()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile saved = createTestProfile(profilesDir);

        auto portPtr = std::make_unique<FakeDevicePort>();
        auto *port = portPtr.get();
        port->acquireError =
            Error{ErrorCode::Conflict,
                  QStringLiteral("Tartarus interface 1 is already grabbed. Stop this pad's "
                                 "input-remapper preset explicitly, then retry.")};
        LiveSession session(profilesDir, std::move(portPtr));

        const auto failed = session.enterTest(saved.id, saved.revision);
        QVERIFY(!failed);
        QCOMPARE(failed.error().code, ErrorCode::Conflict);
        QVERIFY(failed.error().message.contains(QStringLiteral("input-remapper")));
        QVERIFY(!port->isAcquired());
        QCOMPARE(session.snapshot().mode, Mode::Inactive);

        // Acquire cleanly, drop to Suppressed, then try enterTest while a button is held:
        // must fail closed WITHOUT dropping the existing suppression grabs.
        port->acquireError.reset();
        QLocalSocket ownerPeer;
        const auto entered =
            session.handle(ownerPeer, {QStringLiteral("e1"),
                                       Operation::EnterTest,
                                       {{QStringLiteral("profileId"), saved.id},
                                        {QStringLiteral("expected"), saved.revision}}});
        QCOMPARE(entered.value(QStringLiteral("ok")).toBool(), true);
        session.disconnect(ownerPeer);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());

        port->neutral = false;
        const auto blockedSwitch = session.enterTest(saved.id, saved.revision);
        QVERIFY(!blockedSwitch);
        QCOMPARE(blockedSwitch.error().code, ErrorCode::Conflict);
        QVERIFY(port->isAcquired());
        QCOMPARE(port->releaseCalls, 0);
        QCOMPARE(session.snapshot().mode, Mode::Suppressed);

        // Demo isolation: DemoSession rejects hardware Test operations.
        DemoSession demo(profilesDir);
        const auto demoEnter =
            demo.handle(ownerPeer, {QStringLiteral("1"),
                                    Operation::EnterTest,
                                    {{QStringLiteral("profileId"), saved.id},
                                     {QStringLiteral("expected"), saved.revision}}});
        QCOMPARE(demoEnter.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(
            demoEnter.value(QStringLiteral("error")).toString().contains(QStringLiteral("demo")));

        // Hardware Test rejects Phase 4 Activate and demo Input.
        const auto activateReply =
            session.handle(ownerPeer, {QStringLiteral("2"),
                                       Operation::Activate,
                                       {{QStringLiteral("profileId"), saved.id},
                                        {QStringLiteral("expected"), saved.revision}}});
        QCOMPARE(activateReply.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(activateReply.value(QStringLiteral("error"))
                    .toString()
                    .contains(QStringLiteral("virtual keyboard output")));
    }

    void enforcesPeerAuthRetainsSuppressionOnDropAndRecoversOnReconnect()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("service.sock"));
        const QString profilesDir = dir.filePath(QStringLiteral("profiles"));
        const Profile saved = createTestProfile(profilesDir);

        // 1. Unauthorized peer is rejected immediately before any command is processed.
        {
            const QString denySocket = dir.filePath(QStringLiteral("deny.sock"));
            ServiceServer deniedServer(denySocket, profilesDir, std::make_unique<FakeDevicePort>(),
                                       [](const QLocalSocket &) { return false; });
            QVERIFY(deniedServer.error().isEmpty());

            QLocalSocket rogue;
            rogue.connectToServer(denySocket);
            QVERIFY(rogue.waitForConnected(timeoutMs));
            writeFrame(rogue, makeRequest({QStringLiteral("h"), Operation::Hello, {}}));
            QTRY_VERIFY_WITH_TIMEOUT(rogue.state() == QLocalSocket::UnconnectedState, timeoutMs);
        }

        // 2. Authorized server with real sameUserPeer check + FakeDevicePort.
        auto portPtr = std::make_unique<FakeDevicePort>();
        auto *port = portPtr.get();
        ServiceServer server(socketPath, profilesDir, std::move(portPtr), sameUserPeer);
        QVERIFY2(server.error().isEmpty(), qPrintable(server.error()));

        QLocalSocket first;
        first.connectToServer(socketPath);
        QVERIFY(first.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(first, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);

        const auto entered = sendRequest(first, Operation::EnterTest,
                                         {{QStringLiteral("profileId"), saved.id},
                                          {QStringLiteral("expected"), saved.revision}});
        QCOMPARE(entered.value(QStringLiteral("ok")).toBool(), true);
        QVERIFY(port->isAcquired());

        // Second client cannot take over while first owns Test.
        QLocalSocket second;
        second.connectToServer(socketPath);
        QVERIFY(second.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(second, Operation::Hello).value(QStringLiteral("ok")).toBool(), true);
        const auto blocked = sendRequest(second, Operation::Deactivate);
        QCOMPARE(blocked.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(
            blocked.value(QStringLiteral("error")).toString().contains(QStringLiteral("Another")));

        // Physical press pushes an async TestInput event exclusively to the Test owner.
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        const QJsonObject pushFrame = receiveFrame(first);
        ServerEvent parsed{};
        QVERIFY(parseEvent(pushFrame, parsed));
        QCOMPARE(parsed.kind, EventKind::TestInput);
        QVERIFY(parsed.resolution.has_value());
        QCOMPARE(parsed.resolution->control, QStringLiteral("key01"));
        QVERIFY(!second.waitForReadyRead(100));

        // Dropping the Test client transitions to Suppressed while keeping grabs open.
        first.abort();
        QTRY_COMPARE_WITH_TIMEOUT(server.session().snapshot().mode, Mode::Suppressed, timeoutMs);
        QVERIFY(port->isAcquired());
        QVERIFY(server.session().snapshot().heldControls.isEmpty());

        // Drain the StateChanged broadcast on second socket.
        const QJsonObject suppressedFrame = receiveFrame(second);
        QVERIFY(parseEvent(suppressedFrame, parsed));
        QCOMPARE(parsed.kind, EventKind::StateChanged);
        QCOMPARE(parsed.snapshot.mode, Mode::Suppressed);

        // ResumeTest refuses while controls are not neutral.
        port->neutral = false;
        const auto notNeutral = sendRequest(second, Operation::ResumeTest);
        QCOMPARE(notNeutral.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(notNeutral.value(QStringLiteral("error"))
                    .toString()
                    .contains(QStringLiteral("Release")));
        QCOMPARE(server.session().snapshot().mode, Mode::Suppressed);

        // Once neutral, ResumeTest succeeds and transfers ownership to second.
        port->neutral = true;
        const auto resumed = sendRequest(second, Operation::ResumeTest);
        QCOMPARE(resumed.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(server.session().snapshot().mode, Mode::Test);

        // Device removal transitions to Fault and clears held state.
        port->sendControl(QStringLiteral("key01"), ControlEventType::Press);
        QVERIFY(parseEvent(receiveFrame(second), parsed));
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->loseDevice(
            QStringLiteral("Tartarus disconnected. Reconnect it and release all controls."));
        QCOMPARE(server.session().snapshot().mode, Mode::Fault);
        QVERIFY(!port->isAcquired());
        QVERIFY(server.session().snapshot().heldControls.isEmpty());
        QVERIFY(parseEvent(receiveFrame(second), parsed));
        QCOMPARE(parsed.kind, EventKind::DeviceError);
        QCOMPARE(parsed.snapshot.mode, Mode::Fault);

        // Benign profile mutation during Fault preserves ownership so reconnect returns to Test.
        const auto extraProfile = sendRequest(second, Operation::CreateProfile,
                                              {{QStringLiteral("name"), QStringLiteral("Backup")}});
        QCOMPARE(extraProfile.value(QStringLiteral("ok")).toBool(), true);

        // Reconnect while a control is held stays Fault and updates reason.
        port->acquireError =
            Error{ErrorCode::Conflict,
                  QStringLiteral("Release all Tartarus controls before entering Test mode.")};
        server.session().pollReconnect();
        QCOMPARE(server.session().snapshot().mode, Mode::Fault);
        QVERIFY(server.session().snapshot().reason.contains(QStringLiteral("Release")));
        QVERIFY(parseEvent(receiveFrame(second), parsed));
        QCOMPARE(parsed.kind, EventKind::StateChanged);

        // Reconnect once neutral recovers cleanly to Test because client is still connected.
        port->acquireError.reset();
        server.session().pollReconnect();
        QCOMPARE(server.session().snapshot().mode, Mode::Test);
        QVERIFY(port->isAcquired());
        QVERIFY(parseEvent(receiveFrame(second), parsed));
        QCOMPARE(parsed.kind, EventKind::StateChanged);
        QCOMPARE(parsed.snapshot.mode, Mode::Test);

        // Observer peer receives StateChanged when owning client Deactivates.
        QLocalSocket observer;
        observer.connectToServer(socketPath);
        QVERIFY(observer.waitForConnected(timeoutMs));
        QCOMPARE(sendRequest(observer, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                 true);
        QCOMPARE(sendRequest(second, Operation::Deactivate).value(QStringLiteral("ok")).toBool(),
                 true);
        QVERIFY(parseEvent(receiveFrame(observer), parsed));
        QCOMPARE(parsed.kind, EventKind::StateChanged);
        QCOMPARE(parsed.snapshot.mode, Mode::Inactive);
        QVERIFY(!port->isAcquired());

        // Re-enter Test, lose device, disconnect client -> reconnect recovers to Suppressed.
        QCOMPARE(sendRequest(second, Operation::EnterTest,
                             {{QStringLiteral("profileId"), saved.id},
                              {QStringLiteral("expected"), saved.revision}})
                     .value(QStringLiteral("ok"))
                     .toBool(),
                 true);
        QVERIFY(parseEvent(receiveFrame(observer), parsed));
        port->acquireError =
            Error{ErrorCode::NotFound, QStringLiteral("No physical Tartarus V2 found.")};
        port->loseDevice(QStringLiteral("Tartarus disconnected."));
        QCOMPARE(server.session().snapshot().mode, Mode::Fault);
        second.abort();
        QTRY_VERIFY_WITH_TIMEOUT(server.session().snapshot().mode == Mode::Fault, timeoutMs);
        QCoreApplication::processEvents();
        port->acquireError.reset();
        server.session().pollReconnect();
        QCOMPARE(server.session().snapshot().mode, Mode::Suppressed);
        QVERIFY(port->isAcquired());

        // Deactivate restores factory behaviour.
        QVERIFY(server.liveSession() != nullptr);
        QVERIFY(server.liveSession()->deactivate());
        QVERIFY(!port->isAcquired());
        QCOMPARE(server.session().snapshot().mode, Mode::Inactive);
    }
};

} // namespace

QTEST_GUILESS_MAIN(SessionTest)
#include "session_test.moc"
