#include "calibrationdialog.h"
#include "dialoglook.h"
#include "consolelog.h"
#include "glyphs.h"
#include "pageparts.h"
#include "theme.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStyle>
#include <QTimer>
#include <QTimeZone>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>

namespace {

constexpr int LABEL_W = 110, LACK_W = 170;

using calibrationplan::Lack;

class QuietBox final : public pageparts::Choice {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};
class QuietSpin final : public QSpinBox {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};

QLabel *text(const QString &words, const char *role, bool wrap = false) {
    auto *l = wrap ? new QLabel(words) : static_cast<QLabel *>(new pageparts::Line);
    l->setTextFormat(Qt::PlainText);
    l->setText(words);
    l->setProperty("role", role);
    l->setWordWrap(wrap);
    l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    return l;
}

/// Name, what it is about, and the picture of a group.
struct About { QString name, words; const char *glyph; };
About about(const QString &id) {
    using D = CalibrationDialog;
    if (id == QLatin1String("cpu")) return {D::tr("Processor"), D::tr("Boost, energy preference and frequency limits"), "chip"};
    if (id == QLatin1String("idle")) return {D::tr("Sleep and wake-ups"), D::tr("Sleep depth and what ends it"), "moon"};
    if (id == QLatin1String("sched")) return {D::tr("Scheduler timing"), D::tr("Whose turn it is and for how long"), "clock"};
    if (id == QLatin1String("balance")) return {D::tr("Core placement"), D::tr("On which core a program runs"), "cores"};
    if (id == QLatin1String("bore")) return {D::tr("Short bursts (BORE)"), D::tr("How much brief work is favoured"), "boost"};
    if (id == QLatin1String("memory")) return {D::tr("Memory"), D::tr("Swapping, freeing and write-back"), "memory"};
    if (id == QLatin1String("thp")) return {D::tr("Huge pages (THP)"), D::tr("Large memory blocks"), "table"};
    if (id == QLatin1String("storage")) return {D::tr("Storage"), D::tr("Scheduler, queues and read-ahead"), "disk"};
    return {D::tr("Devices at rest"), D::tr("Power saving of PCIe, USB and sound"), "plug"};
}

/// How much a group lacks data: a long bar needs the most.
class LackBar final : public QWidget {
public:
    LackBar() { setFixedHeight(6); setMinimumWidth(LACK_W); }
    void set(double share, const char *const *color) { share_ = share; color_ = color; update(); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QLatin1String(theme::BG3)));
        p.drawRoundedRect(rect(), 3, 3);
        if (!color_ || share_ <= 0) return;
        p.setBrush(QColor(QLatin1String(*color_)));
        p.setOpacity(isEnabled() ? 1.0 : 0.45);
        p.drawRoundedRect(QRectF(0, 0, std::max(6.0, width() * share_), height()), 3, 3);
    }
private:
    double share_ = 0;
    const char *const *color_ = nullptr;
};

const char *const *toneAt(Lack l) { return l == Lack::Everything || l == Lack::Most ? &theme::WARN : l == Lack::Some ? &theme::INFO : &theme::OK; }

}  // namespace

