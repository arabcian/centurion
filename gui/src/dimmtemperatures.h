#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>

inline QJsonObject dimmTemperatures() {
    QJsonObject readings;
    const QDir hwmon(QStringLiteral("/sys/class/hwmon"));
    for (const auto &entry : hwmon.entryList({QStringLiteral("hwmon*")}, QDir::Dirs)) {
        const QString base = hwmon.filePath(entry);
        QFile name(base + "/name");
        if (!name.open(QIODevice::ReadOnly)) continue;
        const auto driver = name.readLine(64).trimmed();
        if (driver != "spd5118" && driver != "jc42") continue;
        const auto device = QFileInfo(base + "/device").canonicalFilePath();
        if (device.isEmpty()) continue;
        QFile input(base + "/temp1_input");
        bool ok = false;
        if (!input.open(QIODevice::ReadOnly)) continue;
        const int milli = input.readLine(32).trimmed().toInt(&ok);
        if (ok && milli >= -55000 && milli <= 150000)
            readings.insert(QFileInfo(device).fileName(), milli / 1000.0);
    }
    return readings;
}
