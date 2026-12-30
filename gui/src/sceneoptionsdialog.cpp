#include "sceneoptionsdialog.h"
#include "dialoglook.h"
#include "glyphs.h"
#include "hometab.h"
#include "mainwindow.h"
#include "amdgputab.h"
#include "pageparts.h"
#include "reactivelighting.h"
#include "scenechecks.h"
#include "sceneicons.h"
#include "scenepolicy.h"
#include "theme.h"
#include "tray.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>

namespace {

constexpr int LABEL_W = 150;  // the column of the labels, on every tab

const QStringList KEYS[] = {{"icon", "color", "exactColor", "osd", "seconds"},
                            {"parent", "layers"},
                            {"amd", "effect", "mode", "scale", "hdr", "colorProfile"},
                            {"before", "after", "failure", "exit", "restore", "recover"},
                            {"adaptive", "cpuLimit", "gpuLimit", "workload"}};

class QuietBox final : public pageparts::Choice {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }  // the page scrolls; an option does not change by it
};

class QuietSpin final : public QSpinBox {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};

/// The dot before a tab's name. Always there, so the names keep their places.
QIcon dot(const char *color) {
    QPixmap pm(32, 32);
    pm.fill(Qt::transparent);
    if (color) {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QLatin1String(color)));
        p.drawEllipse(QRectF(9, 9, 14, 14));
    }
    return QIcon(pm);
}

QToolButton *pictureKey(const QString &name) {
    auto *b = new QToolButton;
    b->setObjectName(QStringLiteral("cardKey"));
    b->setCheckable(true);
    b->setIconSize({28, 28});
    theme::setLiveSheet(b, [] {
        return QStringLiteral("QToolButton { background:transparent; border:2px solid transparent; border-radius:11px; padding:0; }"
                              "QToolButton:hover { background:%1; } QToolButton:focus { border-color:%2; } QToolButton:checked { background:%1; border-color:%3; }")
            .arg(QLatin1String(theme::BG2), QLatin1String(theme::BG3), QLatin1String(theme::ACCENT));
    });
    b->setFixedSize(42, 42);
    b->setToolTip(name);
    b->setAccessibleName(name);
    return b;
}

QToolButton *signKey(const char *sign, const QString &name) {
    auto *b = new QToolButton;
    b->setText(QString::fromUtf8(sign));
    b->setToolTip(name);
    b->setAccessibleName(name);
    b->setAutoRaise(true);
    b->setFixedSize(24, theme::CONTROL_H);
    return b;
}

QLabel *quiet(const QString &text = {}) {
    auto *l = new QLabel(text);
    l->setProperty("role", "sensorDetail");
    l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    l->setWordWrap(true);
    return l;
}

/// Shows a remark, in the colour of errors when it is one; an empty one takes no place.
void say(QLabel *line, const QString &text, bool error = false) {
    line->setText(text);
    line->setVisible(!text.isEmpty());
    line->setStyleSheet(error ? QStringLiteral("color:%1; background:transparent;").arg(QLatin1String(theme::DANGER)) : QString());
}

/// 165.02 as it is stored in "mode": at most four decimals, none that say nothing.
QString hertz(double hz) {
    QString s = QString::number(hz, 'f', 4);
    while (s.endsWith(QLatin1Char('0'))) s.chop(1);
    if (s.endsWith(QLatin1Char('.'))) s.chop(1);
    return s;
}

const QRegularExpression &modeFormat() {
    static const QRegularExpression format(QStringLiteral("^([0-9]{3,5})x([0-9]{3,5})@([0-9]{2,3}(?:[.][0-9]{1,4})?)$"));
    return format;
}

/// `from` takes values from `target`, directly or through others.
bool builtOn(const QString &from, const QString &target, QSet<QString> &seen) {
    if (from == target) return true;
    if (seen.contains(from)) return false;
    seen.insert(from);
    const auto scene = scenes::load(from);
    if (!scene) return false;
    if (const auto parent = scene->studio.value("parent").toString(); !parent.isEmpty() && builtOn(parent, target, seen)) return true;
    for (const auto &layer : scene->studio.value("layers").toArray()) if (builtOn(layer.toString(), target, seen)) return true;
    return false;
}

/// What a command line would do that its writer may not expect. It is started without a shell.
QString commandNote(const QString &line) {
    const auto argv = QProcess::splitCommand(line);
    if (argv.isEmpty()) return {};
    const QString program = argv.first();
    static const QRegularExpression SIGNS(QStringLiteral("^~|^[|<>]|^&|;$|\\$[A-Za-z{(]|&&|\\|\\||'"));
    const bool shell = argv.size() > 1 && argv.at(1).startsWith(QLatin1String("-")) && argv.at(1).endsWith(QLatin1Char('c'));
    if (!shell && std::any_of(argv.cbegin(), argv.cend(), [](const QString &a) { return SIGNS.match(a).hasMatch(); }))
        return SceneOptionsDialog::tr("No shell is used, so signs such as ~ | ; $ ' are passed on as text. For a shell write: sh -c \"…\"");
    const bool found = program.contains(QLatin1Char('/')) ? QFileInfo(program).isExecutable() && QFileInfo(program).isFile()
                                                          : !QStandardPaths::findExecutable(program).isEmpty();
    return found ? QString() : SceneOptionsDialog::tr("Program not found: %1").arg(program);
}

}  // namespace

