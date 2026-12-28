#include "SessionPresentation.h"

#include <QDesktopServices>
#include <QDir>
#include <QUrl>
#include <QString>

SessionPresentation::SessionPresentation(remote::Session &session, QObject *parent)
    : QObject(parent), session_(session), hadFrame_(session.hasPreviewFrame())
{
    connect(&session_.performance(), &remote::PerformanceTest::changed, this, &SessionPresentation::performanceChanged);
    connect(&session_, &remote::Session::changed, this, &SessionPresentation::changed);
    connect(&session_, &remote::Session::listenPortChanged, this, &SessionPresentation::listenPortChanged);
    connect(&session_, &remote::Session::previewFrameChanged, this, [this] {
        emit previewFrameChanged();
        if (hadFrame_ != hasPreviewFrame()) {
            hadFrame_ = hasPreviewFrame();
            emit hasPreviewFrameChanged();
        }
    });
    connect(&session_, &remote::Session::statsChanged, this, &SessionPresentation::statsChanged);
}

QVariantMap SessionPresentation::performance() const
{
    const auto &test = session_.performance();
    const int seconds = test.remaining();
    return {{"active", test.active()}, {"remaining", seconds}, {"status", test.status()},
            {"latest", !test.latest().isEmpty()},
            {"time", QString("%1:%2").arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0'))}};
}

void SessionPresentation::openReports(bool latest)
{
    const auto &test = session_.performance();
    if (latest && !test.latest().isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(test.latest()));
    } else if (QDir().mkpath(test.directory())) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(test.directory()));
    }
}

bool SessionPresentation::requestVideoTarget(int preset, int fps)
{
    const auto details = session_.details();
    if (!details.qualitySupported || !details.videoReady)
        return false;
    const auto tier = remote::VideoQualityState::tierFor(static_cast<remote::VideoPresetId>(preset), fps,
                                                         details.extraQualityTiers, details.baseQualityTiers);
    return tier >= 0 && session_.requestQuality(tier);
}

QVariantMap SessionPresentation::sessionInfo() const
{
    const auto details = session_.details();
    if (!details.available)
        return {};

    QVariantMap info{
        {"performanceSupported", session_.performanceSupported()},
        {"hostSystem", QString::fromStdString(details.hostSystem)},
        {"hostVersion", QString::fromStdString(details.hostVersion)},
        {"capture", QString::fromStdString(details.captureMethod)},
        {"relativeMouse", details.relativeMouse},
        {"qualitySupported", details.qualitySupported},
        {"gameSupported", details.gameSupported},
        {"extraQualityTiers", details.extraQualityTiers},
        {"viewerIp", QString::fromStdString(details.viewerAddress)},
        {"hostIp", QString::fromStdString(details.hostAddress)},
        {"loopback", details.loopback},
        {"viewerVersion", QString::fromStdString(details.viewerVersion)},
        {"viewerSystem", QString::fromStdString(details.viewerSystem)},
        {"rtc", details.rtc},
        {"videoReady", details.videoReady},
        {"qualityIndex", details.qualityIndex},
        {"qualityPending", details.qualityPending},
        {"qualityRejected", details.qualityRejected},
        {"audio", details.audio}
    };
    if (details.qualitySupported) {
        using namespace remote;
        const auto &current = VideoQualities[details.qualityIndex];
        QVariantList presets;
        for (const auto &preset : VideoPresets) {
            QString name;
            switch (preset.id) {
            case VideoPresetId::DataSaver: name = tr("省流"); break;
            case VideoPresetId::HD: name = tr("高清"); break;
            case VideoPresetId::QHD: name = tr("超清"); break;
            case VideoPresetId::Original: name = tr("原画"); break;
            }
            const QString size = preset.id == VideoPresetId::Original ? QStringLiteral("4K")
                               : preset.id == VideoPresetId::QHD ? QStringLiteral("2K")
                               : QString::number(preset.limit.height) + 'p';
            QVariantList rates;
            for (int fps : VideoFrameRates) {
                if (VideoQualityState::tierFor(preset.id, fps, details.extraQualityTiers, details.baseQualityTiers) >= 0)
                    rates.append(fps);
            }
            presets.append(QVariantMap{{"id", int(preset.id)}, {"name", name}, {"size", size}, {"rates", rates},
                                       {"nominalMbps", preset.nominalBitrate.value_or(0) / 1'000'000}});
            if (current.limit == preset.limit) {
                info.insert("qualityPreset", int(preset.id));
                info.insert("qualityLabel", tr("%1 · %2 · %3 FPS").arg(name, size).arg(current.fps));
            }
        }
        info.insert("qualityFps", current.fps);
        info.insert("qualityPresets", presets);
        QVariantList rates;
        for (int fps : VideoFrameRates)
            rates.append(fps);
        info.insert("frameRates", rates);
    }
    if (details.videoReady) {
        info.insert("videoCodec", QString::fromStdString(details.videoCodec));
        info.insert("hardwareVideo", details.hardwareVideo);
        info.insert("openH264Encoder", details.openH264Encoder);
        info.insert("ffmpegDecoder", details.ffmpegDecoder);
    }
    return info;
}

QVariantMap SessionPresentation::liveStats() const
{
    const auto stats = session_.stats();
    QVariantMap result;
    const auto add = [&result](const char *key, const auto &value) {
        if (value)
            result.insert(QLatin1String(key), *value);
    };
    add("rttMs", stats.rttMs);
    add("frameMs", stats.frameMs);
    add("fps", stats.fps);
    add("videoMbps", stats.videoMbps);
    add("downMbps", stats.downMbps);
    add("upMbps", stats.upMbps);
    add("lossPercent", stats.lossPercent);
    add("acquireMs", stats.acquireMs);
    add("readbackMs", stats.readbackMs);
    add("captureQueueMs", stats.captureQueueMs);
    add("captureReplaced", stats.captureReplaced);
    add("submitMs", stats.submitMs);
    add("encoderWaitMs", stats.encoderWaitMs);
    add("encodeMs", stats.encodeMs);
    add("sendDelayMs", stats.sendDelayMs);
    add("jitterBufferMs", stats.jitterBufferMs);
    add("decodeMs", stats.decodeMs);
    add("sinkWaitMs", stats.sinkWaitMs);
    add("sinkReplaced", stats.sinkReplaced);
    if (stats.route == remote::SessionRoute::DirectUdp)
        result.insert("route", "direct_udp");
    else if (stats.route == remote::SessionRoute::Relay)
        result.insert("route", "relay");
    return result;
}
