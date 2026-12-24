#include "scenerulesdialog.h"
#include "dials.h"
#include "glyphs.h"
#include "hometab.h"
#include "mainwindow.h"
#include "pageparts.h"
#include "presetapprovals.h"
#include "sceneicons.h"
#include "theme.h"

#include <QCheckBox>
#include <QCompleter>
#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QLocale>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>

namespace {

constexpr int COMM_BYTES = 15;  // the kernel keeps this much of a process name
constexpr int MOST_RULES = 32;  // scenes::loadAuto() reads no more
enum Kind { AnyGame, OneApp, OneGame };

/// As much of a name as the kernel keeps, never half a character.
QString kept(const QString &name) {
    QString out = name;
    while (out.toUtf8().size() > COMM_BYTES) out.chop(out.back().isLowSurrogate() ? 2 : 1);
    return out;
}

/// A list that is read again whenever it opens.
class FreshBox final : public QComboBox {
public:
    std::function<void()> opening;
    void showPopup() override { if (opening) opening(); QComboBox::showPopup(); }
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }  // the page scrolls; a rule does not change by it
};

class QuietBox final : public pageparts::Choice {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};

/// Process name → name and icon of the installed app that starts it. File reads only, for a worker thread.
QHash<QString, std::pair<QString, QString>> installedApps() {
    QHash<QString, std::pair<QString, QString>> out;
    const QString language = QLocale().name().section(QLatin1Char('_'), 0, 0);
    for (const auto &dir : QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation)) {
        QDirIterator files(dir, {QStringLiteral("*.desktop")}, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            QFile f(files.next());
            if (f.size() > 256 * 1024 || !f.open(QIODevice::ReadOnly)) continue;
            QString name, local, icon, exec;
            bool entry = false, hidden = false;
            for (const auto &raw : f.readAll().split('\n')) {
                const QString line = QString::fromUtf8(raw).trimmed();
                if (line.startsWith(QLatin1Char('['))) { if (entry) break; entry = line == QLatin1String("[Desktop Entry]"); continue; }
                if (!entry) continue;
                const auto cut = line.indexOf(QLatin1Char('='));
                const QString key = line.left(cut).trimmed(), value = line.mid(cut + 1).trimmed();
                if (key == QLatin1String("Name")) name = value;
                else if (key == QStringLiteral("Name[%1]").arg(language)) local = value;
                else if (key == QLatin1String("Icon")) icon = value;
                else if (key == QLatin1String("Exec")) exec = value;
                else if (key == QLatin1String("NoDisplay") || key == QLatin1String("Hidden")) hidden |= value == QLatin1String("true");
            }
            if (hidden || name.isEmpty()) continue;
            auto argv = QProcess::splitCommand(exec);
            if (!argv.isEmpty() && argv.first().section(QLatin1Char('/'), -1) == QLatin1String("env")) argv.removeFirst();
            while (!argv.isEmpty() && argv.first().contains(QLatin1Char('='))) argv.removeFirst();
            if (argv.isEmpty()) continue;
            const QString process = kept(argv.first().section(QLatin1Char('/'), -1));
            if (!process.isEmpty() && !out.contains(process)) out.insert(process, {local.isEmpty() ? name : local, icon});
        }
    }
    return out;
}

QToolButton *key(const char *sign, const QString &name) {
    auto *b = new QToolButton;
    b->setText(QString::fromUtf8(sign));
    b->setToolTip(name);
    b->setAccessibleName(name);
    b->setAutoRaise(true);
    b->setFixedSize(24, theme::CONTROL_H);
    return b;
}

}  // namespace

scenes::Rule SceneRulesDialog::Row::rule() const {
    const int kind = when->currentIndex();
    return {kind == AnyGame ? QString() : kept(app->currentText().trimmed()), scene->currentData().toString(), kind != OneApp};
}