/// One group: the whole row picks it.
class CalibrationGroupRow final : public QFrame {
public:
    CalibrationGroupRow(const QString &id, std::function<void()> changed) : id_(id) {
        setObjectName(QStringLiteral("tuneRow"));
        setProperty("group", id);
        const About a = about(id);
        auto *grid = new QGridLayout(this);
        grid->setContentsMargins(theme::GAP_S, 5, theme::GAP_M, 5);
        grid->setHorizontalSpacing(theme::GAP_S);
        grid->setVerticalSpacing(1);
        box = new QCheckBox;
        box->setAccessibleName(a.name);
        // Automatic: no switch, because an open one would say that the group is left out; the words get its place.
        auto *mark = new QLabel;
        mark->setPixmap(glyphs::icon(QLatin1String(a.glyph)).pixmap(20, 20));
        grid->addWidget(box, 0, 0, 2, 1, Qt::AlignVCenter);
        grid->addWidget(mark, 0, 1, 2, 1, Qt::AlignVCenter);
        grid->addWidget(text(a.name, "groupTitle"), 0, 2);
        grid->addWidget(text(a.words, "sensorDetail"), 1, 2);
        word_ = text({}, "sensorDetail");
        word_->setFixedWidth(LACK_W);
        bar_ = new LackBar;
        bar_->setFixedWidth(LACK_W);
        grid->addWidget(word_, 0, 3);
        grid->addWidget(bar_, 1, 3, Qt::AlignVCenter);
        grid->setColumnMinimumWidth(2, 150);
        grid->setColumnStretch(2, 1);
        connect(box, &QCheckBox::toggled, this, [this, changed = std::move(changed)] { mark_(); changed(); });
    }
    QString id() const { return id_; }
    bool present() const { return present_; }
    /// nullptr: nothing to measure here, for the reason in `why`.
    void show(const calibrationplan::Group *g, const QString &why) {
        present_ = g;
        if (!g) {
            say(why, &theme::MUTED);
            bar_->set(0, nullptr);
            setToolTip({});
            box->setChecked(false);
            return;
        }
        const Lack l = lack(*g);
        const QString open = CalibrationDialog::tr("%n open", nullptr, g->open);
        say(l == Lack::Everything ? CalibrationDialog::tr("No data yet")
            : l == Lack::Most     ? CalibrationDialog::tr("Needs data most") + QStringLiteral(" · ") + open
            : l == Lack::Some     ? CalibrationDialog::tr("More data helps") + QStringLiteral(" · ") + open
                                  : CalibrationDialog::tr("Enough data"), toneAt(l));
        bar_->set(l == Lack::Everything ? 1.0 : std::max(0.04, g->need), toneAt(l));
        QStringList lines;
        for (const auto &k : g->keys) lines << (k.open ? QStringLiteral("○ ") : QStringLiteral("● ")) + (k.label.isEmpty() ? k.key : k.label);
        constexpr int MOST = 24;
        const int more = int(lines.size()) - MOST;
        if (more > 0) { lines = lines.mid(0, MOST); lines << CalibrationDialog::tr("and %n more", nullptr, more); }
        setToolTip(CalibrationDialog::tr("○ still open   ● settled") + QStringLiteral("\n\n") + lines.join(QLatin1Char('\n')));
    }
    void waiting(const QString &words) { say(words, &theme::MUTED); bar_->set(0, nullptr); }
    void lock(bool locked) { box->setVisible(!locked); box->setEnabled(!locked && present_); setCursor(box->isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor); mark_(); }

    QCheckBox *box;

protected:
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()) && box->isEnabled()) box->toggle();
        QFrame::mouseReleaseEvent(e);
    }

private:
    void say(const QString &words, const char *const *color) {
        word_->setText(words);
        theme::setLiveSheet(word_, [color] { return QStringLiteral("color:%1; background:transparent;").arg(QLatin1String(*color)); });
    }
    void mark_() {
        const bool on = box->isChecked() && box->isEnabled();
        if (property("on").toBool() == on) return;
        setProperty("on", on);
        style()->unpolish(this);
        style()->polish(this);
    }
    QString id_;
    bool present_ = true;
    QLabel *word_;
    LackBar *bar_;
};

namespace {

/// A choice between a few words: one rail in the experimental interface, plain radio buttons in the classic one.
QWidget *segments(QButtonGroup *group, const QStringList &names) {
    const bool studio = theme::experimentalEnabled();
    QWidget *host = studio ? new QFrame : new QWidget;
    auto *row = new QHBoxLayout(host);
    row->setContentsMargins(studio ? QMargins(3, 3, 3, 3) : QMargins());
    row->setSpacing(studio ? 2 : theme::GAP_M);
    if (studio) host->setObjectName(QStringLiteral("segmentRail"));
    for (int i = 0; i < names.size(); ++i) {
        auto *b = new QRadioButton(names.at(i));
        if (studio) b->setObjectName(QStringLiteral("segment"));
        group->addButton(b, i);
        row->addWidget(b);
    }
    host->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return host;
}

QFrame *card(QVBoxLayout *&column) {
    auto *frame = new QFrame;
    if (theme::experimentalEnabled()) frame->setObjectName(QStringLiteral("diagCard"));
    else frame->setFrameShape(QFrame::StyledPanel);
    column = new QVBoxLayout(frame);
    column->setContentsMargins(theme::GAP_M, theme::GAP_M, theme::GAP_M, theme::GAP_M);
    column->setSpacing(theme::GAP_S);
    return frame;
}

}  // namespace

