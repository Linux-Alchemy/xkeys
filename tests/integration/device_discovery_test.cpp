#include "core/device_spec.h"
#include "core/profile_store.h"
#include "ipc/endpoint.h"
#include "ipc/protocol.h"
#include "linux/device_discovery.h"
#include "service/session.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <linux/input-event-codes.h>
#include <linux/input.h>
#include <memory>

namespace
{

using namespace xkeys;
using namespace xkeys::ipc;
using namespace xkeys::pad;

QSet<int> typingKeys() { return {KEY_Q, KEY_W, KEY_E, KEY_A, KEY_S, KEY_D, KEY_Z, KEY_ENTER}; }

QList<RawInputNode> makeTartarusNodes(const QString &usbParent, int startEvent, bool r0 = true,
                                      bool r1 = true, bool r2 = true)
{
    const QString physBase = QStringLiteral("usb-0000:0e:00.0-%1").arg(usbParent.section(u'/', -1));
    RawInputNode if0;
    if0.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent);
    if0.name = QStringLiteral("Razer Razer Tartarus V2");
    if0.busType = BUS_USB;
    if0.vendor = 0x1532;
    if0.product = 0x022b;
    if0.phys = physBase + QStringLiteral("/input0");
    if0.usbParent = usbParent;
    if0.syspath = usbParent + QStringLiteral("/if0/input/input1/event%1").arg(startEvent);
    if0.evBits = {EV_SYN, EV_KEY, EV_MSC, EV_LED, EV_REP};
    if0.keyBits = typingKeys();
    if0.readable = r0;
    if0.interfaceNumber = 0;
    if0.interfaceClass = 3;
    if0.interfaceSubclass = 1;
    if0.interfaceProtocol = 1;

    RawInputNode if1;
    if1.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent + 1);
    if1.name = QStringLiteral("Razer Razer Tartarus V2");
    if1.busType = BUS_USB;
    if1.vendor = 0x1532;
    if1.product = 0x022b;
    if1.phys = physBase + QStringLiteral("/input1");
    if1.usbParent = usbParent;
    if1.syspath = usbParent + QStringLiteral("/if1/input/input2/event%1").arg(startEvent + 1);
    if1.evBits = {EV_SYN, EV_KEY, EV_REL, EV_ABS, EV_MSC};
    if1.keyBits = typingKeys();
    if1.relBits = {REL_HWHEEL, REL_HWHEEL_HI_RES};
    if1.readable = r1;
    if1.interfaceNumber = 1;
    if1.interfaceClass = 3;
    if1.interfaceSubclass = 0;
    if1.interfaceProtocol = 1;

    RawInputNode if2;
    if2.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent + 2);
    if2.name = QStringLiteral("Razer Razer Tartarus V2");
    if2.busType = BUS_USB;
    if2.vendor = 0x1532;
    if2.product = 0x022b;
    if2.phys = physBase + QStringLiteral("/input2");
    if2.usbParent = usbParent;
    if2.syspath = usbParent + QStringLiteral("/if2/input/input3/event%1").arg(startEvent + 2);
    if2.evBits = {EV_SYN, EV_KEY, EV_REL, EV_MSC};
    if2.keyBits = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};
    if2.relBits = {REL_X, REL_Y, REL_WHEEL, REL_WHEEL_HI_RES};
    if2.readable = r2;
    if2.interfaceNumber = 2;
    if2.interfaceClass = 3;
    if2.interfaceSubclass = 0;
    if2.interfaceProtocol = 2;

    return {if0, if1, if2};
}

QList<RawInputNode> makeBasiliskNodes(const QString &usbParent, int startEvent,
                                      bool readable = true)
{
    const QString physBase = QStringLiteral("usb-0000:0e:00.0-%1").arg(usbParent.section(u'/', -1));
    RawInputNode if0;
    if0.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent);
    if0.name = QStringLiteral("Razer Razer Basilisk V2");
    if0.busType = BUS_USB;
    if0.vendor = 0x1532;
    if0.product = 0x0085;
    if0.phys = physBase + QStringLiteral("/input0");
    if0.usbParent = usbParent;
    if0.syspath = usbParent + QStringLiteral("/if0/input/input10/event%1").arg(startEvent);
    if0.evBits = {EV_SYN, EV_KEY, EV_REL, EV_MSC};
    if0.keyBits = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};
    if0.relBits = {REL_X, REL_Y, REL_WHEEL, REL_HWHEEL};
    if0.readable = readable;
    if0.interfaceNumber = 0;
    if0.interfaceClass = 3;
    if0.interfaceSubclass = 1;
    if0.interfaceProtocol = 2;

    RawInputNode if1 = if0;
    if1.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent + 1);
    if1.phys = physBase + QStringLiteral("/input1");
    if1.syspath = usbParent + QStringLiteral("/if1/input/input11/event%1").arg(startEvent + 1);
    if1.keyBits = typingKeys();
    if1.relBits = {REL_HWHEEL};
    if1.interfaceNumber = 1;
    if1.interfaceSubclass = 0;
    if1.interfaceProtocol = 1;

    RawInputNode if2 = if1;
    if2.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent + 2);
    if2.phys = physBase + QStringLiteral("/input2");
    if2.syspath = usbParent + QStringLiteral("/if2/input/input12/event%1").arg(startEvent + 2);
    if2.evBits = {EV_SYN, EV_KEY, EV_MSC};
    if2.relBits = {};
    if2.interfaceNumber = 2;
    if2.interfaceSubclass = 1;
    if2.interfaceProtocol = 1;

    return {if0, if1, if2};
}

QList<RawInputNode> makeKeychronWiredNodes()
{
    const QString usbParent = QStringLiteral("/sys/devices/pci0000:00/0000:11:00.3/usb1/1-1");
    RawInputNode kbd;
    kbd.eventPath = QStringLiteral("/dev/input/event2");
    kbd.name = QStringLiteral("Keychron Keychron Q1 Max");
    kbd.busType = BUS_USB;
    kbd.vendor = 0x3434;
    kbd.product = 0x0810;
    kbd.phys = QStringLiteral("usb-0000:11:00.3-1/input0");
    kbd.usbParent = usbParent;
    kbd.syspath = usbParent + QStringLiteral("/1-1:1.0/input/input2/event2");
    kbd.evBits = {EV_SYN, EV_KEY, EV_MSC};
    kbd.keyBits = typingKeys();
    kbd.readable = true;
    kbd.interfaceNumber = 0;
    kbd.interfaceClass = 3;
    kbd.interfaceSubclass = 1;
    kbd.interfaceProtocol = 1;

    RawInputNode mouse = kbd;
    mouse.eventPath = QStringLiteral("/dev/input/event3");
    mouse.name = QStringLiteral("Keychron Keychron Q1 Max Mouse");
    mouse.phys = QStringLiteral("usb-0000:11:00.3-1/input2");
    mouse.syspath = usbParent + QStringLiteral("/1-1:1.2/input/input3/event3");
    mouse.evBits = {EV_SYN, EV_KEY, EV_REL, EV_MSC};
    mouse.keyBits = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
    mouse.relBits = {REL_X, REL_Y, REL_WHEEL};
    mouse.interfaceNumber = 2;
    mouse.interfaceSubclass = 0;
    mouse.interfaceProtocol = 0;

    RawInputNode consumer = mouse;
    consumer.eventPath = QStringLiteral("/dev/input/event5");
    consumer.name = QStringLiteral("Keychron Keychron Q1 Max Consumer Control");
    consumer.syspath = usbParent + QStringLiteral("/1-1:1.2/input/input5/event5");
    consumer.keyBits = {KEY_MUTE, KEY_VOLUMEUP, KEY_VOLUMEDOWN};
    consumer.relBits = {};

    return {kbd, mouse, consumer};
}