SceneRulesDialog::SceneRulesDialog(MainWindow *win, SceneEngine *engine, Store store, QWidget *parent)
    : QDialog(parent), win_(win), engine_(engine), store_(std::move(store)) {
    setObjectName(QStringLiteral("sceneAppRules"));  // DialogSizes keeps the size under it
    setWindowTitle(tr("Automatic app and game rules"));
    setMinimumSize(780, 480);
    resize(880, 600);
    const auto original = engine_->autoConfig();
    machine_.profiles = win_->home()->offeredProfiles();
    machine_.gameMode = !QStandardPaths::findExecutable(QStringLiteral("gamemoded")).isEmpty();
    // Where a rule that starts now would return to.
    const auto status = engine_->ruleStatus();
    const QString active = status.active ? status.base : engine_->active();
    if (const auto base = scenes::load(active.isEmpty() ? original.onAc : active)) machine_.base = scenes::resolve(*base);

    auto *page = new QVBoxLayout(this);
    page->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    page->setSpacing(theme::GAP_S);
    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_S);
    enable_ = new QCheckBox(tr("Use these rules"));
    enable_->setChecked(original.rulesEnabled);
    dot_ = new QLabel;
    dot_->setFixedSize(8, 8);
    state_ = new QLabel;
    state_->setProperty("role", "sensorName");
    head->addWidget(enable_);
    head->addStretch(1);
    head->addWidget(dot_);
    head->addWidget(state_);
    page->addLayout(head);
    auto *about = new QLabel(tr("On AC power the first matching rule applies its scene. When the app closes, the scene that was active before is applied again."));
    about->setProperty("role", "sensorDetail");
    about->setWordWrap(true);
    about->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    page->addWidget(about);

    auto *body = new QWidget;
    list_ = new QVBoxLayout(body);
    list_->setContentsMargins(0, theme::GAP_XS, 0, theme::GAP_XS);
    list_->setSpacing(theme::GAP_S);
    empty_ = new QLabel(tr("No rules yet. A rule applies one of your scenes while an app or a game runs."));
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setProperty("role", "sensorName");
    list_->addWidget(empty_, 1);
    list_->addStretch(0);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(body);
    page->addWidget(pageparts::even(scroll), 1);

    add_ = new QPushButton(tr("Add rule"));
    add_->setObjectName(QStringLiteral("addRule"));
    glyphs::button(add_, "plus");
    problem_ = new pageparts::Line;
    problem_->setObjectName(QStringLiteral("ruleProblem"));
    problem_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    theme::setLiveSheet(problem_, [] { return QStringLiteral("color:%1; background:transparent;").arg(theme::DANGER); });
    auto *cancel = new QPushButton(tr("Cancel"));
    save_ = new QPushButton(tr("Save"));
    save_->setObjectName(QStringLiteral("btnAccent"));
    save_->setDefault(true);
    glyphs::button(save_, "save");
    auto *foot = new QHBoxLayout;
    foot->setSpacing(theme::GAP_S);
    foot->addWidget(add_);
    foot->addWidget(problem_, 1);
    foot->addWidget(cancel);
    foot->addWidget(save_);
    page->addLayout(foot);

    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save_, &QPushButton::clicked, this, &SceneRulesDialog::accept);
    connect(add_, &QPushButton::clicked, this, [this, scroll] {
        if (rows_.isEmpty()) enable_->setChecked(true);  // the first rule is meant to act
        add({}, OneApp);
        rows_.last()->app->setFocus();
        QTimer::singleShot(0, scroll, [scroll] { scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum()); });
    });
    connect(engine_, &SceneEngine::ruleStatusChanged, this, &SceneRulesDialog::showStatus);
    connect(engine_, &SceneEngine::powerSourceChanged, this, &SceneRulesDialog::showStatus);
    connect(engine_, &SceneEngine::pausedChanged, this, &SceneRulesDialog::showStatus);

    for (const auto &rule : original.rules) add(rule, !rule.gameMode ? OneApp : rule.process.isEmpty() ? AnyGame : OneGame);
    renumber();
    showStatus();

    const QPointer<SceneRulesDialog> self(this);
    QThreadPool::globalInstance()->start([self] {
        auto found = installedApps();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, found = std::move(found)] {
            if (!self) return;
            for (auto it = found.cbegin(); it != found.cend(); ++it) self->apps_.insert(it.key(), {it->first, it->second});
            for (Row *row : std::as_const(self->rows_)) self->fillApps(row);
        }, Qt::QueuedConnection);
    });
    win_->collectApprovals([self](const presetapprovals::Report &report) {
        if (!self) return;
        for (const auto &w : report.waiting)
            if (w.kind == presetapprovals::Waiting::Scene || w.kind == presetapprovals::Waiting::CpuTrial) self->machine_.waiting.insert(w.name);
        self->check();
    });
    auto *timer = new QTimer(this);
    timer->setInterval(5000);
    connect(timer, &QTimer::timeout, this, &SceneRulesDialog::look);
    timer->start();
    look();
}

SceneRulesDialog::~SceneRulesDialog() { qDeleteAll(rows_); }