CalibrationDialog::CalibrationDialog(const Setup &setup, QWidget *parent) : QDialog(parent), setup_(setup) {
    setObjectName(QStringLiteral("calibrationMenu"));  // DialogSizes keeps the size under it
    setWindowTitle(tr("Calibration"));
    setMinimumHeight(560);
    resize(1080, 700);
    auto *all = new QVBoxLayout(this);
    all->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    all->setSpacing(theme::GAP_M);
    if (setup_.rest.valid()) all->addWidget(restCard());
    auto *cards = new QHBoxLayout;
    cards->setSpacing(theme::GAP_M);
    cards->addWidget(groupsCard(), 1);
    cards->addWidget(optionsCard(), 1);
    all->addLayout(cards, 1);

    baselineMark_ = new QLabel;
    baseline_ = text({}, "sensorDetail");
    summary_ = text({}, "groupTitle");
    auto *words = new QGridLayout;
    words->setHorizontalSpacing(theme::GAP_S);
    words->setVerticalSpacing(2);
    words->addWidget(summary_, 0, 0, 1, 2);
    words->addWidget(baselineMark_, 1, 0);
    words->addWidget(baseline_, 1, 1);
    words->setColumnStretch(1, 1);
    cancelBoot_ = new QPushButton(tr("Cancel the scheduled one"));
    auto *close = new QPushButton(tr("Close"));
    start_ = new QPushButton;
    start_->setObjectName(QStringLiteral("btnAccent"));
    start_->setDefault(true);
    all->addLayout(words);
    all->addLayout(dialoglook::foot({start_, cancelBoot_}, close, false));
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(start_, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancelBoot_, &QPushButton::clicked, this, [this] { cancelScheduled_ = true; accept(); });

    when_->button(setup_.atBoot ? 1 : 0)->setChecked(true);
    if (setup_.atBoot) sessions_->setValue(4);
    mode_->button(0)->setChecked(true);
    refresh();
    start_->setFocus();
    load(false);
}

/// The interrupted calibration, above everything else. Nothing starts by itself.
QWidget *CalibrationDialog::restCard() {
    QVBoxLayout *column = nullptr;
    QFrame *frame = card(column);
    const QJsonObject req = setup_.rest.request;
    const auto groups = req.value(QLatin1String("options"))[QLatin1String("groups")].toArray();
    QString what = groups.isEmpty() ? tr("All groups") : tr("%n group(s)", nullptr, int(groups.size()));
    if (const QString scene = req.value(QLatin1String("scene")).toString(); !scene.isEmpty()) {
        const auto at = std::find_if(setup_.scenes.cbegin(), setup_.scenes.cend(), [&](const auto &s) { return s.second == scene; });
        what += QStringLiteral(" · ") + (at == setup_.scenes.cend() ? scene : at->first);
    }
    auto *go = new QPushButton(tr("Resume"));
    go->setToolTip(tr("Measures for the time that was left, with the same choices. What was measured before counts."));
    auto *drop = new QPushButton(tr("Discard"));
    drop->setToolTip(tr("Does not offer it again. The finished measurements stay."));
    auto *row = new QGridLayout;
    row->setHorizontalSpacing(theme::GAP_S);
    row->setVerticalSpacing(2);
    row->addWidget(text(tr("Unfinished calibration: %1 left").arg(length(setup_.rest.minutes)), "groupTitle"), 0, 0);
    row->addWidget(text(what, "sensorDetail"), 1, 0);
    row->addWidget(go, 0, 1, 2, 1, Qt::AlignVCenter);
    row->addWidget(drop, 0, 2, 2, 1, Qt::AlignVCenter);
    row->setColumnStretch(0, 1);
    column->addLayout(row);
    connect(go, &QPushButton::clicked, this, [this] { resumed_ = true; accept(); });
    connect(drop, &QPushButton::clicked, this, [this, frame] { restDiscarded_ = true; frame->hide(); });
    return frame;
}

