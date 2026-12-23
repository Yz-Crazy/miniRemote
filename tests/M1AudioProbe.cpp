#include "media/windows/WasapiLoopback.h"
#include "M1AudioTone.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>

#include <atomic>
#include <cstdio>
#include <thread>

int main(int argc, char **argv)
{
    const QCoreApplication application(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Measure default Windows playback locally. No audio is saved or transmitted.");
    parser.addHelpOption();
    parser.addOption({"seconds", "Measure system audio for 1 to 120 seconds.", "seconds"});
    parser.addOption({"test-tone", "Play a quiet 600/1000 Hz sequence on the default output and verify loopback."});
    parser.addOption({"expect-tone-pairs", "Listen without playing. Require exactly this many 600/1000 Hz pairs.", "count"});
    parser.process(application);
    bool valid = false;
    const int seconds = parser.value("seconds").toInt(&valid);
    if (!valid || seconds < 1 || seconds > 120 || !parser.positionalArguments().isEmpty()) {
        std::fputs("Expected --seconds 1..120. Play a continuous sound on the default output.\n", stderr);
        return 2;
    }

    const bool testTone = parser.isSet("test-tone");
    const bool listen = parser.isSet("expect-tone-pairs");
    int expectedPairs = testTone ? seconds : 0;
    if (listen) {
        expectedPairs = parser.value("expect-tone-pairs").toInt(&valid);
        if (testTone || !valid || expectedPairs < 1 || expectedPairs > seconds) {
            std::fputs("Use --expect-tone-pairs 1..seconds without --test-tone.\n", stderr);
            return 2;
        }
    }
    std::fputs(testTone ? "Playing a local test tone and checking loopback. Only statistics are reported.\n"
                        : "Measuring system playback locally. Only aggregate statistics will be reported.\n", stderr);
    using remote::test::AudioTone;
    const int target = seconds * AudioTone::blocksPerSecond;
    int submitted = 0;
    remote::LoopbackResult playback{S_FALSE, "not_started"};
    std::atomic_bool finished{false};
    std::jthread player;
    bool timedOut = false;
    remote::test::AudioMeasurement measurement;
    QElapsedTimer timer;
    const auto result = remote::captureLoopback([&] {
        if (!timer.isValid()) {
            timer.start();
            if (testTone) {
                player = std::jthread([&](std::stop_token stop) {
                    playback = remote::playAudio([&] { return !stop.stop_requested(); },
                                                 [&](remote::AudioFrames::Block &block) {
                        if (submitted >= target)
                            return false;
                        block = AudioTone::generate(submitted++);
                        return true;
                    });
                    finished = true;
                });
            }
        }
        if (!testTone)
            return timer.elapsed() < seconds * 1000;
        if (finished.load())
            return false;
        timedOut = timer.elapsed() >= seconds * 1000 + 2000;
        return !timedOut;
    }, [&](const remote::AudioFrames::Block &block, bool discontinuity) {
        measurement.observe(block, discontinuity, expectedPairs > 0);
    });
    if (player.joinable()) {
        player.request_stop();
        player.join();
    }
    const bool detected = SUCCEEDED(result.code) && measurement.peak > 0;
    const bool complete = !testTone || (!timedOut && SUCCEEDED(playback.code) && submitted == target);
    const bool passed = detected && complete && measurement.matchesExpectedPairs(expectedPairs);
    QJsonObject report{
        {"case", testTone ? "m1_audio_loopback" : listen ? "m1_audio_receive" : "m1_system_audio"},
        {"requested_seconds", seconds},
        {"elapsed_ms", timer.isValid() ? timer.elapsed() : 0},
        {"sample_rate", remote::AudioFrames::sampleRate},
        {"channels", remote::AudioFrames::channels},
        {"blocks_10ms", measurement.blocks},
        {"peak_pcm16", measurement.peak},
        {"discontinuities", result.discontinuities},
        {"signal_detected", detected},
    };
    if (measurement.firstGapBlock > 0)
        report.insert("first_discontinuity_block", measurement.firstGapBlock);
    if (testTone)
        report.insert("generated_blocks_10ms", submitted);
    if (expectedPairs > 0) {
        const auto &tone = measurement.tone;
        report.insert("expected_tone_pairs", expectedPairs);
        report.insert("tone_600hz_blocks", tone.firstBlocks);
        report.insert("tone_1000hz_blocks", tone.secondBlocks);
        report.insert("tone_pairs", tone.pairs);
        report.insert("tone_verified", passed);
    }
    if (FAILED(result.code) || FAILED(playback.code)) {
        const bool captureFailed = FAILED(result.code);
        const auto &failure = captureFailed ? result : playback;
        report.insert("stream", captureFailed ? "capture" : "render");
        report.insert("operation", QString::fromLatin1(failure.operation));
        report.insert("hresult", QStringLiteral("0x%1").arg(quint32(failure.code), 8, 16, QLatin1Char('0')));
    } else if (timedOut) {
        report.insert("operation", "render_timeout");
    } else if (!detected) {
        report.insert("operation", measurement.blocks ? "silence" : "no_complete_block");
    } else if (!passed) {
        report.insert("operation", "tone_mismatch");
    }
    std::fputs(QJsonDocument(report).toJson().constData(), stdout);
    return passed ? 0 : 1;
}
