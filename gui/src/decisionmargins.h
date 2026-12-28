#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStringList>
#include <cmath>

namespace decisionmargins {
inline constexpr double DEFAULT = 0.016, MIN = 0.001, MAX = 0.200;
inline bool valid(double n) { return std::isfinite(n) && n >= MIN && n <= MAX; }
inline double value(const QJsonValue &v) { return v.isDouble() && valid(v.toDouble()) ? v.toDouble() : DEFAULT; }
/// What a score trace written before traces named their margin was decided with.
inline constexpr double UNRECORDED = 0.03;
/// The margin a trace was decided with. Not limited to MAX: Autotune doubles it for a setting the goal touches only on the side.
inline double recorded(const QJsonValue &v) { const double n = v.toDouble(); return std::isfinite(n) && n > 0 ? n : UNRECORDED; }
inline QJsonObject settings() {
    const auto saved = QJsonDocument::fromJson(QSettings().value(QStringLiteral("autotune/decision_margins")).toByteArray()).object();
    return {{"estimate", value(saved.value("estimate"))}, {"measured", value(saved.value("measured"))}};
}
/// Whether Autotune may choose a setting no benchmark sees on a researched estimate.
inline bool estimates() { return QSettings().value(QStringLiteral("autotune/estimates"), true).toBool(); }
inline QStringList calibrationArgs(double margin) {
    return margin == DEFAULT ? QStringList{} : QStringList{QStringLiteral("--measured-margin"), QString::number(margin, 'g', 12)};
}
}
