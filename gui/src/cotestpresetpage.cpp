#include "cotestpresetpage.h"

#include "consolelog.h"
#include "cpustress.h"
#include "cpustressbox.h"
#include "glyphs.h"
#include "pageparts.h"
#include "ryzentab.h"
#include "theme.h"
#include "wraprow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
QTreeWidget *table(const QStringList &headers, const QString &name) {
    auto *t = new QTreeWidget;
    t->setHeaderLabels(headers);
    t->setAccessibleName(name);
    t->setRootIsDecorated(false);
    t->setAlternatingRowColors(true);
    t->setAllColumnsShowFocus(true);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->header()->setStretchLastSection(false);
    t->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    t->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    if (theme::experimentalEnabled()) t->setObjectName(QStringLiteral("flatTree"));
    for (int i = 1; i < headers.size(); ++i) t->headerItem()->setTextAlignment(i, Qt::AlignCenter);
    return t;
}

QTreeWidgetItem *row(const QStringList &texts) {
    auto *item = new QTreeWidgetItem(texts);
    for (int i = 1; i < texts.size(); ++i) item->setTextAlignment(i, Qt::AlignCenter);
    return item;
}
}

CoTestPresetPage::CoTestPresetPage(QWidget *parent) : QWidget(parent),
    list_(table({tr("Preset"), tr("Tests"), tr("Duration")}, tr("Saved Presets"))),
    steps_(table({tr("Test"), tr("Cores"), tr("Duration"), tr("Transitions")}, tr("Tests of the preset"))),
    editor_(new QGroupBox(tr("Tests in the Preset"))), name_(new QLineEdit), load_(new pageparts::Choice), mode_(new QComboBox),
    minutes_(new QSpinBox), rounds_(new QSpinBox), transitions_(new QCheckBox(tr("Idle ↔ load transitions"))),
    total_(new QLabel), note_(new QLabel), new_(new QPushButton(tr("New preset"))), copy_(new QPushButton(tr("Duplicate"))),
    delete_(new QPushButton(tr("Delete"))), add_(new QPushButton(tr("Add test"))), removeStep_(new QPushButton(tr("Remove test"))),
    up_(new QPushButton(tr("Move up"))), down_(new QPushButton(tr("Move down"))) {
    int found = 0;
    for (const auto &cores : ryzen::detect().cores) found += int(cores.size());
    cores_ = std::max(1, found);

    auto *page = new QVBoxLayout(this);
    page->setContentsMargins(0, theme::GAP_S, 0, 0);
    page->setSpacing(theme::GAP_S);
    auto *saved = new QGroupBox(tr("Saved Presets"));
    glyphs::title(saved, "archive");
    auto *savedLayout = new QVBoxLayout(saved);
    savedLayout->addWidget(list_, 1);
    glyphs::title(editor_, "checklist");
    auto *edit = new QVBoxLayout(editor_);
    edit->setSpacing(theme::GAP_S);
    auto *columns = new pageparts::Halves(saved, 2, editor_, 3, 640, theme::GAP_M);

    name_->setMaxLength(64);
    rounds_->setRange(1, cotest::MAX_ROUNDS);
    rounds_->setToolTip(tr("How many times the whole list runs, one time after the other."));
    minutes_->setRange(1, cotest::MAX_STEP_MINUTES);
    minutes_->setSuffix(tr(" min"));
    minutes_->setToolTip(tr("Length of this test in one round. Per core, the cores share it: a core gets this time divided by the number of cores."));
    transitions_->setToolTip(tr("The last third of the test alternates short bursts with pauses, so the core keeps leaving idle states and boosting again. "
                                "The CO cycle and core switching always do."));
    for (const QString &l : cpustress::allLoads()) {
        load_->addItem(CpuStressBox::loadName(l), l);
        load_->setItemData(load_->count() - 1, CpuStressBox::loadTip(l), Qt::ToolTipRole);
    }
    mode_->addItem(tr("Per core"), true);
    mode_->addItem(tr("All cores"), false);
    mode_->setToolTip(tr("Per core: one undervolted core after the other, at its highest boost. All cores: every core at once, for heat and current."));

    const auto field = [](QGridLayout *grid, int line, int column, const QString &caption, QWidget *w) {
        auto *label = new QLabel(caption);
        label->setBuddy(w);
        grid->addWidget(label, line, column);
        grid->addWidget(w, line, column + 1);
    };
    const auto twoColumns = [] {
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(theme::GAP_M);
        grid->setVerticalSpacing(theme::GAP_S);
        for (int c : {1, 3}) { grid->setColumnStretch(c, 1); grid->setColumnMinimumWidth(c, 120); }
        return grid;
    };
    auto *head = twoColumns(), *fields = twoColumns();
    field(head, 0, 0, tr("Name"), name_);
    field(head, 0, 2, tr("Rounds"), rounds_);
    field(fields, 0, 0, tr("Test"), load_);
    field(fields, 0, 2, tr("Cores"), mode_);
    field(fields, 1, 0, tr("Duration"), minutes_);
    fields->addWidget(transitions_, 2, 0, 1, 4);
    // One width for the captions of both rows of fields, so the fields stand under each other.
    for (int c : {0, 2}) {
        int wide = 0;
        for (QGridLayout *grid : {head, fields})
            for (int r = 0; r < grid->rowCount(); ++r)
                if (auto *item = grid->itemAtPosition(r, c); item && qobject_cast<QLabel *>(item->widget())) wide = std::max(wide, item->widget()->sizeHint().width());
        for (QGridLayout *grid : {head, fields}) grid->setColumnMinimumWidth(c, wide);
    }
    edit->addLayout(head);
    edit->addWidget(steps_, 1);
    edit->addLayout(fields);
    auto *keys = pageparts::wrapRow();
    keys->setSpacing(theme::GAP_S);
    for (QPushButton *b : {add_, removeStep_, up_, down_}) keys->addWidget(b, 1);
    edit->addLayout(keys);
    total_->setAlignment(Qt::AlignCenter);
    total_->setWordWrap(true);
    edit->addWidget(total_);
    // In a low window the page scrolls instead of pressing its fields together.
    steps_->setMinimumHeight(3 * (steps_->fontMetrics().height() + 10) + 2 * steps_->frameWidth());
    auto *body = new QWidget;
    auto *low = new QVBoxLayout(body);
    low->setContentsMargins(0, 0, 0, 0);
    low->addWidget(columns);
    page->addWidget(new pageparts::LowPage(body), 1);

    note_->setText(tr("CO Search runs the chosen preset with the whole curve applied: at the end of a search and for Verify a profile. "
                      "Choose it there under Verification. Changes are saved at once."));
    note_->setWordWrap(true);
    note_->setAlignment(Qt::AlignCenter);
    note_->setProperty("tone", "muted");
    page->addWidget(note_);
    delete_->setObjectName(QStringLiteral("btnDanger"));
    glyphs::button(new_, "plus");
    glyphs::button(copy_, "copy");
    glyphs::button(delete_, "trash");
    glyphs::button(add_, "plus");
    glyphs::button(removeStep_, "trash");
    glyphs::button(up_, "up");
    glyphs::button(down_, "down");
    if (theme::experimentalEnabled()) {
        page->addWidget(new pageparts::ActionBar(delete_, pageparts::primary(new_), copy_));
    } else {
        auto *actions = new QHBoxLayout;
        for (QPushButton *b : {new_, copy_, delete_}) actions->addWidget(b);
        actions->addStretch(1);
        savedLayout->addLayout(actions);
    }

    connect(new_, &QPushButton::clicked, this, [this] { create(false); });
    connect(copy_, &QPushButton::clicked, this, [this] { create(true); });
    connect(delete_, &QPushButton::clicked, this, &CoTestPresetPage::removePreset);
    connect(name_, &QLineEdit::editingFinished, this, &CoTestPresetPage::rename);
    connect(add_, &QPushButton::clicked, this, &CoTestPresetPage::addStep);
    connect(removeStep_, &QPushButton::clicked, this, &CoTestPresetPage::removeStep);
    connect(up_, &QPushButton::clicked, this, [this] { moveStep(-1); });
    connect(down_, &QPushButton::clicked, this, [this] { moveStep(1); });
    connect(list_, &QTreeWidget::currentItemChanged, this, [this] { if (!filling_) fillSteps(0); });
    connect(steps_, &QTreeWidget::currentItemChanged, this, [this] { if (!filling_) showStep(); });
    for (QComboBox *c : {load_, mode_}) connect(c, &QComboBox::activated, this, &CoTestPresetPage::edit);
    for (QSpinBox *s : {minutes_, rounds_}) connect(s, &QSpinBox::valueChanged, this, &CoTestPresetPage::edit);
    connect(transitions_, &QCheckBox::toggled, this, &CoTestPresetPage::edit);
    presets_ = cotest::load();
    fillPresets();
    readCapabilities();
}