SceneOptionsDialog::SceneOptionsDialog(MainWindow *win, SceneEngine *engine, scenes::Scene draft, QJsonObject display, Store store, QWidget *parent)
    : QDialog(parent), win_(win), engine_(engine), draft_(std::move(draft)), original_(draft_.studio), display_(std::move(display)),
      store_(std::move(store)), locked_(scenes::locked(draft_.name)) {
    setObjectName(QStringLiteral("sceneOptions"));  // DialogSizes keeps the size under it
    setWindowTitle(tr("Scene options · %1").arg(draft_.name));
    setMinimumSize(700, 480);
    resize(780, 600);
    auto *all = new QVBoxLayout(this);
    all->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    all->setSpacing(theme::GAP_M);
    tabs_ = new QTabWidget;
    all->addWidget(tabs_, 1);
    buildCard();
    buildLayers();
    buildDevices();
    buildActions();
    buildAdaptive();

    auto *cancel = new QPushButton(tr("Cancel"));
    ok_ = new QPushButton(tr("OK"));
    ok_->setObjectName(QStringLiteral("btnAccent"));
    ok_->setDefault(true);
    auto *note = quiet(tr("Stored when you press Save on the Scenes page."));
    note->setAlignment(Qt::AlignCenter);
    all->addWidget(note);
    all->addLayout(dialoglook::foot({ok_}, cancel, false));
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(ok_, &QPushButton::clicked, this, &SceneOptionsDialog::accept);
    drawCard();
    check();
}

QGridLayout *SceneOptionsDialog::page(const QString &name, const QString &about) {
    auto *body = new QWidget;
    auto *column = new QVBoxLayout(body);
    column->setContentsMargins(theme::GAP_M, theme::GAP_S, theme::GAP_M, theme::GAP_S);
    column->setSpacing(theme::GAP_S);
    auto *note = quiet(locked_ ? tr("This scene is locked. Unlock it on the Scenes page to change it.") : about);
    note->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    note->ensurePolished();
    note->setFixedHeight(2 * note->fontMetrics().lineSpacing() + 4);
    column->addWidget(note);
    auto *fields = new QWidget;
    fields->setObjectName(QStringLiteral("sceneFields"));
    fields->setEnabled(!locked_);
    auto *grid = new QGridLayout(fields);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(theme::GAP_M);
    grid->setVerticalSpacing(theme::GAP_XS);
    grid->setColumnMinimumWidth(0, LABEL_W);
    grid->setColumnStretch(1, 1);
    column->addWidget(fields, 1);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(body);
    tabs_->addTab(scroll, name);
    return grid;
}

QLabel *SceneOptionsDialog::row(QGridLayout *grid, const QString &label, QWidget *field) {
    const int at = grid->rowCount();
    if (!label.isEmpty()) {
        auto *name = new QLabel(label);
        name->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        name->setFixedWidth(LABEL_W);
        name->setWordWrap(true);
        name->setBuddy(field);
        grid->addWidget(name, at, 0);
    }
    field->setMinimumHeight(theme::CONTROL_H);
    grid->addWidget(field, at, 1);
    auto *line = quiet();
    line->hide();
    grid->addWidget(line, at + 1, 1);
    grid->setRowMinimumHeight(at + 1, theme::GAP_XS);
    return line;
}

QComboBox *SceneOptionsDialog::choice(const QString &key, const QList<std::pair<QString, QString>> &values) {
    auto *box = new QuietBox;
    box->setObjectName(key);
    box->addItem(tr("Unchanged"), QString());
    for (const auto &[value, text] : values) box->addItem(text, value);
    const auto stored = draft_.studio.value(key).toString();
    if (box->findData(stored) < 0) box->addItem(tr("%1 (missing)").arg(stored), stored);
    box->setCurrentIndex(box->findData(stored));
    connect(box, &QComboBox::currentIndexChanged, this, [this, box, key] { put(key, box->currentData().toString()); });
    return box;
}

// ── Card ───────────────────────────────────────────────────────────────────

