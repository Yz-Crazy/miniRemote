#include "windows/media/DxgiCapture.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

void writeResult(const QJsonObject &result)
{
    const auto json = QJsonDocument(result).toJson(QJsonDocument::Indented);
    std::fputs(json.constData(), stdout);
}

void addError(QJsonObject &report, remote::DxgiCapture::Result result)
{
    report.insert("status", "FAIL");
    report.insert("operation", QString::fromLatin1(result.operation));
    report.insert("hresult", QStringLiteral("0x%1").arg(quint32(result.code), 8, 16, QLatin1Char('0')));
}

QJsonObject sourceInfo(const remote::DxgiCapture::Source &source)
{
    const auto &mode = source.duplication.ModeDesc;
    return {
        {"display", QString::fromWCharArray(source.output.DeviceName)},
        {"adapter", QString::fromWCharArray(source.adapter.Description)},
        {"vendor_id", qint64(source.adapter.VendorId)},
        {"device_id", qint64(source.adapter.DeviceId)},
        {"output_width", qint64(mode.Width)},
        {"output_height", qint64(mode.Height)},
        {"rotation", int(source.duplication.Rotation)},
        {"refresh_numerator", qint64(mode.RefreshRate.Numerator)},
        {"refresh_denominator", qint64(mode.RefreshRate.Denominator)},
    };
}

}

int main(int argc, char **argv)
{
    const QCoreApplication application(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Measure local Windows desktop image updates through DXGI Desktop Duplication.");
    parser.addHelpOption();
    const QCommandLineOption displayOption("display", "Capture this Windows display. Defaults to the primary display.", "name");
    const QCommandLineOption durationOption("seconds", "Sample for 1 to 120 seconds.", "seconds", "10");
    parser.addOptions({displayOption, durationOption});
    if (!parser.parse(application.arguments())) {
        std::fprintf(stderr, "%s\n", qPrintable(parser.errorText()));
        return 2;
    }
    if (parser.isSet("help"))
        parser.showHelp();

    bool durationValid = false;
    const int durationSeconds = parser.value(durationOption).toInt(&durationValid);
    const auto displayName = parser.value(displayOption).toStdWString();
    if (!durationValid || durationSeconds < 1 || durationSeconds > 120
        || !parser.positionalArguments().isEmpty()
        || (parser.isSet(displayOption) && displayName.empty())) {
        std::fputs("Expected --seconds 1..120 and an optional non-empty --display name.\n", stderr);
        return 2;
    }

    QJsonObject report{{"case", "m0_dxgi_capture"}, {"requested_seconds", durationSeconds}};
    remote::DxgiCapture capture;
    auto result = capture.open(displayName.empty() ? nullptr : displayName.c_str());
    if (FAILED(result.code)) {
        addError(report, result);
        writeResult(report);
        return 1;
    }
    report.insert("source", sourceInfo(capture.source()));

    qint64 desktopFrames = 0;
    qint64 nonDesktopUpdates = 0;
    qint64 accumulatedUpdates = 0;
    qint64 waitTimeouts = 0;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    struct Sample {
        qint64 acquired;
        qint64 accumulated;
    };
    constexpr size_t maxSamples = 131072;
    std::vector<Sample> samples;
    samples.reserve(size_t(durationSeconds) * 240);
    D3D11_TEXTURE2D_DESC textureDesc{};
    const remote::DxgiCapture::FrameCallback recordFrame = [&](ID3D11Texture2D &texture, const DXGI_OUTDUPL_FRAME_INFO &info) {
        if (info.LastPresentTime.QuadPart == 0) {
            ++nonDesktopUpdates;
            return;
        }
        if (samples.size() < maxSamples) {
            LARGE_INTEGER acquired{};
            QueryPerformanceCounter(&acquired);
            samples.push_back({acquired.QuadPart, info.AccumulatedFrames});
        }
        if (desktopFrames == 0)
            texture.GetDesc(&textureDesc);
        ++desktopFrames;
        if (info.AccumulatedFrames > 1)
            accumulatedUpdates += info.AccumulatedFrames - 1;
    };

    const auto start = Clock::now();
    const auto deadline = start + std::chrono::seconds(durationSeconds);
    for (auto now = start; now < deadline; now = Clock::now()) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        const auto timeout = std::min(remaining, std::chrono::milliseconds(50));
        result = capture.withFrame(static_cast<UINT>(timeout.count()), recordFrame);
        if (result.code == DXGI_ERROR_WAIT_TIMEOUT) {
            ++waitTimeouts;
            continue;
        }
        if (FAILED(result.code))
            break;
    }

    const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    report.insert("elapsed_seconds", elapsed);
    report.insert("desktop_frames", desktopFrames);
    report.insert("desktop_capture_fps", elapsed > 0 ? double(desktopFrames) / elapsed : 0.0);
    report.insert("non_desktop_updates", nonDesktopUpdates);
    report.insert("additional_accumulated_updates", accumulatedUpdates);
    report.insert("wait_timeouts", waitTimeouts);
    QJsonArray timings;
    for (const auto &sample : samples)
        timings.append(QJsonArray{sample.acquired, sample.accumulated});
    report.insert("qpc_frequency", qint64(frequency.QuadPart));
    report.insert("desktop_acquired_qpc_accumulated", timings);
    if (desktopFrames > 0) {
        report.insert("texture", QJsonObject{
            {"width", qint64(textureDesc.Width)},
            {"height", qint64(textureDesc.Height)},
            {"dxgi_format", int(textureDesc.Format)},
        });
    }

    bool passed = desktopFrames > 0;
    if (FAILED(result.code) && result.code != DXGI_ERROR_WAIT_TIMEOUT) {
        addError(report, result);
        passed = false;
    } else if (desktopFrames != qint64(samples.size())) {
        report.insert("status", "FAIL");
        report.insert("reason", "capture_timing_overflow");
        passed = false;
    } else {
        report.insert("status", passed ? "PASS" : "FAIL");
        if (!passed)
            report.insert("reason", "no_desktop_updates");
    }
    writeResult(report);
    return passed ? 0 : 1;
}