QList<RawInputNode> makeKeychronLinkNodes()
{
    const QString usbParent = QStringLiteral("/sys/devices/pci0000:00/0000:0e:00.0/usb6/6-5");
    RawInputNode n0;
    n0.eventPath = QStringLiteral("/dev/input/event7");
    n0.name = QStringLiteral("Keychron  Keychron Link");
    n0.busType = BUS_USB;
    n0.vendor = 0x3434;
    n0.product = 0xd030;
    n0.phys = QStringLiteral("usb-0000:0e:00.0-5/input0");
    n0.usbParent = usbParent;
    n0.syspath = usbParent + QStringLiteral("/6-5:1.0/input/input7/event7");
    n0.evBits = {EV_SYN, EV_KEY, EV_REL, EV_MSC};
    n0.keyBits = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
    n0.relBits = {REL_X, REL_Y, REL_WHEEL};
    n0.readable = true;
    n0.interfaceNumber = 0;
    n0.interfaceClass = 3;
    n0.interfaceSubclass = 1;
    n0.interfaceProtocol = 2;

    RawInputNode n1 = n0;
    n1.eventPath = QStringLiteral("/dev/input/event8");
    n1.phys = QStringLiteral("usb-0000:0e:00.0-5/input1");
    n1.syspath = usbParent + QStringLiteral("/6-5:1.1/input/input8/event8");
    n1.evBits = {EV_SYN, EV_ABS};
    n1.keyBits = {};
    n1.relBits = {};
    n1.absBits = {ABS_MISC};
    n1.interfaceNumber = 1;

    RawInputNode n2 = n0;
    n2.eventPath = QStringLiteral("/dev/input/event9");
    n2.phys = QStringLiteral("usb-0000:0e:00.0-5/input1");
    n2.syspath = usbParent + QStringLiteral("/6-5:1.1/input/input9/event9");
    n2.evBits = {EV_SYN, EV_KEY, EV_ABS, EV_MSC};
    n2.keyBits = {BTN_TRIGGER, BTN_THUMB};
    n2.relBits = {};
    n2.absBits = {ABS_X, ABS_Y, ABS_Z};
    n2.interfaceNumber = 1;

    RawInputNode n3 = n0;
    n3.eventPath = QStringLiteral("/dev/input/event10");
    n3.name = QStringLiteral("Keychron  Keychron Link  Keyboard");
    n3.phys = QStringLiteral("usb-0000:0e:00.0-5/input2");
    n3.syspath = usbParent + QStringLiteral("/6-5:1.2/input/input10/event10");
    n3.evBits = {EV_SYN, EV_KEY, EV_REL, EV_ABS, EV_MSC};
    n3.keyBits = typingKeys();
    n3.relBits = {REL_HWHEEL};
    n3.interfaceNumber = 2;
    n3.interfaceProtocol = 1;

    return {n0, n1, n2, n3};
}

QList<RawInputNode> makeBlueMicNodes()
{
    const QString usbParent = QStringLiteral("/sys/devices/pci0000:00/0000:12:00.0/usb5/5-1/5-1.1");
    RawInputNode consumer;
    consumer.eventPath = QStringLiteral("/dev/input/event11");
    consumer.name = QStringLiteral("Generic Blue Microphones Consumer Control");
    consumer.busType = BUS_USB;
    consumer.vendor = 0x046d;
    consumer.product = 0x0ab7;
    consumer.phys = QStringLiteral("usb-0000:12:00.0-1.1/input3");
    consumer.uniq = QStringLiteral("2242BAH00KY8");
    consumer.usbParent = usbParent;
    consumer.syspath = usbParent + QStringLiteral("/5-1.1:1.3/input/input11/event11");
    consumer.evBits = {EV_SYN, EV_KEY, EV_REL, EV_ABS, EV_MSC};
    consumer.keyBits = {KEY_MUTE, KEY_VOLUMEDOWN, KEY_VOLUMEUP};
    consumer.absBits = {ABS_VOLUME};
    consumer.readable = true;

    RawInputNode mute = consumer;
    mute.eventPath = QStringLiteral("/dev/input/event12");
    mute.name = QStringLiteral("Generic Blue Microphones");
    mute.syspath = usbParent + QStringLiteral("/5-1.1:1.3/input/input12/event12");
    mute.evBits = {EV_SYN, EV_KEY, EV_MSC};
    mute.keyBits = {KEY_MICMUTE};
    mute.absBits = {};

    return {consumer, mute};
}

QList<RawInputNode> makeBlackSharkNodes()
{
    const QString usbParent = QStringLiteral("/sys/devices/pci0000:00/0000:12:00.0/usb5/5-1/5-1.4");
    RawInputNode base;
    base.busType = BUS_USB;
    base.vendor = 0x1532;
    base.product = 0x101b;
    base.phys = QStringLiteral("usb-0000:12:00.0-1.4/input5");
    base.uniq = QStringLiteral("0000000000000000");
    base.usbParent = usbParent;
    base.readable = false;

    RawInputNode n0 = base;
    n0.eventPath = QStringLiteral("/dev/input/event17");
    n0.name = QStringLiteral("Razer Inc BlackShark V3 Pro PS Consumer Control");
    n0.syspath = usbParent + QStringLiteral("/5-1.4:1.5/input/input17/event17");
    n0.evBits = {EV_SYN, EV_KEY, EV_MSC};
    n0.keyBits = {KEY_MUTE, KEY_VOLUMEDOWN, KEY_VOLUMEUP, KEY_PLAYPAUSE};

    RawInputNode n1 = base;
    n1.eventPath = QStringLiteral("/dev/input/event18");
    n1.name = QStringLiteral("Razer Inc BlackShark V3 Pro PS");
    n1.syspath = usbParent + QStringLiteral("/5-1.4:1.5/input/input18/event18");
    n1.evBits = {EV_SYN, EV_ABS};
    n1.absBits = {ABS_MISC};

    RawInputNode n2 = base;
    n2.eventPath = QStringLiteral("/dev/input/event19");
    n2.name = QStringLiteral("Razer Inc BlackShark V3 Pro PS");
    n2.syspath = usbParent + QStringLiteral("/5-1.4:1.5/input/input19/event19");
    n2.evBits = {EV_SYN, EV_KEY, EV_MSC};
    n2.keyBits = {KEY_MICMUTE, BTN_MISC};

    RawInputNode n3 = n1;
    n3.eventPath = QStringLiteral("/dev/input/event20");
    n3.syspath = usbParent + QStringLiteral("/5-1.4:1.5/input/input20/event20");

    return {n0, n1, n2, n3};
}

