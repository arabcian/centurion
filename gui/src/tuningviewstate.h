#pragma once
#include <QString>
#include <QJsonValue>
#include <QVariant>
namespace tuningview {
inline QString valueText(const QJsonValue &v) {
    if (v.isString()) return v.toString();
    if (v.isDouble()) return QString::number(v.toVariant().toLongLong());
    return {};
}
} // namespace tuningview
