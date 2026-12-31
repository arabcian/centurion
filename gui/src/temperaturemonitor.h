#pragma once
// Home → Dashboard panels → Monitoring: the processor and graphics temperatures as a chart with their figures.
// Home fills the log and says when to read it again.
#include "experimentalui.h"

#include <QDialog>

#include <memory>

class QLabel;

class TemperatureMonitor : public QDialog {
public:
    TemperatureMonitor(QWidget *parent, std::shared_ptr<experimentalui::TemperatureLog> log);
    experimentalui::TemperaturePlot *plot() const { return plot_; }
    /// The figures over the chart, for the range it shows.
    void summarise();

private:
    static QString tr(const char *text);
    experimentalui::TemperaturePlot *plot_;
    QLabel *numbers_[4];
};
