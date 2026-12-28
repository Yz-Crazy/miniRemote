#include "PerformanceReport.h"
#include "api/VideoQuality.h"

#include <QJsonArray>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace remote {

QJsonObject distribution(QList<double> &values)
{
    if (values.empty())
        return {};
    std::sort(values.begin(), values.end());
    const auto percentile = [&](int p) { return values[(p * values.size() + 99) / 100 - 1]; };
    return {{"count", values.size()}, {"mean", std::accumulate(values.begin(), values.end(), 0.) / values.size()},
            {"p50", percentile(50)}, {"p95", percentile(95)}, {"max", values.last()}};
}

namespace {

QString number(QJsonValue v)
{
    return v.isDouble() ? QString::number(v.toDouble(), 'f', 2) : QStringLiteral("—");
}

QString text(const QJsonObject &obj, const char *key)
{
    return obj.value(key).toString("—").toHtmlEscaped();
}

QString plot(const QJsonArray &rows, const char *key, double peak, double duration)
{
    QString path;
    double last = -10000;
    for (const auto value : rows) {
        const auto row = value.toObject();
        const auto y = row.value(key);
        if (!y.isDouble())
            continue;
        const auto ms = row.value("elapsed_ms").toDouble();
        path += QString("%1%2 %3 ").arg(ms - last > 1800 ? "M" : "L")
                    .arg(300 * ms / duration, 0, 'f', 1).arg(32 - 30 * y.toDouble() / peak, 0, 'f', 1);
        last = ms;
    }
    return "<svg viewBox='0 0 300 34' preserveAspectRatio='none'><path d='" + path + "'/></svg>";
}

QString profile(const QJsonObject &machine, const QJsonArray &rows, bool host)
{
    QStringList codecs, tiers, sizes, routes;
    for (const auto value : rows) {
        const auto row = value.toObject();
        for (const auto key : {"codec", "backend"})
            if (row.contains(key))
                codecs.append(text(row, key));
        if (row.contains("route"))
            routes.append(text(row, "route"));
        const auto index = row.value("quality_index").toInt(-1);
        if (index >= 0 && index <= LastTier) {
            const auto &q = VideoQualities[index];
            tiers.append(QString("%1p%2").arg(q.limit.height).arg(q.fps));
        }
        if (row.value("width").toInt() > 0)
            sizes.append(QString("%1×%2").arg(row.value("width").toInt()).arg(row.value("height").toInt()));
    }
    for (auto *list : {&codecs, &tiers, &sizes, &routes})
        list->removeDuplicates();
    QString line = "<section><b>" + QString(host ? "被控端 · 编码" : "主控端 · 解码") + "</b><p>"
        + text(machine, "system") + " · v" + text(machine, "version") + "<br>" + text(machine, "cpu")
        + "<br>" + text(machine, "gpu") + (machine.value("gpu_role") == "primary" ? "（默认适配器）" : "")
        + "<br>驱动 " + text(machine, "driver") + "</p><strong>" + codecs.join(" · ") + "</strong><br>目标 "
        + tiers.join(" / ");
    if (!host)
        line += "<br>接收 " + sizes.join(" / ") + " · " + routes.join(" / ");
    return line + "</section>";
}

struct Metric { bool host; const char *key; const char *name; };

constexpr Metric metrics[] = {
    {true, "capture_fps", "采集提交 · fps"}, {false, "receive_fps", "接收 · fps"},
    {false, "dxgi_present_fps", "DXGI 提交 · fps"}, {false, "qt_fps", "Qt 换帧 · fps"},
    {false, "rtt_ms", "网络 RTT · ms"}, {false, "loss_percent", "丢包 · %"},
    {false, "rtt_change_ms", "相邻 RTT 变化 · ms"},
    {false, "video_mbps", "视频码率 · Mbps"}, {false, "jitter_buffer_ms", "抖动缓冲 · ms"},
    {true, "acquire_us", "等待采集 · μs"}, {true, "readback_us", "回读缩放 · μs"},
    {true, "queue_us", "采集排队 · μs"}, {true, "submit_us", "转换提交 · μs"},
    {true, "encoder_wait_us", "硬编排队 · μs"}, {true, "encode_us", "编码 · μs"},
    {true, "send_delay_us", "每包发送等待 · μs"}, {false, "decode_ms", "解码 · ms"},
    {false, "sink_wait_ms", "解码后排队 · ms"}, {false, "dxgi_present_ms", "接帧至提交 · ms"},
    {false, "swap_ms", "接帧至换帧 · ms"}, {true, "cpu_percent", "被控 CPU · %"},
    {true, "gpu_percent", "被控 GPU · %"}, {false, "cpu_percent", "主控 CPU · %"},
    {false, "gpu_percent", "主控 GPU · %"}
};

} // namespace

