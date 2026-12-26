#pragma once
#include <QStringList>

class QWidget;
QWidget *runtimeHealthPage(QWidget *parent = nullptr);
/// The measurements below `window` that run again and again, by their names, and how to stop them all.
QStringList runningMeasurements(const QWidget *window);
void stopMeasurements(QWidget *window);
