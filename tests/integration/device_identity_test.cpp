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
};
} // namespace

QTEST_GUILESS_MAIN(IdentityTest)
#include "device_identity_test.moc"
