// How much each objective counts for a goal: the defaults, what the user set, and the window that edits them.
#include "calibrationmath.h"
#include "consolelog.h"
#include "decisionmargins.h"
#include "mutedlabel.h"
#include "optimizestudio.h"
#include "optimizetab.h"
#include "theme.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPointer>
#include <QPolygonF>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

using calibrationmath::N_WEIGHTS, calibrationmath::WEIGHT_KEYS;

// Normalized weight comparison. Missing helper values leave an open segment,
// not a false zero. Numeric table in the same dialog is the accessible equivalent.
class WeightRadar final : public QWidget {
public:
    WeightRadar(QList<double> base, QList<double> effective, QWidget *parent=nullptr)
        : QWidget(parent), base_(std::move(base)), effective_(std::move(effective)) { setMinimumSize(270,260); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QPointF center(width()/2.,height()/2.);
        const double radius=std::max(10.,std::min(width(),height())/2.-fontMetrics().height()*2.);
        const auto point=[&](int i,double fraction) {
            const double angle=6.283185307179586*i/N_WEIGHTS-1.5707963267948966;
            return center+QPointF(std::cos(angle)*radius*fraction,std::sin(angle)*radius*fraction);
        };
        p.setPen(QPen(QColor(theme::BORDER),1));
        for(double f:{0.25,0.5,0.75,1.0}) {
            QPolygonF ring; for(int i=0;i<N_WEIGHTS;++i) ring << point(i,f); p.drawPolygon(ring);
        }
        for(int i=0;i<N_WEIGHTS;++i) {
            p.setPen(QColor(theme::BORDER)); p.drawLine(center,point(i,1));
            p.setPen(QColor(theme::FG)); const QPointF label=point(i,1.18);
            p.drawText(QRectF(label.x()-15,label.y()-12,30,24),Qt::AlignCenter,QString::number(i+1));
        }
        const auto series=[&](const QList<double> &values,const QColor &color,Qt::PenStyle style) {
            p.setPen(QPen(color,2,style));
            for(int i=0;i<N_WEIGHTS;++i) {
                const int j=(i+1)%N_WEIGHTS;
                if(!calibrationmath::validWeight(i,values.at(i))) continue;
                const auto a=point(i,values.at(i)/calibrationmath::high(i));
                p.drawEllipse(a,2.5,2.5);
                if(calibrationmath::validWeight(j,values.at(j))) p.drawLine(a,point(j,values.at(j)/calibrationmath::high(j)));
            }
        };
        series(base_,QColor(theme::FG_DIM),Qt::DashLine); series(effective_,QColor(theme::ACCENT),Qt::SolidLine);
    }
private:
    QList<double> base_,effective_;
};

// Fallback copy of centurion_helpers::autotune::Weights::for_goal, used only when tune-helper cannot
// answer "autotune_defaults" (not installed yet, too old, timed out).
static QList<double> fallbackWeights(const QString &goal) {
    if (goal == QLatin1String("gaming")) return {1.0, 0.6, 0.15, 0.4, 1.0, 0.5, 0.6, 0.5, 1.0};
    if (goal == QLatin1String("throughput")) return {0.2, 1.0, 0.2, 0.5, 1.0, 0.7, 0.7, 0.6, 0.0};
    if (goal == QLatin1String("powersave")) return {0.2, 0.1, 1.0, 0.5, 1.0, 0.4, 0.2, 0.0, 0.0};
    return {0.7, 0.3, 0.7, 0.6, 1.0, 0.6, 0.4, 0.15, 0.0};
}

// tune-helper's "autotune_defaults" reply (read-only op, no authentication; asked once per run of the GUI).
struct HelperWeights { QJsonObject goals, adapted; QStringList keys; };

static HelperWeights &helperWeights() {
    static HelperWeights h;
    return h;
}

