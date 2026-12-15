#include "H264RtpBridge.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QSaveFile>

#include <cstdio>
#include <cstring>

namespace {

bool writeFrame(void *context, const uint8_t *data, size_t size)
{
    auto &file = *static_cast<QSaveFile *>(context);
    return file.write(reinterpret_cast<const char *>(data), static_cast<qint64>(size)) == static_cast<qint64>(size);
}

int testInvalidInput()
{
    const uint8_t noAud[] = {0, 0, 0, 1, 0x65, 0x80};
    const uint8_t onlyAud[] = {0, 0, 0, 1, 0x09, 0xf0};
    int writes = 0;
    const auto countWrites = [](void *context, const uint8_t *, size_t) {
        ++*static_cast<int *>(context);
        return true;
    };
    const struct {
        const uint8_t *data;
        size_t size;
        const char *expected;
    } cases[] = {
        {nullptr, 0, "invalid_input_size"},
        {noAud, sizeof(noAud), "expected_annex_b_starting_with_aud"},
        {onlyAud, sizeof(onlyAud), "missing_slice"},
    };
    for (const auto &testCase : cases) {
        MiniRemoteM0RtpStats stats{};
        const auto *error = miniremoteM0H264RtpRoundTrip(testCase.data, testCase.size, countWrites, &writes, &stats);
        if (!error || std::strcmp(error, testCase.expected) != 0 || writes || stats.frames || stats.packets) {
            std::fprintf(stderr, "Expected %s, got %s\n", testCase.expected, error ? error : "success");
            return 1;
        }
    }
    return 0;
}

}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Run an in-process WebRTC H.264 RTP round trip"));
    parser.addHelpOption();
    const QCommandLineOption selfTest(QStringLiteral("self-test"), QStringLiteral("Check invalid input handling"));
    parser.addOption(selfTest);
    parser.addPositionalArgument(QStringLiteral("input"), QStringLiteral("120 fps Annex B stream with AUDs"));
    parser.addPositionalArgument(QStringLiteral("output"), QStringLiteral("Reconstructed Annex B stream"));
    parser.process(app);
    const auto paths = parser.positionalArguments();
    if (parser.isSet(selfTest)) {
        if (!paths.empty())
            parser.showHelp(2);
        return testInvalidInput();
    }
    if (paths.size() != 2)
        parser.showHelp(2);

    QFile input(paths[0]);
    if (!input.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "open_input: %s\n", qPrintable(input.errorString()));
        return 1;
    }
    const auto bytes = input.read(static_cast<qint64>(miniRemoteM0MaxH264InputBytes) + 1);
    if (input.error() != QFileDevice::NoError || bytes.isEmpty()
        || static_cast<size_t>(bytes.size()) > miniRemoteM0MaxH264InputBytes) {
        std::fprintf(stderr, "Expected a readable H.264 stream of 1 to %zu bytes\n", miniRemoteM0MaxH264InputBytes);
        return 1;
    }
    input.close();

    QSaveFile output(paths[1]);
    if (!output.open(QIODevice::WriteOnly)) {
        std::fprintf(stderr, "open_output: %s\n", qPrintable(output.errorString()));
        return 1;
    }
    MiniRemoteM0RtpStats stats{};
    if (const auto *error = miniremoteM0H264RtpRoundTrip(reinterpret_cast<const uint8_t *>(bytes.constData()),
                                                        static_cast<size_t>(bytes.size()), writeFrame, &output, &stats)) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    if (!output.commit()) {
        std::fprintf(stderr, "commit_output: %s\n", qPrintable(output.errorString()));
        return 1;
    }
    std::printf("{\"frames\":%u,\"packets\":%u,\"fu_a_packets\":%u,\"stap_a_packets\":%u,\"max_payload_bytes\":%u}\n",
                stats.frames, stats.packets, stats.fragmentedPackets, stats.aggregatedPackets, stats.maxPayloadBytes);
    return 0;
}
