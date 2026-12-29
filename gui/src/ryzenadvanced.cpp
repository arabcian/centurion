#include "ryzenadvanced.h"
#include "cpuinventoryview.h"
#include "experimentalui.h"
#include "pageparts.h"
#include "glyphs.h"
#include "platformprofile.h"
#include "pagerefresh.h"
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QMessageBox>
#include <QPainter>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <algorithm>
#include <ctime>
#include <utility>

namespace {
// Same two groups as calctx::advanced_key_allowed in the privileged helper.
const QStringList sharedKeys{"tdc", "edc", "shaper", "igpu", "fmax", "scalar"};
const QStringList firmwareKeys{"tctl", "ppt", "fast", "slow", "stapm"};
bool curve(const QString &key) { return key == "igpu" || key == "shaper"; }
qint64 bootMs() {
    timespec t{};
    return clock_gettime(CLOCK_BOOTTIME, &t) == 0 ? t.tv_sec * 1000LL + t.tv_nsec / 1000000 : -1;
}
QLabel *label(const QString &text = {}) {
    auto *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    return l;
}
QWidget *scroll(QWidget *body) {
    auto *s = new QScrollArea;
    s->setWidgetResizable(true);
    s->setFrameShape(QFrame::NoFrame);
    s->setWidget(body);
    return s;
}
QJsonValue valueOf(const QList<QSpinBox *> &edits) {
    if (edits.size() == 1) return edits.first()->value();
    QJsonArray rows;
    for (int i = 0; i < 15; i += 3)
        rows.append(QJsonArray{edits[i]->value(), edits[i + 1]->value(), edits[i + 2]->value()});
    return rows;
}
QList<int> unpack(const QString &key, const QJsonValue &value) {
    constexpr int invalid = 100000;
    if (key != "shaper") {
        const int n = value.toInt(invalid);
        if (n < -30 || n > 6500) return {};
        return {n};
    }
    const auto rows = value.toArray();
    if (rows.size() != 5) return {};
    QList<int> out;
    for (const auto &v : rows) {
        const auto row = v.toArray();
        if (row.size() != 3) return {};
        for (const auto &cell : row) {
            const int n = cell.toInt(invalid);
            if (n < -50 || n > 30) return {};
            out << n;
        }
    }
    return out;
}
// Where the live value (tick) and the target (knob) stand in the range of one trial.
class RangeBar final : public QWidget {
public:
    RangeBar() {
        setMinimumSize(60, 16);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    }
    void set(int lo, int hi, int live, int target) {
        lo_ = lo; hi_ = hi; live_ = live; target_ = target;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF rail(8, height() / 2.0 - 3, width() - 16, 6);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QLatin1String(theme::WELL)));
        p.drawRoundedRect(rail, 3, 3);
        if (hi_ <= lo_) return;
        const auto at = [&](int v) { return rail.left() + rail.width() * std::clamp(double(v - lo_) / (hi_ - lo_), 0.0, 1.0); };
        p.setBrush(QColor(QLatin1String(isEnabled() ? theme::ACCENT_SOFT : theme::BORDER)));
        p.drawRoundedRect(QRectF(rail.topLeft(), QPointF(at(target_), rail.bottom())), 3, 3);
        p.setBrush(QColor(QLatin1String(theme::FG_DIM)));
        p.drawRect(QRectF(at(live_) - 1, rail.top() - 4, 2, rail.height() + 8));
        if (live_ == target_) return;
        p.setBrush(QColor(QLatin1String(theme::ACCENT)));
        p.drawEllipse(QPointF(at(target_), rail.center().y()), 5, 5);
    }

private:
    int lo_ = 0, hi_ = 0, live_ = 0, target_ = 0;
};
} // namespace