QWidget *CalibrationDialog::groupsCard() {
    QVBoxLayout *column = nullptr;
    QFrame *frame = card(column);
    mode_ = new QButtonGroup(this);
    neediest_ = new QPushButton(tr("Pick the neediest"));
    neediest_->setToolTip(tr("Chooses the groups where new measurements help the most."));
    all_ = new QPushButton(tr("All"));
    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_S);
    head->addWidget(segments(mode_, {tr("Automatic"), tr("Choose groups")}));
    head->addStretch(1);
    head->addWidget(neediest_);
    head->addWidget(all_);
    column->addLayout(head);
    about_ = text({}, "sensorDetail", true);
    about_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    about_->ensurePolished();
    about_->setFixedHeight(2 * about_->fontMetrics().lineSpacing() + 4);  // the rows under it keep their place
    column->addWidget(about_);
    auto *list = new QWidget;
    auto *lines = new QVBoxLayout(list);
    lines->setContentsMargins(0, 0, 0, 0);
    lines->setSpacing(0);
    for (const QString &id : calibrationplan::ids()) {
        auto *row = new CalibrationGroupRow(id, [this] { refresh(); });
        rows_ << row;
        lines->addWidget(row, 1);
    }
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(list);
    column->addWidget(scroll, 1);
    state_ = text({}, "sensorDetail");
    column->addWidget(state_);
    connect(neediest_, &QPushButton::clicked, this, [this] { choose(calibrationplan::neediest(plan_)); });
    connect(all_, &QPushButton::clicked, this, [this] { choose(calibrationplan::ids()); });
    connect(mode_, &QButtonGroup::idToggled, this, [this](int id, bool on) {
        if (!on) return;
        // Opening the list starts from what helps most, not from nothing.
        if (id == 1 && chosen().isEmpty()) choose(calibrationplan::neediest(plan_));
        refresh();
    });
    return frame;
}

