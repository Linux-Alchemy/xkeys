#include "linux/tartarus_device.h"

#include <QtTest>

#include <algorithm>
#include <linux/input-event-codes.h>

namespace
{
using namespace xkeys;

DeviceInventory pad(const QString &parent = QStringLiteral("/sys/devices/synthetic/usb1/1-1"),
                    int firstNode = 10)
{
    DeviceInventory result;
    for (int number = 0; number < 3; ++number) {
        InterfaceDescriptor item;
        item.usbParent = parent;
        item.path = QStringLiteral("/dev/input/event%1").arg(firstNode + number);
        item.syspath =
            parent +
            QStringLiteral("/1-1:1.%1/input/input%2/event%2").arg(number).arg(firstNode + number);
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
        item.deviceNumber = static_cast<quint64>(firstNode + number);
        item.inode = static_cast<quint64>(firstNode + number + 100);
        item.complete = true;
        item.readable = true;
        result.append(item);
    }
    return result;
}

class IdentityTest : public QObject
{
    Q_OBJECT
  private slots:
    void identifiesCompleteGroup()
    {
        const auto result = discoverTartarus(pad());
        QVERIFY(result);
        QCOMPARE(result.value().interfaces.size(), 3);
        for (int number = 0; number < 3; ++number) {
            QCOMPARE(result.value().interfaces[number].interfaceNumber, number);
        }
    }

    void renumberingAndEnumerationOrderDoNotSelectRoles()
    {
        auto inventory = pad(QStringLiteral("/sys/devices/synthetic/usb1/1-1"), 259);
        std::ranges::reverse(inventory);
        const auto result = discoverTartarus(inventory);
        QVERIFY(result);
        QCOMPARE(result.value().interfaces[0].path, QStringLiteral("/dev/input/event259"));
        QCOMPARE(result.value().interfaces[2].path, QStringLiteral("/dev/input/event261"));
    }

    void reconnectUsesFreshNodeMetadata()
    {
        const auto before = discoverTartarus(pad());
        const auto after =
            discoverTartarus(pad(QStringLiteral("/sys/devices/synthetic/usb2/2-3"), 80));
        QVERIFY(before);
        QVERIFY(after);
        QVERIFY(before.value().usbParent != after.value().usbParent);
        QVERIFY(before.value().interfaces[0].inode != after.value().interfaces[0].inode);
    }

    void excludesOtherProductsAndVirtualDevices()
    {
        auto inventory = pad();
        auto unrelated = pad(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 40);
        for (auto &item : unrelated) {
            item.product = 0x0085;
        }
        inventory.append(unrelated);
        inventory.append(pad(QStringLiteral("/sys/devices/virtual/input/pad"), 50));
        QVERIFY(discoverTartarus(inventory));
        const auto onlyVirtual =
            discoverTartarus(pad(QStringLiteral("/sys/devices/virtual/input/pad")));
        QVERIFY(!onlyVirtual);
        QCOMPARE(onlyVirtual.error().code, ErrorCode::NotFound);
    }

    void rejectsSecondPadEvenIfItIsIncomplete()
    {
        auto inventory = pad();
        inventory.append(pad(QStringLiteral("/sys/devices/synthetic/usb1/1-2"), 40).first());
        const auto result = discoverTartarus(inventory);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Conflict);
    }

    void rejectsMissingInterfaces_data()
    {
        QTest::addColumn<int>("missing");
        for (int index = 0; index < 3; ++index) {
            QTest::newRow(qPrintable(QString::number(index))) << index;
        }
    }