QList<scenes::Rule> SceneRulesDialog::rules() const {
    QList<scenes::Rule> out;
    for (const Row *row : rows_) out << row->rule();
    return out;
}

void SceneRulesDialog::add(const scenes::Rule &rule, int kind) {
    auto *row = new Row;
    row->card = new QFrame;
    row->card->setObjectName(QStringLiteral("limitRow"));
    auto *grid = new QGridLayout(row->card);
    grid->setContentsMargins(theme::GAP_M, theme::GAP_S, theme::GAP_S, theme::GAP_S);
    grid->setHorizontalSpacing(theme::GAP_S);
    grid->setVerticalSpacing(theme::GAP_XS);
    row->number = new QLabel;
    row->number->setProperty("role", "limitName");
    row->number->setFixedWidth(20);
    row->when = new QuietBox;
    row->when->addItems({tr("Any game"), tr("App"), tr("One game")});
    row->when->setToolTip(tr("Games are the ones that GameMode reports."));
    row->when->setCurrentIndex(kind);
    auto *fresh = new FreshBox;
    row->app = fresh;
    row->app->setEditable(true);
    row->app->setInsertPolicy(QComboBox::NoInsert);
    row->app->setCompleter(nullptr);
    row->app->setToolTip(tr("Pick a running app, or type its process name. Upper and lower case count."));
    row->picture = row->app->lineEdit()->addAction(QIcon(), QLineEdit::LeadingPosition);
    row->scene = new QuietBox;
    row->status = new QLabel;
    row->status->setProperty("role", "sensorDetail");
    row->status->setAlignment(Qt::AlignCenter);
    row->status->setFixedWidth(126);
    row->notes = new QLabel;
    row->notes->setProperty("role", "sensorDetail");
    row->notes->setTextFormat(Qt::RichText);
    row->notes->setWordWrap(true);
    row->notes->hide();
    row->up = key("↑", tr("Move up"));
    row->down = key("↓", tr("Move down"));
    auto *drop = key("✕", tr("Remove rule"));
    auto *arrow = new QLabel(QStringLiteral("→"));
    arrow->setFixedWidth(16);
    arrow->setAlignment(Qt::AlignCenter);
    // One width per column on every card, whatever the entries say.
    int column = 0;
    for (QWidget *w : std::initializer_list<QWidget *>{row->number, row->when, row->app, arrow, row->scene, row->status, pageparts::strip({row->up, row->down, drop}, 0)})
        grid->addWidget(w, 0, column++);
    for (QComboBox *box : std::initializer_list<QComboBox *>{row->when, row->app, row->scene}) {
        box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        box->setMinimumWidth(100);
    }
    row->when->setFixedWidth(116);
    grid->setColumnStretch(2, 12);
    grid->setColumnStretch(4, 11);
    grid->addWidget(row->notes, 1, 1, 1, 6);

    // Every saved scene, in the order of the Scenes page; then a plain one for each power profile that has none.
    row->scene->addItem(tr("Choose a scene…"), QString());
    QSet<QString> covered;
    for (const auto &name : scenes::cardOrder()) {
        const auto saved = scenes::load(name);
        if (!saved) continue;
        const auto resolved = scenes::resolve(*saved);
        row->scene->addItem(sceneicons::sceneIcon(saved->studio.value("icon").toString(), sceneicons::color(saved->studio)), name, name);
        if (resolved && !resolved->platformProfile.isEmpty()) {
            row->scene->setItemData(row->scene->count() - 1, HomeTab::profileLabel(resolved->platformProfile), Qt::ToolTipRole);
            covered.insert(resolved->platformProfile);
        }
    }
    bool divided = false;
    for (const auto &profile : std::as_const(machine_.profiles)) {
        if (profile == QLatin1String("custom") || covered.contains(profile)) continue;
        if (!std::exchange(divided, true)) row->scene->insertSeparator(row->scene->count());
        row->scene->addItem(sceneicons::powerIcon(profile), tr("Create a %1 scene").arg(HomeTab::profileLabel(profile)), QStringLiteral("profile:") + profile);
    }
    if (!rule.scene.isEmpty() && row->scene->findData(rule.scene) < 0) row->scene->addItem(tr("%1 (missing)").arg(rule.scene), rule.scene);
    row->scene->setCurrentIndex(std::max(0, row->scene->findData(rule.scene)));

    fresh->opening = [this, row] {
        const auto now = scenes::runningRuleProcesses();
        processes_ = QSet<QString>(now.cbegin(), now.cend());
        fillApps(row);
        showMatches();
    };
    row->app->setEditText(rule.process);
    fillApps(row);
    const auto kindChanged = [this, row] {
        const bool any = row->when->currentIndex() == AnyGame;
        row->app->setEnabled(!any);
        row->app->lineEdit()->setPlaceholderText(any ? tr("Every game") : tr("App or process name"));
    };
    kindChanged();
    connect(row->when, &QComboBox::currentIndexChanged, this, [this, kindChanged] { kindChanged(); check(); look(); });
    connect(row->scene, &QComboBox::currentIndexChanged, this, &SceneRulesDialog::check);
    connect(row->app, &QComboBox::activated, this, [row](int i) {
        if (const auto process = row->app->itemData(i).toString(); !process.isEmpty()) row->app->setEditText(process);
    });
    connect(row->app, &QComboBox::editTextChanged, this, [this, row] {
        row->shortened = false;
        const auto app = apps_.constFind(row->app->currentText().trimmed());
        row->picture->setIcon(QIcon::fromTheme(app == apps_.constEnd() ? QString() : app->icon, glyphs::icon(QStringLiteral("terminal"))));
        check();
    });
    Q_EMIT row->app->editTextChanged(rule.process);  // its picture
    connect(row->app->lineEdit(), &QLineEdit::editingFinished, this, [this, row] {
        const QString typed = row->app->currentText().trimmed(), name = kept(typed);
        if (name == row->app->currentText()) return;
        row->app->setEditText(name);
        row->shortened = name != typed;
        check();
    });
    connect(row->up, &QToolButton::clicked, this, [this, row] { move(row, -1); });
    connect(row->down, &QToolButton::clicked, this, [this, row] { move(row, 1); });
    connect(drop, &QToolButton::clicked, this, [this, row] { remove(row); });
    list_->insertWidget(int(rows_.size()) + 1, row->card);
    rows_.append(row);
    renumber();
}

