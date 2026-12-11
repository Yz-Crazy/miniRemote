#pragma once

#include "Identity.h"
#include "signaling/Protocol.h"

#include <QDeadlineTimer>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QTimer>

class QWebSocket;
class QWebSocketServer;

namespace remote {

class Session : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)
    Q_PROPERTY(QString invitation READ invitation NOTIFY changed)
    Q_PROPERTY(QString peerId READ peerId NOTIFY changed)
    Q_PROPERTY(QString localId READ localId CONSTANT)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool paired READ paired NOTIFY changed)
    Q_PROPERTY(bool ready READ ready CONSTANT)

public:
    enum Role { Host, Viewer };
    enum State { Idle, Verifying, Waiting, Connected };
    Q_ENUM(State)

    Session(Role role, const QString &directory, QObject *parent = nullptr);
    ~Session() override;

    State state() const { return state_; }
    QString status() const { return status_; }
    QString endpoint() const { return endpoint_; }
    QString invitation() const;
    QString peerId() const;
    QString localId() const;
    bool listening() const { return server_ != nullptr; }
    bool paired() const { return !peerKey_.isEmpty(); }
    bool ready() const { return ready_; }

    bool startListening(int port);
    Q_INVOKABLE void startListening() { startListening(47821); }
    Q_INVOKABLE bool startListening(const QString &address, int port = 47821);
    Q_INVOKABLE QStringList listenAddresses() const;
    Q_INVOKABLE void stopListening();
    Q_INVOKABLE void createInvitation();
    Q_INVOKABLE void connectTo(const QString &endpoint, const QString &invitation);
    Q_INVOKABLE void approve();
    Q_INVOKABLE void deny();
    Q_INVOKABLE void disconnectPeer();
    Q_INVOKABLE void forgetPeer();

signals:
    void changed();

private:
    bool readPeer();
    bool savePeer(const QByteArray &key, const QByteArray &pin);
    void acceptConnections();
    void attach(QWebSocket *socket);
    void receive(const QString &text);
    void receiveHello(const QJsonObject &message);
    void receiveRequest(const QJsonObject &message);
    void receiveApproval(const QJsonObject &message);
    bool sendSigned(QJsonObject message, const QByteArray &purpose);
    bool send(const QJsonObject &message);
    void transition(State state, const QString &status);
    void connected();
    void refreshHeartbeat();
    void finish(const QString &status, const QString &peerMessage = {});
    void clearInvitation();
    bool checkCertificate() const;

    Role role_;
    State state_ = Idle;
    bool ready_ = false;
    QString status_;
    QString endpoint_;
    QString trustPath_;
    QLockFile lock_;
    Identity identity_;
    TlsIdentity tls_;
    QByteArray peerKey_;
    QByteArray peerPin_;
    Transcript transcript_;
    Invitation invitation_;
    QByteArray expectedHostId_;
    QDeadlineTimer invitationDeadline_;
    QDeadlineTimer heartbeatDeadline_;
    QWebSocketServer *server_ = nullptr;
    QWebSocket *socket_ = nullptr;
    QTimer invitationTimer_;
    QTimer phaseTimer_;
    QTimer heartbeat_;
    QTimer watchdog_;
};

} // namespace remote
