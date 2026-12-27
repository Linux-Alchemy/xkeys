#include "linux/pad_capture_cli.h"

#include <QtTest>

#include <array>
#include <csignal>
#include <fcntl.h>
#include <limits>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
using namespace xkeys;
using namespace xkeys::pad;

TartarusDescriptor pad()
{
    const QString parent = QStringLiteral("/sys/devices/synthetic/usb1/1-1");
    DeviceInventory inventory;
    for (int number = 0; number < 3; ++number) {
        InterfaceDescriptor item;
        item.usbParent = parent;
        item.syspath = parent + QStringLiteral("/1-1:1.%1/input/input%1/event%1").arg(number);
        item.path = QStringLiteral("/dev/input/event%1").arg(number);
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
            item.relativeAxes.insert(number == 1 ? REL_HWHEEL : REL_WHEEL);
        }
        item.deviceNumber = static_cast<quint64>(100 + number);
        item.inode = static_cast<quint64>(200 + number);
        item.complete = true;
        item.readable = true;
        inventory.append(item);
    }
    return {parent, inventory};
}

struct Scheduled {
    int source;
    qint64 at;
    Event event;
};

class FakeIo : public Io
{
  public:
    Result<void> open(int source, const InterfaceDescriptor &) override
    {
        if (source == failOpen) {
            return failure();
        }
        opened.insert(source);
        return Result<void>::success();
    }
    Result<void> grab(int source) override
    {
        if (source == failGrab) {
            return Result<void>::failure(ErrorCode::Conflict,
                                         QStringLiteral("Competing remapper."));
        }
        grabbed.insert(source);
        if (afterGrab) {
            afterGrab(source);
        }
        return Result<void>::success();
    }
    Result<void> validate(const TartarusDescriptor &) override
    {
        ++validations;
        return validations == failValidation || now >= topologyChange ? failure()
                                                                      : Result<void>::success();
    }
    Result<bool> neutral(int source) override
    {
        if (now >= neutralFaultAt) {
            return Result<bool>::failure(ErrorCode::Io, QStringLiteral("Lost device state."));
        }
        return Result<bool>::success(!held[source] && !(source == heldSource && now < releaseAt));
    }
    Result<std::optional<Event>> read(int source) override
    {
        using Read = Result<std::optional<Event>>;
        if (now >= readFailureAt) {
            return Read::failure(ErrorCode::Io,
                                 QStringLiteral("Dropped sync or disconnected interface."));
        }
        if (flood && ready) {
            return Read::success(Event{EV_MSC, MSC_SCAN, 1, eventTimeUs()});
        }
        for (auto item = events.begin(); item != events.end(); ++item) {
            if (item->source == source && item->at <= now) {
                auto event = item->event;
                if (event.timestampUs == 0) {
                    event.timestampUs = eventTimeUs();
                }
                if (event.type == EV_KEY) {
                    held[source] = event.value != 0;
                }
                events.erase(item);
                return Read::success(event);
            }
        }
        return Read::success(std::nullopt);
    }
    void close(int source) override
    {
        opened.remove(source);
        grabbed.remove(source);
        closed.append(source);
        closedAt = now;
    }
    qint64 elapsedMs() const override { return now; }
    qint64 eventTimeUs() const override { return clockFailure ? -1 : 1000000 + now * 1000; }
    bool cancelled() const override { return now >= cancelAt; }
    void wait(int ms) override { now += ms; }
    bool publish(const QJsonObject &frame) override
    {
        frames.append(frame);
        const auto type = frame.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("ready")) {
            ready = true;
            readyHadAllGrabs = grabbed.size() == 3;
            if (onReady) {
                onReady();
            }
        }
        return type != failPublish;
    }

    static Result<void> failure()
    {
        return Result<void>::failure(ErrorCode::Io, QStringLiteral("Synthetic failure."));
    }
    QString finalType() const { return frames.last().value(QStringLiteral("type")).toString(); }
    int run() { return observe(pad(), QStringLiteral("button-01"), 2000, *this); }
    void tap()
    {
        events.append({0, 100, {EV_KEY, KEY_A, 1}});
        events.append({0, 200, {EV_KEY, KEY_A, 0}});
    }

    qint64 now = 0;
    qint64 closedAt = -1;
    qint64 cancelAt = std::numeric_limits<qint64>::max();
    qint64 topologyChange = std::numeric_limits<qint64>::max();
    qint64 readFailureAt = std::numeric_limits<qint64>::max();
    qint64 neutralFaultAt = std::numeric_limits<qint64>::max();
    qint64 releaseAt = std::numeric_limits<qint64>::max();
    int failOpen = -1;
    int failGrab = -1;
    int failValidation = -1;
    int heldSource = -1;
    int validations = 0;
    bool ready = false;
    bool readyHadAllGrabs = false;
    bool flood = false;
    bool clockFailure = false;
    QString failPublish;
    QSet<int> opened;
    QSet<int> grabbed;
    QList<int> closed;
    QList<QJsonObject> frames;
    QList<Scheduled> events;
    std::array<bool, 3> held{};
    std::function<void(int)> afterGrab;
    std::function<void()> onReady;
};