int CoTestPresetPage::current() const { return list_->indexOfTopLevelItem(list_->currentItem()); }
int CoTestPresetPage::step() const { return steps_->indexOfTopLevelItem(steps_->currentItem()); }

/// Loads this CPU cannot run stay in the list, so a preset from another computer can be read, but cannot be chosen.
void CoTestPresetPage::readCapabilities() {
    const QString program = QStandardPaths::findExecutable(QStringLiteral("centurion-cpustress"));
    if (program.isEmpty()) return;
    auto *p = new QProcess(this);
    consolelog::watch(p);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        if (code != 0 || status != QProcess::NormalExit) return;
        const auto info = cpustress::parseInfo(p->readAllStandardOutput());
        auto *model = qobject_cast<QStandardItemModel *>(load_->model());
        if (!model || info.loads.isEmpty()) return;
        for (int i = 0; i < load_->count(); ++i) {
            if (info.loads.contains(load_->itemData(i).toString())) continue;
            model->item(i)->setEnabled(false);
            load_->setItemData(i, tr("This CPU cannot run this test."), Qt::ToolTipRole);
        }
    });
    connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) p->deleteLater(); });
    QTimer::singleShot(5000, p, [p] { p->kill(); });
    p->start(program, {QStringLiteral("info")});
}