QList<RawInputNode> makeBoseBluetoothNodes(const QString &uniqMac, int startEvent)
{
    RawInputNode avrcp;
    avrcp.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent);
    avrcp.name = QStringLiteral("Bose QuietComfort Earbuds (AVRCP)");
    avrcp.busType = BUS_BLUETOOTH;
    avrcp.vendor = 0x0094;
    avrcp.product = 0x0004;
    avrcp.phys = QStringLiteral("bc:c7:46:98:f7:cf");
    avrcp.uniq = QString{};
    avrcp.syspath = QStringLiteral("/sys/devices/virtual/input/input46/event%1").arg(startEvent);
    avrcp.evBits = {EV_SYN, EV_KEY};
    avrcp.keyBits = {KEY_PLAYCD, KEY_PAUSECD, KEY_NEXTSONG, KEY_PREVIOUSSONG};
    avrcp.readable = false;
    avrcp.isVirtual = false;

    RawInputNode uhid;
    uhid.eventPath = QStringLiteral("/dev/input/event%1").arg(startEvent + 1);
    uhid.name = QStringLiteral("Bose QuietComfort Earbuds");
    uhid.busType = BUS_BLUETOOTH;
    uhid.vendor = 0x0094;
    uhid.product = 0x0004;
    uhid.phys = QStringLiteral("bc:c7:46:98:f7:cf");
    uhid.uniq = uniqMac;
    uhid.syspath = QStringLiteral("/sys/devices/virtual/misc/uhid/0005:0094:0004/input/input47/"
                                  "event%1")
                       .arg(startEvent + 1);
    uhid.evBits = {EV_SYN, EV_KEY, EV_MSC};
    uhid.keyBits = {KEY_VOLUMEDOWN, KEY_VOLUMEUP};
    uhid.readable = false;
    uhid.isVirtual = false;

    return {avrcp, uhid};
}

class FakeDevicePort final : public pad::DevicePort
{
  public:
    explicit FakeDevicePort(QObject *parent = nullptr) : pad::DevicePort(parent) {}

    Result<void> acquire() override
    {
        m_acquired = true;
        return Result<void>::success();
    }
    Result<bool> verifyAndCheckNeutral() override { return Result<bool>::success(true); }
    Result<void> drainPending() override { return Result<void>::success(); }
    void release() override { m_acquired = false; }
    bool isAcquired() const override { return m_acquired; }

  private:
    bool m_acquired = false;
};

class FakeDeviceDiscovery final : public pad::DeviceDiscovery
{
  public:
    explicit FakeDeviceDiscovery(QObject *parent = nullptr) : pad::DeviceDiscovery(parent) {}

    Result<QList<DiscoveredDevice>> list() const override
    {
        if (error) {
            return Result<QList<DiscoveredDevice>>::failure(error->code, error->message);
        }
        return Result<QList<DiscoveredDevice>>::success(devices);
    }

    void triggerChanged() { emit devicesChanged(); }

    QList<DiscoveredDevice> devices;
    std::optional<Error> error;
};

bool writeFrame(QLocalSocket &socket, const QJsonObject &object)
{
    if (!sendFrame(socket, object)) {
        return false;
    }
    socket.flush();
    return true;
}

QJsonObject readOneObject(QLocalSocket &socket, int timeout = 2000)
{
    QElapsedTimer clock;
    clock.start();
    QJsonObject object;
    while (clock.elapsed() < timeout) {
        const Frame state = readFrame(socket, object);
        if (state == Frame::Object) {
            return object;
        }
        if (state == Frame::Invalid) {
            return {};
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        socket.waitForReadyRead(20);
    }
    return {};
}

QJsonObject sendRequest(QLocalSocket &socket, Operation op, const QJsonObject &args = {})
{
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const Request request{id, op, args};
    if (!writeFrame(socket, makeRequest(request))) {
        return {};
    }
    return readOneObject(socket);
}

const DiscoveredDevice *findByVidPid(const QList<DiscoveredDevice> &list, quint16 vendor,
                                     quint16 product)
{
    for (const auto &dev : list) {
        if (dev.vendor == vendor && dev.product == product) {
            return &dev;
        }
    }
    return nullptr;
}

} // namespace

class DeviceDiscoveryTest final : public QObject
{
    Q_OBJECT

  private slots:
    void groupsMultiInterfaceUsbHardware()
    {
        QList<RawInputNode> nodes;
        nodes.append(
            makeTartarusNodes(QStringLiteral("/sys/devices/pci0000:00/usb6/6-3/6-3.1"), 22));
        nodes.append(
            makeBasiliskNodes(QStringLiteral("/sys/devices/pci0000:00/usb6/6-3/6-3.4"), 13));
        nodes.append(makeKeychronWiredNodes());
        nodes.append(makeKeychronLinkNodes());
        nodes.append(makeBlueMicNodes());
        nodes.append(makeBlackSharkNodes());

        const auto devices = classifyAndGroupDevices(nodes);
        QCOMPARE(devices.size(), 6);

        const auto *tartarus = findByVidPid(devices, 0x1532, 0x022b);
        QVERIFY(tartarus != nullptr);
        QCOMPARE(tartarus->name, QStringLiteral("Razer Tartarus V2"));
        QCOMPARE(tartarus->specId, QStringLiteral("razer-tartarus-v2"));
        QCOMPARE(tartarus->transport, DeviceTransport::Usb);
        QCOMPARE(tartarus->deviceClass, DeviceClass::Keypad);
        QCOMPARE(tartarus->access, AccessState::Ready);
        QCOMPARE(tartarus->interfaceCount, 3);

        const auto *basilisk = findByVidPid(devices, 0x1532, 0x0085);
        QVERIFY(basilisk != nullptr);
        QCOMPARE(basilisk->name, QStringLiteral("Razer Basilisk V2"));
        QVERIFY(basilisk->specId.isEmpty());
        QCOMPARE(basilisk->transport, DeviceTransport::Usb);
        QCOMPARE(basilisk->deviceClass, DeviceClass::Mouse);
        QCOMPARE(basilisk->access, AccessState::Ready);
        QCOMPARE(basilisk->interfaceCount, 3);

        const auto *q1Wired = findByVidPid(devices, 0x3434, 0x0810);
        QVERIFY(q1Wired != nullptr);
        QCOMPARE(q1Wired->name, QStringLiteral("Keychron Q1 Max"));
        QCOMPARE(q1Wired->transport, DeviceTransport::Usb);
        QCOMPARE(q1Wired->deviceClass, DeviceClass::Keyboard);
        QCOMPARE(q1Wired->access, AccessState::Ready);
        QCOMPARE(q1Wired->interfaceCount, 3);

        const auto *link = findByVidPid(devices, 0x3434, 0xd030);
        QVERIFY(link != nullptr);
        QCOMPARE(link->name, QStringLiteral("Keychron Link"));
        QCOMPARE(link->transport, DeviceTransport::WirelessReceiver);
        QCOMPARE(link->deviceClass, DeviceClass::Keyboard);
        QCOMPARE(link->access, AccessState::Ready);
        QCOMPARE(link->interfaceCount, 4);

        const auto *blueMic = findByVidPid(devices, 0x046d, 0x0ab7);
        QVERIFY(blueMic != nullptr);
        QCOMPARE(blueMic->name, QStringLiteral("Generic Blue Microphones"));
        QCOMPARE(blueMic->transport, DeviceTransport::Usb);
        QCOMPARE(blueMic->deviceClass, DeviceClass::Media);
        QCOMPARE(blueMic->access, AccessState::Ready);
        QCOMPARE(blueMic->interfaceCount, 2);

        const auto *blackShark = findByVidPid(devices, 0x1532, 0x101b);
        QVERIFY(blackShark != nullptr);
        QCOMPARE(blackShark->name, QStringLiteral("Razer Inc BlackShark V3 Pro PS"));
        QCOMPARE(blackShark->transport, DeviceTransport::Usb);
        QCOMPARE(blackShark->deviceClass, DeviceClass::Media);
        QCOMPARE(blackShark->access, AccessState::NoAccess);
        QCOMPARE(blackShark->interfaceCount, 4);
    }