RyzenAdvanced::RyzenAdvanced(QTabWidget *tabs, QVBoxLayout *outer, const QString &driver, Run run,
                             std::function<bool()> busy, std::function<quint64()> session, std::function<QString()> readMode,
                             bool merged)
    : QObject(tabs), tabs_(tabs), run_(std::move(run)), busy_(std::move(busy)), session_(std::move(session)),
      readMode_(std::move(readMode)), merged_(merged) {
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    combo_ = new QComboBox;
    combo_->setObjectName("advancedCurve");
    layout->addWidget(combo_);
    auto *stack = new QStackedWidget;
    layout->addWidget(stack);
    const QStringList bands{tr("Minimum"), tr("Low"), tr("Medium"), tr("High"), tr("Maximum")};
    const QStringList temperatures{tr("Cold"), tr("Moderate"), tr("Hot")};
    if (driver != "20") {
        combo_->addItem(tr("Curve Shaper"), "shaper");
        auto *panel = new QWidget;
        auto *grid = new QGridLayout(panel);
        grid->setHorizontalSpacing(12);
        grid->setVerticalSpacing(8);
        Field f{new QCheckBox(tr("Include Curve Shaper")), {}, {}, label()};
        grid->addWidget(f.use, 0, 0, 1, 3);
        grid->addWidget(f.range, 0, 3, 1, 4, Qt::AlignRight);
        for (int j = 0; j < 3; ++j) {
            grid->addWidget(label(temperatures[j]), 1, 1 + 2 * j, 1, 2, Qt::AlignCenter);
            grid->addWidget(label(tr("Live")), 2, 1 + 2 * j, Qt::AlignCenter);
            grid->addWidget(label(tr("Target")), 2, 2 + 2 * j, Qt::AlignCenter);
            grid->setColumnStretch(1 + 2 * j, 1);
            grid->setColumnStretch(2 + 2 * j, 2);
        }
        for (int i = 0; i < 5; ++i) {
            auto *band = label(bands[i]);
            grid->addWidget(band, 3 + i, 0);
            if (merged_) grid->setRowStretch(3 + i, 1);  // beside a taller table the bands spread, not the headings
            for (int j = 0; j < 3; ++j) {
                auto *edit = new QSpinBox;
                edit->setAccessibleName(bands[i] + " / " + temperatures[j]);
                f.edits << edit;
                f.live << label();
                grid->addWidget(f.live.last(), 3 + i, 1 + 2 * j, Qt::AlignCenter);
                grid->addWidget(edit, 3 + i, 2 + 2 * j, Qt::AlignVCenter);
            }
        }
        addField("shaper", f);
        stack->addWidget(panel);
        shaperGrid_ = panel;
    }
    auto scalarGrid = [this](QWidget *panel) {
        auto *grid = new QGridLayout(panel);
        grid->setHorizontalSpacing(14);
        grid->setVerticalSpacing(8);
        grid->setColumnStretch(0, 2);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(2, 1);
        grid->setColumnStretch(3, 1);
        const QStringList headers{tr("Include in profile"), tr("Live"), tr("Target"), tr("Trial range")};
        for (int i = 0; i < 4; ++i) {
            auto *header = label(headers[i]);
            header->setProperty("role", merged_ ? "heading" : "value");
            if (i) header->setAlignment(Qt::AlignCenter);
            if (i == 3)
                header->setToolTip(tr("Centurion's window for one trial, set around the live value. "
                                      "It is not a firmware limit and not a verified stable range."));
            grid->addWidget(header, 0, i);
        }
        return grid;
    };
    auto scalar = [this](QGridLayout *grid, const QString &key, const QString &name) {
        auto *edit = new QSpinBox;
        edit->setAccessibleName(name);
        Field f{new QCheckBox(name), {edit}, {label()}, label()};
        f.live.first()->setAlignment(Qt::AlignCenter);
        f.range->setAlignment(Qt::AlignCenter);
        int i = grid->rowCount();
        grid->addWidget(f.use, i, 0);
        grid->addWidget(f.live.first(), i, 1);
        grid->addWidget(edit, i, 2);
        grid->addWidget(f.range, i, 3);
        if (merged_) {
            f.bar = new RangeBar;
            f.bar->setToolTip(tr("Mark: live value. Bar: target within the trial range."));
            grid->addWidget(f.bar, i, 4);
            grid->setColumnStretch(4, 2);
        }
        addField(key, f);
    };
    combo_->addItem(tr("iGPU Curve Optimizer"), "igpu");
    if (!merged_) {
        auto *gpu = new QWidget;
        auto *gpuGrid = scalarGrid(gpu);
        scalar(gpuGrid, "igpu", tr("iGPU offset"));
        gpuGrid->setRowStretch(2, 1);
        stack->addWidget(gpu);
        layout->addStretch();
        curves_ = scroll(body);
        tabs_->addTab(curves_, tr("Curve Shaper / iGPU"));
    }

    auto *limitsBody = new QWidget;
    auto *power = new QVBoxLayout(limitsBody);
    // Merged: two tables of about equal length; without the STAPM rows TDC and EDC fit into the first one.
    const bool few = driver == "23";
    auto *panel = new QGroupBox(!merged_ ? tr("Power, current and boost limits")
                                : few    ? tr("Power, current and temperature") : tr("Power and temperature"));
    auto *grid = scalarGrid(panel);
    auto *boost = merged_ ? new QGroupBox(few ? tr("Boost and iGPU") : tr("Current, boost and iGPU")) : nullptr;
    auto *boostGrid = merged_ ? scalarGrid(boost) : grid;
    auto *currentGrid = few ? grid : boostGrid;
    scalar(grid, "ppt", driver == "20" ? tr("Fast PPT (W)") : tr("PPT (W)"));
    if (driver != "23") {
        scalar(grid, "stapm", tr("STAPM (W)"));
        if (driver != "20") scalar(grid, "fast", tr("Fast PPT (W)"));
        scalar(grid, "slow", tr("Slow PPT (W)"));
    }
    scalar(currentGrid, "tdc", tr("TDC (A)"));
    scalar(currentGrid, "edc", tr("EDC (A)"));
    scalar(grid, "tctl", tr("Tctl (°C)"));
    scalar(boostGrid, "fmax", tr("Fmax (MHz)"));
    scalar(boostGrid, "scalar", tr("Scalar (×)"));
    if (merged_) {
        // One page: the limits and the iGPU offset in two tables, Curve Shaper beside them.
        scalar(boostGrid, "igpu", tr("iGPU offset"));
        combo_->setParent(limitsBody);
        combo_->hide();  // nothing to choose: both curves are on the page
        auto *columns = new experimentalui::ColumnBox(theme::GAP_XS);  // one under the other in a narrow window
        auto *limitTables = new experimentalui::ColumnBox(theme::GAP_XS);
        limitTables->addPart(panel);
        limitTables->addPart(boost);
        limitTables->setStacked(shaperGrid_);
        columns->addPart(limitTables);
        // The tables keep their own height in every window; the capabilities below take what is left.
        columns->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        power->addWidget(columns);
        new glyphs::CardGlyph(panel, "power");
        new glyphs::CardGlyph(boost, "boost");
        if (shaperGrid_) {
            auto *shaper = new QGroupBox(tr("Curve Shaper"));
            new glyphs::CardGlyph(shaper, "shaper");
            auto *shaperBox = new QVBoxLayout(shaper);
            shaperBox->addWidget(shaperGrid_, 1);
            columns->addPart(shaper);
            shaperGrid_->show();
            shaperGrid_ = shaper;
            shaperNote_ = label();
            shaperNote_->setWordWrap(true);
            shaperNote_->hide();
            shaperBox->addWidget(shaperNote_);
        }
        delete body;
    } else {
        power->addWidget(panel);
    }
    auto *aod = new QPushButton(tr("Read ACPI AOD ranges"));
    aod->setObjectName("readAcpiAodRanges");
    const auto readInto = [this](CpuInventoryView *view, const QString &op) {
        run_({{"op", op}}, [view](const QJsonObject &r, const QString &error) { view->finishRead(r, error); });
    };
    if (merged_) {
        // The report stays open under the tables; the ACPI ranges open and close above it.
        auto *ranges = new CpuInventoryView(CpuInventoryView::Kind::AodRanges);
        ranges->setHeading(tr("ACPI AOD ranges"), "ranges");
        ranges->bindToggle(aod, nullptr, tr("Hide ACPI AOD ranges"), [ranges, readInto] { readInto(ranges, "aod_inventory"); });
        capabilities_ = new CpuInventoryView(CpuInventoryView::Kind::Capabilities);
        capabilities_->setHeading(tr("CPU capabilities and factory limits"), "chip", aod);
        power->addWidget(ranges, 1);
        power->addWidget(capabilities_, 1);
    } else {
        auto *tools = new QHBoxLayout;
        auto *inspect = new QPushButton(tr("CPU capabilities and factory limits"));
        inspect->setObjectName("readCpuCapabilities");
        tools->addWidget(inspect);
        tools->addWidget(aod);
        power->addLayout(tools);
        auto inventory = [power, readInto](CpuInventoryView::Kind kind, QPushButton *button, QPushButton *other,
                                           const QString &title, const QString &op) {
            auto *view = new CpuInventoryView(kind);
            view->setMinimumHeight(240);
            power->addWidget(view);
            view->bindToggle(button, other, title, [view, readInto, op] { readInto(view, op); });
        };
        inventory(CpuInventoryView::Kind::Capabilities, inspect, aod, tr("Hide CPU capabilities"), "curve_capabilities");
        inventory(CpuInventoryView::Kind::AodRanges, aod, inspect, tr("Hide ACPI AOD ranges"), "aod_inventory");
        power->addStretch(1);
    }
    limits_ = scroll(limitsBody);
    if (merged_) curves_ = limits_;
    tabs_->addTab(limits_, merged_ ? tr("Curve Shaper / PBO") : tr("PBO / DPTC"));

    footer_ = new QWidget;
    auto *actions = new QVBoxLayout(footer_);
    actions->setContentsMargins(8, 0, 8, 6);
    actions->setSpacing(2);
    summary_ = label();
    status_ = label();
    modeNote_ = label(customHint());
    modeNote_->setObjectName("ryzenCustomPolicy");
    offsets_ = new QCheckBox(tr("Save CPU offsets too"));
    clear_ = new QPushButton(tr("Clear selection"));
    read_ = new QPushButton(tr("Read live"));
    read_->setObjectName("readAdvancedLive");
    test_ = new QPushButton(tr("Test selected for 30 s"));
    test_->setObjectName("btnAccent");
    approve_ = new QCheckBox(tr("Approve for presets in this mode"));
    keep_ = new QPushButton(tr("Keep live setting"));
    keep_->setObjectName("keepAdvanced");
    approve_->setObjectName("approveAdvanced");
    undo_ = new QPushButton(tr("Revert now"));
    if (merged_) {
        // The words over the page's action bar: reading at the left, the trial in the middle, the choices at the right.
        actions->setSpacing(theme::GAP_XS);
        for (QLabel *l : {summary_, status_, modeNote_}) { l->setAlignment(Qt::AlignCenter); actions->addWidget(l); }
        auto *trial = pageparts::strip({test_, keep_, undo_, approve_});
        actions->addWidget(new pageparts::ActionBar(read_, trial, pageparts::strip({offsets_, clear_}, theme::GAP_M)));
    } else {
        // One row: what is selected and what happened on the left, every action on the right; the policy under it.
        auto *texts = new QVBoxLayout;
        texts->setSpacing(0);
        texts->addWidget(summary_);
        texts->addWidget(status_);
        auto *line = new QHBoxLayout;
        line->setSpacing(8);
        line->addWidget(read_);
        line->addLayout(texts, 1);
        for (QWidget *w : QList<QWidget *>{offsets_, clear_, test_, approve_, keep_, undo_}) line->addWidget(w);
        actions->addLayout(line);
        actions->addWidget(modeNote_);
    }
    modeNote_->setProperty(merged_ ? "role" : "tone", merged_ ? "muted" : "dim");
    for (auto *l : {summary_, status_, modeNote_}) l->setWordWrap(true);
    outer->addWidget(footer_);
    timer_ = new QTimer(this);
    timer_->setInterval(250);
    connect(timer_, &QTimer::timeout, this, [this] {
        const auto now = bootMs();
        if (now < 0 || now >= deadline_) {
            decide(false);
            return;
        }
        const auto remaining = (deadline_ - now + 999) / 1000;
        say((revision_ != trialRevision_)
                             ? tr("Power mode changed. Automatic rollback in %1 s.").arg(remaining)
                             : tr("Verified. Automatic rollback in %1 s.").arg(remaining));
    });
    connect(clear_, &QPushButton::clicked, this, [this] { load({}, offsets_->isChecked()); });
    connect(read_, &QPushButton::clicked, this, [this] {
        capabilitiesRead_ = false;  // read again with the live values
        readPage();
    });
    connect(test_, &QPushButton::clicked, this, &RyzenAdvanced::startTrial);
    connect(keep_, &QPushButton::clicked, this, [this] { decide(true); });
    connect(undo_, &QPushButton::clicked, this, [this] { decide(false); });
    if (!merged_) connect(combo_, &QComboBox::currentIndexChanged, stack, &QStackedWidget::setCurrentIndex);
    activation_ = new PageRefresh(tabs_, this, [this] { readPage(); }, [this] {
        // Returning from another main page may follow writes even in the same mode.
        // Do not disturb an active trial or its rollback timer.
        if (!active()) { invalidate(); refresh(); }
    });
    connect(combo_, &QComboBox::activated, this, [this] { activation_->request(); });
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        refresh();
        if (!features().isEmpty()) activation_->request();
    });
    refresh();
}

