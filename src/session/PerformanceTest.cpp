#include "PerformanceTest.h"
#include "PerformanceReport.h"

#ifdef Q_OS_WIN
#include "windows/PerformanceProbe.h"
#endif

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSysInfo>
#include <QThreadPool>
#include <QUuid>

namespace remote {
namespace {

bool save(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QJsonObject machine()
{
    return {{"system", QSysInfo::prettyProductName().left(96)},
            {"version", QCoreApplication::applicationVersion().left(32)}};
}

QString format(VideoCodec codec)
{
    if (codec == VideoCodec::H265Main61)
        return "H.265 Main 6.1";
    if (codec == VideoCodec::H265Main52)
        return "H.265 Main 5.2";
    if (codec == VideoCodec::H264High52)
        return "H.264 High 5.2";
    if (codec == VideoCodec::H265Main51)
        return "H.265 Main 5.1";
    if (codec == VideoCodec::H265Main41)
        return "H.265 Main 4.1";
    if (codec == VideoCodec::Vp8Libvpx)
        return "VP8";
    return codec == VideoCodec::H264High51 ? "H.264 High 5.1" : "H.264";
}

} // namespace

PerformanceTest::PerformanceTest(bool host, const QString &directory)
    : host_(host), directory_(QDir(directory).absoluteFilePath("reports"))
{
    end_.setSingleShot(true);
    end_.setTimerType(Qt::PreciseTimer);
    connect(&end_, &QTimer::timeout, this, [this] { finish("completed"); });
    tick_.setInterval(1000);
    connect(&tick_, &QTimer::timeout, this, &PerformanceTest::changed);
}

int PerformanceTest::remaining() const
{
    return active() ? std::max(0, seconds_ - int(clock_.elapsed() / 1000)) : 0;
}

void PerformanceTest::begin(const QString &id, int seconds)
{
    id_ = id;
    seconds_ = seconds;
    clock_.start();
    outgoing_ = {};
    firstInterval_ = true;
    status_.clear();
    hostInfo_ = host_ ? machine() : QJsonObject{};
    viewerInfo_ = host_ ? QJsonObject{} : machine();
    // Host has its own deadline in case the viewer never sends another request.
    end_.start((seconds + (host_ ? 2 : 0)) * 1000);
    tick_.start();
    emit changed();
}

bool PerformanceTest::start(int seconds, bool game, const QString &session, const QString &attempt, bool local)
{
    if (host_ || active() || seconds < 1 || seconds > 600)
        return false;
    const auto now = QDateTime::currentDateTimeUtc();
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!QDir().mkpath(directory_)) {
        status_ = tr("无法创建报告目录，请检查写入权限。");
        emit changed();
        return false;
    }
    report_ = {{"schema_version", 1}, {"run_id", id}, {"session_id", session}, {"attempt_id", attempt},
               {"started_utc", now.toString(Qt::ISODateWithMs)}, {"requested_seconds", seconds},
               {"local_peer", local}, {"scene", game ? "game" : "desktop"}};
    lastFrameUs_ = -1;
    longestUs_ = frozenUs_ = stalls_ = freezes_ = 0;
    latest_.clear();
    begin(id, seconds);
    return true;
}

QJsonObject PerformanceTest::heartbeat() const
{
    if (!active())
        return {};
    QJsonObject data{{"run_id", id_}};
    if (host_) {
        data.insert("machine", hostInfo_);
        data.insert("sample", outgoing_);
    } else {
        data.insert("seconds", seconds_);
    }
    return data;
}

void PerformanceTest::receive(const QJsonObject &data, bool ready)
{
    const auto id = data.value("run_id").toString();
    if (host_) {
        if (id.isEmpty()) {
            finish("stopped");
            return;
        }
        const auto seconds = data.value("seconds").toInt();
        if (id != id_ && ready && seconds >= 1 && seconds <= 600 && !QUuid(id).isNull() &&
            QUuid(id).toString(QUuid::WithoutBraces) == id) {
            finish("stopped");
            begin(id, seconds);
        }
        return;
    }
    if (!active() || id != id_)
        return;
    const auto info = data.value("machine").toObject();
    for (const auto key : {"system", "version", "cpu", "gpu", "driver", "gpu_role"}) {
        const auto value = info.value(key).toString().left(96).simplified();
        if (!value.isEmpty())
            hostInfo_.insert(key, value);
    }
    // Heartbeats are more frequent than samples. Never aggregate a sample twice.
    const auto row = data.value("sample").toObject();
    const auto ms = row.value("elapsed_ms").toInt(-1);
    if (ms < 0 || ms > (seconds_ + 2) * 1000 || hostSamples_.size() >= seconds_ + 5 ||
        (!hostSamples_.isEmpty() && ms <= hostSamples_.last().toObject().value("elapsed_ms").toInt()))
        return;
    QJsonObject clean{{"elapsed_ms", ms}, {"received_ms", clock_.elapsed()}};
    for (const auto key : {"capture_fps", "acquire_us", "readback_us", "queue_us", "submit_us", "replaced",
                           "encoder_wait_us", "encode_us", "send_delay_us", "cpu_percent", "gpu_percent",
                           "quality_index", "media_round", "monotonic_us"}) {
        const double value = row.value(key).toDouble(-1);
        const auto name = QLatin1String(key);
        const double limit = name == "monotonic_us" ? 1e16 : name.endsWith(QLatin1String("_percent")) ? 100 :
                             name == "quality_index" ? LastTier : name == "capture_fps" ? 1000 : 1e8;
        if (value >= 0 && value <= limit)
            clean.insert(key, value);
    }
    const auto codec = row.value("codec").toString();
    if (QStringList{"H.265 Main 4.1", "H.265 Main 5.1", "H.265 Main 5.2", "H.265 Main 6.1",
                    "H.264 High 5.1", "H.264 High 5.2", "H.264", "VP8"}.contains(codec))
        clean.insert("codec", codec);
    const auto backend = row.value("backend").toString();
    if (QStringList{"NVENC", "QSV", "AMF", "OpenH264", "libvpx"}.contains(backend))
        clean.insert("backend", backend);
    if (clean.contains("capture_fps"))
        hostSamples_.append(clean);
}

void PerformanceTest::load(QJsonObject &fields, VideoPath path)
{
#ifdef Q_OS_WIN
    if (pending_.valid()) {
        if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto result = pending_.get();
        if (pendingDevice_ == path.device) {
            auto &info = host_ ? hostInfo_ : viewerInfo_;
            for (const auto key : {"cpu_percent", "gpu_percent"})
                fields.insert(key, result.take(key));
            auto backend = result.take("vendor_backend");
            if (path.kind == VideoPath::Vendor && !backend.isUndefined())
                fields.insert("backend", backend);
            info = machine();
            for (auto it = result.begin(); it != result.end(); ++it)
                info.insert(it.key(), it.value());
        }
    }
    if (!probe_)
        probe_ = std::make_shared<PerformanceProbe>();
    pendingDevice_ = path.device;
    std::packaged_task<QJsonObject()> task([probe = probe_, device = path.device, sending = host_] {
        return probe->sample(device, sending);
    });
    pending_ = task.get_future();
    QThreadPool::globalInstance()->start(std::move(task));
#else
    Q_UNUSED(fields)
    Q_UNUSED(path)
#endif
}

void PerformanceTest::sample(QJsonObject fields, const VideoProfile &profile, VideoPath path, int quality, int round)
{
    const auto codec = profile.codec;
    if (!active())
        return;
    fields.insert("elapsed_ms", clock_.elapsed());
    fields.insert("monotonic_us", QDeadlineTimer::current(Qt::PreciseTimer).deadlineNSecs() / 1000);
    fields.insert("quality_index", quality);
    fields.insert("media_round", round);
    fields.insert("codec", profile.softwareLevel == 52 ? "H.264 High 5.2" :
                           profile.softwareLevel == 51 ? "H.264 High 5.1" : format(codec));
    load(fields, path);
    // The live counter interval already in progress includes time before Start.
    if (firstInterval_) {
        firstInterval_ = false;
        return;
    }
    if (host_ ? softwareEncoder(codec) : softwareDecoder(codec))
        fields.insert("backend", host_ ? "OpenH264" : "FFmpeg");
    else if (codec == VideoCodec::Vp8Libvpx)
        fields.insert("backend", "libvpx");
    else if (path.kind == VideoPath::Dxva)
        fields.insert("backend", "DXVA");
    if (host_) {
        outgoing_ = fields;
    } else {
        if (!viewerSamples_.isEmpty()) {
            const auto previous = viewerSamples_.last().toObject();
            if (previous.contains("rtt_ms") && fields.contains("rtt_ms") &&
                previous.value("route") == fields.value("route") &&
                fields.value("elapsed_ms").toInt() - previous.value("elapsed_ms").toInt() < 1800)
                fields.insert("rtt_change_ms", qAbs(previous.value("rtt_ms").toDouble() - fields.value("rtt_ms").toDouble()));
        }
        viewerSamples_.append(fields);
    }
}

void PerformanceTest::presentation(double fps, double delayMs, bool gpu, bool dxgi)
{
    if (!active() || host_ || viewerSamples_.isEmpty())
        return;
    auto row = viewerSamples_.last().toObject();
    if (row.contains("gpu_texture"))
        return;
    if (fps >= 0)
        row.insert(dxgi ? "dxgi_present_fps" : "qt_fps", fps);
    if (delayMs >= 0)
        row.insert(dxgi ? "dxgi_present_ms" : "swap_ms", delayMs);
    row.insert("gpu_texture", gpu);
    viewerSamples_.replace(viewerSamples_.size() - 1, row);
}

void PerformanceTest::gap(qint64 us, bool interval)
{
    longestUs_ = std::max(longestUs_, us);
    if (interval && intervals_.size() < 150000)
        intervals_.append(us / 1000.);
    if (us > 50000)
        ++stalls_;
    if (us > 1000000) {
        ++freezes_;
        frozenUs_ += us;
    }
}

void PerformanceTest::presented()
{
    if (host_ || !active())
        return;
    const auto us = clock_.nsecsElapsed() / 1000;
    gap(us - std::max<qint64>(0, lastFrameUs_), lastFrameUs_ >= 0);
    lastFrameUs_ = us;
}

void PerformanceTest::finish(const QString &reason)
{
    if (!active())
        return;
    end_.stop();
    tick_.stop();
    id_.clear();
    probe_.reset();
    pending_ = {};
    if (!host_) {
        const auto us = clock_.nsecsElapsed() / 1000;
        gap(us - std::max<qint64>(0, lastFrameUs_), false);
        report_.insert("duration_ms", us / 1000);
        report_.insert("reason", reason);
        report_.insert("host", hostInfo_);
        report_.insert("viewer", viewerInfo_);
        report_.insert("host_samples", hostSamples_);
        report_.insert("viewer_samples", viewerSamples_);
        report_.insert("submission_interval_ms", distribution(intervals_));
        report_.insert("gaps_over_50ms", stalls_);
        report_.insert("gaps_over_1s", freezes_);
        report_.insert("total_gaps_over_1s_ms", frozenUs_ / 1000.);
        report_.insert("longest_gap_ms", longestUs_ / 1000.);
        const auto base = QDir(directory_).filePath(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-")
                                                   + report_.value("run_id").toString());
        const auto html = renderPerformanceReport(report_);
        const bool jsonOk = save(base + ".json", QJsonDocument(report_).toJson());
        const bool htmlOk = save(base + ".html", html);
        if (htmlOk)
            latest_ = base + ".html";
        if (!jsonOk || !htmlOk)
            status_ = tr("写入失败，请检查磁盘和权限。%1").arg(!jsonOk && !htmlOk ? "HTML / JSON" : !jsonOk ? "JSON" : "HTML");
        else
            status_ = report_.value("complete").toBool() ? tr("测试完成，报告已保存。") : tr("测试未完成，已保存部分报告。");
        intervals_.clear();
        viewerSamples_ = hostSamples_ = {};
        report_ = {};
    }
    emit changed();
}

} // namespace remote