    void groupsBluetoothAvrcpSiblingAndKeepsDistinctMacsSeparate()
    {
        // Single Bose pair: AVRCP (uniq='') + UHID (uniq='e4:58:bc:4b:4e:28') collapse into 1.
        const auto singlePair = makeBoseBluetoothNodes(QStringLiteral("e4:58:bc:4b:4e:28"), 262);
        const auto singleResult = classifyAndGroupDevices(singlePair);
        QCOMPARE(singleResult.size(), 1);
        QCOMPARE(singleResult.first().name, QStringLiteral("Bose QuietComfort Earbuds"));
        QCOMPARE(singleResult.first().transport, DeviceTransport::Bluetooth);
        QCOMPARE(singleResult.first().deviceClass, DeviceClass::Media);
        QCOMPARE(singleResult.first().access, AccessState::NoAccess);
        QCOMPARE(singleResult.first().interfaceCount, 2);

        // Two distinct Bluetooth devices of identical model with different uniq MACs stay separate.
        RawInputNode boseA = singlePair.at(1);
        boseA.eventPath = QStringLiteral("/dev/input/event263");
        boseA.uniq = QStringLiteral("aa:bb:cc:dd:ee:01");

        RawInputNode boseB = singlePair.at(1);
        boseB.eventPath = QStringLiteral("/dev/input/event264");
        boseB.uniq = QStringLiteral("aa:bb:cc:dd:ee:02");

        const auto distinctResult = classifyAndGroupDevices({boseB, boseA});
        QCOMPARE(distinctResult.size(), 2);
        QVERIFY(distinctResult.at(0).id != distinctResult.at(1).id);
        QCOMPARE(distinctResult.at(0).name, QStringLiteral("Bose QuietComfort Earbuds"));
        QCOMPARE(distinctResult.at(1).name, QStringLiteral("Bose QuietComfort Earbuds (2)"));
    }

    void preservesIdsAcrossEventAndInputRenumberingAndSeparatesSharedReceiverAndUnmatchedBt()
    {
        // 1. Renumbering eventN and inputN across USB, Bluetooth, and empty-phys non-USB nodes
        //    must produce identical DiscoveredDevice::id values.
        auto makeFixtureSet = [](int offset) {
            QList<RawInputNode> list;
            auto tartarus = makeTartarusNodes(QStringLiteral("/sys/devices/pci0000:00/usb6/6-3.1"),
                                              10 + offset);
            for (int i = 0; i < tartarus.size(); ++i) {
                tartarus[i].syspath =
                    QStringLiteral("/sys/devices/pci0000:00/usb6/6-3.1/if%1/input/input%2/event%3")
                        .arg(i)
                        .arg(100 + offset + i)
                        .arg(10 + offset + i);
            }
            list.append(tartarus);

            auto bose = makeBoseBluetoothNodes(QStringLiteral("e4:58:bc:4b:4e:28"), 200 + offset);
            bose[0].syspath = QStringLiteral("/sys/devices/virtual/input/input%1/event%2")
                                  .arg(50 + offset)
                                  .arg(200 + offset);
            bose[1].syspath = QStringLiteral("/sys/devices/virtual/misc/uhid/0005:0094:0004/input/"
                                             "input%1/event%2")
                                  .arg(51 + offset)
                                  .arg(201 + offset);
            list.append(bose);

            // Empty-phys non-USB I2C touchpad falling back to stripped syspath parent.
            RawInputNode i2c;
            i2c.eventPath = QStringLiteral("/dev/input/event%1").arg(30 + offset);
            i2c.name = QStringLiteral("Synaptics Touchpad");
            i2c.busType = BUS_I2C;
            i2c.vendor = 0x06cb;
            i2c.product = 0x7e7e;
            i2c.phys = QString{};
            i2c.uniq = QString{};
            i2c.syspath = QStringLiteral("/sys/devices/platform/i2c-SYN0001/input/input%1/event%2")
                              .arg(70 + offset)
                              .arg(30 + offset);
            i2c.evBits = {EV_SYN, EV_KEY, EV_ABS};
            i2c.keyBits = {BTN_LEFT, BTN_TOOL_FINGER};
            i2c.absBits = {ABS_X, ABS_Y, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};
            i2c.readable = true;
            list.append(i2c);
            return list;
        };

        const auto runA = classifyAndGroupDevices(makeFixtureSet(0));
        const auto runB = classifyAndGroupDevices(makeFixtureSet(87));
        QCOMPARE(runA.size(), 3);
        QCOMPARE(runA, runB);

        // 2. Two unmatched empty-uniq Bluetooth AVRCP devices on the same adapter (same VID:PID)
        //    must get distinct IDs and pass IPC round-trip validation cleanly.
        RawInputNode bt1;
        bt1.eventPath = QStringLiteral("/dev/input/event80");
        bt1.name = QStringLiteral("Bose Earbuds (AVRCP)");
        bt1.busType = BUS_BLUETOOTH;
        bt1.vendor = 0x0000;
        bt1.product = 0x0000;
        bt1.phys = QStringLiteral("bc:c7:46:98:f7:cf");
        bt1.syspath = QStringLiteral("/sys/devices/virtual/input/input80/event80");
        bt1.evBits = {EV_SYN, EV_KEY};
        bt1.keyBits = {KEY_PLAYCD, KEY_PAUSECD};

        RawInputNode bt2 = bt1;
        bt2.eventPath = QStringLiteral("/dev/input/event81");
        bt2.name = QStringLiteral("Sony WH-1000XM5 (AVRCP)");
        bt2.syspath = QStringLiteral("/sys/devices/virtual/input/input81/event81");

        const auto btPair = classifyAndGroupDevices({bt1, bt2});
        QCOMPARE(btPair.size(), 2);
        QVERIFY(btPair.at(0).id != btPair.at(1).id);
        const auto btRoundTrip = discoveredDevicesFromJson(discoveredDevicesToJson(btPair));
        QVERIFY(btRoundTrip.has_value());
        QCOMPARE(*btRoundTrip, btPair);

        // 3. Two wireless peripherals paired to one shared USB receiver (same usbParent, distinct
        //    uniq) must remain distinct devices.
        const QString receiverParent = QStringLiteral("/sys/devices/pci0000:00/usb3/3-2");
        RawInputNode mxKeys;
        mxKeys.eventPath = QStringLiteral("/dev/input/event90");
        mxKeys.name = QStringLiteral("Logitech Unifying Receiver Keyboard");
        mxKeys.busType = BUS_USB;
        mxKeys.vendor = 0x046d;
        mxKeys.product = 0xc52b;
        mxKeys.usbParent = receiverParent;
        mxKeys.phys = QStringLiteral("usb-0000:00:14.0-2/input2:1");
        mxKeys.uniq = QStringLiteral("408a-aa-bb-cc-01");
        mxKeys.syspath = receiverParent + QStringLiteral("/3-2:1.2/input/input90/event90");
        mxKeys.evBits = {EV_SYN, EV_KEY};
        mxKeys.keyBits = typingKeys();
        mxKeys.readable = true;

        RawInputNode mxMaster = mxKeys;
        mxMaster.eventPath = QStringLiteral("/dev/input/event91");
        mxMaster.name = QStringLiteral("Logitech Unifying Receiver Mouse");
        mxMaster.phys = QStringLiteral("usb-0000:00:14.0-2/input2:2");
        mxMaster.uniq = QStringLiteral("4082-aa-bb-cc-02");
        mxMaster.syspath = receiverParent + QStringLiteral("/3-2:1.2/input/input91/event91");
        mxMaster.evBits = {EV_SYN, EV_KEY, EV_REL};
        mxMaster.keyBits = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
        mxMaster.relBits = {REL_X, REL_Y, REL_WHEEL};

        const auto sharedReceiver = classifyAndGroupDevices({mxKeys, mxMaster});
        QCOMPARE(sharedReceiver.size(), 2);
        QVERIFY(sharedReceiver.at(0).id != sharedReceiver.at(1).id);
        QCOMPARE(sharedReceiver.at(0).transport, DeviceTransport::WirelessReceiver);
        QCOMPARE(sharedReceiver.at(1).transport, DeviceTransport::WirelessReceiver);
    }

