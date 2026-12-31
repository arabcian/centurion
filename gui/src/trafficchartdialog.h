#pragma once
// Network Protection → Traffic → Daily Traffic Charts: the recorded daily totals of a program as a curve and a table.
#include "traffic.h"

class QWidget;

namespace trafficcharts {

inline constexpr int DAYS_SHOWN = 30;  // the newest days, here and in the list of the Traffic tab

/// `valid`: the ledger could be read. The window shows the days as they were when it opened.
void show(QWidget *parent, const TrafficDays &captured, bool valid);

}  // namespace trafficcharts
