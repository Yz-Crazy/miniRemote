#pragma once

#include "session/Session.h"

#include <QObject>
#include <QStringList>
#include <QVariantMap>

/** Converts shared session snapshots to the QVariant values consumed by QML. */
class SessionPresentation final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap sessionInfo READ sessionInfo NOTIFY changed)
    Q_PROPERTY(QVariantMap performance READ performance NOTIFY performanceChanged)
    Q_PROPERTY(QVariantMap liveStats READ liveStats NOTIFY statsChanged)
    Q_PROPERTY(int state READ state NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)
    Q_PROPERTY(QString listenPort READ listenPort NOTIFY listenPortChanged)
    Q_PROPERTY(QString deviceId READ deviceId CONSTANT)
    Q_PROPERTY(QString temporaryPassword READ temporaryPassword NOTIFY changed)
    Q_PROPERTY(int verificationMode READ verificationMode NOTIFY changed)
    Q_PROPERTY(int refreshPolicy READ refreshPolicy NOTIFY changed)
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
    Q_PROPERTY(bool recoveringVideo READ recoveringVideo NOTIFY changed)
    Q_PROPERTY(bool hasPreviewFrame READ hasPreviewFrame NOTIFY hasPreviewFrameChanged)

public:
    enum State {
        Idle = remote::Session::Idle,
        Verifying = remote::Session::Verifying,
        Waiting = remote::Session::Waiting,
        Connected = remote::Session::Connected
    };
    Q_ENUM(State)
    enum VerificationMode {
        RandomOnly = remote::Session::RandomOnly,
        CustomOnly = remote::Session::CustomOnly,
        EitherCode = remote::Session::EitherCode
    };
    Q_ENUM(VerificationMode)
    enum RefreshPolicy {
        EachSessionEnd = remote::Session::EachSessionEnd,
        RefreshOff = remote::Session::RefreshOff,
        Hourly = remote::Session::Hourly,
        Every12Hours = remote::Session::Every12Hours,
        Every24Hours = remote::Session::Every24Hours
    };
    Q_ENUM(RefreshPolicy)

    explicit SessionPresentation(remote::Session &session, QObject *parent = nullptr);

    QVariantMap sessionInfo() const;
    QVariantMap performance() const;
    Q_INVOKABLE bool startPerformance(int seconds, bool game) { return session_.startPerformance(seconds, game); }
    Q_INVOKABLE void stopPerformance() { session_.performance().finish("stopped"); }
    Q_INVOKABLE void openReports(bool latest);
    QVariantMap liveStats() const;
    int state() const { return static_cast<int>(session_.snapshot().phase); }
    QString status() const { return session_.status(); }
    QString endpoint() const { return session_.endpoint(); }
    QString listenPort() const { return session_.listenPort(); }
    QString deviceId() const { return session_.deviceId(); }
    QString temporaryPassword() const { return session_.temporaryPassword(); }
    int verificationMode() const { return static_cast<int>(session_.verificationMode()); }
    int refreshPolicy() const { return static_cast<int>(session_.refreshPolicy()); }
    bool customPasswordSet() const { return session_.customPasswordSet(); }
    QString peerId() const { return session_.peerId(); }
    QString localId() const { return session_.localId(); }
    bool listening() const { return session_.snapshot().listening; }
    bool ready() const { return session_.snapshot().ready; }
    bool siteMode() const { return session_.siteMode(); }
    bool previewAvailable() const { return session_.snapshot().videoAvailable; }
    bool previewRequested() const { return session_.previewRequested(); }
    bool controlSupported() const { return session_.controlSupported(); }
    bool desktopInput() const { return session_.desktopInput(); }
    bool keyboardAllowed() const { return session_.snapshot().keyboardAllowed; }
    QString inputReleaseReport() const { return session_.inputReleaseReport(); }
    bool controlAllowed() const { return session_.snapshot().inputAllowed; }
    bool audioSupported() const { return session_.audioSupported(); }
    bool shareSystemAudio() const { return session_.shareSystemAudio(); }
    remote::VideoFrame videoFrame() const { return session_.videoFrame(); }
    bool recoveringVideo() const { return session_.recoveringVideo(); }
    void framePresented() { session_.framePresented(); }
    bool hasPreviewFrame() const { return session_.hasPreviewFrame(); }

    Q_INVOKABLE bool rtcVideo() const { return session_.details().rtc; }
    Q_INVOKABLE void disconnectPeer() { session_.disconnectPeer(); }
    Q_INVOKABLE void stopListening() { session_.stopListening(); }
    Q_INVOKABLE void setControlAllowed(bool allowed) { session_.setControlAllowed(allowed); }
    Q_INVOKABLE void setShareSystemAudio(bool enabled) { session_.setShareSystemAudio(enabled); }
    Q_INVOKABLE void connectTo(const QString &deviceId, const QString &password)
    {
        session_.connectTo(remote::ConnectionRequest{deviceId.toStdString(), password.toStdString()});
    }
    Q_INVOKABLE void grantControl(bool keyboard) { session_.grantControl(remote::ControlGrant{true, keyboard}); }
    Q_INVOKABLE bool startListening(const QString &address, const QString &port) { return session_.startListening(address, port); }
    Q_INVOKABLE QStringList listenAddresses() const { return session_.listenAddresses(); }
    Q_INVOKABLE void refreshPassword() { session_.refreshPassword(); }
    Q_INVOKABLE bool setCustomPassword(const QString &password) { return session_.setCustomPassword(password); }
    Q_INVOKABLE bool setVerificationMode(int mode)
    {
        return session_.setVerificationMode(static_cast<remote::Session::VerificationMode>(mode));
    }
    Q_INVOKABLE bool setRefreshPolicy(int policy)
    {
        return session_.setRefreshPolicy(static_cast<remote::Session::RefreshPolicy>(policy));
    }
    Q_INVOKABLE bool requestQuality(int index) { return session_.requestQuality(index); }
    Q_INVOKABLE void tracePresentation(double fps, double swapMs, bool gpuTexture, bool dxgi) const
    {
        session_.tracePresentation(fps, swapMs, gpuTexture, dxgi);
    }
    Q_INVOKABLE void traceFirstSwap(qint64 ms, bool gpuTexture, bool dxgi) const
    {
        session_.traceFirstSwap(ms, gpuTexture, dxgi);
    }
    bool sendInput(const remote::InputEvent &event) { return session_.sendInput(event); }

signals:
    void changed();
    void statsChanged();
    void performanceChanged();
    void listenPortChanged();
    void previewFrameChanged();
    void hasPreviewFrameChanged();

private:
    remote::Session &session_;
    bool hadFrame_;
};