void SceneOptionsDialog::buildCard() {
    auto *grid = page(tr("Card"), tr("How the scene looks in the list, in the tray and in its overlay."));
    // The card itself stands where the other tabs have their labels.
    auto *card = new QWidget;
    auto *column = new QVBoxLayout(card);
    column->setContentsMargins(0, 0, 0, 0);
    picture_ = new QLabel;
    picture_->setFixedSize(112, 112);
    auto *name = new QLabel(draft_.name);
    name->setAlignment(Qt::AlignCenter);
    name->setWordWrap(true);
    name->setProperty("role", "limitName");
    column->addWidget(picture_, 0, Qt::AlignHCenter);
    column->addWidget(name);
    column->addStretch(1);
    card->setFixedWidth(LABEL_W);

    auto *pictures = new QWidget;
    auto *field = new QGridLayout(pictures);
    field->setContentsMargins(0, 0, 0, 0);
    field->setSpacing(theme::GAP_XS);
    const auto stored = sceneicons::icons();
    constexpr int PER_ROW = 10;
    for (int i = 0; i < stored.size(); ++i) {
        auto *key = pictureKey(sceneicons::label(stored.at(i)));
        key->setProperty("stored", stored.at(i));
        connect(key, &QToolButton::clicked, this, [this, icon = stored.at(i)] { put(QStringLiteral("icon"), icon); drawCard(); });
        icons_ << key;
        field->addWidget(key, i / PER_ROW, i % PER_ROW);
    }
    field->setColumnStretch(PER_ROW, 1);
    row(grid, {}, pictures);

    auto *colors = new QWidget;
    auto *line = new QHBoxLayout(colors);
    line->setContentsMargins(0, theme::GAP_S, 0, 0);
    line->setSpacing(theme::GAP_XS);
    for (const auto &tone : sceneicons::tones()) {
        auto *key = pictureKey(tone);
        connect(key, &QToolButton::clicked, this, [this, tone] {
            draft_.studio.remove(QStringLiteral("exactColor"));
            put(QStringLiteral("color"), tone);
            drawCard();
        });
        tones_ << key;
        line->addWidget(key);
    }
    own_ = pictureKey(tr("Own color…"));
    own_->setObjectName(QStringLiteral("ownColor"));
    connect(own_, &QToolButton::clicked, this, [this] {
        const auto c = QColorDialog::getColor(QColor(sceneicons::color(draft_.studio)), this, tr("Own color"));
        if (c.isValid()) {
            draft_.studio.insert(QStringLiteral("exactColor"), true);
            put(QStringLiteral("color"), c.name());
        }
        drawCard();
    });
    line->addWidget(own_);
    line->addStretch(1);
    row(grid, {}, colors);

    auto *osd = new QCheckBox(tr("Show an overlay when the scene is applied"));
    osd->setObjectName(QStringLiteral("osd"));
    osd->setChecked(draft_.studio.value("osd").toBool());
    auto *seconds = new QuietSpin;
    seconds->setObjectName(QStringLiteral("seconds"));
    seconds->setRange(1, 10);
    seconds->setSuffix(tr(" s"));
    seconds->setValue(draft_.studio.value("seconds").toInt(3));
    seconds->setEnabled(osd->isChecked());
    seconds->setAccessibleName(tr("Overlay duration (s)"));
    seconds->setToolTip(seconds->accessibleName());
    auto *example = new QPushButton(tr("Show example"));
    auto *overlay = new QWidget;
    auto *parts = new QHBoxLayout(overlay);
    parts->setContentsMargins(0, theme::GAP_S, 0, 0);
    parts->setSpacing(theme::GAP_S);
    parts->addWidget(osd);
    parts->addStretch(1);
    parts->addWidget(seconds);
    parts->addWidget(example);
    row(grid, {}, overlay);
    connect(osd, &QCheckBox::toggled, this, [this, seconds](bool on) {
        seconds->setEnabled(on);
        if (on) draft_.studio.insert(QStringLiteral("seconds"), seconds->value()); else draft_.studio.remove(QStringLiteral("seconds"));
        put(QStringLiteral("osd"), on ? QJsonValue(true) : QJsonValue());
    });
    connect(seconds, &QSpinBox::valueChanged, this, [this](int s) { put(QStringLiteral("seconds"), s); });
    connect(example, &QPushButton::clicked, this, [this, seconds] {
        auto shown = draft_.studio;
        shown.insert(QStringLiteral("seconds"), seconds->value());
        scenes::showOverlayExample(draft_.name, shown);
    });
    grid->addWidget(card, 1, 0, grid->rowCount(), 1);
    grid->setRowStretch(grid->rowCount(), 1);
}

void SceneOptionsDialog::drawCard() {
    const auto color = sceneicons::color(draft_.studio);
    const auto icon = draft_.studio.value("icon").toString();
    const qreal dpr = devicePixelRatioF();
    auto large = QPixmap::fromImage(sceneicons::scene(icon, color, qRound(picture_->width() * dpr)));
    large.setDevicePixelRatio(dpr);
    picture_->setPixmap(large);
    // An unknown or missing icon is drawn as the first one.
    const auto name = sceneicons::label(icon);
    for (auto *key : std::as_const(icons_)) {
        key->setIcon(sceneicons::sceneIcon(key->property("stored").toString(), color));
        key->setChecked(key->toolTip() == name);
    }
    const bool own = draft_.studio.value("exactColor").toBool() && QColor(draft_.studio.value("color").toString()).isValid();
    const auto tones = sceneicons::tones();
    for (int i = 0; i < tones_.size(); ++i) {
        tones_[i]->setIcon(sceneicons::sceneIcon(icon, tones.at(i)));
        tones_[i]->setChecked(!own && tones.at(i) == color);
    }
    own_->setIcon(own ? sceneicons::sceneIcon(icon, color) : glyphs::icon(QStringLiteral("sliders")));
    own_->setChecked(own);
}