QByteArray renderPerformanceReport(QJsonObject &report)
{
    const auto host = report.value("host_samples").toArray();
    const auto viewer = report.value("viewer_samples").toArray();
    const auto reason = report.value("reason").toString();
    const auto duration = std::max(1., report.value("duration_ms").toDouble());
    const auto covered = [duration](const QJsonArray &rows) {
        int last = 0;
        for (const auto row : rows) {
            const auto ms = row.toObject().value("elapsed_ms").toInt();
            if (ms - last > 2500)
                return false;
            last = ms;
        }
        return !rows.isEmpty() && last >= duration - 2500;
    };
    const bool complete = reason == "completed" && covered(host) && covered(viewer);
    report.insert("complete", complete);
    report.insert("physical_display_fps", "NOT_RUN");
    report.insert("physical_input_latency", "NOT_RUN");
    report.insert("A3", "NOT_RUN");

    QString table;
    QJsonObject summary;
    for (const auto &metric : metrics) {
        const auto &rows = metric.host ? host : viewer;
        QList<double> values;
        for (const auto row : rows) {
            const auto value = row.toObject().value(metric.key);
            if (value.isDouble())
                values.append(value.toDouble());
        }
        const auto stats = distribution(values);
        if (!stats.isEmpty())
            summary.insert(QString(metric.host ? "host_" : "viewer_") + metric.key, stats);
        table += QString("<tr><td>%1</td><td>%2</td>").arg(metric.name).arg(values.size());
        for (const auto key : {"mean", "p50", "p95", "max"})
            table += "<td>" + number(stats.value(key)) + "</td>";
        table += "<td>" + (values.size() < 2 ? QStringLiteral("—") :
                          plot(rows, metric.key, std::max(0.01, values.last()), duration)) + "</td></tr>";
    }
    report.insert("summary", summary);
    const auto intervals = report.value("submission_interval_ms").toObject();
    QStringList notes;
    if (!complete)
        notes << (reason == "disconnected" ? "连接已结束，保留断开前的样本。" :
                  reason == "stopped" ? "已提前结束，保留现有样本。" : "双端样本覆盖不足，请检查两端版本和连接。");
    if (report.value("local_peer").toBool())
        notes << "本机回环，仅用于功能检查。";
    if (report.value("gaps_over_1s").toInt())
        notes << "存在超过 1 秒的提交空档，请结合静止画面、窗口最小化与视频恢复情况排查。";
    const auto p95 = [&](const char *key) { return summary.value(key).toObject().value("p95").toDouble(); };
    if (p95("viewer_loss_percent") > 0)
        notes << "检测到丢包，建议对照 RTT 和抖动缓冲曲线。";
    if (p95("host_cpu_percent") >= 90 || p95("viewer_cpu_percent") >= 90 ||
        p95("host_gpu_percent") >= 90 || p95("viewer_gpu_percent") >= 90)
        notes << "至少一端 CPU 或 GPU 负载 p95 达到 90%，请对照编解码耗时。";
    bool recovered = false, software = false;
    for (const auto &rows : {host, viewer}) {
        for (const auto value : rows) {
            const auto row = value.toObject();
            recovered |= row.value("media_round").toInt() > 0;
            software |= row.value("backend") == "OpenH264" || row.value("backend") == "FFmpeg";
        }
    }
    if (recovered)
        notes << "会话发生过视频恢复，具体媒体轮次见 JSON。";
    if (software)
        notes << "本次使用了 H.264 软件编解码，实际档位见各端采样记录。";
    if (!summary.contains("host_gpu_percent") || !summary.contains("viewer_gpu_percent"))
        notes << "部分 GPU 负载不可用，请检查 GPU 性能计数器或延长采样时间。";
    if (notes.isEmpty())
        notes << "未触发提交长空档、持续丢包或高负载提示。";
    report.insert("findings", QJsonArray::fromStringList(notes));

    QString html = R"HTML(<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>miniRemote · 双机性能报告</title><style>
body{background:#f3f6fa;color:#162536;font:15px/1.65 'Segoe UI','Microsoft YaHei',sans-serif;margin:3vw auto;padding:0 3vw;max-width:1080px}
header{border-top:5px solid #08786b}h1{margin:14px 0 2px}h2{font-size:19px;margin:26px 0 10px}
p,small{color:#4b6273}b,strong{color:#066655}div{display:grid;grid-template-columns:repeat(auto-fit,minmax(285px,1fr));gap:14px}
section,article{background:white;border:1px solid #d9e2e8;border-radius:12px;padding:18px;overflow-wrap:anywhere}
article{overflow-x:auto;padding:0}table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums;white-space:nowrap}
td,th{padding:8px 12px;text-align:right;border-bottom:1px solid #e6ebf1}th{background:#173046;color:white}
td:first-child,th:first-child{text-align:left}td:last-child{width:30%;min-width:120px}tr:hover{background:#f0fbf7}
svg{width:100%;height:30px;display:block;background:#f3f8fa}path{fill:none;stroke:#008978;stroke-width:1.6;vector-effect:non-scaling-stroke}
</style><header><h1>双机性能报告</h1>)HTML";
    html += QString("<b>%1 · %2</b>　%3　%4 秒 / %5 秒　被控 %6 份 · 主控 %7 份</header>")
        .arg(complete ? "采样完成" : "部分报告", report.value("scene") == "game" ? "游戏" : "桌面",
             text(report, "started_utc"), number(duration / 1000.))
        .arg(report.value("requested_seconds").toInt()).arg(host.size()).arg(viewer.size());
    html += "<h2>诊断提示</h2><section>" + notes.join("<br>") + "</section><h2>设备与视频路径</h2><div>"
        + profile(report.value("host").toObject(), host, true)
        + profile(report.value("viewer").toObject(), viewer, false) + "</div>";
    html += QString("<h2>应用提交与换帧</h2><section>帧间隔 p95 <b>%1 ms</b>　最长空档 %2 ms　"
                    "超过 50 ms 共 %3 次，其中超过 1 秒共 %4 次，合计 %5 ms。</section>")
        .arg(number(intervals.value("p95")), number(report.value("longest_gap_ms")))
        .arg(report.value("gaps_over_50ms").toInt()).arg(report.value("gaps_over_1s").toInt())
        .arg(number(report.value("total_gaps_over_1s_ms")));
    html += "<h2>分段性能</h2><article><table><tr><th>指标</th><th>样本</th><th>均值</th><th>p50</th>"
            "<th>p95</th><th>最大值</th><th>趋势 · 各行独立刻度</th></tr>" + table +
            "</table></article><p>按各端本地经过时间绘制，约每秒一个区间。缺失值不计入统计。"
            "CPU 为系统负载，GPU 为整机最忙引擎。提交空档包含首尾等待。"
            "实际显示帧率与输入到屏幕的物理延迟需外部测量，A3 验收为 NOT_RUN。</p>"
            "<small>miniRemote · " + text(report, "run_id") + "</small></html>";
    return html.toUtf8();
}

} // namespace remote