    void enforcesProducerValidatorSymmetryForAdversarialNamesAndIds()
    {
        // Adversarial 200-char sysfs name with control chars, plus duplicated 126-char names.
        const QString dirty200 =
            QStringLiteral("\x01\x1f") + QString(200, u'A') + QStringLiteral("\x7f\t\n");
        const QString long126 = QString(126, u'B');

        RawInputNode n0;
        n0.eventPath = QStringLiteral("/dev/input/event100");
        n0.name = dirty200;
        n0.busType = BUS_USB;
        n0.vendor = 0x1234;
        n0.product = 0x0001;
        n0.usbParent = QStringLiteral("/sys/devices/pci0000:00/usb1/1-1");
        n0.syspath = n0.usbParent + QStringLiteral("/input/input100/event100");
        n0.evBits = {EV_SYN, EV_KEY};
        n0.keyBits = typingKeys();
        n0.readable = true;

        RawInputNode n1 = n0;
        n1.eventPath = QStringLiteral("/dev/input/event101");
        n1.name = long126;
        n1.product = 0x0002;
        n1.usbParent = QStringLiteral("/sys/devices/pci0000:00/usb1/1-2");
        n1.syspath = n1.usbParent + QStringLiteral("/input/input101/event101");

        RawInputNode n2 = n1;
        n2.eventPath = QStringLiteral("/dev/input/event102");
        n2.usbParent = QStringLiteral("/sys/devices/pci0000:00/usb1/1-3");
        n2.syspath = n2.usbParent + QStringLiteral("/input/input102/event102");

        const auto produced = classifyAndGroupDevices({n0, n1, n2});
        QCOMPARE(produced.size(), 3);
        for (const auto &dev : produced) {
            QVERIFY(dev.name.size() <= maxDeviceNameLength);
            const auto roundTrip = discoveredDeviceFromJson(discoveredDeviceToJson(dev));
            QVERIFY2(roundTrip.has_value(), qPrintable(dev.name));
            QCOMPARE(*roundTrip, dev);
        }

        // Validator must reject control characters and whitespace in id, and DEL (0x7f) in name.
        QJsonObject base = discoveredDeviceToJson(produced.first());
        QJsonObject spaceId = base;
        spaceId.insert(QStringLiteral("id"), QStringLiteral("dev:0003 1234"));
        QVERIFY(!discoveredDeviceFromJson(spaceId).has_value());

        QJsonObject ctrlId = base;
        ctrlId.insert(QStringLiteral("id"), QStringLiteral("dev:0003\x01:1234"));
        QVERIFY(!discoveredDeviceFromJson(ctrlId).has_value());

        QJsonObject delName = base;
        delName.insert(QStringLiteral("name"), QStringLiteral("Bad\x7fName"));
        QVERIFY(!discoveredDeviceFromJson(delName).has_value());
    }