// ── Layers ─────────────────────────────────────────────────────────────────

void SceneOptionsDialog::buildLayers() {
    auto *grid = page(tr("Layers"), tr("Build this scene on others: a later scene wins over an earlier one, and this scene wins over all.\n"
                                       "Commands, shortcut, card and rules are never taken over."));
    if (const auto parent = draft_.studio.value("parent").toString(); !parent.isEmpty()) order_ << parent;
    for (const auto &v : draft_.studio.value("layers").toArray()) order_ << v.toString();
    const auto head = [](const QString &text) {
        auto *l = new QLabel(text);
        l->setProperty("role", "limitName");
        l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        l->setFixedHeight(theme::CONTROL_H);
        return l;
    };
    auto *both = new QWidget;
    auto *columns = new QHBoxLayout(both);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(theme::GAP_L);
    auto *left = new QVBoxLayout, *right = new QVBoxLayout;
    left->setSpacing(theme::GAP_XS);
    right->setSpacing(theme::GAP_XS);
    left->addWidget(head(tr("Applied in this order")));
    rows_ = new QVBoxLayout;
    rows_->setSpacing(theme::GAP_XS);
    left->addLayout(rows_);
    add_ = new QPushButton(tr("Add scene"));
    add_->setObjectName(QStringLiteral("addLayer"));
    glyphs::button(add_, "plus");
    auto *menu = new QMenu(add_);
    add_->setMenu(menu);
    left->addWidget(add_, 0, Qt::AlignLeft);
    layersProblem_ = quiet();
    layersProblem_->setObjectName(QStringLiteral("layersProblem"));
    left->addWidget(layersProblem_);
    left->addStretch(1);
    right->addWidget(head(tr("This scene ends up with")));
    result_ = new QTreeWidget;
    result_->setObjectName(QStringLiteral("layersResult"));
    result_->setHeaderLabels({tr("Setting"), tr("Value"), tr("From")});
    result_->setRootIsDecorated(false);
    result_->setSelectionMode(QAbstractItemView::NoSelection);
    result_->setFocusPolicy(Qt::NoFocus);
    result_->header()->setStretchLastSection(false);
    result_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    result_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    result_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    right->addWidget(result_, 1);
    columns->addLayout(left, 5);
    columns->addLayout(right, 9);
    grid->addWidget(both, 1, 0, 1, 2);
    grid->setRowStretch(1, 1);
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
        menu->clear();
        for (const auto &name : scenes::cardOrder()) {
            QSet<QString> seen;
            if (order_.contains(name) || builtOn(name, draft_.name, seen)) continue;  // a circle cannot be resolved
            const auto scene = scenes::load(name);
            if (!scene) continue;
            menu->addAction(sceneicons::sceneIcon(scene->studio.value("icon").toString(), sceneicons::color(scene->studio)), QString(name).replace(QLatin1Char('&'), QLatin1String("&&")),
                            this, [this, name] { setOrder(order_ + QStringList{name}); });
        }
        if (menu->isEmpty()) menu->addAction(tr("No other scene can be added"))->setEnabled(false);
    });
    showOrder();
}

void SceneOptionsDialog::setOrder(const QStringList &order) {
    order_ = order;
    QStringList before;
    if (const auto parent = original_.value("parent").toString(); !parent.isEmpty()) before << parent;
    for (const auto &v : original_.value("layers").toArray()) before << v.toString();
    draft_.studio.remove(QStringLiteral("parent"));
    draft_.studio.remove(QStringLiteral("layers"));
    if (order_ == before) {  // as it was stored, which list held what included
        for (const char *key : {"parent", "layers"}) if (original_.contains(QLatin1String(key))) draft_.studio.insert(QLatin1String(key), original_.value(QLatin1String(key)));
    } else {
        if (!order_.isEmpty()) draft_.studio.insert(QStringLiteral("parent"), order_.first());
        if (order_.size() > 1) draft_.studio.insert(QStringLiteral("layers"), QJsonArray::fromStringList(order_.mid(1)));
    }
    showOrder();
    check();
}

