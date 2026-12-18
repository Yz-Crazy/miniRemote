#include "M0TextureSequence.h"

#include <QtTest>

using namespace remote::m0;

class M0TextureSequenceTest : public QObject {
    Q_OBJECT

private slots:
    void sourceTicksSkipLateFramesAndStopAtDeadline()
    {
        TextureSequence sequence(10'000'000, 120);
        QCOMPARE(sequence.frameAt(-1), -1);
        QCOMPARE(sequence.frameAt(0), 0);
        QCOMPARE(sequence.frameAt(83'333), 0);
        QCOMPARE(sequence.frameAt(83'334), 1);
        QCOMPARE(sequence.frameAt(500'000), 6);
        QCOMPARE(sequence.frameAt(1'199'999'999), 14'399);
        QCOMPARE(sequence.frameAt(1'200'000'000), -1);
    }

    void busyTexturesAreNotOverwritten()
    {
        TextureSequence sequence(1000, 1);
        auto busy = [](int) { return false; };
        for (int index = 0; index < textureCount; ++index) {
            QCOMPARE(sequence.availableTexture(busy), index);
            sequence.select(index, index);
        }
        QCOMPARE(sequence.availableTexture(busy), -1);
        QCOMPARE(sequence.availableTexture([](int index) { return index == 2; }), -1);
        QCOMPARE(sequence.availableTexture([](int index) { return index == 1; }), 1);
        sequence.select(1, 4);
        QCOMPARE(sequence.reuses, 1);
        QCOMPARE(sequence.availableTexture(busy), -1);
    }

    void swapsExcludeEmptyAndRepeatedRepaints()
    {
        TextureSequence sequence(1000, 1);
        sequence.recordSwap(0, 0);
        sequence.select(0, 0);
        sequence.recordSwap(8, 0);
        sequence.recordSwap(12, 0);
        sequence.select(1, 1);
        sequence.select(2, 3);
        sequence.recordSwap(31, 0);
        QCOMPARE(sequence.swaps.size(), 2u);
        QCOMPARE(sequence.inWindowSwaps, 2);
        QCOMPARE(sequence.swaps.front().ticks, 8);
        QCOMPARE(sequence.swaps.back().frameId, 3);
    }

    void lateSwapKeepsCameraIdWithoutIncreasingRate()
    {
        TextureSequence sequence(1000, 1);
        sequence.select(0, 118);
        sequence.recordSwap(1499, 500);
        sequence.select(1, 119);
        sequence.recordSwap(1500, 500);
        sequence.recordSwap(1510, 500);
        QCOMPARE(sequence.swaps.size(), 2u);
        QCOMPARE(sequence.swaps.back().frameId, 119);
        QCOMPARE(sequence.inWindowSwaps, 1);
    }

    void markerHasGuardsAndComplementaryBits()
    {
        for (const int frame : {0, 1, 0x1234, 14399}) {
            QVERIFY(!whiteCell(frame, 0));
            QVERIFY(whiteCell(frame, markerCells - 2));
            int decoded = 0;
            for (int cell = 0; cell < markerCells; cell += 2) {
                QVERIFY(whiteCell(frame, cell) != whiteCell(frame, cell + 1));
                if (cell > 0 && cell < markerCells - 2)
                    decoded = (decoded << 1) | whiteCell(frame, cell);
            }
            QCOMPARE(decoded, frame);
        }
    }
};

QTEST_APPLESS_MAIN(M0TextureSequenceTest)
#include "M0TextureSequenceTest.moc"
