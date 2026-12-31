#include "core/profile_store.h"
#include "core/remapper.h"
#include "linux/uinput_output.h"

#include <QtTest>

#include <linux/input-event-codes.h>
#include <memory>

namespace
{

using namespace xkeys;

struct WrittenEvent {
    int type = 0;
    int code = 0;
    int value = 0;

    bool operator==(const WrittenEvent &) const = default;
};

class FakeUinputBackend final : public pad::UinputBackend
{
  public:
    Result<void> create(const QString &name, const QList<int> &keyCodes) override
    {
        if (createError) {
            openState = false;
            return Result<void>::failure(createError->code, createError->message);
        }
        createdName = name;
        createdKeys = keyCodes;
        openState = true;
        ++createCalls;
        return Result<void>::success();
    }

    Result<void> writeEvent(int type, int code, int value) override
    {
        if (!openState) {
            return Result<void>::failure(ErrorCode::Io, QStringLiteral("Not open."));
        }
        if (failWriteAt >= 0 && written.size() == failWriteAt) {
            return Result<void>::failure(ErrorCode::Io, QStringLiteral("Simulated write error."));
        }
        written.append({type, code, value});
        return Result<void>::success();
    }

    void destroy() override
    {
        if (openState) {
            ++destroyCalls;
        }
        openState = false;
    }

    bool isOpen() const override { return openState; }

    QString createdName;
    QList<int> createdKeys;
    QList<WrittenEvent> written;
    bool openState = false;
    int createCalls = 0;
    int destroyCalls = 0;
    qsizetype failWriteAt = -1;
    std::optional<Error> createError;
};

class OutputTest : public QObject
{
    Q_OBJECT

  private slots:
    void createsIdentifiableVirtualKeyboardWithSupportedKeys()
    {
        auto backendPtr = std::make_unique<FakeUinputBackend>();
        auto *backend = backendPtr.get();
        auto output = pad::createUinputOutputDevice(std::move(backendPtr));

        QVERIFY(!output->isOpen());
        QVERIFY(output->open());
        QVERIFY(output->isOpen());
        QCOMPARE(backend->createdName, QString::fromLatin1(pad::virtualKeyboardName));
        QVERIFY(backend->createdKeys.contains(KEY_LEFTCTRL));
        QVERIFY(backend->createdKeys.contains(KEY_E));
        QVERIFY(backend->createdKeys.contains(KEY_ESC));
        QVERIFY(!backend->createdKeys.contains(KEY_RESERVED));
        QVERIFY(!backend->createdKeys.contains(KEY_UNKNOWN));
        QVERIFY(!backend->createdKeys.contains(BTN_MISC));

        output->close();
        QVERIFY(!output->isOpen());
        QCOMPARE(backend->destroyCalls, 1);
    }