    void rejectsMissingInterfaces()
    {
        QFETCH(int, missing);
        auto inventory = pad();
        inventory.removeAt(missing);
        const auto result = discoverTartarus(inventory);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Invalid);
    }

    void rejectsChangedMetadata_data()
    {
        QTest::addColumn<int>("change");
        const QStringList names{QStringLiteral("duplicate-interface"),
                                QStringLiteral("duplicate-path"),
                                QStringLiteral("duplicate-device-number"),
                                QStringLiteral("incomplete"),
                                QStringLiteral("wrong-parent"),
                                QStringLiteral("wrong-protocol"),
                                QStringLiteral("missing-keyboard-capability"),
                                QStringLiteral("missing-wheel"),
                                QStringLiteral("unsafe-node"),
                                QStringLiteral("unsafe-syspath"),
                                QStringLiteral("unknown-interface"),
                                QStringLiteral("extra-interface"),
                                QStringLiteral("wrong-class"),
                                QStringLiteral("missing-event-type")};
        for (qsizetype index = 0; index < names.size(); ++index) {
            QTest::newRow(qPrintable(names[index])) << static_cast<int>(index);
        }
    }

    void rejectsChangedMetadata()
    {
        QFETCH(int, change);
        auto inventory = pad();
        switch (change) {
        case 0:
            inventory[1].interfaceNumber = 0;
            break;
        case 1:
            inventory[1].path = inventory[0].path;
            break;
        case 2:
            inventory[1].deviceNumber = inventory[0].deviceNumber;
            break;
        case 3:
            inventory[1].complete = false;
            break;
        case 4:
            inventory[1].syspath = QStringLiteral("/sys/devices/elsewhere/event11");
            break;
        case 5:
            inventory[2].interfaceProtocol = 1;
            break;
        case 6:
            inventory[0].keys.remove(KEY_A);
            break;
        case 7:
            inventory[2].relativeAxes.remove(REL_WHEEL);
            break;
        case 8:
            inventory[1].path = QStringLiteral("/dev/input/event11/../event10");
            break;
        case 9:
            inventory[1].syspath += QStringLiteral("/../event10");
            break;
        case 10:
            inventory[2].interfaceNumber = 3;
            break;
        case 11:
            inventory.append(inventory.last());
            break;
        case 12:
            inventory[1].interfaceClass = 0;
            break;
        case 13:
            inventory[2].events.remove(EV_REL);
            break;
        default:
            QFAIL("Unknown mutation");
        }
        const auto result = discoverTartarus(inventory);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Invalid);
    }

    void rejectsInaccessibleInterface()
    {
        auto inventory = pad();
        inventory[2].readable = false;
        const auto result = discoverTartarus(inventory);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Io);
    }

    void rejectsMissingParent()
    {
        auto inventory = pad();
        inventory[0].usbParent.clear();
        const auto result = discoverTartarus(inventory);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Invalid);
    }

    void boundsInventoryAndReportsAbsence()
    {
        const auto empty = discoverTartarus({});
        QVERIFY(!empty);
        QCOMPARE(empty.error().code, ErrorCode::NotFound);
        DeviceInventory excessive(257);
        const auto result = discoverTartarus(excessive);
        QVERIFY(!result);
        QCOMPARE(result.error().code, ErrorCode::Invalid);
    }

    void decodesAllVerifiedTartarusControls()
    {
        const auto descriptor = discoverTartarus(pad());
        QVERIFY(descriptor);
        const auto &if0 = descriptor.value().interfaces[0];
        const auto &if1 = descriptor.value().interfaces[1];
        const auto &if2 = descriptor.value().interfaces[2];

        const QList<std::pair<int, QString>> expectedIf1{
            {KEY_1, QStringLiteral("key01")},         {KEY_2, QStringLiteral("key02")},
            {KEY_3, QStringLiteral("key03")},         {KEY_4, QStringLiteral("key04")},
            {KEY_5, QStringLiteral("key05")},         {KEY_TAB, QStringLiteral("key06")},
            {KEY_Q, QStringLiteral("key07")},         {KEY_W, QStringLiteral("key08")},
            {KEY_E, QStringLiteral("key09")},         {KEY_R, QStringLiteral("key10")},
            {KEY_CAPSLOCK, QStringLiteral("key11")},  {KEY_A, QStringLiteral("key12")},
            {KEY_S, QStringLiteral("key13")},         {KEY_D, QStringLiteral("key14")},
            {KEY_F, QStringLiteral("key15")},         {KEY_LEFTSHIFT, QStringLiteral("key16")},
            {KEY_Z, QStringLiteral("key17")},         {KEY_X, QStringLiteral("key18")},
            {KEY_C, QStringLiteral("key19")},         {KEY_LEFTALT, QStringLiteral("thumb")},
            {KEY_SPACE, QStringLiteral("paddle")},    {KEY_UP, QStringLiteral("dpadUp")},
            {KEY_RIGHT, QStringLiteral("dpadRight")}, {KEY_DOWN, QStringLiteral("dpadDown")},
            {KEY_LEFT, QStringLiteral("dpadLeft")},
        };
        for (const auto &[code, id] : expectedIf1) {
            const auto pressed = decodeControl({EV_KEY, code, 1}, if1);
            QVERIFY(pressed);
            QVERIFY(pressed.value().has_value());
            QCOMPARE(pressed.value()->control, id);
            QCOMPARE(pressed.value()->type, ControlEventType::Press);

            const auto repeated = decodeControl({EV_KEY, code, 2}, if1);
            QVERIFY(repeated);
            QVERIFY(!repeated.value().has_value());

            const auto released = decodeControl({EV_KEY, code, 0}, if1);
            QVERIFY(released);
            QVERIFY(released.value().has_value());
            QCOMPARE(released.value()->control, id);
            QCOMPARE(released.value()->type, ControlEventType::Release);
        }

        const auto clickDown = decodeControl({EV_KEY, BTN_MIDDLE, 1}, if2);
        QVERIFY(clickDown && clickDown.value().has_value());
        QCOMPARE(clickDown.value()->control, QStringLiteral("wheelClick"));
        QCOMPARE(clickDown.value()->type, ControlEventType::Press);
        const auto clickUp = decodeControl({EV_KEY, BTN_MIDDLE, 0}, if2);
        QVERIFY(clickUp && clickUp.value().has_value());
        QCOMPARE(clickUp.value()->control, QStringLiteral("wheelClick"));
        QCOMPARE(clickUp.value()->type, ControlEventType::Release);

        const auto wheelUp = decodeControl({EV_REL, REL_WHEEL, 1}, if2);
        QVERIFY(wheelUp && wheelUp.value().has_value());
        QCOMPARE(wheelUp.value()->control, QStringLiteral("wheelUp"));
        QCOMPARE(wheelUp.value()->type, ControlEventType::Press);
        const auto wheelDown = decodeControl({EV_REL, REL_WHEEL, -1}, if2);
        QVERIFY(wheelDown && wheelDown.value().has_value());
        QCOMPARE(wheelDown.value()->control, QStringLiteral("wheelDown"));
        QCOMPARE(wheelDown.value()->type, ControlEventType::Press);

        // Bookkeeping, keyboard LED echoes, and parallel high-resolution wheel reports are ignored.
        for (const auto &source : {if0, if1, if2}) {
            const auto syn = decodeControl({EV_SYN, SYN_REPORT, 0}, source);
            QVERIFY(syn && !syn.value().has_value());
            const auto msc = decodeControl({EV_MSC, MSC_SCAN, 0x7001e}, source);
            QVERIFY(msc && !msc.value().has_value());
            const auto led = decodeControl({EV_LED, LED_CAPSL, 1}, source);
            QVERIFY(led && !led.value().has_value());
        }
        const auto hiRes = decodeControl({EV_REL, REL_WHEEL_HI_RES, 120}, if2);
        QVERIFY(hiRes && !hiRes.value().has_value());
        const auto zeroWheel = decodeControl({EV_REL, REL_WHEEL, 0}, if2);
        QVERIFY(zeroWheel && !zeroWheel.value().has_value());
    }

    void rejectsUnknownOrWrongInterfaceEvents()
    {
        const auto descriptor = discoverTartarus(pad());
        QVERIFY(descriptor);
        const auto &if0 = descriptor.value().interfaces[0];
        const auto &if1 = descriptor.value().interfaces[1];
        const auto &if2 = descriptor.value().interfaces[2];

        const auto onIf0 = decodeControl({EV_KEY, KEY_1, 1}, if0);
        QVERIFY(!onIf0);
        QCOMPARE(onIf0.error().code, ErrorCode::Invalid);

        const auto unknownKey = decodeControl({EV_KEY, KEY_ENTER, 1}, if1);
        QVERIFY(!unknownKey);
        QCOMPARE(unknownKey.error().code, ErrorCode::Invalid);

        const auto wrongTypeOnIf1 = decodeControl({EV_REL, REL_WHEEL, 1}, if1);
        QVERIFY(!wrongTypeOnIf1);
        QCOMPARE(wrongTypeOnIf1.error().code, ErrorCode::Invalid);

        const auto badKeyValue = decodeControl({EV_KEY, KEY_1, 3}, if1);
        QVERIFY(!badKeyValue);
        QCOMPARE(badKeyValue.error().code, ErrorCode::Invalid);

        const auto wrongButtonOnIf2 = decodeControl({EV_KEY, BTN_LEFT, 1}, if2);
        QVERIFY(!wrongButtonOnIf2);
        QCOMPARE(wrongButtonOnIf2.error().code, ErrorCode::Invalid);

        const auto wrongAxisOnIf2 = decodeControl({EV_REL, REL_X, 1}, if2);
        QVERIFY(!wrongAxisOnIf2);
        QCOMPARE(wrongAxisOnIf2.error().code, ErrorCode::Invalid);

        auto unknownIf = if0;
        unknownIf.interfaceNumber = 3;
        const auto badIf = decodeControl({EV_KEY, KEY_1, 1}, unknownIf);
        QVERIFY(!badIf);
        QCOMPARE(badIf.error().code, ErrorCode::Invalid);
    }
};
} // namespace

QTEST_GUILESS_MAIN(IdentityTest)
#include "device_identity_test.moc"
