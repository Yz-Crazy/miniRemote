#pragma once

#include "rtc/VideoPeer.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
#include <future>

namespace remote {

class PerformanceProbe;

class PerformanceTest : public QObject {
    Q_OBJECT
public:
    PerformanceTest(bool host, const QString &directory);
    bool active() const { return !id_.isEmpty(); }
    int remaining() const;
    QString status() const { return status_; }
    QString directory() const { return directory_; }
    QString latest() const { return latest_; }

    bool start(int seconds, bool game, const QString &session, const QString &attempt, bool local);
    void finish(const QString &reason);
    QJsonObject heartbeat() const;
    void receive(const QJsonObject &data, bool ready);
    void sample(QJsonObject fields, const VideoProfile &profile, VideoPath path, int quality, int round);
    void presented();
    void presentation(double fps, double delayMs, bool gpu, bool dxgi);

signals:
    void changed();

private:
    void begin(const QString &id, int seconds);
    void load(QJsonObject &fields, VideoPath path);
    void gap(qint64 us, bool interval);

    const bool host_;
    const QString directory_;
    QString id_, status_, latest_;
    QElapsedTimer clock_;
    QTimer end_, tick_;
    int seconds_ = 0;
    bool firstInterval_ = true;
    QJsonObject report_, outgoing_, viewerInfo_, hostInfo_;
    QJsonArray hostSamples_, viewerSamples_;
    qint64 lastFrameUs_ = -1, longestUs_ = 0, frozenUs_ = 0;
    int stalls_ = 0, freezes_ = 0;
    QList<double> intervals_;
    std::shared_ptr<PerformanceProbe> probe_;
    std::future<QJsonObject> pending_;
    quint64 pendingDevice_ = 0;
};

} // namespace remote
