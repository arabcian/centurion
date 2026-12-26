#include "undervoltdialog.h"
#include "glyphs.h"
#include "theme.h"
#include "vfcurvewidget.h"
#include "i18n.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

using uvplan::Advice;
using uvplan::Evidence;
using uvplan::Goal;
using uvplan::Top;
using uvplan::Verdict;

namespace {

QLabel *fact(QHBoxLayout *row, const QString &caption, const QString &tip) {
    auto *box = new QVBoxLayout;
    box->setSpacing(2);
    auto *name = new QLabel(caption), *value = new QLabel(QStringLiteral("—"));
    name->setProperty("role", "muted");
    value->setProperty("role", "rowValue");
    for (QLabel *l : {name, value}) { l->setAlignment(Qt::AlignCenter); l->setToolTip(tip); l->setMinimumWidth(1); box->addWidget(l); }
    row->addLayout(box, 1);
    return value;
}

QString share(double part) {  // of one: "−31 %"
    const int percent = qRound(100 * (part - 1));
    return (percent > 0 ? QStringLiteral("+") : percent < 0 ? QStringLiteral("−") : QString()) + QStringLiteral("%1 %").arg(std::abs(percent));
}

enum class Mark { Fine, Problem, Watch, Unknown };

}  // namespace

/// One sentence on how things are, coloured by it, and a key at the right.
class VerdictStrip final : public QFrame {
public:
    VerdictStrip() : row_(new QHBoxLayout(this)), text_(new QLabel) {
        setObjectName(QStringLiteral("healthCard"));
        row_->setContentsMargins(0, 0, 0, 0);
        text_->setWordWrap(true);
        row_->addWidget(text_, 1);
    }
    void say(Mark mark, const QString &strong, const QString &text = {}) {
        const char *ink = mark == Mark::Fine ? theme::OK : mark == Mark::Problem ? theme::DANGER : mark == Mark::Watch ? theme::WARN : theme::FG;
        setAccessibleName(QString(strong + QLatin1Char(' ') + text).trimmed());
        text_->setText(QStringLiteral("<span style='color:%1;font-weight:600'>%2</span> %3")
                           .arg(QLatin1String(ink), strong.toHtmlEscaped(), text.toHtmlEscaped()));
    }
    void addKey(QPushButton *key) { row_->addWidget(key); }
private:
    QHBoxLayout *row_;
    QLabel *text_;
};