class CaptureTest : public QObject
{
    Q_OBJECT
  private slots:
    void recordsSourcesAndWheelEventsWithoutCombiningThem()
    {
        FakeIo io;
        io.tap();
        io.events.append({2, 300, {EV_REL, REL_WHEEL_HI_RES, 120}});
        io.events.append({2, 300, {EV_REL, REL_WHEEL, 1}});
        io.events.append({2, 300, {EV_SYN, SYN_REPORT, 0}});
        QCOMPARE(io.run(), 0);
        QVERIFY(io.readyHadAllGrabs);
        QCOMPARE(io.finalType(), QStringLiteral("complete"));
        QCOMPARE(io.frames.size(), 7);
        QCOMPARE(io.frames[3].value(QStringLiteral("interface")).toInt(), 2);
        QCOMPARE(io.frames[3].value(QStringLiteral("code")).toInt(), REL_WHEEL_HI_RES);
        QCOMPARE(io.frames[4].value(QStringLiteral("code")).toInt(), REL_WHEEL);
        QVERIFY(io.opened.isEmpty());
        QVERIFY(io.grabbed.isEmpty());
        QCOMPARE(io.closedAt, 2000);
    }

    void rollsBackEveryPartialAcquisition_data()
    {
        QTest::addColumn<int>("source");
        QTest::addColumn<bool>("opening");
        for (int source = 0; source < 3; ++source) {
            QTest::newRow(qPrintable(QStringLiteral("open-%1").arg(source))) << source << true;
            QTest::newRow(qPrintable(QStringLiteral("grab-%1").arg(source))) << source << false;
        }
    }
    void rollsBackEveryPartialAcquisition()
    {
        QFETCH(int, source);
        QFETCH(bool, opening);
        FakeIo io;
        if (opening) {
            io.failOpen = source;
        } else {
            io.failGrab = source;
        }
        QCOMPARE(io.run(), 1);
        QVERIFY(!io.ready);
        QVERIFY(io.opened.isEmpty());
        QVERIFY(io.grabbed.isEmpty());
        QCOMPARE(io.closed.size(), opening ? source : 3);
    }

