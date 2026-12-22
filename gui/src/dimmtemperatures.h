#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QMap>
#include <optional>

struct DimmReading {
    double celsius = 0;
    std::optional<double> max, crit;       // the module's own limits
    std::optional<bool> maxAlarm, critAlarm;
};

/// Every memory module sensor, by its I2C device name. `details` also reads the limits and alarm bits. The spd5118 driver
/// clears a set alarm bit when it is read, so ask for them only where they are shown.
inline QMap<QString, DimmReading> dimmReadings(bool details, const QString &root = {}) {
    QMap<QString, DimmReading> readings;
    const QDir hwmon(root + QStringLiteral("/sys/class/hwmon"));
    for (const auto &entry : hwmon.entryList({QStringLiteral("hwmon*")}, QDir::Dirs)) {
        const QString base = hwmon.filePath(entry);
        QFile name(base + "/name");
        if (!name.open(QIODevice::ReadOnly)) continue;
        const auto driver = name.readLine(64).trimmed();
        if (driver != "spd5118" && driver != "jc42") continue;
        const auto device = QFileInfo(base + "/device").canonicalFilePath();
        if (device.isEmpty()) continue;
        const auto number = [&base](const char *file) -> std::optional<int> {
            QFile input(base + QLatin1String(file));
            bool ok = false;
            if (!input.open(QIODevice::ReadOnly)) return {};
            const int value = input.readLine(32).trimmed().toInt(&ok);
            return ok ? std::optional(value) : std::nullopt;
        };
        const auto celsius = [&number](const char *file) -> std::optional<double> {
            const auto milli = number(file);
            return milli && *milli >= -55000 && *milli <= 150000 ? std::optional(*milli / 1000.0) : std::nullopt;
        };
        const auto now = celsius("/temp1_input");
        if (!now) continue;
        DimmReading reading{*now, {}, {}, {}, {}};
        if (details) {
            reading.max = celsius("/temp1_max");
            reading.crit = celsius("/temp1_crit");
            if (const auto alarm = number("/temp1_max_alarm")) reading.maxAlarm = *alarm != 0;
            if (const auto alarm = number("/temp1_crit_alarm")) reading.critAlarm = *alarm != 0;
        }
        readings.insert(QFileInfo(device).fileName(), reading);
    }
    return readings;
}

inline QJsonObject dimmTemperatures() {
    QJsonObject out;
    const auto readings = dimmReadings(false);
    for (auto it = readings.cbegin(); it != readings.cend(); ++it) out.insert(it.key(), it->celsius);
    return out;
}