// Weight row (helper key order) mapped onto WEIGHT_KEYS; keys the helper does not send keep `base`.
static QList<double> weightRow(const QJsonArray &row, QList<double> base) {
    const QStringList &keys = helperWeights().keys;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        const qsizetype j = keys.indexOf(QString::fromLatin1(WEIGHT_KEYS[i]));
        if (j >= 0 && j < row.size() && row.at(j).isDouble() && calibrationmath::validWeight(i,row.at(j).toDouble())) base[i] = row.at(j).toDouble();
    }
    return base;
}

// The goal's default weights as the helper defines them; the fallback copy when it cannot answer.
static QList<double> defaultWeights(const QString &goal) {
    return weightRow(helperWeights().goals.value(goal).toArray(), fallbackWeights(goal));
}

QJsonObject OptimizeTab::autotuneWeights(const QString &goal) const {
    const QByteArray raw = QSettings().value(QStringLiteral("autotune/weights/") + goal).toByteArray();
    return QJsonDocument::fromJson(raw).object();
}

QList<double> OptimizeTab::goalWeights(const QString &goal) const {
    QList<double> all = defaultWeights(goal);
    const QJsonObject own = autotuneWeights(goal);
    for (int i = 0; i < N_WEIGHTS; ++i)
        if (const QJsonValue v = own.value(QLatin1String(WEIGHT_KEYS[i])); v.isDouble() && calibrationmath::validWeight(i, v.toDouble())) all[i] = v.toDouble();
    return all;
}

void OptimizeTab::storeAutotuneWeights(const QString &goal, const QJsonObject &weights) {
    const QList<double> def = defaultWeights(goal);
    QJsonObject w;
    for (int i = 0; i < N_WEIGHTS; ++i)
        if (weights.contains(WEIGHT_KEYS[i]) && qAbs(weights.value(WEIGHT_KEYS[i]).toDouble() - def[i]) > 1e-6) w[WEIGHT_KEYS[i]] = weights.value(WEIGHT_KEYS[i]).toDouble();
    const QString key = QStringLiteral("autotune/weights/") + goal;
    if (w.isEmpty()) QSettings().remove(key); else QSettings().setValue(key, QJsonDocument(w).toJson(QJsonDocument::Compact));
}

void OptimizeTab::editAutotuneWeights() {
    if (weightsPending_ || busy_) return;
    if (!helperWeights().goals.isEmpty()) { showAutotuneWeights(); return; }
    weightsPending_ = true;
    const QString goal = autoGoal_->currentData().toString();
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    const QPointer<OptimizeTab> alive(this);
    auto complete = [p, alive, goal](bool success) {
        const auto bytes = p->readAllStandardOutput();
        p->deleteLater();
        if (!alive) return;
        alive->weightsPending_ = false;
        if (success && bytes.size() <= 1024 * 1024) {
            const auto r = QJsonDocument::fromJson(bytes).object();
            if (r.value(QStringLiteral("ok")).toBool()) {
                HelperWeights h;
                h.goals = r.value(QStringLiteral("goals")).toObject();
                h.adapted = r.value(QStringLiteral("adapted")).toObject();
                for (const auto &k : r.value(QStringLiteral("keys")).toArray()) h.keys << k.toString();
                helperWeights() = h;
            }
        }
        if (alive->isVisible() && !alive->busy() && alive->autoGoal_->currentData().toString() == goal)
            alive->showAutotuneWeights();
    };
    connect(p, &QProcess::finished, p, [complete](int code, QProcess::ExitStatus status) {
        complete(code == 0 && status == QProcess::NormalExit);
    });
    connect(p, &QProcess::errorOccurred, p, [complete](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) complete(false);
    });
    QTimer::singleShot(5000, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(helperPathForDescribe(), {});
    p->write(R"({"op":"autotune_defaults"})");
    p->closeWriteChannel();
}