// An empty line would only make the footer taller.
void RyzenAdvanced::say(const QString &text) {
    status_->setText(text);
    status_->setVisible(!text.isEmpty() && (active() || !features().isEmpty()));
}

void RyzenAdvanced::readCapabilities() {
    if (!capabilities_ || !capabilities_->beginRead()) return;
    capabilitiesRead_ = capabilitiesPending_ = true;
    refresh();
    run_({{"op", "curve_capabilities"}}, [this](const QJsonObject &r, const QString &error) {
        capabilitiesPending_ = false;
        capabilities_->finishRead(r, error);
        refresh();
    });
}

QStringList RyzenAdvanced::features() const {
    if (merged_ && tabs_->currentWidget() == limits_)
        return shaperGrid_ ? QStringList{"limits", "igpu", "shaper"} : QStringList{"limits", "igpu"};
    if (tabs_->currentWidget() == limits_) return {"limits"};
    return tabs_->currentWidget() == curves_ ? QStringList{combo_->currentData().toString()} : QStringList();
}

void RyzenAdvanced::addField(const QString &key, Field f) {
    f.use->setObjectName("include_" + key);
    fields_.insert(key, f);
    connect(f.use, &QCheckBox::toggled, this, [this, key](bool on) {
        if (active() || reading_ || pendingBusy_ || !keyAllowed(mode_, key)) return;
        if (on)
            selected_[key] = valueOf(fields_[key].edits);
        else
            selected_.remove(key);
        refresh();
    });
    int i = 0;
    for (auto *edit : f.edits) {
        edit->setObjectName(key + QString::number(i++));
        edit->setAlignment(Qt::AlignCenter);
        edit->setKeyboardTracking(false);
        connect(edit, &QSpinBox::valueChanged, this, [this, key] {
            if (active() || reading_ || pendingBusy_ || !keyAllowed(mode_, key)) return;
            selected_[key] = valueOf(fields_[key].edits);
            refresh();
        });
    }
}