QWidget *CalibrationDialog::optionsCard() {
    QVBoxLayout *column = nullptr;
    QFrame *frame = card(column);
    auto *body = new QWidget;
    auto *grid = new QGridLayout(body);
    grid->setContentsMargins(0, 0, theme::GAP_XS, 0);
    grid->setHorizontalSpacing(theme::GAP_M);
    grid->setVerticalSpacing(theme::GAP_S);
    grid->setColumnMinimumWidth(0, LABEL_W);
    grid->setColumnStretch(1, 1);
    const auto line = [grid](const QString &name, QWidget *field, const QString &tip) {
        const int at = grid->rowCount();
        auto *label = new QLabel(name);
        label->setMinimumHeight(theme::CONTROL_H);
        label->setToolTip(tip);
        field->setToolTip(tip);
        grid->addWidget(label, at, 0, Qt::AlignLeft | Qt::AlignVCenter);
        grid->addWidget(field, at, 1);
    };
    const auto title = [grid](const QString &words) { grid->addWidget(text(words, "cardTitle"), grid->rowCount(), 0, 1, 2); };
    const auto option = [grid](const QString &words, const QString &tip, bool on) {
        auto *box = new QCheckBox(words);
        box->setChecked(on);
        box->setToolTip(tip);
        grid->addWidget(box, grid->rowCount(), 0, 1, 2);
        return box;
    };
    /// What an option costs, in one line under it.
    const auto remark = [grid](const QString &words) {
        auto *l = text(words, "sensorDetail", true);
        l->setIndent(theme::experimentalEnabled() ? 43 : 25);  // under the words of the option
        grid->addWidget(l, grid->rowCount(), 0, 1, 2);
    };
    const auto choice = [](std::initializer_list<std::pair<QString, const char *>> values) {
        auto *box = new QuietBox;
        for (const auto &v : values) box->addItem(v.first, QString::fromLatin1(v.second));
        return box;
    };

    title(tr("Time and place"));
    when_ = new QButtonGroup(this);
    auto *when = new QWidget;
    auto *whenRow = new QHBoxLayout(when);
    whenRow->setContentsMargins(0, 0, 0, 0);
    whenRow->addWidget(segments(when_, {tr("Now"), tr("At next boot")}));
    whenRow->addStretch(1);
    line(tr("Start"), when, tr("At the next boot it waits until the computer is on AC power and nobody has touched it for 5 minutes.\n"
                               "A key press or a mouse move ends the running session cleanly; it goes on after the next quiet stretch.\n"
                               "Until then the boot preset and the scenes are held back; afterwards they return."));
    auto *time = new QWidget;
    auto *timeRow = new QHBoxLayout(time);
    timeRow->setContentsMargins(0, 0, 0, 0);
    timeRow->setSpacing(theme::GAP_S);
    sessions_ = new QuietSpin;
    sessions_->setRange(1, 12);
    minutes_ = new QuietSpin;
    minutes_->setRange(5, 60);
    minutes_->setSingleStep(5);
    minutes_->setValue(15);
    minutes_->setSuffix(tr(" min"));
    sessions_->setAccessibleName(tr("Sessions"));
    minutes_->setAccessibleName(tr("Minutes per session"));
    timeRow->addWidget(sessions_, 1);
    timeRow->addWidget(new QLabel(QStringLiteral("×")));
    timeRow->addWidget(minutes_, 1);
    fit_ = new QPushButton(tr("Fill the gaps"));
    fit_->setToolTip(tr("Sets as many sessions as the missing data of the chosen groups takes, twelve at most."));
    timeRow->addWidget(fit_);
    line(tr("Sessions"), time, tr("Every session goes on where the last one stopped. Several short ones are worth more than a single long one."));
    scene_ = new QuietBox;
    for (const auto &[shown, name] : setup_.scenes) scene_->addItem(shown, name);
    line(tr("Power context"), scene_, tr("What a setting does depends on the power profile and its limits. A scene lends its profile, limits and fan mode, never its Optimizations preset."));
    fan_ = option(tr("Run the fans at maximum"), tr("Off: the fans follow their own curve, as in daily use.\nOn: full speed on AC power for the whole calibration. "
                                                   "The temperature varies less from run to run, but it is loud."), false);
    remark(tr("Steadier temperatures, but loud. Not needed for a good result."));

    title(tr("Accuracy"));
    remark(tr("Measured win threshold: %1 (change in Weights and thresholds).").arg(setup_.measuredMargin, 0, 'f', 3));
    depth_ = choice({{tr("Automatic, by the time given"), "auto"}, {tr("Broad: single settings"), "lean"}, {tr("Deep: settings and pairs"), "deep"},
                     {tr("Deepest: larger combinations"), "max"}});
    line(tr("Depth"), depth_, tr("How far settings are changed together to find out how they act on each other. Automatic grows with the time and with what is already known."));
    heat_ = choice({{tr("Automatic"), "auto"}, {tr("Always"), "on"}, {tr("Never"), "off"}});
    line(tr("Also when hot"), heat_, tr("Repeats part of the runs on a heated processor: some settings act differently there."));
    auto *situations = new QWidget;
    auto *cells = new QGridLayout(situations);
    cells->setContentsMargins(0, 0, 0, 0);
    cells->setVerticalSpacing(theme::GAP_XS);
    const std::pair<QString, const char *> SITUATIONS[] = {{tr("At rest"), "idle"}, {tr("Under load"), "load"}, {tr("Storage work"), "io"}, {tr("On battery"), "dev"}};
    for (int i = 0; i < 4; ++i) {
        auto *box = new QCheckBox(SITUATIONS[i].first);
        box->setChecked(true);
        box->setProperty("phase", QString::fromLatin1(SITUATIONS[i].second));
        cells->addWidget(box, i / 2, i % 2);
        connect(box, &QCheckBox::toggled, this, &CalibrationDialog::refresh);
        phases_ << box;
    }
    line(tr("Situations"), situations, tr("Where the settings are measured. Without “Under load” there is no data for games and heavy work.\n"
                                          "“On battery” measures the devices at rest and only takes part while the battery is in use."));
    ioBudget_ = new QuietSpin;
    ioBudget_->setRange(1, 200);
    ioBudget_->setValue(setup_.writeLimit);
    ioBudget_->setSuffix(tr(" GiB per day"));
    line(tr("Disk writing"), ioBudget_, tr("The storage tests write no more than this in a day, to spare the disk."));
    written_ = text({}, "sensorDetail", true);
    grid->addWidget(written_, grid->rowCount(), 0, 1, 2);
    connect(ioBudget_, &QSpinBox::valueChanged, this, &CalibrationDialog::refresh);
    confirm_ = option(tr("Check the best result once more"), tr("At the end the predicted best settings are measured against the starting point. This finds predictions that are too good to be true."), true);
    remark(tr("Finds predictions that are too good to be true."));
    thorough_ = option(tr("Longer measurements"), tr("Every measurement takes 1.6 times as long: calmer numbers, but fewer runs in the same time."), false);
    connect(thorough_, &QCheckBox::toggled, this, &CalibrationDialog::refresh);
    strict_ = option(tr("Stop when the computer is not quiet"), tr("Ends the session when its first readings do not match the earlier ones, for example because another program is busy."), false);
    if (!setup_.ownWeights.isEmpty()) {
        own_ = option(tr("Also plan for my own weights (%1)").arg(setup_.goalName), tr("Spends part of the runs on the settings your weights decide, besides the four standard goals."), false);
    }
    grid->setRowStretch(grid->rowCount(), 1);

    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(body);
    column->addWidget(scroll, 1);
    connect(when_, &QButtonGroup::idToggled, this, [this](int, bool on) { if (on) refresh(); });
    connect(sessions_, &QSpinBox::valueChanged, this, &CalibrationDialog::refresh);
    connect(minutes_, &QSpinBox::valueChanged, this, &CalibrationDialog::refresh);
    connect(fit_, &QPushButton::clicked, this, [this] {
        sessions_->setValue(int(std::ceil(calibrationplan::minutesLeft(plan_, options().groups) / minutes_->value())));
    });
    return frame;
}