void SceneOptionsDialog::showOrder() {
    for (auto *old : std::exchange(rowWidgets_, {})) { rows_->removeWidget(old); old->hide(); old->deleteLater(); }
    for (int i = 0; i < order_.size(); ++i) {
        const auto name = order_.at(i);
        const auto scene = scenes::load(name);
        auto *number = new QLabel(QString::number(i + 1));
        number->setProperty("role", "limitName");
        number->setFixedWidth(16);
        auto *picture = new QLabel;
        picture->setFixedSize(20, 20);
        if (scene) picture->setPixmap(sceneicons::sceneIcon(scene->studio.value("icon").toString(), sceneicons::color(scene->studio)).pixmap(20, 20));
        auto *text = new pageparts::Line;
        text->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        text->setText(scene ? name : tr("%1 (missing)").arg(name));
        if (!scene) text->setStyleSheet(QStringLiteral("color:%1; background:transparent;").arg(QLatin1String(theme::DANGER)));
        auto *up = signKey("↑", tr("Move up")), *down = signKey("↓", tr("Move down")), *drop = signKey("✕", tr("Remove"));
        up->setEnabled(i > 0);
        down->setEnabled(i + 1 < order_.size());
        const auto move = [this, i](int by) { auto next = order_; next.move(i, i + by); setOrder(next); };
        connect(up, &QToolButton::clicked, this, [move] { move(-1); }, Qt::QueuedConnection);  // the row goes with its keys
        connect(down, &QToolButton::clicked, this, [move] { move(1); }, Qt::QueuedConnection);
        connect(drop, &QToolButton::clicked, this, [this, i] { auto next = order_; next.removeAt(i); setOrder(next); }, Qt::QueuedConnection);
        auto *host = new QFrame;
        host->setObjectName(QStringLiteral("limitRow"));
        auto *line = new QHBoxLayout(host);
        line->setContentsMargins(theme::GAP_M, 2, theme::GAP_S, 2);
        line->setSpacing(theme::GAP_XS);
        line->addWidget(number);
        line->addWidget(picture);
        line->addWidget(text, 1);
        line->addWidget(pageparts::strip({up, down, drop}, 0));
        rows_->addWidget(host);
        rowWidgets_ << host;
    }
    add_->setVisible(!locked_);
}

void SceneOptionsDialog::showResult() {
    QString error;
    QMap<QString, QString> origin;
    const auto resolved = scenes::resolve(draft_, &error, &origin);
    say(layersProblem_, resolved ? QString() : error, true);
    result_->clear();
    if (!resolved) return;
    const auto values = scenes::settings(*resolved);
    for (const auto &key : scenechecks::ordered(values.keys())) {
        const auto from = origin.value(key);
        const auto value = scenechecks::value(key, values.value(key));
        auto *item = new QTreeWidgetItem({scenechecks::label(key), value, from == draft_.name ? tr("This scene") : from});
        item->setToolTip(1, value);
        if (from != draft_.name) for (int c = 0; c < 3; ++c) item->setForeground(c, QColor(QLatin1String(theme::FG_DIM)));
        result_->addTopLevelItem(item);
    }
    if (!result_->topLevelItemCount()) result_->addTopLevelItem(new QTreeWidgetItem({tr("Nothing yet"), {}, {}}));
}

// ── Devices ────────────────────────────────────────────────────────────────