    void emitsOrderedChordsSharedModifiersWheelTapAndResetWithSynReport()
    {
        auto backendPtr = std::make_unique<FakeUinputBackend>();
        auto *backend = backendPtr.get();
        auto output = pad::createUinputOutputDevice(std::move(backendPtr));
        QVERIFY(output->open());

        Profile profile = makeBlankProfile(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                                           QStringLiteral("Trial"));
        profile.devices[0].layers[0][QStringLiteral("key01")] = {
            QStringLiteral("Break even"), {KEY_LEFTCTRL, KEY_LEFTALT, KEY_E}};
        profile.devices[0].layers[0][QStringLiteral("key02")] = {QStringLiteral("Flatten"),
                                                                 {KEY_LEFTCTRL, KEY_F}};
        profile.devices[0].layers[0][QStringLiteral("wheelUp")] = {QStringLiteral("Zoom"),
                                                                   {KEY_EQUAL}};

        Remapper remapper;
        QVERIFY(remapper.activate(profile));

        // 1. Press key01 -> modifiers before main key + SYN_REPORT.
        const auto pressOne = remapper.consume({QStringLiteral("key01"), ControlEventType::Press});
        QVERIFY(pressOne.valid);
        QVERIFY(output->write(pressOne.output));
        QCOMPARE(backend->written, (QList<WrittenEvent>{
                                       {EV_KEY, KEY_LEFTCTRL, 1},
                                       {EV_KEY, KEY_LEFTALT, 1},
                                       {EV_KEY, KEY_E, 1},
                                       {EV_SYN, SYN_REPORT, 0},
                                   }));

        // 2. Press key02 while key01 is held -> shared Ctrl is NOT re-emitted.
        backend->written.clear();
        const auto pressTwo = remapper.consume({QStringLiteral("key02"), ControlEventType::Press});
        QVERIFY(pressTwo.valid);
        QVERIFY(output->write(pressTwo.output));
        QCOMPARE(backend->written, (QList<WrittenEvent>{
                                       {EV_KEY, KEY_F, 1},
                                       {EV_SYN, SYN_REPORT, 0},
                                   }));

        // 3. Repeat on held key produces empty batch -> zero writes.
        backend->written.clear();
        const auto repeat = remapper.consume({QStringLiteral("key01"), ControlEventType::Repeat});
        QVERIFY(repeat.valid);
        QVERIFY(repeat.output.isEmpty());
        QVERIFY(output->write(repeat.output));
        QVERIFY(backend->written.isEmpty());

        // 4. Release key01 -> E and Alt go up, shared Ctrl stays held.
        const auto releaseOne =
            remapper.consume({QStringLiteral("key01"), ControlEventType::Release});
        QVERIFY(output->write(releaseOne.output));
        QCOMPARE(backend->written, (QList<WrittenEvent>{
                                       {EV_KEY, KEY_E, 0},
                                       {EV_KEY, KEY_LEFTALT, 0},
                                       {EV_SYN, SYN_REPORT, 0},
                                   }));

        // 5. Reset releases remaining owned keys in reverse order + SYN_REPORT.
        backend->written.clear();
        const auto drained = remapper.reset();
        QVERIFY(output->write(drained));
        QCOMPARE(backend->written, (QList<WrittenEvent>{
                                       {EV_KEY, KEY_F, 0},
                                       {EV_KEY, KEY_LEFTCTRL, 0},
                                       {EV_SYN, SYN_REPORT, 0},
                                   }));

        // 6. Wheel impulse taps Down+Up cleanly with SYN_REPORT.
        backend->written.clear();
        const auto wheel = remapper.consume({QStringLiteral("wheelUp"), ControlEventType::Press});
        QVERIFY(wheel.valid);
        QVERIFY(output->write(wheel.output));
        QCOMPARE(backend->written, (QList<WrittenEvent>{
                                       {EV_KEY, KEY_EQUAL, 1},
                                       {EV_KEY, KEY_EQUAL, 0},
                                       {EV_SYN, SYN_REPORT, 0},
                                   }));
    }

    void rejectsClosedInvalidCodeAndPartialWriteFailures()
    {
        auto backendPtr = std::make_unique<FakeUinputBackend>();
        auto *backend = backendPtr.get();
        auto output = pad::createUinputOutputDevice(std::move(backendPtr));

        // Writing while closed fails explicitly.
        const auto closedWrite = output->write({{KEY_A, KeyTransition::Down}});
        QVERIFY(!closedWrite);
        QCOMPARE(closedWrite.error().code, ErrorCode::Io);

        // Open failure propagates cleanly.
        backend->createError = Error{ErrorCode::Io, QStringLiteral("Cannot open /dev/uinput.")};
        const auto failedOpen = output->open();
        QVERIFY(!failedOpen);
        QVERIFY(!output->isOpen());
        backend->createError.reset();

        QVERIFY(output->open());

        // Invalid keycode fails BEFORE emitting any earlier valid code in the batch.
        const auto invalidBatch =
            output->write({{KEY_LEFTCTRL, KeyTransition::Down}, {BTN_LEFT, KeyTransition::Down}});
        QVERIFY(!invalidBatch);
        QCOMPARE(invalidBatch.error().code, ErrorCode::Invalid);
        QVERIFY(backend->written.isEmpty());

        // Partial write failure mid-batch returns ErrorCode::Io immediately.
        backend->failWriteAt = 1;
        const auto partial =
            output->write({{KEY_LEFTCTRL, KeyTransition::Down}, {KEY_E, KeyTransition::Down}});
        QVERIFY(!partial);
        QCOMPARE(partial.error().code, ErrorCode::Io);
        QCOMPARE(backend->written.size(), 1);
    }
};

} // namespace

QTEST_GUILESS_MAIN(OutputTest)
#include "output_test.moc"