void SceneRulesDialog::remove(Row *row) {
    rows_.removeOne(row);
    row->card->hide();
    row->card->deleteLater();
    // Its signals can still be on their way: the row goes with its card.
    connect(row->card, &QObject::destroyed, [row] { delete row; });
    renumber();
}

void SceneRulesDialog::move(Row *row, int by) {
    const auto from = rows_.indexOf(row), to = from + by;
    if (to < 0 || to >= rows_.size()) return;
    rows_.move(from, to);
    list_->removeWidget(row->card);
    list_->insertWidget(int(to) + 1, row->card);
    renumber();
    // The pointer stays with the rule that was moved.
    (by < 0 ? row->up : row->down)->setFocus();
}

void SceneRulesDialog::renumber() {
    for (int i = 0; i < rows_.size(); ++i) {
        rows_[i]->number->setText(QString::number(i + 1));
        rows_[i]->up->setEnabled(i > 0);
        rows_[i]->down->setEnabled(i + 1 < rows_.size());
    }
    empty_->setVisible(rows_.isEmpty());
    list_->setStretch(0, rows_.isEmpty() ? 1 : 0);
    list_->setStretch(list_->count() - 1, rows_.isEmpty() ? 0 : 1);
    add_->setEnabled(rows_.size() < MOST_RULES);
    check();
}

void SceneRulesDialog::check() {
    const auto notes = scenechecks::rules(rules(), machine_);
    QString first;
    for (int i = 0; i < rows_.size(); ++i) {
        QStringList lines;
        for (const auto &note : notes.at(i)) {
            if (note.error && first.isEmpty()) first = note.text;
            lines << (note.error ? QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), note.text.toHtmlEscaped()) : note.text.toHtmlEscaped());
        }
        if (rows_[i]->shortened) lines << tr("Shortened to 15 bytes: Linux keeps no more of a process name.").toHtmlEscaped();
        rows_[i]->notes->setText(lines.join(QStringLiteral("<br>")));
        rows_[i]->notes->setVisible(!lines.isEmpty());
    }
    problem_->setText(first);
    save_->setEnabled(first.isEmpty());
    showMatches();
}

