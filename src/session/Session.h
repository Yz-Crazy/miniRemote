#pragma once

#include "Identity.h"
#include "signaling/Protocol.h"

#include <QDeadlineTimer>
#include <QImage>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QUdpSocket>

class QWebSocket;
class QWebSocketServer;

namespace remote {

class Session : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)
    Q_PROPERTY(QString deviceId READ deviceId NOTIFY changed)
    Q_PROPERTY(QString temporaryPassword READ temporaryPassword NOTIFY changed)
    Q_PROPERTY(QString peerId READ peerId NOTIFY changed)
    Q_PROPERTY(QString localId READ localId CONSTANT)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool ready READ ready CONSTANT)
    Q_PROPERTY(bool previewAvailable READ previewAvailable NOTIFY changed)
    Q_PROPERTY(bool previewRequested READ previewRequested NOTIFY changed)
    Q_PROPERTY(QImage previewFrame READ previewFrame NOTIFY previewFrameChanged)
    Q_PROPERTY(bool hasPreviewFrame READ hasPreviewFrame NOTIFY previewFrameChanged)

public:
    enum Role { Host, Viewer };
    enum State { Idle, Verifying, Waiting, Connected };
    Q_ENUM(State)

    Session(Role role, const QString &directory, QObject *parent = nullptr, int passwordLifetimeMs = 300'000);
    ~Session() override;

    State state() const { return state_; }
    QString status() const { return status_; }
    QString endpoint() const { return endpoint_; }
    QString deviceId() const { return deviceId_; }
    QString temporaryPassword() const;
    QString peerId() const;
    QString localId() const;
    bool listening() const { return server_ != nullptr; }
    bool ready() const { return ready_; }
    bool previewAvailable() const { return previewAvailable_; }
    QImage previewFrame() const { return previewFrame_; }
    bool hasPreviewFrame() const { return !previewFrame_.isNull(); }
    void enablePreview();
    bool previewRequested() const { return state_ == Connected && previewRequested_; }
    bool canSendPreview() const;
    void sendPreview(const QByteArray &jpeg);

    bool startListening(int port);
    Q_INVOKABLE void startListening() { startListening(47821); }
    Q_INVOKABLE bool startListening(const QString &address, int port = 47821);
    Q_INVOKABLE QStringList listenAddresses() const;
    Q_INVOKABLE void stopListening();
    Q_INVOKABLE void refreshPassword();
    Q_INVOKABLE void connectTo(const QString &deviceId, const QString &password);
    Q_INVOKABLE void disconnectPeer();

signals:
    void changed();
    void previewFrameChanged();

private:
    bool renewPassword();
    void clearPassword();
    void answerDiscovery();
    void sendDiscovery();
    void receiveDiscovery();
    void openEndpoint(const QString &address);
    void acceptConnections();
    void attach(QWebSocket *socket);
    void receive(const QString &text);
    void receivePreview(const QByteArray &jpeg);
    void clearPreviewFrame();
    void receiveHello(const QJsonObject &message);
    void receiveRequest(const QJsonObject &message);
    void receiveAuthorization(const QJsonObject &message);
    bool sendSigned(QJsonObject message, const QByteArray &purpose);
    bool send(const QJsonObject &message);
    void transition(State state, const QString &status);
    void connected();
    void refreshHeartbeat();
    void finish(const QString &status, const QString &peerMessage = {});
    bool checkCertificate() const;

    Role role_;
    State state_ = Idle;
    bool ready_ = false;
    bool previewEnabled_ = false;
    bool previewAvailable_ = false;
    bool previewRequested_ = false;
    bool previewInFlight_ = false;
    QImage previewFrame_;
    QTimer previewFrameTimer_;
    QString status_;
    QString endpoint_;
    QLockFile lock_;
    Identity identity_;
    TlsIdentity tls_;
    Transcript transcript_;
    QString deviceId_;
    QByteArray password_;
    const int passwordLifetimeMs_;
    QString targetId_;
    QByteArray discoveryNonce_;
    QList<QHostAddress> discoveryTargets_;
    QHostAddress listenAddress_;
    QHostAddress listenBroadcast_;
    int listenPrefix_ = -1;
    int listenInterface_ = 0;
    QByteArray expectedHostId_;
    QDeadlineTimer passwordDeadline_;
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
