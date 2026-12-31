#include "temperaturemonitor.h"

#include "guisettings.h"
#include "pageparts.h"
#include "theme.h"

#include <QButtonGroup>
#include <QCoreApplication>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

// The texts keep the translations they had on Home.
QString TemperatureMonitor::tr(const char *text) { return QCoreApplication::translate("HomeTab", text); }

TemperatureMonitor::TemperatureMonitor(QWidget *parent, std::shared_ptr<experimentalui::TemperatureLog> log) : QDialog(parent) {
    setObjectName(QStringLiteral("temperatureMonitor"));
    setWindowTitle(tr("Monitoring"));
    resize(820, 480);
    auto *chartLayout = new QVBoxLayout(this);
    chartLayout->setSpacing(theme::GAP_M);
    QSettings prefs = guisettings::open();
    const int wanted = prefs.value(QStringLiteral("ui/home_plot_minutes"), 5).toInt();
    plot_ = new experimentalui::TemperaturePlot(this, std::move(log));
    auto *tiles = new pageparts::ReadingTiles;
    const auto spanTip = tr("Lowest, mean and highest reading of the shown range.");
    numbers_[0] = tiles->add(tr("CPU now"));
    numbers_[1] = tiles->add(tr("CPU low · mean · high"), nullptr, spanTip);
    numbers_[2] = tiles->add(tr("GPU low · mean · high"), nullptr, spanTip);
    numbers_[3] = tiles->add(tr("GPU now"), nullptr, tr("The EC's reading while the graphics processor is awake. It is not woken for this chart."));
    chartLayout->addWidget(tiles);
    auto *card = new QGroupBox(tr("Temperatures"));
    glyphs::title(card, "temp");
    auto *inside = new QVBoxLayout(card);
    inside->addWidget(plot_, 1);
    chartLayout->addWidget(card, 1);
    // The range in the middle under the chart, as one choice.
    auto *range = pageparts::rail({});
    range->setAccessibleName(tr("Monitoring time range"));
    auto *choice = new QButtonGroup(range);
    for (const int minutes : {1, 5, 15, 30, 60}) {
        auto *key = new QPushButton(tr("%1 min").arg(minutes));
        key->setObjectName(QStringLiteral("segmentKey"));
        key->setCheckable(true);
        key->setAutoDefault(false);
        choice->addButton(key, minutes);
        range->layout()->addWidget(key);
    }
    (choice->button(wanted) ? choice->button(wanted) : choice->button(5))->setChecked(true);
    plot_->setRangeMinutes(choice->checkedId());
    connect(choice, &QButtonGroup::idClicked, this, [this](int minutes) {
        plot_->setRangeMinutes(minutes);
        summarise();
        guisettings::open().setValue(QStringLiteral("ui/home_plot_minutes"), minutes);
    });
    chartLayout->addWidget(range, 0, Qt::AlignHCenter);
}

void TemperatureMonitor::summarise() {
    const auto now = [this](bool cpu) {
        const auto value = plot_->latest(cpu);
        return value ? pageparts::figure(QStringLiteral("%1 °C").arg(qRound(*value))) : QStringLiteral("—");
    };
    const auto span = [this](bool cpu) {
        const auto s = plot_->span(cpu);
        return s ? QStringLiteral("%1 · %2 · %3°").arg(qRound(s->low)).arg(qRound(s->mean)).arg(qRound(s->high)) : QStringLiteral("—");
    };
    numbers_[0]->setText(now(true)); numbers_[1]->setText(span(true)); numbers_[2]->setText(span(false)); numbers_[3]->setText(now(false));
}