void RyzenAdvanced::render(const QString &key) {
    auto &f = fields_[key];
    const bool checked = selected_.contains(key);
    const bool permitted = keyAllowed(mode_, key);
    const bool firmware = mode_ == "custom" && firmwareKeys.contains(key);
    const QSignalBlocker block(f.use);
    f.use->setChecked(checked);
    const auto &s = f.snapshot;
    auto live = unpack(key, s.value("live").toObject().value(key));
    const auto target = checked ? unpack(key, selected_.value(key)) : live;
    const bool matrix = key == "shaper";
    const bool hx = s.value("experimental_chiplet").toBool();
    const auto bounds = s.value("trial_bounds").toArray();
    int lo = bounds.at(0).toInt(100000), hi = bounds.at(1).toInt(-100000);
    const bool writable = permitted && s.value("ok").toBool() && s.value("qualified").toBool() && !live.isEmpty() &&
                          (matrix || (lo >= -30 && hi <= 6500 && lo <= live.first() && hi >= live.first()));
    f.valid = writable && !target.isEmpty();
    for (int i = 0; i < f.edits.size(); ++i) {
        auto *edit = f.edits[i];
        const QSignalBlocker guard(edit);
        const int n = live.value(i);
        if (matrix) {
            lo = qMin(n, qMax(hx ? -35 : -20, n - 5));
            hi = qMax(n, qMin(hx ? 20 : 0, n + 5));
        }
        f.live[i]->setText(live.isEmpty() ? QStringLiteral("—") : QString::number(n));
        const int v = target.value(i);
        const bool inside = writable && !target.isEmpty() && v >= lo && v <= hi;
        f.valid &= inside;
        // Leave the disabled control in place even if no live Tctl was reported.
        edit->setVisible(merged_ || firmware || !target.isEmpty());
        edit->setSpecialValueText(target.isEmpty() ? QStringLiteral("—") : QString());
        edit->setRange(inside ? lo : v, inside ? hi : v);
        edit->setValue(v);
        edit->setEnabled(inside && !active() && !reading_ && !pendingBusy_);
    }
    if (f.bar) {
        const bool known = writable && !target.isEmpty();
        static_cast<RangeBar *>(f.bar)->set(known ? lo : 0, known ? hi : 0, live.value(0), target.value(0));
    }
    f.use->setEnabled(!active() && !reading_ && !pendingBusy_ && permitted && (checked || f.valid));
    f.use->setToolTip(firmware ? customHint() : QString());
    f.range->setText(firmware         ? tr("FW Attributes")
                     : live.isEmpty() ? tr("Unavailable")
                     : !writable      ? tr("Read only")
                     : !f.valid       ? tr("Uncheck to reset")
                     : matrix         ? tr("Up to ±5 per cell")
                                      : tr("%1 to %2").arg(lo).arg(hi));
    f.range->setToolTip(s.value("error").toString());
}

