#pragma once

#include "core/Identity.h"
#include "core/InputAuthorization.h"
#include "api/VideoQuality.h"
#include "api/Connection.h"
#include "api/SessionDetails.h"
#include "api/SessionState.h"
#include "api/SessionStats.h"
#include "api/VideoFrame.h"
#include "core/VideoQualityState.h"
#include "input/DesktopKeyboard.h"
#include "input/DesktopMouse.h"
#include "media/CaptureTiming.h"
#include "rtc/VideoPeer.h"
#include "core/Protocol.h"
#include "core/SessionLifecycle.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QUdpSocket>
#include <QVariantMap>
#include <atomic>
#include <functional>

class QThread;
class QWebSocket;
class QWebSocketServer;

namespace remote {

class Session : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)
    Q_PROPERTY(QString listenPort READ listenPort NOTIFY listenPortChanged)
    Q_PROPERTY(QString deviceId READ deviceId CONSTANT)
    Q_PROPERTY(QString temporaryPassword READ temporaryPassword NOTIFY changed)
    Q_PROPERTY(VerificationMode verificationMode READ verificationMode NOTIFY changed)
    Q_PROPERTY(RefreshPolicy refreshPolicy READ refreshPolicy NOTIFY changed)
    Q_PROPERTY(bool customPasswordSet READ customPasswordSet NOTIFY changed)
    Q_PROPERTY(QString peerId READ peerId NOTIFY changed)
    Q_PROPERTY(QString localId READ localId CONSTANT)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool ready READ ready CONSTANT)
    Q_PROPERTY(bool siteMode READ siteMode CONSTANT)
    Q_PROPERTY(bool previewAvailable READ previewAvailable NOTIFY changed)
    Q_PROPERTY(bool previewRequested READ previewRequested NOTIFY changed)
    Q_PROPERTY(bool controlSupported READ controlSupported NOTIFY changed)
    Q_PROPERTY(bool desktopInput READ desktopInput CONSTANT)
    Q_PROPERTY(bool keyboardAllowed READ keyboardAllowed NOTIFY changed)
    Q_PROPERTY(QString inputReleaseReport READ inputReleaseReport NOTIFY changed)
    Q_PROPERTY(bool controlAllowed READ controlAllowed WRITE setControlAllowed NOTIFY changed)
    Q_PROPERTY(bool audioSupported READ audioSupported NOTIFY changed)
    Q_PROPERTY(bool shareSystemAudio READ shareSystemAudio WRITE setShareSystemAudio NOTIFY changed)
    Q_PROPERTY(remote::PreviewFrame previewFrame READ displayFrame NOTIFY previewFrameChanged)
    Q_PROPERTY(bool hasPreviewFrame READ hasPreviewFrame NOTIFY previewFrameChanged)
    Q_PROPERTY(QVariantMap sessionInfo READ sessionInfo NOTIFY changed)
    Q_PROPERTY(QVariantMap liveStats READ liveStats NOTIFY statsChanged)

