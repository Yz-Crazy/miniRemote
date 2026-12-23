#include "media/AudioFrames.h"
#include "M1AudioTone.h"

#include <QtTest>

using remote::AudioFrames;
using remote::test::AudioTone;

class AudioFramesTest : public QObject {
    Q_OBJECT

private slots:
    void passiveMeasurementCountsExactPairsIncludingLateExtras()
    {
        remote::test::AudioMeasurement measurement;
        for (int index = 0; index < 200; ++index)
            measurement.observe({}, index == 0, true);
        QVERIFY(!measurement.matchesExpectedPairs(5));
        for (int index = 0; index < 500; ++index) {
            auto block = AudioTone::generate(index);
            for (auto &sample : block)
                sample /= 8;
            measurement.observe(block, false, true);
        }
        QVERIFY(measurement.matchesExpectedPairs(5));
        QCOMPARE(measurement.firstGapBlock, 1);
        for (int index = 0; index < 100; ++index)
            measurement.observe(AudioTone::generate(index), index == 0, true);
        QCOMPARE(measurement.firstGapBlock, 1);
        QVERIFY(!measurement.matchesExpectedPairs(5));
        QCOMPARE(measurement.tone.pairs, 6);
    }

    void passiveMeasurementRejectsPairSplitByGap()
    {
        remote::test::AudioMeasurement measurement;
        for (int index = 0; index < 100; ++index)
            measurement.observe(AudioTone::generate(index), index == 50, true);
        QCOMPARE(measurement.firstGapBlock, 51);
        QVERIFY(measurement.peak > 0);
        QVERIFY(!measurement.matchesExpectedPairs(1));
        QVERIFY(measurement.matchesExpectedPairs(0));
    }

    void detectsTonePairsAcrossMisalignedPackets()
    {
        AudioFrames frames;
        AudioTone tone;
        auto consume = [&](const AudioFrames::Block &block) { tone.observe(block); };
        QVERIFY(frames.append({}, 127, true, false, consume));
        for (int index = 0; index < 300; ++index) {
            auto block = AudioTone::generate(index);
            for (auto &sample : block)
                sample /= 8;
            QVERIFY(frames.append(block, AudioFrames::framesPerBlock, false, false, consume));
        }
        QCOMPARE(tone.pairs, 3);
        QVERIFY(tone.firstBlocks >= 117 && tone.secondBlocks >= 117);
    }

    void rejectsSilenceUnrelatedSignalAndWrongOrder()
    {
        AudioTone tone;
        AudioFrames::Block unrelated{};
        for (int frame = 0; frame < AudioFrames::framesPerBlock; ++frame) {
            const auto sample = static_cast<std::int16_t>(frame % 2 ? 1234 : -1234);
            unrelated[2 * frame] = unrelated[2 * frame + 1] = sample;
        }
        for (int index = 0; index < 10; ++index) {
            tone.observe({});
            tone.observe(unrelated);
        }
        QCOMPARE(tone.firstBlocks + tone.secondBlocks, 0);
        for (int index = 0; index < 10; ++index)
            tone.observe(AudioTone::generate(50));
        for (int index = 0; index < 10; ++index)
            tone.observe(AudioTone::generate(0));
        QCOMPARE(tone.pairs, 0);
        tone.resetSequence();
        for (int index = 0; index < 10; ++index)
            tone.observe(AudioTone::generate(50));
        QCOMPARE(tone.pairs, 0);
    }

    void preservesInterleavedSamplesAcrossPackets()
    {
        std::array<std::int16_t, 3 * AudioFrames::Block{}.size()> samples{};
        for (size_t index = 0; index < samples.size(); ++index)
            samples[index] = static_cast<std::int16_t>(index);
        AudioFrames frames;
        size_t offset = 0;
        auto check = [&](const AudioFrames::Block &block) {
            QCOMPARE(block.size(), size_t(960));
            QVERIFY(offset + block.size() <= samples.size());
            QVERIFY(std::equal(block.begin(), block.end(), samples.begin() + offset));
            offset += block.size();
        };
        QVERIFY(frames.append(std::span(samples).first(200), 100, false, false, check));
        QCOMPARE(offset, size_t(0));
        QVERIFY(frames.append(std::span(samples).subspan(200), 1340, false, false, check));
        QCOMPARE(offset, samples.size());
    }

    void silentPacketOverwritesPreviousAudio()
    {
        AudioFrames frames;
        AudioFrames::Block signal;
        signal.fill(-123);
        int blocks = 0;
        auto check = [&](const AudioFrames::Block &block) {
            const int nonzero = std::count(block.begin(), block.end(), -123);
            QCOMPARE(nonzero, blocks == 0 ? 960 : blocks == 1 ? 240 : 0);
            QCOMPARE(std::count(block.begin(), block.end(), 0), 960 - nonzero);
            ++blocks;
        };
        QVERIFY(frames.append(signal, 480, false, false, check));
        QVERIFY(frames.append(std::span(signal).first(240), 120, false, false, check));
        QVERIFY(frames.append({}, 840, true, false, check));
        QCOMPARE(blocks, 3);
    }

    void discontinuityDropsPartialBlock()
    {
        AudioFrames frames;
        int blocks = 0;
        auto check = [&](const AudioFrames::Block &block) {
            QVERIFY(std::all_of(block.begin(), block.end(), [](auto sample) { return sample == 0; }));
            ++blocks;
        };
        const std::array<std::int16_t, 2> pair{17, -17};
        QVERIFY(frames.append(pair, 1, false, false, check));
        QVERIFY(frames.append({}, 479, true, true, check));
        QCOMPARE(blocks, 0);
        QVERIFY(frames.append({}, 1, true, false, check));
        QCOMPARE(blocks, 1);
    }

    void rejectsMalformedStereoPacket()
    {
        AudioFrames frames;
        const std::array<std::int16_t, 3> samples{1, 2, 3};
        auto reject = [](const AudioFrames::Block &) { QFAIL("Unexpected block"); };
        QVERIFY(!frames.append(samples, 1, false, false, reject));
        QVERIFY(!frames.append({}, 480, false, false, reject));
        QVERIFY(!frames.append(std::span(samples).first(2), 2, false, false, reject));
    }
};

QTEST_APPLESS_MAIN(AudioFramesTest)
#include "M1AudioFramesTest.moc"