UndervoltDialog::UndervoltDialog(const Input &in, QWidget *parent) : QDialog(parent), in_(in) {
    setObjectName(QStringLiteral("undervoltPlanner"));
    setWindowTitle(tr("Undervolt planner"));
    resize(1160, 680);
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(theme::GAP_M);

    // What to aim for: a goal fills in the clock, which can still be changed.
    const QStringList names{tr("Full speed"), tr("Balanced"), tr("Cool and quiet")};
    const QStringList tips{tr("Holds the highest clock of the stock curve, %1 MHz, at a lower voltage."),
                           tr("7 % below the highest stock clock, %1 MHz: a little slower, clearly less power and heat."),
                           tr("18 % below the highest stock clock, %1 MHz: for long battery life and quiet fans.")};
    for (int i = 0; i < 3; ++i) {
        const int mhz = uvplan::goalClock(in_.base, in_.start, static_cast<Goal>(i));
        auto *key = goals_[i] = new QPushButton(names[i]);
        key->setCheckable(true);
        key->setToolTip(tips[i].arg(mhz));
        key->setProperty("mhz", mhz);
        key->setAutoDefault(false);
        connect(key, &QPushButton::clicked, this, [this, mhz] {
            wanted_ = -1;
            if (clock_->value() == mhz) fill();
            else clock_->setValue(mhz);
        });
    }
    auto *head = new QHBoxLayout;
    for (auto *key : goals_) head->addWidget(key);
    head->addStretch();
    clock_ = new QSpinBox;
    const int peak = uvplan::goalClock(in_.base, in_.start, Goal::Speed);
    clock_->setRange(int(in_.base.value(in_.start).y()), peak);
    clock_->setSuffix(QStringLiteral(" MHz"));
    clock_->setSingleStep(15);
    clock_->setKeyboardTracking(false);
    clock_->setValue(in_.clock);
    clock_->setMinimumWidth(120);
    top_ = new QComboBox;
    top_->addItem(tr("Stop there"));
    top_->addItem(tr("Boost on at stock voltage"));
    top_->setItemData(0, tr("The GPU never runs faster than this clock. The most power is saved this way."), Qt::ToolTipRole);
    top_->setItemData(1, tr("Light loads may still go up to the stock clocks, with the stock voltage for them."), Qt::ToolTipRole);
    top_->setCurrentIndex(in_.top == Top::Boost ? 1 : 0);
    head->addWidget(new QLabel(tr("Clock to hold")));
    head->addWidget(clock_);
    head->addSpacing(theme::GAP_L);
    head->addWidget(new QLabel(tr("Above it")));
    head->addWidget(top_);
    layout->addLayout(head);

    // What is known, and what to do next.
    strip_ = new VerdictStrip;
    next_ = new QPushButton;
    next_->setAutoDefault(false);
    strip_->addKey(next_);
    layout->addWidget(strip_);
    connect(next_, &QPushButton::clicked, this, [this] {
        if (testFirst_) { testWanted_ = true; reject(); return; }
        wanted_ = -1;
        table_->setCurrentCell(advice_.row, 0);
    });

    auto *body = new QHBoxLayout;
    body->setSpacing(theme::GAP_M);
    table_ = new QTableWidget(0, 5);
    table_->setHorizontalHeaderLabels({tr("Voltage"), tr("Saving"), tr("Offset"), tr("Core power"), tr("Tested")});
    table_->horizontalHeaderItem(3)->setToolTip(tr("Estimate at the same clock: dynamic power follows the square of the voltage. "
                                                  "Leakage, memory and the rest of the board are not included."));
    table_->horizontalHeaderItem(4)->setToolTip(tr("From the core tests of Health → Curve Stability and from GPU errors while a curve was in use.\n"
                                                  "✓ this curve, or one that asks for more, passed · ✗ this curve, or one that asks for less, failed."));
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    body->addWidget(table_, 1);
    auto *right = new QVBoxLayout;
    right->setSpacing(theme::GAP_S);
    plot_ = new VfCurveWidget;
    plot_->setEnabled(false);
    plot_->setReferenceCurves(in_.base, in_.readback == in_.base ? QVector<QPointF>() : in_.readback);
    right->addWidget(plot_, 1);
    auto *facts = new QHBoxLayout;
    voltage_ = fact(facts, tr("Voltage at this clock"), tr("What the stock curve needs for this clock, and what the plan gives it."));
    power_ = fact(facts, tr("Power against full stock speed"),
                  tr("Estimate from clock and voltage, for the highest stock clock against this plan. Memory and leakage are not included."));
    limited_ = fact(facts, tr("Clock at the power limit"),
                    tr("Stock, then this plan. When the power limit holds the GPU back, a lower voltage raises the clock. Estimated from the newest GPU core test "
                       "that ran at the power limit; without one it is not known."));
    right->addLayout(facts);
    body->addLayout(right, 1);
    layout->addLayout(body, 1);

    auto *note = new QLabel(tr("Dashed: stock · dotted: last read · solid: plan. A plan is only a draft: apply it, run the GPU core test, "
                               "then open the planner again. It remembers what passed and what failed."));
    note->setWordWrap(true);
    note->setProperty("role", "muted");
    layout->addWidget(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    accept_ = buttons->button(QDialogButtonBox::Ok);
    accept_->setText(tr("Use as draft"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    if (in_.draftPoint >= 0)
        for (const auto &step : vfshape::undervoltSteps(in_.base, in_.volts, in_.start, clock_->value(), in_.maxOffset))
            if (step.point == in_.draftPoint) wanted_ = step.savedUv;
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (row >= 0 && row < steps_.size()) wanted_ = steps_[row].savedUv;
        preview();
    });
    connect(clock_, &QSpinBox::valueChanged, this, &UndervoltDialog::fill);
    connect(top_, &QComboBox::currentIndexChanged, this, &UndervoltDialog::fill);
    fill();
}

int UndervoltDialog::clock() const { return clock_->value(); }
Top UndervoltDialog::top() const { return top_->currentIndex() == 1 ? Top::Boost : Top::Stop; }
vfshape::UndervoltStep UndervoltDialog::step() const { return steps_.value(table_->currentRow()); }
QString UndervoltDialog::mv(int row) const { return tr("%1 mV").arg(in_.volts[steps_[row].point] / 1000.); }

/// The rows for the clock and the shape chosen now. Another clock keeps the saving the user picked.
void UndervoltDialog::fill() {
    const QSignalBlocker block(table_);
    steps_ = vfshape::undervoltSteps(in_.base, in_.volts, in_.start, clock(), in_.maxOffset);
    plans_.clear();
    verdicts_.clear();
    applied_ = -1;
    for (int i = 0; i < steps_.size(); ++i) {
        plans_.append(uvplan::planned(in_.base, in_.start, steps_[i], clock(), top()));
        verdicts_.append(uvplan::judge(plans_[i], in_.evidence, in_.start));
        if (!in_.applied.isEmpty() && uvplan::covers(plans_[i], in_.applied, in_.start) && uvplan::covers(in_.applied, plans_[i], in_.start)) applied_ = i;
    }
    for (auto *key : goals_) key->setChecked(key->property("mhz").toInt() == clock());
    advise();
    table_->setRowCount(int(steps_.size()));
    int chosen = advice_.row;
    for (int i = 0; i < steps_.size(); ++i) {
        const auto &step = steps_[i];
        QString tip;
        const char *ink = theme::MUTED;
        const QStringList tested = evidenceText(i, &tip, &ink);
        const QStringList cells{mv(i), i ? QStringLiteral("−%1 mV").arg(step.savedUv / 1000.) : tr("Stock"),
            QStringLiteral("%1%2 MHz").arg(step.offset > 0 ? QStringLiteral("+") : QString()).arg(step.offset),
            i ? share(step.power) : QStringLiteral("—"), tested.join(QStringLiteral(" · "))};
        for (int c = 0; c < cells.size(); ++c) {
            auto *item = new QTableWidgetItem(cells[c]);
            item->setTextAlignment(Qt::AlignCenter);
            if (c == 4) { item->setForeground(QColor(QLatin1String(ink))); item->setToolTip(tip); }
            if (i == applied_) { QFont strong = table_->font(); strong.setBold(true); item->setFont(strong); }
            table_->setItem(i, c, item);
        }
        if (wanted_ >= 0 && (i == 0 || std::abs(step.savedUv - wanted_) < std::abs(steps_[chosen].savedUv - wanted_))) chosen = i;
    }
    if (!steps_.isEmpty()) {
        table_->setCurrentCell(chosen, 0);
        table_->scrollToItem(table_->item(chosen, 0), QAbstractItemView::PositionAtCenter);
    }
    preview();
}

/// The Tested cell of a row: what decided about it, and whether that was this very curve.
QStringList UndervoltDialog::evidenceText(int row, QString *tip, const char **ink) const {
    QStringList out;
    if (row == applied_) { out << tr("in use now"); *ink = theme::FG; }
    const Verdict &v = verdicts_[row];
    if (v.state == Verdict::State::Unknown) return out.isEmpty() ? QStringList{QStringLiteral("—")} : out;
    const Evidence &e = in_.evidence[v.evidence];
    const bool passed = v.state == Verdict::State::Passed;
    const bool same = uvplan::covers(plans_[row], e.curve, in_.start) && uvplan::covers(e.curve, plans_[row], in_.start);
    *ink = !passed ? theme::DANGER : e.weak ? theme::MUTED : theme::OK;
    const QString when = QLocale(i18n::effective()).toString(QDateTime::fromSecsSinceEpoch(e.t), QLocale::ShortFormat);
    QStringList lines;
    if (e.kind == Evidence::Kind::Pass) {
        lines << tr("Passed a %1 minute core test, %2.").arg(e.seconds / 60).arg(when);
        if (!same) lines << tr("That curve asked for at least as much as this one.");
        if (e.weak) lines << tr("That was an older core test without sudden load changes. Run it again: the test now has them too.");
    } else {
        lines << (e.kind == Evidence::Kind::Crash ? tr("The machine went down during a core test, %1.").arg(when)
                  : e.kind == Evidence::Kind::Use ? tr("%1 GPU errors in %2 hours of use, the last %3.").arg(e.errors).arg(e.hours, 0, 'f', 1).arg(when)
                                                  : tr("Failed a core test with %1 errors, %2.").arg(e.errors).arg(when));
        if (!same) lines << tr("That curve asked for no more than this one, so this one is expected to fail too.");
    }
    if (e.mhz > 0) {
        lines << tr("Average under load: %1 MHz, %2 W, %3 °C.").arg(qRound(e.mhz)).arg(qRound(e.watts)).arg(qRound(e.celsius));
        // A load that never came near the clock says little about the point that holds it.
        if (passed && e.mhz < clock() - 45)
            lines << tr("The test ran below %1 MHz, so the voltage for that clock itself was hardly tried. Play something light as well.").arg(clock());
    }
    *tip = lines.join(QLatin1Char('\n'));
    if (!same) out << (passed ? QStringLiteral("✓") : tr("✗ expected"));
    else if (passed) out << (e.mhz > 0 && e.watts > 0 ? QStringLiteral("✓ %1 MHz, %2 W").arg(qRound(e.mhz)).arg(qRound(e.watts)) : tr("✓ %1 min").arg(e.seconds / 60));
    else out << (e.kind == Evidence::Kind::Crash ? tr("✗ went down") : e.kind == Evidence::Kind::Use ? tr("✗ errors in use") : tr("✗ failed"));
    return out;
}

void UndervoltDialog::advise() {
    advice_ = uvplan::advise(steps_, verdicts_);
    const bool raised = [&] {
        for (int i = in_.start; i < in_.applied.size(); ++i) if (in_.applied[i].y() > in_.base[i].y() + uvplan::TOLERANCE) return true;
        return false;
    }();
    const Verdict inUse = uvplan::judge(in_.applied, in_.evidence, in_.start);
    const bool weak = inUse.state == Verdict::State::Passed && in_.evidence[inUse.evidence].weak;
    testFirst_ = in_.canTest && raised && (inUse.state == Verdict::State::Unknown || weak);
    next_->setText(testFirst_ ? tr("Open GPU test") : tr("Choose it"));
    if (testFirst_) {
        strip_->say(Mark::Watch, weak ? tr("The curve in use now passed only an older core test.") : tr("The curve in use now has not been tested yet."), tr("Run the core test on it before you go lower."));
        return;
    }
    const auto at = [this](int row) { return row >= 0 && row < steps_.size() ? mv(row) : QString(); };
    const QString next = at(advice_.row), passed = at(advice_.passed), failed = at(advice_.failed);
    switch (advice_.kind) {
    case Advice::Kind::None: strip_->say(Mark::Unknown, tr("The stock curve does not reach this clock.")); break;
    case Advice::Kind::Start:
        if (advice_.row == 0) strip_->say(Mark::Unknown, tr("There is nothing to save at this clock."), tr("Choose a higher one."));
        else strip_->say(Mark::Unknown, tr("Nothing tested at this clock yet."), tr("%1 is a careful start.").arg(next));
        break;
    case Advice::Kind::Deeper: strip_->say(Mark::Fine, tr("%1 passed.").arg(passed), tr("Next: %1.").arg(next)); break;
    case Advice::Kind::Between: strip_->say(Mark::Watch, tr("%1 passed, %2 failed.").arg(passed, failed), tr("Next: %1, between them.").arg(next)); break;
    case Advice::Kind::Safer: strip_->say(Mark::Problem, tr("%1 failed.").arg(failed), tr("Go back to %1.").arg(next)); break;
    case Advice::Kind::Done:
        strip_->say(Mark::Fine, tr("Limit found: %1 passed, %2 failed.").arg(passed, failed), tr("%1 leaves some room for every day.").arg(next));
        break;
    case Advice::Kind::End: strip_->say(Mark::Fine, tr("%1, the lowest voltage here, passed.").arg(passed)); break;
    }
}

void UndervoltDialog::preview() {
    const int row = table_->currentRow();
    const bool valid = row >= 0 && row < steps_.size();
    accept_->setEnabled(valid);
    next_->setEnabled(testFirst_ || (valid && row != advice_.row));
    if (!valid) {
        curve_.clear();
        for (QLabel *l : {voltage_, power_, limited_}) l->setText(QStringLiteral("—"));
        return;
    }
    curve_ = plans_[row];
    const auto &step = steps_[row];
    const double uv = double(in_.volts[step.point]), stock = double(in_.volts[step.point] + step.savedUv);
    plot_->setPoints(curve_);
    plot_->fitAxes();
    plot_->setLivePoints({QPointF(uv / 1000, clock())});
    voltage_->setText(step.savedUv ? QStringLiteral("%1 → %2 mV").arg(stock / 1000).arg(uv / 1000) : tr("%1 mV").arg(uv / 1000));
    const int peak = goals_[0]->property("mhz").toInt();
    power_->setText(share(uvplan::corePower(clock(), uv, peak, uvplan::voltageFor(in_.base, peak) * 1000)));
    // The newest measurement at the power limit; a stock one is preferred, because the gain is told against stock.
    const Evidence *ref = nullptr;
    for (const Evidence &e : in_.evidence)
        if (e.powerLimited && e.mhz > 0 && (!ref || std::pair(e.stock, e.t) > std::pair(ref->stock, ref->t))) ref = &e;
    const double refMv = ref ? uvplan::voltageFor(ref->curve, ref->mhz) : 0;
    const int reached = refMv > 0 ? uvplan::clockAtPower(curve_, ref->mhz, refMv) : 0;
    const int before = refMv > 0 ? uvplan::clockAtPower(in_.base, ref->mhz, refMv) : 0;
    limited_->setText(!reached || !before ? tr("not measured") : QStringLiteral("≈ %1 → %2 MHz").arg(before).arg(reached));
}
