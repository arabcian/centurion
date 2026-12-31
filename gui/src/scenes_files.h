#pragma once
// Reading and writing the small JSON files of the scenes, for the parts of scenes.cpp.
#include <QJsonObject>
#include <QString>

namespace scenes {

/// The object in `path`; empty when it is missing, too large or not one.
QJsonObject readObject(const QString &path);
bool writeObject(const QString &path, const QJsonObject &o, QString *err);

}  // namespace scenes