void RyzenAdvanced::refresh() {
    const bool knownMode = allowed({}, mode_);
    const auto effective = forMode(mode_, selected_);
    modeNote_->setVisible(mode_ == "custom");
    const auto names = [this](const QStringList &keys) {
        QStringList out;
        for (const auto &key : keys)
            out << (key == "shaper" ? tr("Curve Shaper") : fields_.contains(key) ? fields_[key].use->text() : key);
        return out.join(", ");
    };
    QStringList missing;
    // Without a reading the grid stays in place, greyed out, unless its target has to be taken out of the selection.
    if (shaperNote_) shaperGrid_->setEnabled(shaperNote_->isHidden() || selected_.contains("shaper"));
    for (const auto &key : fields_.keys())
        render(key);
    for (const auto &key : effective.keys())
        if (!fields_.contains(key) || !fields_[key].valid) missing << key;
    const bool editing = !features().isEmpty();
    footer_->setVisible(editing || active() || (tabs_->currentIndex() == 0 && !selected_.isEmpty()));
    read_->setVisible(editing && !active());
    say(status_->text());
    combo_->setEnabled(!active());
    read_->setEnabled(!reading_ && !active() && !features().isEmpty());
    clear_->setEnabled(!active() && !selected_.isEmpty());
    offsets_->setEnabled(!active() && !selected_.isEmpty());
    test_->setVisible(editing && id_.isEmpty());
    test_->setEnabled(knownMode && !reading_ && !capabilitiesPending_ && !pendingBusy_ && !active() && !effective.isEmpty() && missing.isEmpty());
    const bool keep = !id_.isEmpty() && canKeep_ && mode_ == trialMode_;
    keep_->setVisible(keep);
    approve_->setVisible(keep);
    undo_->setVisible(!id_.isEmpty());
    for (QWidget *w : QList<QWidget *>{keep_, approve_, undo_})
        w->setEnabled(!applying_);
    summary_->setText(!knownMode ? tr("Read only. The active power mode could not be verified.")
                      : !selected_.isEmpty() && effective.isEmpty()
                          ? tr("All selected targets are managed by firmware in Custom.")
                      : selected_.isEmpty() ? tr("Check a setting or edit a target to include it in the profile.")
                      : !missing.isEmpty()  ? tr("Read or review these targets before testing: %1").arg(names(missing))
                                            : tr("%1 · Selected settings: %2").arg(mode_, names(effective.keys())));
}