void SceneOptionsDialog::buildDevices() {
    auto *grid = page(tr("Devices"), tr("What the scene sets on the screen and the keyboard besides the choices of the Scenes page."));
    const auto &studio = draft_.studio;
    const bool known = display_.value("ok").toBool();

    // The modes the screen offers now; the typed form where the desktop does not tell them.
    const auto stored = studio.value("mode").toString();
    const auto modes = display_.value("modes").toArray();
    QWidget *mode;
    if (known && !modes.isEmpty()) {
        struct Mode { int w, h; double hz; bool now; };
        QList<Mode> offered;
        for (const auto &v : modes) {
            const auto o = v.toObject();
            const Mode m{o.value("width").toInt(), o.value("height").toInt(), o.value("refresh").toDouble(), o.value("current").toBool()};
            if (modeFormat().match(QStringLiteral("%1x%2@%3").arg(m.w).arg(m.h).arg(hertz(m.hz))).hasMatch()) offered << m;
        }
        std::sort(offered.begin(), offered.end(), [](const Mode &a, const Mode &b) { return std::tuple(-a.w, -a.h, -a.hz) < std::tuple(-b.w, -b.h, -b.hz); });
        const auto wanted = modeFormat().match(stored);
        QList<std::pair<QString, QString>> values;
        for (const auto &m : std::as_const(offered)) {
            QString value = QStringLiteral("%1x%2@%3").arg(m.w).arg(m.h).arg(hertz(m.hz));
            // As close as `centurion-display set-mode` takes it: the same mode, so its stored form stays.
            if (wanted.hasMatch() && wanted.captured(1).toInt() == m.w && wanted.captured(2).toInt() == m.h && std::abs(wanted.captured(3).toDouble() - m.hz) < 0.015) value = stored;
            if (std::any_of(values.cbegin(), values.cend(), [&](const auto &v) { return v.first == value; })) continue;
            const auto text = QStringLiteral("%1 × %2 · %3 Hz").arg(m.w).arg(m.h).arg(QString::number(m.hz, 'f', m.hz == std::floor(m.hz) ? 0 : 2));
            values.append({value, m.now ? tr("%1 (now)").arg(text) : text});
        }
        auto *box = choice(QStringLiteral("mode"), values);
        if (!stored.isEmpty() && box->currentText() == tr("%1 (missing)").arg(stored)) box->setItemText(box->currentIndex(), tr("%1 (not offered now)").arg(stored));
        mode = box;
    } else {
        modeEdit_ = new QLineEdit(stored);
        modeEdit_->setObjectName(QStringLiteral("mode"));
        modeEdit_->setPlaceholderText(QStringLiteral("1920x1080@60"));
        connect(modeEdit_, &QLineEdit::textEdited, this, [this](const QString &t) { put(QStringLiteral("mode"), t.trimmed()); });
        mode = modeEdit_;
    }
    modeNote_ = row(grid, tr("Resolution and Hz"), mode);
    modeNote_->setObjectName(QStringLiteral("modeNote"));

    auto *scale = new QuietBox;
    scale->setObjectName(QStringLiteral("scale"));
    scale->addItem(tr("Unchanged"), 0.0);
    for (int percent = 75; percent <= 300; percent += 25) scale->addItem(QStringLiteral("%1 %").arg(percent), percent / 100.0);
    if (const double kept = studio.value("scale").toDouble(); kept > 0) {
        int at = scale->findData(kept);
        if (at < 0) {
            for (at = 1; at < scale->count() && scale->itemData(at).toDouble() < kept; ) ++at;
            scale->insertItem(at, QStringLiteral("%1 %").arg(kept * 100), kept);
        }
        scale->setCurrentIndex(at);
    }
    connect(scale, &QComboBox::currentIndexChanged, this, [this, scale] {
        const double s = scale->currentData().toDouble();
        put(QStringLiteral("scale"), s > 0 ? QJsonValue(s) : QJsonValue());
    });
    row(grid, tr("Scale"), scale);

    auto *hdr = choice(QStringLiteral("hdr"), {{QStringLiteral("on"), tr("On")}, {QStringLiteral("off"), tr("Off")}});
    auto *hdrNote = row(grid, tr("HDR"), hdr);
    if (known && !display_.value("hdr").isBool()) {
        hdr->setEnabled(studio.contains("hdr"));  // a stored choice can still be removed
        say(hdrNote, tr("This screen or desktop does not offer HDR."));
    }
    auto *color = choice(QStringLiteral("colorProfile"), {{QStringLiteral("edid"), tr("Panel (EDID)")}, {QStringLiteral("srgb"), QStringLiteral("sRGB")}});
    auto *colorNote = row(grid, tr("Color source"), color);
    if (known && !display_.value("color_profile").toBool()) {
        color->setEnabled(studio.contains("colorProfile"));
        say(colorNote, tr("This screen or desktop does not offer a color source."));
    }

    // By what they listen to, as in the tray menu.
    auto *lights = win_->reactiveLighting();
    if (lights || studio.contains("effect")) {
        auto *effect = new QuietBox;
        effect->setObjectName(QStringLiteral("effect"));
        effect->addItem(tr("Unchanged"), QString());
        const auto all = lights ? lights->sceneModes() : QList<QPair<QString, QString>>();
        const auto heading = [effect](const QString &text) {
            effect->addItem(text);
            if (auto *model = qobject_cast<QStandardItemModel *>(effect->model())) {
                auto *item = model->item(effect->count() - 1);
                item->setEnabled(false);
                item->setData(QStringLiteral("-"), Qt::UserRole);
            }
        };
        const auto kind = [](const QString &id) { return id == QLatin1String("off") ? QStringLiteral("off") : ReactiveLighting::captureInput(id); };
        for (const auto &[input, text] : std::initializer_list<std::pair<QString, QString>>{
                 {QStringLiteral("off"), {}}, {QStringLiteral("audio"), tr("Reacts to sound")}, {QStringLiteral("screen"), tr("Reacts to the screen")}, {QString(), tr("Reacts to the computer")}}) {
            bool named = text.isEmpty();
            for (const auto &[id, name] : all) {
                if (kind(id) != input) continue;
                if (!std::exchange(named, true)) heading(text);
                effect->addItem(effectIcon(id), name, id);
            }
        }
        const auto now = studio.value("effect").toString();
        if (effect->findData(now) < 0) effect->addItem(tr("%1 (missing)").arg(now), now);
        effect->setCurrentIndex(effect->findData(now));
        effect->setMaxVisibleItems(16);
        connect(effect, &QComboBox::currentIndexChanged, this, [this, effect] { put(QStringLiteral("effect"), effect->currentData().toString()); });
        row(grid, tr("Live effect"), effect)->setObjectName(QStringLiteral("effectNote"));
    }
    if (win_->amdgpu() || studio.contains("amd")) {
        QList<std::pair<QString, QString>> profiles;
        if (win_->amdgpu()) for (const auto &name : win_->amdgpu()->savedProfileNames()) profiles.append({name, name});
        say(row(grid, tr("AMD GPU trial"), choice(QStringLiteral("amd"), profiles)), tr("Needs Apply by hand, and a confirmation on the AMD GPU page."));
    }
    grid->setRowStretch(grid->rowCount(), 1);
}