void OptimizeTab::showAutotuneWeights() {
    const QString goal = autoGoal_->currentData().toString();
    const QList<double> def = defaultWeights(goal);
    const QJsonObject cur = autotuneWeights(goal);
    // What autotune uses for a weight left at its default: leaned towards this machine's history.
    const QJsonObject adapted = helperWeights().adapted.value(goal).toObject();
    const QList<double> eff = weightRow(adapted.value(QStringLiteral("weights")).toArray(), def);
    const QJsonObject effWhy = adapted.value(QStringLiteral("why")).toObject();
    QList<bool> effectiveKnown;
    const auto adaptedRow=adapted.value(QStringLiteral("weights")).toArray();
    for(int i=0;i<N_WEIGHTS;++i) {
        const auto j=helperWeights().keys.indexOf(QString::fromLatin1(WEIGHT_KEYS[i]));
        effectiveKnown << (j>=0 && j<adaptedRow.size() && adaptedRow.at(j).isDouble() && calibrationmath::validWeight(i,adaptedRow.at(j).toDouble()));
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("autotuneWeights"));
    dlg.setWindowTitle(tr("Weights and thresholds — %1").arg(autoGoal_->currentText()));
    auto *form = new QFormLayout(&dlg);
    if (studio_) {
        dlg.setWindowTitle(tr("Weights and thresholds — %1").arg(autoGoal_->currentText()));
        form->setHorizontalSpacing(24);
        form->setVerticalSpacing(10);
        auto *intro = muted(tr("How much each of these counts when Autotune chooses between two values. 0 leaves it out, 1 is normal, higher counts more. The numbers are kept for this goal only."));
        intro->setWordWrap(true);
        intro->setMinimumWidth(560);
        form->addRow(intro);
    } else form->addRow(muted(tr("0 = ignore this objective, 1 = the goal's normal emphasis, up to 3.\n"
                                      "Stability cannot go below 0.5. Saved per goal.\n"
                                      "Storage: how much the calibrated disk benchmarks count (Storage rows, dirty window);\n"
                                      "their latency/throughput/power/footprint are weighed with the weights above times this.\n"
                                      "Load share (0-1): how much the calibration's loaded-machine phase (memory short, half the CPUs busy)\n"
                                      "counts against the quiet-machine phase. Left at the defaults, footprint, storage and load share\n"
                                      "lean towards what this machine's recorded history shows (see the report's notes).\n"
                                      "Heat share (0-1): how much the calibration's heat-soaked runs count (long games and builds run hot).\n"
                                      "GPU budget (0-1): credit CPU power savings as GPU clock where the GPU takes what the CPU leaves\n"
                                      "(NVIDIA Dynamic Boost; gaming only).")));
    const auto savedMargins = decisionmargins::settings();
    auto *marginHint = muted(tr("Win thresholds apply to all goals. Lower values accept smaller score gains and may be more sensitive to noise; safety checks still apply."));
    marginHint->setWordWrap(true);
    form->addRow(marginHint);
    const auto marginBox = [&](const QString &label, const QString &name, const char *key) {
        auto *box = new QDoubleSpinBox;
        box->setObjectName(name);
        box->setAccessibleName(label);
        box->setDecimals(3);
        box->setRange(decisionmargins::MIN, decisionmargins::MAX);
        box->setSingleStep(0.001);
        box->setValue(savedMargins.value(key).toDouble());
        form->addRow(label, box);
        return box;
    };
    auto *estimate = marginBox(tr("Autotune win threshold (estimated)"), QStringLiteral("autotuneEstimateMargin"), "estimate");
    auto *measured = marginBox(tr("Calibration win threshold (measured)"), QStringLiteral("autotuneMeasuredMargin"), "measured");
    QCheckBox *researched = nullptr;
    if (studio_) {
        researched = new QCheckBox(tr("Also choose settings on researched estimates"));
        researched->setObjectName(QStringLiteral("autotuneEstimates"));
        researched->setToolTip(tr("Some settings show in no benchmark. Autotune then weighs what documentation and published tests say, counts it less the more seldom it shows, and never trades stability for it. Applies to all goals."));
        researched->setChecked(decisionmargins::estimates());
        form->addRow(researched);
    }
    const QStringList labels = {tr("Latency / smoothness"), tr("Throughput"), tr("Power / heat"),
                                tr("Memory footprint"), tr("Stability"), tr("Storage (I/O) relevance"),
                                tr("Load share (loaded vs quiet machine)"), tr("Heat share (heat-soaked vs cool)"),
                                tr("CPU→GPU power budget")};
    const QStringList plain = {tr("Steady frames and quick reactions."), tr("Work done per second: builds, encodes, averages."),
                               tr("Less power drawn, less heat and noise, longer battery life."), tr("More memory left free for programs."),
                               tr("Fewer risky values. It cannot go below 0.5."), tr("Speed and power of the drives, as far as they were measured."),
                               tr("0 trusts the measurements of the quiet computer, 1 those taken under load with little free memory."),
                               tr("0 trusts the measurements of the cool computer, 1 those taken after it had warmed up."),
                               tr("For games: power the processor saves counts as speed of the graphics card (NVIDIA Dynamic Boost).")};
    QList<QDoubleSpinBox *> boxes;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        auto *b = new QDoubleSpinBox;
        b->setRange(calibrationmath::low(i), calibrationmath::high(i));
        b->setSingleStep(0.1);
        b->setDecimals(2);
        const auto saved=cur.value(WEIGHT_KEYS[i]);
        b->setValue(saved.isDouble() && calibrationmath::validWeight(i,saved.toDouble()) ? saved.toDouble() : def[i]);
        if (studio_) {
            auto *about = new QWidget;
            auto *lines = new QVBoxLayout(about);
            lines->setContentsMargins(0, 0, 0, 0);
            lines->setSpacing(1);
            lines->addWidget(new QLabel(labels[i]));
            QString text = plain[i];
            if (qAbs(eff[i] - def[i]) > 1e-6) text += QLatin1Char(' ') + tr("Left at %1, the history of this computer makes it %2.").arg(QLocale().toString(def[i], 'f', 2), QLocale().toString(eff[i], 'f', 2));
            auto *detail = muted(text);
            detail->setWordWrap(true);
            detail->setFixedWidth(480);
            detail->ensurePolished();
            detail->setMinimumHeight(detail->heightForWidth(480));  // the form gives a label one height for every width
            detail->setToolTip(effWhy.value(QLatin1String(WEIGHT_KEYS[i])).toString());
            lines->addWidget(detail);
            b->setAccessibleName(labels[i]);
            b->setMinimumWidth(96);
            form->addRow(about, b);
            boxes << b;
            continue;
        }
        auto *row = new QWidget;
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(b);
        auto *meter = new QProgressBar;
        meter->setRange(0, int(b->maximum() * 100));
        meter->setValue(qRound(b->value() * 100));
        meter->setTextVisible(false);
        meter->setAccessibleName(labels[i]);
        meter->setToolTip(tr("Configured weight relative to its allowed maximum; not a measured performance effect."));
        connect(b, &QDoubleSpinBox::valueChanged, meter, [meter](double value) { meter->setValue(qRound(value * 100)); });
        h->addWidget(meter, 1);
        auto *effective = new QLabel;
        effective->setTextFormat(Qt::PlainText);
        auto updateEffective = [b,effective,i,def,eff,effectiveKnown] {
            const auto value=calibrationmath::effectiveWeight(i,b->value(),def[i],eff[i]);
            if (!value || (qAbs(b->value()-def[i])<=1e-6 && !effectiveKnown.at(i))) effective->setText(tr("Effective weight: unknown"));
            else effective->setText(tr("Effective preview: %1 / %2").arg(*value,0,'g',12).arg(calibrationmath::high(i),0,'g',12));
        };
        connect(b,&QDoubleSpinBox::valueChanged,effective,updateEffective); updateEffective();
        h->addWidget(effective);
        if (qAbs(eff[i] - def[i]) > 1e-6) {
            auto *hint = muted(tr("default %1 → in effect %2").arg(def[i], 0, 'f', 2).arg(eff[i], 0, 'f', 2));
            const QString why = effWhy.value(QLatin1String(WEIGHT_KEYS[i])).toString();
            hint->setToolTip(why);
            b->setToolTip(why);
            h->addWidget(hint, 1);
        }
        form->addRow(labels[i], row);
        boxes << b;
    }
    auto *compareWeights=new QPushButton(tr("Compare Weight Profiles…")); form->addRow(compareWeights);
    connect(compareWeights,&QPushButton::clicked,&dlg,[&dlg,boxes,def,eff,effectiveKnown,labels] {
        QDialog comparison(&dlg); comparison.setObjectName(QStringLiteral("autotuneWeightComparison")); comparison.setWindowTitle(tr("Weight Comparison")); comparison.resize(680,530);
        auto *layout=new QVBoxLayout(&comparison);
        auto *hint=new QLabel(tr("Dashed: goal defaults. Solid: effective preview using the last helper response. Each axis is weight / legal maximum; stability retains its 0.5 minimum. Missing helper evidence leaves a gap. These are weights, not measured gains."));
        hint->setWordWrap(true); layout->addWidget(hint);
        QList<double> actual;
        auto *table=new QTableWidget(N_WEIGHTS,4); table->setHorizontalHeaderLabels({tr("Objective"),tr("Default"),tr("Edited"),tr("Effective preview")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setStretchLastSection(true);
        for(int i=0;i<N_WEIGHTS;++i) {
            auto value=calibrationmath::effectiveWeight(i,boxes[i]->value(),def[i],eff[i]);
            if(qAbs(boxes[i]->value()-def[i])<=1e-6 && !effectiveKnown.at(i)) value.reset();
            actual << value.value_or(std::numeric_limits<double>::quiet_NaN());
            const QStringList cells{QStringLiteral("%1. %2").arg(i+1).arg(labels.at(i)),QString::number(def[i],'g',12),QString::number(boxes[i]->value(),'g',12),value?QString::number(*value,'g',12):tr("Unknown")};
            for(int c=0;c<cells.size();++c) table->setItem(i,c,new QTableWidgetItem(cells.at(c)));
        }
        auto *radar=new WeightRadar(def,actual,&comparison); radar->setAccessibleName(tr("Weight Comparison")); layout->addWidget(radar,1); layout->addWidget(table,1);
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close); connect(close,&QDialogButtonBox::rejected,&comparison,&QDialog::reject); layout->addWidget(close); comparison.exec();
    });
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults);
    connect(bb->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dlg, [&] { for (int i = 0; i < N_WEIGHTS; ++i) boxes[i]->setValue(def[i]); estimate->setValue(decisionmargins::DEFAULT); measured->setValue(decisionmargins::DEFAULT); if (researched) researched->setChecked(true); });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(bb);
    if (dlg.exec() != QDialog::Accepted) return;
    QJsonObject w;
    bool custom = false;
    for (int i = 0; i < N_WEIGHTS; ++i) {
        // Only what was changed is stored and sent: a weight left at its default stays free to
        // lean towards the machine's recorded history (the helper adapts footprint, storage, load).
        if (qAbs(boxes[i]->value() - def[i]) <= 1e-6) continue;
        w[WEIGHT_KEYS[i]] = boxes[i]->value();
        custom = true;
    }
    const QString key = QStringLiteral("autotune/weights/") + goal;
    if (custom) QSettings().setValue(key, QJsonDocument(w).toJson(QJsonDocument::Compact));
    else QSettings().remove(key);
    if (researched) QSettings().setValue(QStringLiteral("autotune/estimates"), researched->isChecked());
    const QJsonObject margins{{"estimate", estimate->value()}, {"measured", measured->value()}};
    if (margins != savedMargins) {
        QSettings().setValue(QStringLiteral("autotune/decision_margins"), QJsonDocument(margins).toJson(QJsonDocument::Compact));
        showStatus(tr("Win thresholds saved; run Autotune again to use them."), theme::OK, 6000);
    } else showStatus(custom ? tr("Custom weights saved for %1; run Autotune to use them.").arg(autoGoal_->currentText())
                      : tr("%1 uses its default weights.").arg(autoGoal_->currentText()), theme::OK, 6000);
    if (studio_) studio_->optionsChanged();
}