    void classifiesTabletTouchpadGamepadAndDisambiguatesDuplicatesDeterministically()
    {
        RawInputNode tablet;
        tablet.eventPath = QStringLiteral("/dev/input/event40");
        tablet.name = QStringLiteral("Wacom Intuos");
        tablet.busType = BUS_USB;
        tablet.vendor = 0x056a;
        tablet.product = 0x0374;
        tablet.usbParent = QStringLiteral("/sys/devices/pci0000:00/usb1/1-2");
        tablet.syspath = tablet.usbParent + QStringLiteral("/input40/event40");
        tablet.evBits = {EV_SYN, EV_KEY, EV_ABS};
        tablet.keyBits = {BTN_STYLUS, BTN_TOOL_PEN};
        tablet.absBits = {ABS_X, ABS_Y};
        tablet.readable = true;

        RawInputNode touchpad;
        touchpad.eventPath = QStringLiteral("/dev/input/event41");
        touchpad.name = QStringLiteral("Synaptics Touchpad");
        touchpad.busType = BUS_I2C;
        touchpad.vendor = 0x06cb;
        touchpad.product = 0x7e7e;
        touchpad.phys = QStringLiteral("i2c-SYN0001");
        touchpad.syspath = QStringLiteral("/sys/devices/platform/i2c/input41/event41");
        touchpad.evBits = {EV_SYN, EV_KEY, EV_ABS};
        touchpad.keyBits = {BTN_LEFT, BTN_TOOL_FINGER};
        touchpad.absBits = {ABS_X, ABS_Y, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};
        touchpad.readable = true;

        RawInputNode gamepad;
        gamepad.eventPath = QStringLiteral("/dev/input/event42");
        gamepad.name = QStringLiteral("Xbox Wireless Controller");
        gamepad.busType = BUS_USB;
        gamepad.vendor = 0x045e;
        gamepad.product = 0x02ea;
        gamepad.usbParent = QStringLiteral("/sys/devices/pci0000:00/usb1/1-3");
        gamepad.syspath = gamepad.usbParent + QStringLiteral("/input42/event42");
        gamepad.evBits = {EV_SYN, EV_KEY, EV_ABS};
        gamepad.keyBits = {BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST};
        gamepad.absBits = {ABS_X, ABS_Y};
        gamepad.readable = true;

        // Two identical Basilisk mice on different USB ports, presented in both orders.
        auto basiliskA =
            makeBasiliskNodes(QStringLiteral("/sys/devices/pci0000:00/usb6/6-1"), 50, true);
        auto basiliskB =
            makeBasiliskNodes(QStringLiteral("/sys/devices/pci0000:00/usb6/6-2"), 60, true);

        QList<RawInputNode> orderOne{tablet, touchpad, gamepad};
        orderOne.append(basiliskA);
        orderOne.append(basiliskB);

        QList<RawInputNode> orderTwo;
        orderTwo.append(basiliskB);
        orderTwo.append(basiliskA);
        orderTwo.append({gamepad, touchpad, tablet});

        const auto resOne = classifyAndGroupDevices(orderOne);
        const auto resTwo = classifyAndGroupDevices(orderTwo);
        QCOMPARE(resOne, resTwo);
        QCOMPARE(resOne.size(), 5);

        const auto *tabDev = findByVidPid(resOne, 0x056a, 0x0374);
        QVERIFY(tabDev != nullptr);
        QCOMPARE(tabDev->deviceClass, DeviceClass::Tablet);

        const auto *tpDev = findByVidPid(resOne, 0x06cb, 0x7e7e);
        QVERIFY(tpDev != nullptr);
        QCOMPARE(tpDev->deviceClass, DeviceClass::Touchpad);
        QCOMPARE(tpDev->transport, DeviceTransport::Other);

        const auto *gpDev = findByVidPid(resOne, 0x045e, 0x02ea);
        QVERIFY(gpDev != nullptr);
        QCOMPARE(gpDev->deviceClass, DeviceClass::Gamepad);
        QCOMPARE(gpDev->transport, DeviceTransport::WirelessReceiver);

        QStringList basiliskNames;
        QSet<QString> basiliskIds;
        for (const auto &dev : resOne) {
            if (dev.vendor == 0x1532 && dev.product == 0x0085) {
                basiliskNames.append(dev.name);
                basiliskIds.insert(dev.id);
            }
        }
        QCOMPARE(basiliskNames, QStringList({QStringLiteral("Razer Basilisk V2"),
                                             QStringLiteral("Razer Basilisk V2 (2)")}));
        QCOMPARE(basiliskIds.size(), 2);
    }

    void classifiesReadyPartialAndNoAccessAndIncompleteTartarus()
    {
        auto readyTartarus = makeTartarusNodes(QStringLiteral("/sys/devices/pci0000:00/usb1/1-1"),
                                               10, true, true, true);
        auto partialTartarus = makeTartarusNodes(QStringLiteral("/sys/devices/pci0000:00/usb1/1-2"),
                                                 20, true, false, true);
        auto lockedTartarus = makeTartarusNodes(QStringLiteral("/sys/devices/pci0000:00/usb1/1-3"),
                                                30, false, false, false);

        const auto r1 = classifyAndGroupDevices(readyTartarus);
        QCOMPARE(r1.size(), 1);
        QCOMPARE(r1.first().access, AccessState::Ready);
        QCOMPARE(r1.first().specId, QStringLiteral("razer-tartarus-v2"));

        const auto r2 = classifyAndGroupDevices(partialTartarus);
        QCOMPARE(r2.size(), 1);
        QCOMPARE(r2.first().access, AccessState::PartialAccess);
        QCOMPARE(r2.first().specId, QStringLiteral("razer-tartarus-v2"));

        const auto r3 = classifyAndGroupDevices(lockedTartarus);
        QCOMPARE(r3.size(), 1);
        QCOMPARE(r3.first().access, AccessState::NoAccess);

        // Incomplete Tartarus (only 2 of 3 interfaces) must NOT claim specId "razer-tartarus-v2".
        QList<RawInputNode> incomplete = {readyTartarus.at(0), readyTartarus.at(1)};
        const auto r4 = classifyAndGroupDevices(incomplete);
        QCOMPARE(r4.size(), 1);
        QVERIFY(r4.first().specId.isEmpty());
        QCOMPARE(r4.first().interfaceCount, 2);
    }