public:
    enum Role { Host, Viewer };
    enum State { Idle, Verifying, Waiting, Connected };
    Q_ENUM(State)
    enum VerificationMode { RandomOnly, CustomOnly, EitherCode };
    Q_ENUM(VerificationMode)
    enum RefreshPolicy { EachSessionEnd = -1, RefreshOff = 0, Hourly = 1, Every12Hours = 12, Every24Hours = 24 };
    Q_ENUM(RefreshPolicy)

    Session(Role role, const QString &directory, QObject *parent = nullptr, int refreshHourMs = 3'600'000);
    ~Session() override;

    State state() const { return static_cast<State>(lifecycle_.phase()); }
    SessionSnapshot snapshot() const;
    VideoFrame videoFrame() const;
    QString status() const { return status_; }
    QString endpoint() const { return endpoint_; }
    QString listenPort() const { return listenPort_; }
    QString deviceId() const { return deviceId_; }
    QString temporaryPassword() const;
    VerificationMode verificationMode() const { return verification_.mode; }
    RefreshPolicy refreshPolicy() const { return verification_.policy; }
    bool customPasswordSet() const { return !verification_.customKey.isEmpty(); }
    QString peerId() const;
    QString localId() const;
    bool listening() const { return server_ != nullptr; }
    bool ready() const { return ready_; }
    bool siteMode() const { return !sitePeers_.isEmpty(); }
    bool previewAvailable() const { return previewAvailable_; }
    PreviewFrame displayFrame() const { return previewFrame_; }
    QImage previewFrame() const { return previewFrame_.image(); }
    bool hasPreviewFrame() const { return !previewFrame_.isNull(); }
    QVariantMap sessionInfo() const;
    SessionDetails details() const;
    SessionStats stats() const { return liveStats_; }
    QVariantMap liveStats() const;
    Q_INVOKABLE void tracePresentation(double fps, double swapMs, bool gpuTexture) const;
    Q_INVOKABLE void traceFirstSwap(qint64 clickToFirstSwapMs, bool gpuTexture) const;
    void setCaptureMethod(const QString &method);
    void enablePreview();
    bool previewRequested() const { return state() == Connected && previewRequested_; }
    bool canSendPreview() const;
    bool canTakeCapture();
    void sendPreview(const QByteArray &jpeg);
    void setVideoFactory(VideoPeer::Factory factory);
    using InputReceiver = std::function<void(const InputEvent &)>;
    bool setInputReceiver(InputReceiver receiver);
    bool setDesktopInput(DesktopMouse::Send mouse, DesktopKeyboard::Send keyboard);
    bool desktopInput() const { return desktopMouse_.has_value(); }
    bool controlSupported() const { return role_ == Host && usesVideo() && previewEnabled_; }
    bool controlAllowed() const { return inputAuthorization_.sessionInputAllowed(); }
    bool keyboardAllowed() const { return inputAuthorization_.sessionKeyboardAllowed(); }
    QString inputReleaseReport() const { return inputReleaseReport_; }
    Q_INVOKABLE void grantControl(bool keyboard);
    void grantControl(const ControlGrant &grant);
    void setControlAllowed(bool allowed);
    bool sendInput(const InputEvent &event);
    using AudioDriver = std::function<QString(VideoPeer &, const QHostAddress &, const std::function<bool()> &)>;
    void setAudioDriver(AudioDriver driver);
    bool audioSupported() const { return usesVideo() && bool(audioDriver_); }
    bool shareSystemAudio() const { return shareSystemAudio_; }
    void setShareSystemAudio(bool enabled);
    bool usesVideo() const { return videoFactory_.capabilities && videoFactory_.create; }
    const VideoQuality &videoQuality() const { return VideoQualities[qualityState_.currentTier()]; }
    Q_INVOKABLE bool requestQuality(int index);
    bool hardwareEncoding() const { return role_ == Host && videoProfile_.codec == VideoCodec::H264Hardware; }
    void submitVideo(const CaptureFrame &image, const CaptureTiming &timing);
    void captureFailed(const QString &reason);

    bool startListening(int port);
    bool startListening(const QString &address, int port);
    Q_INVOKABLE bool startListening(const QString &address, const QString &portText);
    Q_INVOKABLE QStringList listenAddresses() const;
    Q_INVOKABLE void stopListening();
    Q_INVOKABLE void refreshPassword();
    Q_INVOKABLE bool setVerificationMode(VerificationMode mode);
    Q_INVOKABLE bool setRefreshPolicy(RefreshPolicy policy);
    Q_INVOKABLE bool setCustomPassword(const QString &code);
    Q_INVOKABLE void connectTo(const QString &deviceId, const QString &password);
    void connectTo(const ConnectionRequest &request);
    Q_INVOKABLE void disconnectPeer();

signals:
    void stopCapture();
    void resumeCapture();
    void listenPortChanged();
    void changed();
    void previewFrameChanged();
    void statsChanged();

