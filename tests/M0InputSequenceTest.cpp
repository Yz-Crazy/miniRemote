#include "M0InputSequence.h"

#include <QtTest>

#include <vector>

using namespace remote::m0;
using enum InputEvent;
using Events = std::vector<InputEvent>;

class M0InputSequenceTest : public QObject {
    Q_OBJECT

private slots:
    void keyboardReleasesInReverseOrder()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Keyboard, [&](InputEvent event) {
            events.push_back(event);
            return true;
        }, [](auto) { return true; });
        QCOMPARE(result.outcome, InputOutcome::Completed);
        QCOMPARE(result.unreleasedControls, 0);
        QCOMPARE(events, (Events{ShiftDown, ForwardDown, ForwardUp, ShiftUp}));
    }

    void mouseMovesWhileHeldAndThenReleases()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Mouse, [&](InputEvent event) {
            events.push_back(event);
            return true;
        }, [](auto) { return true; });
        Events expected(10, MoveRight);
        expected.insert(expected.begin(), RightDown);
        expected.push_back(RightUp);
        QCOMPARE(result.outcome, InputOutcome::Completed);
        QCOMPARE(result.unreleasedControls, 0);
        QCOMPARE(events, expected);
    }

    void cancelledBeforeFirstPressDoesNotInject()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Keyboard, [&](InputEvent event) {
            events.push_back(event);
            return true;
        }, [](auto) { return false; });
        QCOMPARE(result.outcome, InputOutcome::Stopped);
        QVERIFY(events.empty());
    }

    void focusLossWhileHeldReleasesWithoutMoreMovement()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Mouse, [&](InputEvent event) {
            events.push_back(event);
            return true;
        }, [&](auto) { return events.size() < 2; });
        QCOMPARE(result.outcome, InputOutcome::Stopped);
        QCOMPARE(result.unreleasedControls, 0);
        QCOMPARE(events, (Events{RightDown, MoveRight, RightUp}));
    }

    void rejectedSecondPressReleasesOnlyAcceptedPress()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Keyboard, [&](InputEvent event) {
            events.push_back(event);
            return event != ForwardDown;
        }, [](auto) { return true; });
        QCOMPARE(result.outcome, InputOutcome::SendFailed);
        QCOMPARE(result.unreleasedControls, 0);
        QCOMPARE(events, (Events{ShiftDown, ForwardDown, ShiftUp}));
    }

    void transientReleaseFailureIsStillReported()
    {
        int rightReleaseAttempts = 0;
        const auto result = runInputSequence(InputScenario::Mouse, [&](InputEvent event) {
            return event != RightUp || ++rightReleaseAttempts > 1;
        }, [](auto) { return true; });
        QCOMPARE(rightReleaseAttempts, 2);
        QCOMPARE(result.releaseFailures, 1);
        QCOMPARE(result.unreleasedControls, 0);
    }

    void failedReleaseIsRetriedWithoutSkippingOtherRelease()
    {
        Events events;
        const auto result = runInputSequence(InputScenario::Keyboard, [&](InputEvent event) {
            events.push_back(event);
            return event != ForwardUp;
        }, [](auto) { return true; });
        QCOMPARE(result.releaseFailures, 3);
        QCOMPARE(result.unreleasedControls, 1);
        QCOMPARE(events, (Events{ShiftDown, ForwardDown, ForwardUp, ForwardUp, ForwardUp, ShiftUp}));
    }
};

QTEST_APPLESS_MAIN(M0InputSequenceTest)
#include "M0InputSequenceTest.moc"
