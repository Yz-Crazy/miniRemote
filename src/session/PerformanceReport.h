#pragma once

#include <QJsonObject>
#include <QList>

namespace remote {

QJsonObject distribution(QList<double> &values);
QByteArray renderPerformanceReport(QJsonObject &report);

} // namespace remote
