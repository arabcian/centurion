#include "trafficchartdialog.h"

#include "charts.h"
#include "netparts.h"
#include "theme.h"
#include "workspacestate.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDate>
#include <QDateEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <limits>

using namespace netparts;

static QString tr(const char *text) { return QCoreApplication::translate("NetPage", text); }

void trafficcharts::show(QWidget *parent, const TrafficDays &captured, bool valid) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("dailyTrafficCharts")); dlg.setWindowTitle(tr("Daily Traffic Charts")); dlg.resize(760, 620);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Recorded daily totals, not instantaneous bandwidth. Missing days are not measured zeros. Chart coordinates are approximate; ≥ marks a counter at the INT64_MAX saturation limit. Totals are per program path, not per process lifetime."));
    hint->setWordWrap(true); layout->addWidget(hint);
    if (!valid) {
        auto *warning = new QLabel(tr("Traffic ledger is unavailable or invalid. No measurements can be displayed."));
        warning->setWordWrap(true); layout->addWidget(warning); layout->addStretch(1);
        auto *close = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(close);
        QObject::connect(close, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        dlg.resize(560, 0); dlg.exec(); return;
    }
    auto *range = new QHBoxLayout;
    auto *first = new QDateEdit; auto *last = new QDateEdit;
    const auto end = captured.isEmpty() ? QDate::currentDate() : QDate::fromString(captured.lastKey(), Qt::ISODate);
    const auto begin = captured.isEmpty() ? end : QDate::fromString(captured.firstKey(), Qt::ISODate);
    for (auto *edit : {first, last}) { edit->setCalendarPopup(true); edit->setDisplayFormat(QStringLiteral("yyyy-MM-dd")); edit->setDateRange(begin, end); }
    first->setDate(qMax(begin, end.addDays(1 - DAYS_SHOWN))); last->setDate(end);
    range->addWidget(new QLabel(tr("From"))); range->addWidget(first);
    range->addWidget(new QLabel(tr("To"))); range->addWidget(last);
    auto *topN = new QSpinBox; topN->setRange(1, 100); topN->setValue(20);
    range->addWidget(new QLabel(tr("Top programs"))); range->addWidget(topN); layout->addLayout(range);
    auto *program = new QComboBox; program->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    layout->addWidget(program);
    auto *metrics = new QHBoxLayout;
    auto *metric = new QComboBox; metric->addItems({tr("Sent"), tr("Received"), tr("Total"), tr("Connections")});
    metrics->addWidget(metric, 1);
    auto *unit = new QComboBox;
    unit->setObjectName(QStringLiteral("dailyTrafficUnit"));
    unit->addItem(QStringLiteral("B"), 1);
    unit->addItem(QStringLiteral("KiB"), 1024);
    unit->addItem(QStringLiteral("MiB"), 1024 * 1024);
    unit->addItem(QStringLiteral("GiB"), 1024 * 1024 * 1024);
    unit->setToolTip(tr("Binary byte units (1 KiB = 1024 B). Applies to data totals, not connection counts."));
    const QString unitKey = workspace::key(theme::experimentalEnabled(), QStringLiteral("network/dailyTrafficUnit"));
    const int savedUnit = unit->findText(workspace::settings().value(unitKey, QStringLiteral("B")).toString());
    unit->setCurrentIndex(qMax(0, savedUnit));
    auto *unitLabel = new QLabel(tr("Data unit"));
    unitLabel->setBuddy(unit);
    metrics->addWidget(unitLabel); metrics->addWidget(unit); layout->addLayout(metrics);
    auto *chart = new LineChart; layout->addWidget(chart, 1);
    auto *table = makeTree({tr("Day"), tr("Sent"), tr("Received"), tr("Total"), tr("Connections")}); layout->addWidget(table, 1);
    auto update = [=] {
        QVector<LineChart::Point> points; table->clear();
        const QString symbol = unit->currentText();
        const double divisor = unit->currentData().toDouble();
        const bool connections = metric->currentIndex() == 3;
        table->setHeaderLabels({tr("Day"), tr("Sent (%1)").arg(symbol), tr("Received (%1)").arg(symbol),
                                tr("Total (%1)").arg(symbol), tr("Connections")});
        const auto counter = [](qint64 n, double scale) {
            const QString prefix = n == std::numeric_limits<qint64>::max() ? QStringLiteral("≥") : QString();
            return prefix + (scale == 1.0 ? QString::number(n) : QString::number(double(n) / scale, 'g', 12));
        };
        QDate previousDate;
        const QString start = first->date().toString(Qt::ISODate), finish = last->date().toString(Qt::ISODate);
        const QStringList ranked = rankTraffic(captured, start, finish).mid(0, topN->value());
        const int kind = program->currentData(Qt::UserRole + 1).toInt();
        const QString name = program->currentData().toString();
        for (auto it = captured.lowerBound(start); it != captured.cend() && it.key() <= finish; ++it) {
            const auto date = QDate::fromString(it.key(), Qt::ISODate);
            const auto &day = it.value();
            if (kind == 0 && !day.contains(name)) continue;
            if (kind == 1 && day.isEmpty()) continue;
            if (kind == 2) {
                bool hasOther = false;
                for (auto p = day.cbegin(); p != day.cend(); ++p) if (!ranked.contains(p.key())) { hasOther = true; break; }
                if (!hasOther) continue;
            }
            const auto t = kind == 0 ? day.value(name) : sumTraffic(day, kind == 2 ? ranked : QStringList{});
            const qint64 total = addTrafficCounter(t.tx, t.rx);
            const qint64 value = metric->currentIndex() == 0 ? t.tx : metric->currentIndex() == 1 ? t.rx : metric->currentIndex() == 2 ? total : t.conns;
            points.append({double(date.toJulianDay()), double(value) / (connections ? 1.0 : divisor), it.key(),
                           previousDate.isValid() && previousDate.daysTo(date)>1});
            previousDate = date;
            auto *row = new SortItem({it.key(), counter(t.tx, divisor), counter(t.rx, divisor),
                                      counter(total, divisor), counter(t.conns, 1.0)});
            row->setData(1, SortRole, t.tx); row->setData(2, SortRole, t.rx); row->setData(3, SortRole, total); row->setData(4, SortRole, t.conns);
            // Retain exact stored counters even when the selected display unit is rounded.
            row->setToolTip(1, counter(t.tx, 1.0) + QStringLiteral(" B"));
            row->setToolTip(2, counter(t.rx, 1.0) + QStringLiteral(" B"));
            row->setToolTip(3, counter(total, 1.0) + QStringLiteral(" B"));
            table->addTopLevelItem(row);
        }
        chart->setPoints(points, connections ? QString() : QStringLiteral(" ") + symbol,
                         connections ? QStringLiteral("y_connections") : QStringLiteral("y_") + symbol);
    };
    auto rebuild = [=] {
        const QString selected = program->currentData().toString();
        const int previous = program->currentData(Qt::UserRole + 1).toInt();
        QSignalBlocker blocker(program);
        program->clear();
        program->addItem(tr("All recorded programs")); program->setItemData(0, 1, Qt::UserRole + 1);
        const auto names = rankTraffic(captured, first->date().toString(Qt::ISODate), last->date().toString(Qt::ISODate));
        for (const auto &name : names.mid(0, topN->value())) program->addItem(name, name);
        if (names.size() > topN->value()) { program->addItem(tr("Other programs (outside top N)")); program->setItemData(program->count() - 1, 2, Qt::UserRole + 1); }
        if (previous == 2) program->setCurrentIndex(qMax(0, program->findData(2, Qt::UserRole + 1)));
        else if (previous == 0 && !selected.isEmpty()) program->setCurrentIndex(qMax(0, program->findData(selected)));
        update();
    };
    QObject::connect(first, &QDateEdit::dateChanged, &dlg, [=](const QDate &date) { if (last->date() < date) last->setDate(date); rebuild(); });
    QObject::connect(last, &QDateEdit::dateChanged, &dlg, [=](const QDate &date) { if (first->date() > date) first->setDate(date); rebuild(); });
    QObject::connect(topN, &QSpinBox::valueChanged, &dlg, rebuild);
    QObject::connect(program, &QComboBox::currentIndexChanged, &dlg, update);
    QObject::connect(metric, &QComboBox::currentIndexChanged, &dlg, update);
    QObject::connect(unit, &QComboBox::currentIndexChanged, &dlg, [=] {
        workspace::settings().setValue(unitKey, unit->currentText());
        const auto view = chart->viewRange();
        update();
        // Changing only presentation units leaves the sample dates and zoom unchanged.
        chart->setViewRange(view.first, view.second);
    });
    rebuild();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); update(); dlg.exec();
}