void RyzenAdvanced::load(const QJsonObject &values, bool offsets) {
    selected_ = values;
    offsets_->setChecked(offsets);
    refresh();
}
bool RyzenAdvanced::includeOffsets() const { return selected_.isEmpty() || offsets_->isChecked(); }

void RyzenAdvanced::invalidate() {
    ++revision_;
    for (auto &f : fields_)
        f.snapshot = {};
}
bool RyzenAdvanced::allowed(const QString &requested, const QString &actual) {
    return pp::VALID_PROFILES.contains(actual) && (requested.isEmpty() || requested == actual);
}

bool RyzenAdvanced::keyAllowed(const QString &mode, const QString &key) {
    return allowed({}, mode) && (sharedKeys.contains(key) || (mode != "custom" && firmwareKeys.contains(key)));
}

bool RyzenAdvanced::knownTargets(const QJsonObject &saved) {
    for (auto it = saved.constBegin(); it != saved.constEnd(); ++it)
        if (!sharedKeys.contains(it.key()) && !firmwareKeys.contains(it.key())) return false;
    return true;
}

QJsonObject RyzenAdvanced::forMode(const QString &mode, const QJsonObject &saved) {
    // Preserve the full profile for Save and subsequent power-mode changes.
    QJsonObject out;
    for (auto it = saved.constBegin(); it != saved.constEnd(); ++it)
        if (keyAllowed(mode, it.key())) out.insert(it.key(), it.value());
    return out;
}

QString RyzenAdvanced::customHint() {
    return tr("Custom allows CPU CO, Curve Shaper, iGPU CO, TDC, EDC, Fmax and Scalar where supported. "
              "Set power and temperature limits in FW Attributes. Tctl, PPT, STAPM and fast/slow PPT stay saved but "
              "are skipped. "
              "Test and approve advanced targets separately in each mode.");
}

void RyzenAdvanced::profileApplied(const QString &message) {
    if (active()) return;
    invalidate();
    refresh();
    if (!features().isEmpty() && tabs_->isVisible()) {
        afterRead_ = message;
        activation_->request();
    }
}

bool RyzenAdvanced::updateMode(const QString &mode) {
    if (mode == mode_) return false;
    mode_ = mode;
    // A switch invalidates the trial snapshot even if Fn+Q cycles back.
    canKeep_ = false;
    afterRead_.clear();
    invalidate();
    refresh();
    return true;
}