/// Wide enough for every group and option: words are longer in some languages, and only the theme knows the controls' sizes.
void CalibrationDialog::showEvent(QShowEvent *e) {
    for (auto *scroll : findChildren<QScrollArea *>())
        scroll->setMinimumWidth(scroll->widget()->minimumSizeHint().width() + scroll->verticalScrollBar()->sizeHint().width());
    layout()->activate();
    setMinimumWidth(layout()->minimumSize().width());
    QDialog::showEvent(e);
}

bool CalibrationDialog::atBoot() const { return !resumed_ && when_->checkedId() == 1; }
int CalibrationDialog::writeLimit() const { return ioBudget_->value(); }

QStringList CalibrationDialog::chosen() const {
    QStringList out;
    for (const auto *row : rows_) if (row->box->isChecked() && row->present()) out << row->id();
    return out;
}

void CalibrationDialog::choose(const QStringList &ids) {
    for (auto *row : rows_) row->box->setChecked(row->present() && ids.contains(row->id()));
}

calibrationplan::Options CalibrationDialog::options() const {
    calibrationplan::Options o;
    if (mode_->checkedId() == 1) {
        o.groups = chosen();
        // All of them is the automatic choice.
        const bool every = std::all_of(rows_.cbegin(), rows_.cend(), [](const auto *r) { return !r->present() || r->box->isChecked(); });
        if (every) o.groups.clear();
    }
    for (const auto *box : phases_) if (box->isChecked()) o.phases << box->property("phase").toString();
    if (o.phases.size() == phases_.size()) o.phases.clear();
    o.depth = depth_->currentData().toString();
    o.heat = heat_->currentData().toString();
    o.fanMax = fan_->isChecked();
    o.strict = strict_->isChecked();
    o.thorough = thorough_->isChecked();
    o.confirm = confirm_->isChecked();
    o.ioBudget = ioBudget_->value();
    return o;
}