void CoTestPresetPage::store() {
    if (cotest::save(presets_)) return;
    presets_ = cotest::load();
    fillPresets();
    QMessageBox::warning(this, tr("CO Search Presets"), tr("The presets could not be saved to %1.").arg(cotest::file()));
}

void CoTestPresetPage::create(bool copy) {
    const int from = current();
    if ((copy && from < 0) || presets_.size() >= cotest::MAX_PRESETS) return;
    cotest::Preset p = copy ? presets_.at(from) : cotest::Preset{QString(), 1, cotest::starter()};
    const QString base = copy ? tr("%1 copy").arg(p.name.left(48)) : tr("My CO test");
    p.name = base;
    const auto taken = [this](const QString &name) { return std::any_of(presets_.begin(), presets_.end(), [&](const auto &x) { return x.name == name; }); };
    for (int i = 2; taken(p.name); ++i) p.name = QStringLiteral("%1 %2").arg(base).arg(i);
    presets_ << p;
    store();
    fillPresets();
    list_->setCurrentItem(list_->topLevelItem(int(presets_.size()) - 1));
    name_->setFocus();
    name_->selectAll();
}

void CoTestPresetPage::removePreset() {
    const int at = current();
    if (at < 0 || QMessageBox::question(this, tr("Delete preset"), tr("Delete the test preset '%1'?").arg(presets_.at(at).name),
                                       QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    presets_.removeAt(at);
    store();
    fillPresets();
}

void CoTestPresetPage::rename() {
    const int at = current();
    const QString name = name_->text().trimmed();
    if (at < 0 || name == presets_.at(at).name) { if (at >= 0) name_->setText(name); return; }
    const bool taken = std::any_of(presets_.begin(), presets_.end(), [&](const auto &x) { return x.name == name; });
    if (taken || !cotest::validName(name)) {
        name_->setText(presets_.at(at).name);
        total_->setText(taken ? tr("Another preset has the name '%1'; the old name stays.").arg(name) : tr("A preset needs a name; the old one stays."));
        return;
    }
    presets_[at].name = name;
    list_->topLevelItem(at)->setText(0, name);
    store();
}

void CoTestPresetPage::addStep() {
    const int at = current();
    if (at < 0 || presets_.at(at).steps.size() >= cotest::MAX_STEPS) return;
    const int place = step() + 1;
    presets_[at].steps.insert(place, cotest::Step{});
    store();
    fillSteps(place);
}

void CoTestPresetPage::removeStep() {
    const int at = current(), i = step();
    if (at < 0 || i < 0 || presets_.at(at).steps.size() < 2) return;  // a preset without tests would prove nothing
    presets_[at].steps.removeAt(i);
    store();
    fillSteps(std::min<int>(i, int(presets_.at(at).steps.size()) - 1));
}

void CoTestPresetPage::moveStep(int by) {
    const int at = current(), i = step();
    if (at < 0 || i < 0 || i + by < 0 || i + by >= presets_.at(at).steps.size()) return;
    presets_[at].steps.swapItemsAt(i, i + by);
    store();
    fillSteps(i + by);
}

void CoTestPresetPage::fillPresets() {
    const int keep = std::max(0, current());
    filling_ = true;
    list_->clear();
    for (const cotest::Preset &p : std::as_const(presets_)) list_->addTopLevelItem(row({p.name, QString(), QString()}));
    if (!presets_.isEmpty()) list_->setCurrentItem(list_->topLevelItem(std::min<int>(keep, int(presets_.size()) - 1)));
    filling_ = false;
    fillSteps(0);
}

void CoTestPresetPage::fillSteps(int select) {
    const int at = current();
    filling_ = true;
    steps_->clear();
    if (at >= 0) {
        const cotest::Preset &p = presets_.at(at);
        for (qsizetype i = 0; i < p.steps.size(); ++i) steps_->addTopLevelItem(row({QString(), QString(), QString(), QString()}));
        steps_->setCurrentItem(steps_->topLevelItem(select));
        name_->setText(p.name);
        rounds_->setValue(p.rounds);
    } else {
        name_->clear();
        rounds_->setValue(1);
    }
    filling_ = false;
    showStep();
}

void CoTestPresetPage::showStep() {
    const int at = current(), i = step();
    if (at >= 0 && i >= 0) {
        const cotest::Step s = presets_.at(at).steps.at(i);
        filling_ = true;
        load_->setCurrentIndex(load_->findData(s.load));
        mode_->setCurrentIndex(mode_->findData(s.perCore));
        minutes_->setValue(s.minutes);
        transitions_->setChecked(s.transitions || cotest::ownSchedule(s.load));
        filling_ = false;
    }
    updateState();
}

void CoTestPresetPage::edit() {
    const int at = current(), i = step();
    if (filling_ || at < 0 || i < 0) return;
    cotest::Preset p = presets_.at(at);
    p.rounds = rounds_->value();
    cotest::Step &s = p.steps[i];
    const bool fixed = cotest::ownSchedule(s.load);  // the box shows the load's own schedule, not a choice
    s.load = load_->currentData().toString();
    s.perCore = mode_->currentData().toBool() || s.load == QLatin1String("hop");
    s.minutes = minutes_->value();
    s.transitions = !cotest::ownSchedule(s.load) && (fixed || transitions_->isChecked());
    if (p == presets_.at(at)) return;
    presets_[at] = p;
    store();
    showStep();
}

void CoTestPresetPage::updateState() {
    const int at = current(), i = step();
    for (int k = 0; k < presets_.size() && k < list_->topLevelItemCount(); ++k) {
        const cotest::Preset &p = presets_.at(k);
        list_->topLevelItem(k)->setText(1, p.rounds > 1 ? QStringLiteral("%1 × %2").arg(p.rounds).arg(p.steps.size()) : QString::number(p.steps.size()));
        list_->topLevelItem(k)->setText(2, cotest::duration(cotest::seconds(p, cores_)));
    }
    const bool any = at >= 0, chosen = any && i >= 0;
    if (any) {
        const cotest::Preset &p = presets_.at(at);
        for (int k = 0; k < p.steps.size(); ++k) {
            const cotest::Step &s = p.steps.at(k);
            auto *item = steps_->topLevelItem(k);
            item->setText(0, CpuStressBox::loadName(s.load));
            item->setToolTip(0, CpuStressBox::loadTip(s.load));
            item->setText(1, s.perCore ? tr("Per core") : tr("All cores"));
            item->setText(2, cotest::duration(s.minutes * 60));
            item->setText(3, s.transitions || cotest::ownSchedule(s.load) ? tr("yes") : QStringLiteral("–"));
        }
        const int all = cotest::seconds(p, cores_);
        total_->setText(cores_ > 1 ? tr("Whole verification: about %1 with all %2 cores undervolted").arg(cotest::duration(all)).arg(cores_)
                                   : tr("Whole verification: about %1").arg(cotest::duration(all)));
    } else {
        total_->setText(tr("No preset yet. New preset starts with the built-in tests, 30 minutes; change them as you like."));
    }
    const QString load = load_->currentData().toString();
    for (QWidget *w : std::initializer_list<QWidget *>{name_, rounds_, steps_, copy_, delete_}) w->setEnabled(any);
    for (QWidget *w : std::initializer_list<QWidget *>{load_, minutes_}) w->setEnabled(chosen);
    mode_->setEnabled(chosen && load != QLatin1String("hop"));
    transitions_->setEnabled(chosen && !cotest::ownSchedule(load));
    new_->setEnabled(presets_.size() < cotest::MAX_PRESETS);
    copy_->setEnabled(any && presets_.size() < cotest::MAX_PRESETS);
    add_->setEnabled(any && presets_.at(at).steps.size() < cotest::MAX_STEPS);
    removeStep_->setEnabled(chosen && presets_.at(at).steps.size() > 1);
    up_->setEnabled(chosen && i > 0);
    down_->setEnabled(chosen && i + 1 < presets_.at(at).steps.size());
}