void SceneRulesDialog::fillApps(Row *row) {
    const QString text = row->app->currentText();
    const QSignalBlocker quiet(row->app), edit(row->app->lineEdit());
    row->app->clear();
    QStringList running = processes_ ? processes_->values() : QStringList();
    running.sort(Qt::CaseInsensitive);
    QList<std::pair<QString, QString>> known;  // app name, process
    for (const auto &process : std::as_const(running))
        if (const auto app = apps_.constFind(process); app != apps_.constEnd()) known.append({app->name, process});
    std::sort(known.begin(), known.end(), [](const auto &a, const auto &b) { return a.first.localeAwareCompare(b.first) < 0; });
    const QIcon plain = glyphs::icon(QStringLiteral("terminal"));
    for (const auto &[name, process] : std::as_const(known)) {
        row->app->addItem(QIcon::fromTheme(apps_.value(process).icon, plain), name.compare(process, Qt::CaseInsensitive) == 0 ? process : tr("%1 (%2)").arg(name, process), process);
        running.removeOne(process);
    }
    if (!known.isEmpty() && !running.isEmpty()) row->app->insertSeparator(row->app->count());
    for (const auto &process : std::as_const(running)) row->app->addItem(plain, process, process);
    row->app->addItem(tr("Start the app once to pick it here"));
    if (auto *model = qobject_cast<QStandardItemModel *>(row->app->model())) model->item(row->app->count() - 1)->setEnabled(false);
    row->app->view()->setMinimumWidth(row->app->view()->sizeHintForColumn(0) + 40);
    row->app->setCurrentIndex(-1);
    row->app->setEditText(text);
    row->app->lineEdit()->setCursorPosition(0);  // a long name shows its beginning
    const auto app = apps_.constFind(text.trimmed());
    row->picture->setIcon(app == apps_.constEnd() ? plain : QIcon::fromTheme(app->icon, plain));
}

void SceneRulesDialog::look() {
    const QPointer<SceneRulesDialog> self(this);
    QThreadPool::globalInstance()->start([self] {
        const auto now = scenes::runningRuleProcesses();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, now] {
            if (!self) return;
            self->processes_ = QSet<QString>(now.cbegin(), now.cend());
            self->showMatches();
        }, Qt::QueuedConnection);
    });
    if (std::any_of(rows_.cbegin(), rows_.cend(), [](const Row *row) { return row->when->currentIndex() != OneApp; }))
        scenes::queryGameModeClients(this, [this](std::optional<QSet<QString>> sample) { games_ = std::move(sample); showMatches(); });
}

void SceneRulesDialog::showMatches() {
    const auto status = engine_->ruleStatus();
    int winner = -1;
    for (int i = 0; i < rows_.size(); ++i) {
        const auto rule = rows_[i]->rule();
        const auto &seen = rule.gameMode ? games_ : processes_;
        QString text;
        bool lit = false;
        if (!rule.gameMode && rule.process.isEmpty()) text.clear();
        else if (rule.gameMode && !machine_.gameMode) text = tr("Not running");
        else if (!seen) text = QStringLiteral("…");
        else if (rule.gameMode && rule.process.isEmpty() ? seen->isEmpty() : !seen->contains(rule.process)) text = tr("Not running");
        else if (winner >= 0) text = tr("Matches · rule %1 wins").arg(winner + 1);
        else {
            winner = i;
            lit = status.active && status.scene == rule.scene;
            text = lit ? tr("Active") : tr("Matches");
        }
        rows_[i]->status->setText(text);
        theme::setLiveSheet(rows_[i]->status, [lit] { return QStringLiteral("color:%1; background:transparent;").arg(lit ? theme::OK : theme::FG_DIM); });
    }
}

void SceneRulesDialog::showStatus() {
    using scenerules::Hold;
    const auto status = engine_->ruleStatus();
    state_->setText(engine_->ruleStatusText());
    const char *colour = status.hold == Hold::Unusable || status.hold == Hold::Failed || status.hold == Hold::CrashGuard ? theme::DANGER
        : status.active ? theme::OK : status.hold == Hold::None || status.hold == Hold::Busy ? theme::INFO : status.hold == Hold::Off ? theme::MUTED : theme::WARN;
    dot_->setStyleSheet(QStringLiteral("background:%1; border-radius:4px;").arg(QLatin1String(colour)));
    showMatches();
}

void SceneRulesDialog::accept() {
    if (!save_->isEnabled()) return;
    auto a = engine_->autoConfig();
    a.rulesEnabled = enable_->isChecked();
    a.rules = rules();
    QString err;
    if (store_(a, &err)) { QDialog::accept(); return; }
    QMessageBox::warning(this, windowTitle(), tr("Could not save rules: %1").arg(err));
}