// ── Actions ────────────────────────────────────────────────────────────────

void SceneOptionsDialog::buildActions() {
    auto *grid = page(tr("Actions"), tr("Commands in the order they run. They run as your user, and each one has to be approved once by applying the scene by hand."));
    const auto field = [&](const char *key, const QString &label) {
        const auto name = QString::fromLatin1(key);
        auto *line = new QLineEdit(draft_.studio.value(name).toString());
        line->setObjectName(name);
        line->setPlaceholderText(tr("Program and its arguments"));
        line->setCursorPosition(0);
        connect(line, &QLineEdit::textEdited, this, [this, name](const QString &t) { put(name, t.trimmed()); });
        commandNotes_.insert(name, row(grid, label, line));
    };
    field("before", tr("Before the settings"));
    auto *command = new QLineEdit(draft_.command);
    command->setReadOnly(true);
    command->setEnabled(false);
    command->setPlaceholderText(tr("None. It is set on the Scenes page."));
    command->setToolTip(tr("This one is set on the Scenes page."));
    row(grid, tr("Run command"), command);
    field("after", tr("After success"));
    field("failure", tr("If a step fails"));
    field("exit", tr("When another scene replaces it"));
    field("restore", tr("When returning to it"));
    auto *recover = new QCheckBox(tr("If a step fails, restore the power profile and the screen brightness"));
    recover->setObjectName(QStringLiteral("recover"));
    recover->setChecked(draft_.studio.value("recover").toBool());
    connect(recover, &QCheckBox::toggled, this, [this](bool on) { put(QStringLiteral("recover"), on ? QJsonValue(true) : QJsonValue()); });
    row(grid, {}, recover);
    grid->setRowStretch(grid->rowCount(), 1);
}

// ── Adaptive ───────────────────────────────────────────────────────────────

void SceneOptionsDialog::buildAdaptive() {
    auto *grid = page(tr("Adaptive"), tr("On AC, steps down to Balanced after 6 s above either limit and back after 60 s at 6 °C below both.\n"
                                         "Pausing the automatic scenes pauses this too."));
    const auto &studio = draft_.studio;
    works_ = quiet();
    works_->setObjectName(QStringLiteral("adaptiveWorks"));
    row(grid, tr("This scene"), works_);
    auto *adaptive = new QCheckBox(tr("Step down when it gets hot"));
    adaptive->setObjectName(QStringLiteral("adaptive"));
    adaptive->setChecked(studio.value("adaptive").toBool());
    row(grid, tr("Temperature control"), adaptive);
    const auto limit = [&](const char *key, const QString &label, int low, int high, int initial, QLabel **now) {
        auto *spin = new QuietSpin;
        spin->setObjectName(QString::fromLatin1(key));
        spin->setRange(low, high);
        spin->setSuffix(QStringLiteral(" °C"));
        spin->setValue(studio.value(QLatin1String(key)).toInt(initial));
        spin->setEnabled(adaptive->isChecked());
        spin->setFixedWidth(110);
        *now = quiet();
        auto *host = new QWidget;
        auto *line = new QHBoxLayout(host);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(theme::GAP_M);
        line->addWidget(spin);
        line->addWidget(*now, 1);
        row(grid, label, host);
        connect(spin, &QSpinBox::valueChanged, this, [this, name = QString::fromLatin1(key)](int v) { put(name, v); });
        return spin;
    };
    auto *cpu = limit("cpuLimit", tr("CPU limit"), 50, 100, 85, &cpuNow_);
    auto *gpu = limit("gpuLimit", tr("GPU limit"), 45, 95, 78, &gpuNow_);
    connect(adaptive, &QCheckBox::toggled, this, [this, cpu, gpu](bool on) {
        for (auto *spin : {cpu, gpu}) {
            spin->setEnabled(on);
            if (on) draft_.studio.insert(spin->objectName(), spin->value()); else draft_.studio.remove(spin->objectName());
        }
        put(QStringLiteral("adaptive"), on ? QJsonValue(true) : QJsonValue());
    });
    // Only where the load can be read; a stored choice can still be removed.
    if (scenes::gpuLoadReadable() || studio.contains("workload")) {
        QList<std::pair<QString, QString>> others;
        for (const auto &name : scenes::cardOrder()) if (name != draft_.name) others.append({name, name});
        auto *note = row(grid, tr("High load scene"), choice(QStringLiteral("workload"), others));
        say(note, scenes::gpuLoadReadable()
                      ? tr("On AC with the battery above 20 %: enters after 15 s above 65 % GPU load, returns after 60 s below 20 %. Both scenes need a power profile.")
                      : tr("Has no effect here: no GPU on this machine reports its load."));
    }
    QMap<QString, QJsonObject> studios;
    for (const auto &name : scenes::names()) if (const auto scene = scenes::load(name)) studios.insert(name, scene->studio);
    const auto config = engine_->autoConfig();
    QList<std::pair<QString, QString>> rules;
    for (int i = 0; i < config.rules.size(); ++i) {
        const auto &rule = config.rules.at(i);
        const auto what = !rule.process.isEmpty() ? rule.process : tr("any game");
        rules.append({tr("rule %1 (%2)").arg(i + 1).arg(what), rule.scene});
    }
    const auto users = scenepolicy::dependents(draft_.name, studios, rules, config.onAc, config.onBattery);
    QStringList by;
    for (const auto &list : {users.detachable, users.blocking})
        for (const auto &[name, ref] : list) {
            using scenepolicy::Ref;
            by << (ref == Ref::OnAc ? tr("AC scene") : ref == Ref::OnBattery ? tr("battery scene") : ref == Ref::Rule ? name
                   : ref == Ref::Workload ? tr("high load scene of %1").arg(name) : tr("layers of %1").arg(name));
        }
    auto *used = quiet(by.isEmpty() ? tr("Nothing: it is only applied by hand.") : by.join(QStringLiteral(" · ")));
    used->setObjectName(QStringLiteral("usedBy"));
    row(grid, tr("Used by"), used);
    grid->setRowStretch(grid->rowCount(), 1);
    auto *timer = new QTimer(this);
    timer->setInterval(2000);
    connect(timer, &QTimer::timeout, this, [this] { if (tabs_->currentIndex() == Adaptive) showTemperatures(); });
    timer->start();
    showTemperatures();
}