    void excludesNoiseVirtualSecurityTokensCamerasAndCapabilitylessNodes()
    {
        auto makeNode = [](const QString &eventPath, const QString &name, quint16 bus,
                           quint16 vendor, quint16 product, const QString &phys,
                           const QSet<int> &ev, const QSet<int> &keys, bool isVirtual = false) {
            RawInputNode node;
            node.eventPath = eventPath;
            node.name = name;
            node.busType = bus;
            node.vendor = vendor;
            node.product = product;
            node.phys = phys;
            node.syspath = isVirtual ? QStringLiteral("/sys/devices/virtual/input/input99/event99")
                                     : QStringLiteral("/sys/devices/platform/test/input/event99");
            node.evBits = ev;
            node.keyBits = keys;
            node.readable = true;
            node.isVirtual = isVirtual;
            return node;
        };

        const QList<RawInputNode> noisy = {
            makeNode(QStringLiteral("/dev/input/event0"), QStringLiteral("Power Button"), BUS_HOST,
                     0, 1, QStringLiteral("PNP0C0C/button/input0"), {EV_SYN, EV_KEY}, {KEY_POWER}),
            makeNode(QStringLiteral("/dev/input/event1"), QStringLiteral("Sleep Button"), BUS_HOST,
                     0, 3, QStringLiteral("PNP0C0E/button/input0"), {EV_SYN, EV_KEY}, {KEY_SLEEP}),
            makeNode(QStringLiteral("/dev/input/event2"), QStringLiteral("Lid Switch"), BUS_HOST, 0,
                     5, QStringLiteral("PNP0C0D/button/input0"), {EV_SYN, EV_SW}, {}),
            makeNode(QStringLiteral("/dev/input/event3"), QStringLiteral("Video Bus"), BUS_HOST, 0,
                     6, QStringLiteral("LNXVIDEO/video/input0"), {EV_SYN, EV_KEY},
                     {KEY_BRIGHTNESSUP}),
            makeNode(QStringLiteral("/dev/input/event4"), QStringLiteral("PC Speaker"), BUS_ISA,
                     0x001f, 0x0001, QStringLiteral("isa0061/input0"), {EV_SYN, EV_SND}, {}),
            makeNode(QStringLiteral("/dev/input/event5"),
                     QStringLiteral("HD-Audio Generic Front Headphone"), 0, 0, 0,
                     QStringLiteral("ALSA"), {EV_SYN, EV_SW}, {}),
            makeNode(QStringLiteral("/dev/input/event6"), QStringLiteral("Logitech Webcam C920"),
                     BUS_USB, 0x046d, 0x082d, QStringLiteral("usb-0000:00:14.0-2/input0"),
                     {EV_SYN, EV_KEY}, {KEY_CAMERA}),
            makeNode(QStringLiteral("/dev/input/event7"), QStringLiteral("Capabilityless Sensor"),
                     BUS_USB, 0x1234, 0x5678, QStringLiteral("usb-0000:00:14.0-3/input0"),
                     {EV_SYN, EV_MSC}, {}),
            makeNode(QStringLiteral("/dev/input/event8"), QStringLiteral("xkeys virtual keyboard"),
                     BUS_USB, 0x1d6b, 0x0104, QString{}, {EV_SYN, EV_KEY}, typingKeys(), true),
            makeNode(QStringLiteral("/dev/input/event9"), QStringLiteral("xkeys virtual pointer"),
                     BUS_USB, 0x1d6b, 0x0105, QString{}, {EV_SYN, EV_KEY, EV_REL}, {BTN_LEFT},
                     true),
            makeNode(QStringLiteral("/dev/input/event10"),
                     QStringLiteral("input-remapper Razer Basilisk V2 forwarded"), BUS_USB, 0x1532,
                     0x0085, QString{}, {EV_SYN, EV_KEY}, typingKeys(), true),
            makeNode(QStringLiteral("/dev/input/event11"),
                     QStringLiteral("Yubico YubiKey OTP+FIDO+CCID"), BUS_USB, 0x1050, 0x0407,
                     QStringLiteral("usb-0000:00:14.0-4/input0"), {EV_SYN, EV_KEY}, typingKeys()),
            makeNode(QStringLiteral("/dev/input/event12"), QStringLiteral("Nitrokey 3 FIDO2"),
                     BUS_USB, 0x20a0, 0x42b2, QStringLiteral("usb-0000:00:14.0-5/input0"),
                     {EV_SYN, EV_KEY}, typingKeys()),
            makeNode(QStringLiteral("/dev/input/event13"), QStringLiteral("SoloKey Security Key"),
                     BUS_USB, 0x0483, 0xa2ca, QStringLiteral("usb-0000:00:14.0-6/input0"),
                     {EV_SYN, EV_KEY}, typingKeys()),
        };

        const auto filtered = classifyAndGroupDevices(noisy);
        QVERIFY(filtered.isEmpty());

        // Mixing one real HID peripheral into all the noise keeps only the real peripheral.
        QList<RawInputNode> mixed = noisy;
        mixed.append(makeBlueMicNodes());
        const auto kept = classifyAndGroupDevices(mixed);
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().name, QStringLiteral("Generic Blue Microphones"));
    }

    void ipcDiscoveredDeviceSerializationAndValidation()
    {
        const DiscoveredDevice device{
            QStringLiteral("dev:0003:1532:022b:abcdef012345"),
            QStringLiteral("razer-tartarus-v2"),
            QStringLiteral("Razer Tartarus V2"),
            0x1532,
            0x022b,
            DeviceTransport::Usb,
            DeviceClass::Keypad,
            AccessState::Ready,
            3,
        };
        const QJsonObject json = discoveredDeviceToJson(device);
        const auto parsed = discoveredDeviceFromJson(json);
        QVERIFY(parsed.has_value());
        QCOMPARE(*parsed, device);

        // Reject invalid specId, invalid vendor, invalid access, zero interfaceCount, extra keys.
        QJsonObject badSpec = json;
        badSpec.insert(QStringLiteral("specId"), QStringLiteral("unknown-device-spec"));
        QVERIFY(!discoveredDeviceFromJson(badSpec).has_value());

        QJsonObject badCount = json;
        badCount.insert(QStringLiteral("interfaceCount"), 0);
        QVERIFY(!discoveredDeviceFromJson(badCount).has_value());

        QJsonObject badVendor = json;
        badVendor.insert(QStringLiteral("vendor"), 70000);
        QVERIFY(!discoveredDeviceFromJson(badVendor).has_value());

        QJsonObject badExtra = json;
        badExtra.insert(QStringLiteral("extra"), true);
        QVERIFY(!discoveredDeviceFromJson(badExtra).has_value());

        // Reject duplicate IDs in array.
        QJsonArray dupes;
        dupes.append(json);
        dupes.append(json);
        QVERIFY(!discoveredDevicesFromJson(dupes).has_value());

        // Lean EventKind::DevicesChanged round-trip (MUST NOT include "state").
        const ServerEvent ev{EventKind::DevicesChanged, {}, std::nullopt, {}, {}, {device}};
        const QJsonObject frame = makeEvent(ev);
        const QJsonObject data = frame.value(QStringLiteral("data")).toObject();
        QCOMPARE(data.size(), 1);
        QVERIFY(!data.contains(QStringLiteral("state")));
        QVERIFY(data.contains(QStringLiteral("devices")));

        ServerEvent parsedEv;
        QVERIFY(parseEvent(frame, parsedEv));
        QCOMPARE(parsedEv.kind, EventKind::DevicesChanged);
        QCOMPARE(parsedEv.devices, QList<DiscoveredDevice>{device});

        // Reject DevicesChanged frames bloated with an unexpected "state" object.
        QJsonObject bloatedFrame = frame;
        QJsonObject bloatedData = data;
        bloatedData.insert(QStringLiteral("state"), snapshotToJson(Snapshot{}));
        bloatedFrame.insert(QStringLiteral("data"), bloatedData);
        QVERIFY(!parseEvent(bloatedFrame, parsedEv));
    }

    void demoAndLiveSessionsServeDevicesReadOnlyAndBroadcastChanges()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString demoProfiles = temp.path() + QStringLiteral("/demo-profiles");
        const QString liveProfiles = temp.path() + QStringLiteral("/live-profiles");
        const QString demoSock = temp.path() + QStringLiteral("/demo.sock");
        const QString liveSock = temp.path() + QStringLiteral("/live.sock");

        // 1. DemoSession returns synthetic Ready Tartarus V2 without touching host hardware.
        ServiceServer demoServer(demoSock, std::make_unique<DemoSession>(demoProfiles),
                                 sameUserPeer);
        QVERIFY2(demoServer.error().isEmpty(), qPrintable(demoServer.error()));

        QLocalSocket demoClient;
        demoClient.connectToServer(demoSock);
        QVERIFY(demoClient.waitForConnected(2000));
        QCOMPARE(sendRequest(demoClient, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                 true);
        const auto demoReply = sendRequest(demoClient, Operation::Devices);
        QCOMPARE(demoReply.value(QStringLiteral("ok")).toBool(), true);
        const auto demoList = discoveredDevicesFromJson(
            demoReply.value(QStringLiteral("data")).toObject().value(QStringLiteral("devices")));
        QVERIFY(demoList.has_value());
        QCOMPARE(demoList->size(), 1);
        QCOMPARE(demoList->first().specId, QStringLiteral("razer-tartarus-v2"));
        QCOMPARE(demoList->first().access, AccessState::Ready);
        QCOMPARE(demoList->first().interfaceCount, 3);

        // 2. LiveSession with FakeDeviceDiscovery serves devices read-only (including to
        //    non-owner peers while another peer owns Edit), propagates errors, bounds both
        //    replies and broadcasts to maxDiscoveredDevices, and broadcasts DevicesChanged
        //    ONLY to peers that opted in via Operation::Devices.
        auto discovery = std::make_unique<FakeDeviceDiscovery>();
        auto *discoveryRaw = discovery.get();
        const DiscoveredDevice tartarus{
            QStringLiteral("dev:0003:1532:022b:111111111111"),
            QStringLiteral("razer-tartarus-v2"),
            QStringLiteral("Razer Tartarus V2"),
            0x1532,
            0x022b,
            DeviceTransport::Usb,
            DeviceClass::Keypad,
            AccessState::Ready,
            3,
        };
        const DiscoveredDevice basilisk{
            QStringLiteral("dev:0003:1532:0085:222222222222"),
            QString{},
            QStringLiteral("Razer Basilisk V2"),
            0x1532,
            0x0085,
            DeviceTransport::Usb,
            DeviceClass::Mouse,
            AccessState::Ready,
            3,
        };
        discoveryRaw->devices = {tartarus};

        auto liveSession =
            std::make_unique<LiveSession>(liveProfiles, std::make_unique<FakeDevicePort>(), nullptr,
                                          nullptr, QString{}, std::move(discovery));
        ServiceServer liveServer(liveSock, std::move(liveSession), sameUserPeer);
        QVERIFY2(liveServer.error().isEmpty(), qPrintable(liveServer.error()));

        // ownerClient simulates an older v1 peer that NEVER calls Operation::Devices.
        QLocalSocket ownerClient;
        ownerClient.connectToServer(liveSock);
        QVERIFY(ownerClient.waitForConnected(2000));
        QCOMPARE(sendRequest(ownerClient, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                 true);

        const auto created = sendRequest(ownerClient, Operation::CreateProfile,
                                         {{QStringLiteral("name"), QStringLiteral("Alpha")}});
        QCOMPARE(created.value(QStringLiteral("ok")).toBool(), true);
        const QString profileId = created.value(QStringLiteral("data"))
                                      .toObject()
                                      .value(QStringLiteral("profile"))
                                      .toObject()
                                      .value(QStringLiteral("id"))
                                      .toString();
        QCOMPARE(
            sendRequest(ownerClient, Operation::Edit, {{QStringLiteral("profileId"), profileId}})
                .value(QStringLiteral("ok"))
                .toBool(),
            true);

        // observerClient opts in via Operation::Devices while ownerClient holds Edit lock.
        QLocalSocket observerClient;
        observerClient.connectToServer(liveSock);
        QVERIFY(observerClient.waitForConnected(2000));
        QCOMPARE(sendRequest(observerClient, Operation::Hello).value(QStringLiteral("ok")).toBool(),
                 true);

        const auto liveDevicesReply = sendRequest(observerClient, Operation::Devices);
        QCOMPARE(liveDevicesReply.value(QStringLiteral("ok")).toBool(), true);
        const auto liveDevices =
            discoveredDevicesFromJson(liveDevicesReply.value(QStringLiteral("data"))
                                          .toObject()
                                          .value(QStringLiteral("devices")));
        QVERIFY(liveDevices.has_value());
        QCOMPARE(*liveDevices, QList<DiscoveredDevice>{tartarus});

        // Live topology change broadcasts DevicesChanged ONLY to observerClient, NOT ownerClient.
        discoveryRaw->devices = {basilisk, tartarus};
        discoveryRaw->triggerChanged();
        const QJsonObject eventFrame = readOneObject(observerClient);
        ServerEvent received;
        QVERIFY(parseEvent(eventFrame, received));
        QCOMPARE(received.kind, EventKind::DevicesChanged);
        QCOMPARE(received.devices, QList<DiscoveredDevice>({basilisk, tartarus}));

        // ownerClient must NOT have received any unexpected DevicesChanged event.
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QCOMPARE(ownerClient.bytesAvailable(), 0);
        QVERIFY(readOneObject(ownerClient, 100).isEmpty());

        // Discovery error propagates cleanly on Operation::Devices.
        discoveryRaw->error = Error{ErrorCode::Io, QStringLiteral("Synthetic udev failure")};
        const auto errReply = sendRequest(observerClient, Operation::Devices);
        QCOMPARE(errReply.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(errReply.value(QStringLiteral("error")).toString(),
                 QStringLiteral("Synthetic udev failure"));
        discoveryRaw->error.reset();

        // Oversized device list (> maxDiscoveredDevices) is bounded safely in reply AND broadcast.
        QList<DiscoveredDevice> many;
        for (int i = 0; i < 80; ++i) {
            many.append(DiscoveredDevice{
                QStringLiteral("dev:0003:1234:%1:000000000000").arg(i, 4, 16, u'0'),
                QString{},
                QStringLiteral("Device %1").arg(i),
                0x1234,
                static_cast<quint16>(i),
                DeviceTransport::Usb,
                DeviceClass::Other,
                AccessState::Ready,
                1,
            });
        }
        discoveryRaw->devices = many;
        const auto boundedReply = sendRequest(observerClient, Operation::Devices);
        QCOMPARE(boundedReply.value(QStringLiteral("ok")).toBool(), true);
        const auto boundedList = discoveredDevicesFromJson(
            boundedReply.value(QStringLiteral("data")).toObject().value(QStringLiteral("devices")));
        QVERIFY(boundedList.has_value());
        QCOMPARE(boundedList->size(), maxDiscoveredDevices);

        discoveryRaw->triggerChanged();
        const QJsonObject boundedBroadcastFrame = readOneObject(observerClient);
        ServerEvent boundedBroadcast;
        QVERIFY(parseEvent(boundedBroadcastFrame, boundedBroadcast));
        QCOMPARE(boundedBroadcast.kind, EventKind::DevicesChanged);
        QCOMPARE(boundedBroadcast.devices.size(), maxDiscoveredDevices);
    }
};

QTEST_GUILESS_MAIN(DeviceDiscoveryTest)
#include "device_discovery_test.moc"