    void rejectsTopologyChanges_data()
    {
        QTest::addColumn<int>("when");
        QTest::newRow("before-grab") << 1;
        QTest::newRow("after-grab") << 2;
        QTest::newRow("during-sample") << 3;
    }
    void rejectsTopologyChanges()
    {
        QFETCH(int, when);
        FakeIo io;
        io.failValidation = when;
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.ready, when == 3);
        QVERIFY(io.grabbed.isEmpty());
        QCOMPARE(io.finalType(), QStringLiteral("error"));
    }

    void rejectsHeldControlsBeforeReady()
    {
        FakeIo io;
        io.heldSource = 1;
        QCOMPARE(io.run(), 1);
        QVERIFY(!io.ready);
        QCOMPARE(io.now, 0);
        QVERIFY(io.grabbed.isEmpty());
    }

    void rejectsInputDuringAcquisitionAndDrainsIt()
    {
        FakeIo io;
        io.afterGrab = [&](int source) {
            if (source == 2) {
                io.heldSource = 0;
                io.releaseAt = 100;
            }
        };
        QCOMPARE(io.run(), 1);
        QVERIFY(!io.ready);
        QCOMPARE(io.closedAt, 100);
    }

    void rejectsQueuedPreReadyInput()
    {
        FakeIo io;
        io.events.append({0, 0, {EV_REL, REL_WHEEL, 1}});
        QCOMPARE(io.run(), 1);
        QVERIFY(!io.ready);
    }

    void rejectsDelayedPreReadyInput()
    {
        FakeIo io;
        io.onReady = [&] { io.events.append({0, 0, {EV_KEY, KEY_A, 1, 999999}}); };
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.finalType(), QStringLiteral("error"));
        QVERIFY(io.grabbed.isEmpty());
    }

    void cancellationRetainsGrabsUntilRelease()
    {
        FakeIo io;
        io.tap();
        io.cancelAt = 150;
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.finalType(), QStringLiteral("cancelled"));
        QCOMPARE(io.closedAt, 200);
        QVERIFY(io.grabbed.isEmpty());
    }

    void failedOutputDrainsHeldControls()
    {
        FakeIo io;
        io.tap();
        io.failPublish = QStringLiteral("event");
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.closedAt, 200);
        QVERIFY(io.grabbed.isEmpty());
    }

    void failedReadyOutputReleasesImmediately()
    {
        FakeIo io;
        io.failPublish = QStringLiteral("ready");
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.closedAt, 0);
        QVERIFY(io.grabbed.isEmpty());
    }

    void faultAfterReadyInvalidatesSample()
    {
        FakeIo io;
        io.tap();
        io.readFailureAt = 300;
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.finalType(), QStringLiteral("error"));
        QVERIFY(io.grabbed.isEmpty());
    }

    void stuckControlHitsDrainDeadline()
    {
        FakeIo io;
        io.events.append({0, 100, {EV_KEY, KEY_A, 1}});
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.closedAt, 4000);
        QVERIFY(io.grabbed.isEmpty());
    }

    void failedNeutralStateHitsDrainDeadline()
    {
        FakeIo io;
        io.tap();
        io.neutralFaultAt = 1000;
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.closedAt, 4000);
        QVERIFY(io.grabbed.isEmpty());
    }

    void lateReleaseCannotMasqueradeAsCompleteSample()
    {
        FakeIo io;
        io.events.append({0, 100, {EV_KEY, KEY_A, 1}});
        io.events.append({0, 2010, {EV_KEY, KEY_A, 0}});
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.closedAt, 2010);
        QCOMPARE(io.finalType(), QStringLiteral("error"));
    }

    void emptySampleNeedsRetry()
    {
        FakeIo io;
        QCOMPARE(io.run(), 1);
        QCOMPARE(io.finalType(), QStringLiteral("error"));
        QCOMPARE(io.closedAt, 2000);
    }

    void boundsFlood()
    {
        FakeIo io;
        io.flood = true;
        QCOMPARE(io.run(), 1);
        QVERIFY(io.now < 2000);
        QVERIFY(io.grabbed.isEmpty());
    }

    void invalidRequestNeverOpensDevices()
    {
        FakeIo io;
        QCOMPARE(observe(pad(), QStringLiteral("trial"), 20000, io), 1);
        QVERIFY(io.closed.isEmpty());
        QVERIFY(!io.ready);
    }

    void clockFailureNeverReportsReady()
    {
        FakeIo io;
        io.clockFailure = true;
        QCOMPARE(io.run(), 1);
        QVERIFY(!io.ready);
        QVERIFY(io.grabbed.isEmpty());
    }

    void watchdogReturnsWorkerStatus()
    {
        QCOMPARE(supervise([] { return 7; }, 1000), 7);
    }

    void watchdogKillsStoppedWorker()
    {
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(supervise(
                     [] {
                         raise(SIGSTOP);
                         return 0;
                     },
                     100),
                 1);
        QVERIFY(clock.elapsed() < 2000);
    }

    void parentDeathClosesWorkerDescriptors()
    {
        std::array<int, 2> pipe{};
        QVERIFY(pipe2(pipe.data(), O_CLOEXEC | O_NONBLOCK) == 0);
        const pid_t supervisor = fork();
        QVERIFY(supervisor >= 0);
        if (supervisor == 0) {
            close(pipe[0]);
            _exit(supervise(
                [&] {
                    const char ready = 'R';
                    if (write(pipe[1], &ready, 1) != 1) {
                        return 1;
                    }
                    while (true) {
                        pause();
                    }
                    return 0;
                },
                5000));
        }
        close(pipe[1]);
        pollfd input{pipe[0], POLLIN, 0};
        const int available = poll(&input, 1, 2000);
        char ready = 0;
        const auto received = read(pipe[0], &ready, 1);
        kill(supervisor, SIGKILL);
        int status = 0;
        waitpid(supervisor, &status, 0);
        input.revents = 0;
        const int ended = poll(&input, 1, 2000);
        const auto eof = read(pipe[0], &ready, 1);
        close(pipe[0]);
        QCOMPARE(available, 1);
        QCOMPARE(received, 1);
        QCOMPARE(ended, 1);
        QCOMPARE(eof, 0);
    }

    void cliRejectsInvalidOrMixedModes_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("mixed-demo") << QStringList{"--capture-pad", "--demo", "--label", "key01"};
        QTest::newRow("missing-label") << QStringList{"--capture-pad"};
        QTest::newRow("invalid-label") << QStringList{"--capture-pad", "--label", "bad label"};
        QTest::newRow("flag-shaped-label")
            << QStringList{"--capture-pad", "--label", "--capture-pad-worker"};
        QTest::newRow("too-long") << QStringList{"--capture-pad", "--label", "key01", "--seconds",
                                                 "60"};
        QTest::newRow("too-short")
            << QStringList{"--capture-pad", "--label", "key01", "--seconds", "0"};
        QTest::newRow("demo-with-capture-option") << QStringList{"--demo", "--seconds", "8"};
        QTest::newRow("mixed-socket")
            << QStringList{"--capture-pad", "--label", "key01", "--socket", "/tmp/no-socket"};
    }

    void cliRejectsInvalidOrMixedModes()
    {
        QFETCH(QStringList, arguments);
        QProcess process;
        process.start(QCoreApplication::applicationDirPath() + QStringLiteral("/xkeysd"),
                      arguments);
        QVERIFY(process.waitForFinished(3000));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 2);
        QVERIFY(process.readAllStandardOutput().isEmpty());
    }
};
} // namespace

QTEST_GUILESS_MAIN(CaptureTest)
#include "pad_capture_test.moc"