void SceneOptionsDialog::showTemperatures() {
    for (const bool cpu : {true, false}) {
        const auto t = win_->home()->recentTemperature(cpu);
        QStringList parts;
        if (t.now) parts << tr("Now %1 °C").arg(qRound(*t.now));
        if (t.highest) parts << tr("Highest in the last hour %1 °C").arg(qRound(*t.highest));
        (cpu ? cpuNow_ : gpuNow_)->setText(parts.isEmpty() ? tr("No reading yet") : parts.join(QStringLiteral(" · ")));
    }
}

// ── All tabs ───────────────────────────────────────────────────────────────

void SceneOptionsDialog::put(const QString &key, const QJsonValue &value) {
    if (value.isNull() || value.isUndefined() || (value.isString() && value.toString().isEmpty())) draft_.studio.remove(key);
    else draft_.studio.insert(key, value);
    check();
}

void SceneOptionsDialog::check() {
    bool wrong[TabCount] = {};
    showResult();
    const auto resolved = scenes::resolve(draft_);
    wrong[Layers] = !resolved;

    const auto mode = draft_.studio.value("mode").toString();
    if (!mode.isEmpty() && !modeFormat().match(mode).hasMatch()) {
        wrong[Devices] = true;
        say(modeNote_, tr("Use WIDTHxHEIGHT@HZ, for example 1920x1080@60."), true);
    } else if (!mode.isEmpty() && draft_.refresh > 0)
        say(modeNote_, tr("Used instead of the refresh rate on the Scenes page (%1 Hz).").arg(hertz(draft_.refresh)));
    else say(modeNote_, {});
    if (const auto scale = draft_.studio.value("scale"); !scale.isUndefined() && scale.toDouble() < 0.5) wrong[Devices] = true;

    for (auto it = commandNotes_.cbegin(); it != commandNotes_.cend(); ++it) say(it.value(), commandNote(draft_.studio.value(it.key()).toString()));

    // Temperature control steps down these two only (SceneEngine's policy).
    const auto profile = resolved ? resolved->platformProfile : draft_.platformProfile;
    if (profile == QLatin1String("performance") || profile == QLatin1String("balanced-performance"))
        works_->setText(tr("Works with this scene (%1).").arg(HomeTab::profileLabel(profile)));
    else {
        QString text = profile.isEmpty() ? tr("Has no effect: this scene sets no power profile.") : tr("Has no effect: this scene uses %1.").arg(HomeTab::profileLabel(profile));
        text += QLatin1Char(' ') + tr("Only %1 and %2 are stepped down.").arg(HomeTab::profileLabel(QStringLiteral("performance")),
                                                                          HomeTab::profileLabel(QStringLiteral("balanced-performance")));
        if (profile == QLatin1String("custom")) text += QLatin1Char(' ') + tr("In Custom, set the CPU and GPU temperature in the firmware limits instead.");
        works_->setText(text);
    }

    for (int i = 0; i < TabCount; ++i) {
        const bool set = std::any_of(KEYS[i].cbegin(), KEYS[i].cend(), [this](const QString &key) { return draft_.studio.contains(key); });
        tabs_->setTabIcon(i, wrong[i] || set ? dot(wrong[i] ? theme::DANGER : theme::INFO) : QIcon());  // no empty place beside the name
        tabs_->setTabToolTip(i, wrong[i] ? tr("Something here has to be corrected") : set ? tr("Has settings") : QString());
    }
    ok_->setEnabled(!locked_ && std::none_of(std::begin(wrong), std::end(wrong), [](bool w) { return w; }));
}

void SceneOptionsDialog::accept() {
    if (ok_->isEnabled() && store_(draft_.studio, this)) QDialog::accept();
}
