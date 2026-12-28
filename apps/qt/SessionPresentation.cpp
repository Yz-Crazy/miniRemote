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