private:
    struct VerificationSettings {
        VerificationMode mode = RandomOnly;
        RefreshPolicy policy = EachSessionEnd;
        QString temporaryCode;
        QByteArray temporaryKey;
        QByteArray customKey;
        qint64 generatedAt = 0;
        bool refreshAfterSession = false;
    };

    struct SitePeer {
        QHostAddress address;
        QByteArray fingerprint;
    };

    bool loadSiteDirectory(const QString &path);
    bool loadVerification();
    bool saveVerification(VerificationSettings settings);
    bool renewPassword();
    qint64 refreshRemainingMs() const;
    void scheduleRefresh();
    QList<QByteArray> activeVerificationKeys() const;
    void answerDiscovery();
    void sendDiscovery();
    void receiveDiscovery();
    void openEndpoint(const QString &address);
    void acceptConnections();
    void attach(QWebSocket *socket);
    void receive(const QString &text);
    void receivePreview(const QByteArray &jpeg);
    void startVideo();
    void sampleStats();
    void traceVideo(const char *event, QJsonObject fields = {}) const;
    bool stopInput(const char *trigger, QDeadlineTimer started = QDeadlineTimer::current(Qt::PreciseTimer));
    void startAudio();
    void stopAudio();
    void pollVideo();
    void receiveMedia();
    bool receiveVideoDescription(const QJsonObject &message);
    bool sendQuality(const QString &type, int index);
    bool receiveQuality(const QJsonObject &message);
    void clearPreviewFrame();
    void receiveHello(const QJsonObject &message);
    void receiveRequest(const QJsonObject &message);
    void receiveAuthorization(const QJsonObject &message);
    bool sendSigned(QJsonObject message, const QByteArray &purpose);
    bool send(const QJsonObject &message);
    void transition(State state, const QString &status);
    void connected();
    void refreshHeartbeat();
    void finish(const QString &status, const QString &peerMessage = {}, const char *trigger = "session_end",
                QDeadlineTimer started = QDeadlineTimer::current(Qt::PreciseTimer));
    bool checkCertificate() const;

    Role role_;
    SessionLifecycle lifecycle_;
    bool ready_ = false;
    bool previewEnabled_ = false;
    bool previewAvailable_ = false;
    bool previewRequested_ = false;
    bool previewInFlight_ = false;
    PreviewFrame previewFrame_;
    QTimer previewFrameTimer_;
    QString captureMethod_;
    SessionDetails hostDetails_;
    SessionStats liveStats_;
    QTimer statsTimer_;
    QElapsedTimer statsClock_;
    const bool videoTrace_ = qEnvironmentVariableIntValue("MINIREMOTE_VIDEO_TRACE") == 1;
    RemoteVideoStats previousStats_;
    struct StageTime {
        qint64 totalUs = 0;
        int samples = 0;
        void add(qint64 us)
        {
            if (us >= 0) {
                totalUs += us;
                ++samples;
            }
        }
    };
    struct {
        StageTime acquire, readback, queue, submit;
        int replaced = 0;
    } captureStats_;
    QJsonObject hostTiming_;
    int receivedFrames_ = 0;
    qint64 jpegBytes_ = 0;
    qint64 jpegDecodeNs_ = 0;
    qint64 pongMs_ = -1;
    VideoPeer::Factory videoFactory_;
    VideoCodecs requestedDecoders_;
    VideoProfile videoProfile_;
    std::unique_ptr<VideoPeer> video_;
    InputReceiver inputReceiver_;
    std::optional<DesktopMouse> desktopMouse_;
    std::optional<DesktopKeyboard> desktopKeyboard_;
    bool desktopFrameSent_ = false;
    bool waitingForEncoder_ = false;
    InputStream inputStream_;
    InputAuthorization inputAuthorization_;
    QString inputReleaseReport_;
    AudioDriver audioDriver_;
    bool shareSystemAudio_ = false;
    std::unique_ptr<QThread> audioThread_;
    std::atomic<qint64> audioDeadline_{0};
    QString audioError_;
    QTimer videoTimer_;
    QDeadlineTimer videoDeadline_;
    bool localDescriptionSent_ = false;
    bool remoteDescriptionSet_ = false;
    bool videoReady_ = false;
    qint64 authorizationMonotonicUs_ = -1;
    VideoQualityState qualityState_;
    QDeadlineTimer qualityDeadline_;
    int videoKbps_ = -1;
    QString status_;
    QString endpoint_;
    QLockFile lock_;
    Identity identity_;
    TlsIdentity tls_;
    Transcript transcript_;
    QString deviceId_;
    const QString listenPortPath_;
    QString listenPort_ = QStringLiteral("47821");
    const QString verificationPath_;
    VerificationSettings verification_;
    QByteArray viewerVerificationKey_;
    const int refreshHourMs_;
    QString targetId_;
    QHash<QString, SitePeer> sitePeers_;
    QByteArray discoveryNonce_;
    QList<QHostAddress> discoveryTargets_;
    QHostAddress listenAddress_;
    QHostAddress listenBroadcast_;
    int listenPrefix_ = -1;
    int listenInterface_ = 0;
    QByteArray expectedHostId_;
    QDeadlineTimer heartbeatDeadline_;
    QWebSocketServer *server_ = nullptr;
    QWebSocket *socket_ = nullptr;
    QUdpSocket discovery_;
    QTimer discoveryTimer_;
    QTimer passwordTimer_;
    QTimer phaseTimer_;
    QTimer heartbeat_;
    QTimer watchdog_;
};

} // namespace remote
