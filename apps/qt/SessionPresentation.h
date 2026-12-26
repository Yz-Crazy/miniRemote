#pragma once

#include "session/Session.h"

#include <QObject>
#include <QVariantMap>

/** Converts shared session snapshots to the QVariant values consumed by QML. */
class SessionPresentation final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap sessionInfo READ sessionInfo NOTIFY changed)
    Q_PROPERTY(QVariantMap liveStats READ liveStats NOTIFY statsChanged)

public:
    explicit SessionPresentation(remote::Session &session, QObject *parent = nullptr);

    QVariantMap sessionInfo() const;
    QVariantMap liveStats() const;

signals:
    void changed();
    void statsChanged();

private:
    remote::Session &session_;
};