QJsonObject CalibrationDialog::request() const {
    if (resumed_) {
        QJsonObject rest = setup_.rest.request;
        rest.insert(QStringLiteral("op"), QStringLiteral("calibrate_now"));
        return rest;
    }
    QJsonObject req{{QStringLiteral("op"), atBoot() ? QStringLiteral("calibrate_on_boot") : QStringLiteral("calibrate_now")},
                    {QStringLiteral("sessions"), sessions_->value()}, {QStringLiteral("budget"), minutes_->value()}};
    if (atBoot()) req.insert(QStringLiteral("cancel"), cancelScheduled_);
    if (const QString scene = scene_->currentData().toString(); !scene.isEmpty()) req.insert(QStringLiteral("scene"), scene);
    QJsonObject o = toJson(options());
    if (setup_.measuredMargin != decisionmargins::DEFAULT) o["measured_margin"] = setup_.measuredMargin;
    if (!o.isEmpty()) req.insert(QStringLiteral("options"), o);
    if (own_ && own_->isChecked() && !atBoot())
        req.insert(QStringLiteral("own"), QJsonObject{{QStringLiteral("goal"), setup_.goal}, {QStringLiteral("weights"), setup_.ownWeights}});
    return req;
}

/// "35 min" or "2 h 10 min".
QString CalibrationDialog::length(double minutes) const {
    const int whole = std::max(1, int(std::ceil(minutes)));
    if (whole < 60) return tr("%1 min").arg(whole);
    // Hours are an estimate: no false minutes behind them.
    const int rounded = (whole + 4) / 10 * 10;
    return rounded % 60 ? tr("%1 h %2 min").arg(rounded / 60).arg(rounded % 60) : tr("%1 h").arg(rounded / 60);
}

void CalibrationDialog::showPlan(const calibrationplan::Plan &plan) {
    const QStringList before = chosen();
    const bool first = !plan_.valid;
    plan_ = plan;
    for (auto *row : rows_) {
        const auto *g = plan_.find(row->id());
        row->show(g, row->id() == QLatin1String("devices") && !plan_.battery ? tr("Only on battery") : tr("Not on this computer"));
    }
    if (first && mode_->checkedId() == 1 && before.isEmpty()) choose(calibrationplan::neediest(plan_));
    refresh();
}