void RyzenAdvanced::setMode(const QString &mode) {
    if (updateMode(mode) && !active()) activation_->request();
}

void RyzenAdvanced::contextChanged() {
    if (readMode_) updateMode(readMode_());
    if (active()) return;
    invalidate();
    refresh();
    activation_->request();
}

void RyzenAdvanced::retryPending() {
    if (pendingBusy_ && !busy_() && !active() && tabs_->isVisible()) activation_->request();
}

void RyzenAdvanced::readPage() {
    if (!tabs_->isVisible()) return;
    if (readMode_) updateMode(readMode_());
    const QStringList keys = features();
    if (keys.isEmpty()) { pendingBusy_ = false; return; }
    if (active()) return;
    if (reading_) {
        queued_ = true;
        return;
    }
    for (auto it = fields_.begin(); it != fields_.end(); ++it)
        if (keys.contains(curve(it.key()) ? it.key() : QStringLiteral("limits"))) it->snapshot = {};
    pendingBusy_ = busy_();
    if (pendingBusy_) {
        say(tr("Finish the active CO operation first."));
        refresh();
        return;
    }
    reading_ = true;
    say(tr("Reading live values…"));
    refresh();
    readFeature(keys, {}, revision_);
}

void RyzenAdvanced::readFeature(QStringList keys, QStringList errors, quint64 revision) {
    const QString key = keys.takeFirst();
    run_({{"op", "advanced_read"}, {"params", QJsonObject{{"feature", key}}}},
         [this, key, keys, errors, revision](const QJsonObject &reply, const QString &error) mutable {
             const auto shown = features();
             if (tabs_->isVisible() && revision == revision_ && shown.contains(key) && !queued_) {
                 const bool ok =
                     error.isEmpty() && reply.value("ok").toBool() && reply.value("mode").toString() == mode_;
                 if (ok) {
                     const auto rows = reply.value("rows").toObject();
                     for (auto it = fields_.begin(); it != fields_.end(); ++it)
                         if (key == "limits" ? !curve(it.key()) : it.key() == key)
                             it->snapshot = key == "limits" ? rows.value(it.key()).toObject() : reply;
                 }
                 const QString problem = ok                ? QString()
                                         : error.isEmpty() ? tr("Read failed or power mode changed. Refresh live values.")
                                                           : error;
                 if (merged_ && key == "shaper") {
                     // The reason stands under the grid; refresh() greys it out.
                     shaperNote_->setVisible(!ok);
                     shaperNote_->setText(tr("Curve Shaper is not available on this computer now: %1").arg(problem));
                 } else if (!ok) {
                     errors << (merged_ && key == "igpu" ? fields_[key].use->text() + ": " + problem : problem);
                 }
                 if (!keys.isEmpty() && !busy_()) {
                     refresh();  // what is known so far; the controls stay locked while reading
                     readFeature(keys, errors, revision);
                     return;
                 }
                 if (!keys.isEmpty()) queued_ = true;  // something else started: read the rest once it is done
                 say(errors.isEmpty() ? std::exchange(afterRead_, QString()) : errors.join(merged_ ? " · " : "\n"));
             } else if (!queued_) {
                 // Do not leave "Reading…" behind when no newer read replaces this one.
                 say(tr("Read failed or power mode changed. Refresh live values."));
             }
             reading_ = false;
             // Dispatch a queued read before re-enabling controls based on the previous result.
             if (std::exchange(queued_, false) && tabs_->isVisible() && !features().isEmpty()) {
                 readPage();
                 return;
             }
             refresh();
             // The report opens with the page, once the helper has answered: a refused request is not repeated.
             if (!capabilitiesRead_ && tabs_->isVisible() && !features().isEmpty() &&
                 std::any_of(fields_.cbegin(), fields_.cend(), [](const Field &f) { return f.snapshot.value("ok").toBool(); }))
                 readCapabilities();
         });
}

