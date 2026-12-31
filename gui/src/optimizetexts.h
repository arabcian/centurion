#pragma once
// The texts Optimizations makes from an answer of the helper. `d`: the whole answer of "describe".
#include "calibrationjobstatus.h"
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace optimizetexts {

/// "PL1 80W · CPU temp 95°C"; empty without a known limit.
QString firmwareLimits(const QJsonObject &d);
/// One line for each swap device.
QStringList swapTiers(const QJsonObject &d);
/// Conflicts, firmware limits and swap tiers, one line each.
QString conflictReport(const QJsonObject &d);
/// The CCDs, or the P- and E-cores, as rich text.
QString topologyText(const QJsonObject &topology);
/// More about the live value of the setting `key`; `o`: its row in the answer.
QString liveTip(const QString &key, bool available, const QString &current, const QJsonObject &o);

/// What an active calibration or verification does now.
QString runningCalibration(const calibrationjob::Status &job);
struct CalibrationText { QString text, toolTip; };
/// Without an active run. `st` and `flag`: the status files of a calibration at boot.
CalibrationText calibrationText(const calibrationjob::Status &job, const QJsonObject &st, const QJsonObject &flag, bool studio);

}  // namespace optimizetexts