void CalibrationDialog::refresh() {
    if (!start_) return;  // still being built
    const bool pick = mode_->checkedId() == 1;
    for (auto *row : rows_) row->lock(!pick);
    neediest_->setEnabled(pick && plan_.valid);
    all_->setEnabled(pick);
    fit_->setEnabled(plan_.valid && !(pick && chosen().isEmpty()));
    about_->setText(pick ? tr("Only the ticked groups are measured. The long bars show where new data helps the most.")
                         : tr("Every group takes part. Each run goes where it teaches the most, so repeated calibrations fill the gaps by themselves."));
    const auto o = options();
    const int total = sessions_->value() * minutes_->value();
    const bool nothing = pick && chosen().isEmpty(), nowhere = std::none_of(phases_.cbegin(), phases_.cend(), [](const auto *b) { return b->isChecked(); });
    // The limit counts per day: what was written today says nothing about the next boot.
    const bool full = !atBoot() && calibrationplan::writesUsedUp(plan_, o), stuck = full && calibrationplan::onlyStorage(o);
    written_->setText(atBoot() || plan_.written < 0 ? tr("At the limit the storage tests end and the others go on.")
                      : full ? tr("Written today: %1 GiB. The storage tests are left out, the others get their time.").arg(setup_.locale.toString(plan_.written, 'f', 1))
                             : tr("Written today: %1 GiB. At the limit the storage tests end and the others go on.").arg(setup_.locale.toString(plan_.written, 'f', 1)));
    // The days are counted in UTC.
    written_->setToolTip(tr("The count starts again at %1.").arg(setup_.locale.toString(QDateTime(QDateTime::currentDateTimeUtc().date().addDays(1), QTime(0, 0), QTimeZone::utc()).toLocalTime().time(), QLocale::ShortFormat)));
    QString words;
    if (nothing) words = tr("Choose at least one group.");
    else if (nowhere) words = tr("Choose at least one situation.");
    else if (stuck) words = tr("Today's disk writing is used up. Choose other groups too or raise the limit.");
    else {
        words = (o.groups.isEmpty() ? tr("All groups") : tr("%n group(s)", nullptr, int(o.groups.size()))) + QStringLiteral(" · ") + tr("about %1").arg(length(total));
        const double left = plan_.valid ? calibrationplan::minutesLeft(plan_, o.groups) : 0;
        if (plan_.valid) words += QStringLiteral(" · ") + (left < 1 ? tr("every value has been measured, new runs refine the result") : left <= total ? tr("enough for the missing data")
                                                                                                                          : tr("the missing data takes about %1").arg(length(left)));
    }
    summary_->setText(words);
    const char *mark = "ok";
    if (atBoot()) baseline_->setText(setup_.scheduled ? tr("One is already scheduled for the next boot. This one would replace it.") : tr("Waits for AC power and five quiet minutes after the start."));
    else if (!setup_.canStart) { baseline_->setText(tr("A calibration or verification is running.")); mark = "notice"; }
    else if (setup_.changed > 0) {
        baseline_->setText(setup_.preset.isEmpty() ? tr("%n setting(s) differ from the defaults. You are asked before they are put back.", nullptr, setup_.changed)
                                                   : tr("“%1” is active. You are asked before the settings go back to the defaults.").arg(setup_.preset));
        mark = "notice";
    } else baseline_->setText(tr("The settings are at their defaults: ready to start."));
    baselineMark_->setPixmap(glyphs::icon(QLatin1String(mark)).pixmap(14, 14));
    cancelBoot_->setVisible(atBoot() && setup_.scheduled);
    start_->setText(atBoot() ? tr("Schedule") : tr("Start calibration"));
    start_->setEnabled(!nothing && !nowhere && !stuck && (atBoot() || setup_.canStart));
    if (own_) own_->setEnabled(!atBoot());
}

QString CalibrationDialog::groupName(const QString &id) { return about(id).name; }

/// The state of the data: first what was measured (at once), then judged by the model (seconds on a long log).
void CalibrationDialog::load(bool need) {
    if (!need) {
        for (auto *row : rows_) row->waiting(tr("Reading…"));
        state_->setText(tr("Reading what is already known…"));
    }
    const auto failed = [this, need] {
        if (need) { state_->setText(tr("The bars show how much has not been measured yet.")); return; }
        for (auto *row : rows_) row->waiting(tr("Unknown"));
        state_->setText(tr("The state of the data could not be read. Calibration works without it."));
    };
    if (!QFileInfo(setup_.program).isExecutable()) { failed(); return; }
    // Not a child of the dialog: a QProcess that dies with its parent would block until the program ends.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    connect(p, &QProcess::finished, p, &QObject::deleteLater);
    connect(this, &QObject::destroyed, p, [p] { p->kill(); });
    connect(p, &QProcess::errorOccurred, this, [failed](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) failed(); });
    connect(p, &QProcess::finished, this, [this, p, need, failed](int code, QProcess::ExitStatus st) {
        const auto plan = st == QProcess::NormalExit && code == 0 ? calibrationplan::parse(p->readAllStandardOutput()) : calibrationplan::Plan{};
        if (!plan.valid) { failed(); return; }
        showPlan(plan);
        state_->setText(plan.modelled ? tr("The bars show how much new data would improve the decisions.")
                        : need        ? tr("The bars show how much has not been measured yet.") : tr("Working out where new data helps the most…"));
        if (!need) load(true);
    });
    QTimer::singleShot(120000, p, [p] { p->kill(); });
    QStringList args{QStringLiteral("--list"), QStringLiteral("--json")};
    if (need) args << QStringLiteral("--need");
    args += decisionmargins::calibrationArgs(setup_.measuredMargin);
    p->start(setup_.program, args);
}