void RyzenAdvanced::startTrial() {
    if (active() || reading_ || !test_->isEnabled()) return;
    if (busy_()) {
        say(tr("Finish the active CO operation first."));
        return;
    }
    const auto session = session_();
    if (!session) {
        say(tr("Unlock hardware controls first."));
        return;
    }
    const auto mode = mode_;
    const auto targets = forMode(mode, selected_);
    if (targets.isEmpty()) return;
    const auto revision = revision_;
    QJsonObject expected;
    for (const auto &key : targets.keys())
        expected[key] = fields_[key].snapshot.value("live").toObject().value(key);
    if (QMessageBox::warning(
            tabs_, tr("Temporary hardware change"),
            tr("Test these targets in %1? An unstable setting can freeze the computer before rollback.").arg(mode) +
                "\n\n" + QString::fromUtf8(QJsonDocument(targets).toJson(QJsonDocument::Compact)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (session != session_() || busy_() || !test_->isEnabled() || mode != mode_ || revision != revision_ ||
        targets != forMode(mode_, selected_))
        return;
    trialMode_ = mode;
    trialRevision_ = revision;
    afterRead_.clear();
    keepFailure_.clear();
    applying_ = true;
    approve_->setChecked(false);
    say(tr("Starting temporary trial…"));
    refresh();
    Q_EMIT activityChanged();
    run_({{"op", "advanced_trial"},
          {"params", QJsonObject{{"mode", mode}, {"expected", expected}, {"target", targets}}}},
         [this](const QJsonObject &r, const QString &error) {
             applying_ = false;
             const bool ok =
                 error.isEmpty() && r.value("ok").toBool() && r.value("verification").toString() == "verified";
             id_ = r.value("state").toString() == "original" ? QString() : r.value("trial").toString();
             deadline_ = r.value("deadline_ms").toInteger();
             const bool sameMode = mode_ == trialMode_ && revision_ == trialRevision_;
             canKeep_ = ok && sameMode && r.value("can_keep").toBool() && !id_.isEmpty();
             if (ok && !id_.isEmpty()) {
                 say(sameMode ? tr("Verified. Automatic rollback is armed.")
                                           : tr("Power mode changed. Automatic rollback is armed."));
                 // The helper may return after Fn+Q. Never show the old mode's
                 // verified result as the current mode's live reading.
                 if (sameMode) {
                     const auto values = r.value("live").toObject();
                     for (const auto &key : values.keys())
                         if (fields_.contains(key) && keyAllowed(mode_, key))
                             fields_[key].snapshot["live"] = QJsonObject{{key, values.value(key)}};
                 }
                 timer_->start();
             } else {
                 invalidate();
                 say(error.isEmpty() ? tr("Trial unverified. Read live again.") : error);
             }
             refresh();
             Q_EMIT activityChanged();
         });
}

void RyzenAdvanced::decide(bool keep) {
    if (id_.isEmpty() || applying_) return;
    const auto id = id_;
    const bool approve = keep && approve_->isChecked();
    if (keep) {
        const auto session = session_();
        if (!session) {
            say(tr("Unlock hardware controls first."));
            return;
        }
        if (QMessageBox::warning(
                tabs_, tr("Keep experimental setting"),
                approve ? tr("Stop rollback and allow profiles and scenes to reuse these exact settings in %1?")
                              .arg(trialMode_)
                        : tr("Stop automatic rollback and keep these settings for this session?"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        if (id != id_ || applying_ || !canKeep_ || mode_ != trialMode_ || session != session_()) return;
    }
    timer_->stop();
    applying_ = true;
    say(keep ? tr("Verifying targets…") : tr("Restoring original values…"));
    refresh();
    run_({{"op", keep ? "trial_keep" : "trial_revert"},
          {"params", QJsonObject{{"trial", id}, {"approve_preset", approve}}}},
         [this, keep, approve, id](const QJsonObject &r, const QString &error) {
             if (id_ != id) return;
             applying_ = canKeep_ = false;
             const bool ok = error.isEmpty() && r.value("ok").toBool() &&
                             (keep ? r.value("kept").toBool() : r.value("state").toString() == "original");
             // Closed elsewhere, for example by Reset: there is nothing left to keep or revert.
             const bool ended = r.value("trial_missing").toBool();
             if (ok || ended) id_.clear();
             invalidate();
             say(ended     ? tr("This trial had already ended. Check the live values.")
                              : !ok     ? tr("Unverified. %1").arg(error)
                              : !keep   ? tr("Original values restored and verified.")
                              : approve && !r.value("approved").toBool() ? tr("Kept for this session, but scene approval failed: %1").arg(r.value("approval_warning").toString())
                              : approve ? tr("Approved for this mode. Save the profile to use it in scenes.")
                                        : tr("Kept for this session."));
             refresh();
             Q_EMIT activityChanged();
             if (keep && !ok && !ended) {
                 keepFailure_ = error;
                 decide(false);
             } else if ((ok || ended) && !features().isEmpty()) {
                 afterRead_ = status_->text();
                 if (!keepFailure_.isEmpty()) {
                     afterRead_ = tr("Could not keep settings. %1").arg(keepFailure_) + " " + afterRead_;
                     keepFailure_.clear();
                 }
                 readPage();
             }
         });
}
