#include "unlock.h"
#include "glyphs.h"
#include "amdgputab.h"
#include "reactivelighting.h"
#include "platformprofile.h"
#include <QFormLayout>
#include <QColorDialog>
#include <QPainter>
#include <QRegularExpression>
#include <QDoubleSpinBox>
#include "presetstorage.h"
#include "scenestab.h"
#include "sceneicons.h"
#include "scenepolicy.h"
#include "sceneoptionsdialog.h"
#include "scenerulesdialog.h"
#include "consolelog.h"
#include "diagsources.h"
#include "profilediff.h"
#include "privileged.h"
#include "lighting.h"
#include "mangohud.h"
#include "bundle.h"
#include "fwattrtab.h"
#include "hometab.h"
#include "inteltab.h"
#include "mainwindow.h"
#include "nvidiatab.h"
#include "optimizetab.h"
#include "ryzentab.h"
#include "ryzenadvanced.h"
#include "shortcuts.h"
#include "theme.h"
#include "experimentalui.h"
#include "pageparts.h"
#include "sceneflow.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QCheckBox>
#include <QColor>
#include <QFile>
#include <QFileInfo>
#include <optional>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QStandardItemModel>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <tuple>
#include <utility>
#include <QCoreApplication>
#include <QDate>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPlainTextEdit>
#include <QDateTime>
#include <QTreeWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QDir>
#include <QFileDialog>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHash>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QSet>
#include <QListWidget>
#include <QMenu>
#include <QToolButton>
#include <QStyleOptionButton>
#include <QToolTip>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QWidgetAction>
#include <QMessageBox>
#include <QPushButton>
#include <QShowEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QSpinBox>
#include <QTimer>
#include <QThreadPool>
#include <QFutureWatcher>
#include <QCryptographicHash>
#include <QScrollBar>
#include <sys/stat.h>
#include <cerrno>
#include <QPromise>
#include <QPointer>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QSplitter>
#include <functional>

using scenes::Choice;
using scenes::Scene;

// Combo item data: "u" unchanged, "r" reset, "p:<name>" profile.
static QString encode(const Choice &c) {
    return c.kind == Choice::Reset ? QStringLiteral("r") : c.kind == Choice::Profile ? "p:" + c.name : QStringLiteral("u");
}
static Choice decode(const QString &d) {
    if (d == QLatin1String("r")) return {Choice::Reset, {}};
    if (d.startsWith(QLatin1String("p:"))) return {Choice::Profile, d.mid(2)};
    return {};
}

/// Fills a component combo, keeping `keep` selectable even when its profile
/// has since been deleted — shown as missing instead of silently dropped.
static void fillChoice(QComboBox *c, const QStringList &names, const QString &resetLabel, const Choice &keep,
                       const std::function<QString(const QString &)> &display = {}) {
    c->clear();
    c->addItem(QCoreApplication::translate("ScenesTab", "Unchanged"), QStringLiteral("u"));
    if (!resetLabel.isEmpty()) c->addItem(resetLabel, QStringLiteral("r"));
    for (const QString &n : names) {
        c->addItem(display ? display(n) : presetstorage::label(n), "p:" + n);
        if (!display) c->setItemData(c->count() - 1, QCoreApplication::translate("ScenesTab", "✓ Saved profile"), Qt::ToolTipRole);
    }
    if (keep.kind == Choice::Profile && !names.contains(keep.name)) c->addItem(QCoreApplication::translate("ScenesTab", "%1 (missing)").arg(keep.name), "p:" + keep.name);
    c->setCurrentIndex(std::max(0, c->findData(encode(keep))));
}

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setProperty("role", "muted");
    return l;
}

namespace {
// A button whose text is cut with "…" where the page is narrow, instead of making the page wider.
class SummaryButton final : public QPushButton {
protected:
    void initStyleOption(QStyleOptionButton *o) const override {
        QPushButton::initStyleOption(o);
        o->text = o->fontMetrics.elidedText(o->text, Qt::ElideRight, width() - 36);  // padding and the menu arrow
    }
};
}

static QString shortened(const QString &detail) { return detail.size() > 160 ? detail.left(160) + QStringLiteral("…") : detail; }

SceneTabState::SceneTabState(SceneEngine *engine) : QObject(engine), engine_(engine) {
    connect(engine_, &SceneEngine::transactionState, this, [this](const QString &id, const QString &scene, const QString &step, const QString &state, const QString &detail) {
        history_.append(StepEvent{QDateTime::currentDateTime().toString(Qt::ISODate), id, scene, step, state,
                                  detail.size() > 16384 ? detail.left(16384) + QStringLiteral("\n…") : detail});
        if (history_.size() > 200) history_.removeFirst();
        // Only the last apply: lastComponents() hold its steps, not those of an older transaction.
        if ((step == QStringLiteral("GPU curve") || step == QStringLiteral("Reactive")) && !engine_->busy()
            && id == engine_->lastTransaction()) updateLastApply(scene);
    });
    connect(engine_, &SceneEngine::started, this, [this](const QString &name) {
        applying_ = true;
        status_ = ScenesTab::tr("Applying '%1'…").arg(name);
        statusColor_ = nullptr;
    });
    connect(engine_, &SceneEngine::finished, this, [this](const QString &name, bool ok, const QStringList &log) {
        if (name.isEmpty()) {
            status_ = log.join(' ');
            statusColor_ = theme::FG_DIM;
            return;
        }
        applying_ = false;
        const QString outcome = engine_->lastOutcome();
        if (ok && scenes::activeScene() == name && (outcome == "partial" || outcome == "returned_unverified" || outcome == "deferred_pending")) {
            status_ = outcome == "partial" ? ScenesTab::tr("%1 — active; exceptions in Execution Log.").arg(name)
                : ScenesTab::tr("%1 — active; see Execution Log for verification and pending steps.").arg(name);
            statusColor_ = theme::OK;
        } else {
            status_ = ScenesTab::tr("%1 — %2. See Execution Log.").arg(name, scenes::outcomeLabel(outcome));
            statusColor_ = theme::WARN;
        }
        if (outcome == QLatin1String("rejected")) {
            // Nothing ran: the components on record belong to the previous apply.
            steps_.clear();
            rejected_ = log.join(QLatin1Char('\n'));
            stepsHead_ = QStringLiteral("<b>%1</b> · %2").arg(name.toHtmlEscaped(), QTime::currentTime().toString(QStringLiteral("HH:mm")));
            lastApply_ = ScenesTab::tr("<b>Last apply:</b> %1 · rejected: %2").arg(name.toHtmlEscaped(), log.join(QLatin1Char(' ')).toHtmlEscaped());
        } else updateLastApply(name);
    });
    connect(engine_, &SceneEngine::activeSceneChanged, this, [this](const QString &name, bool game) {
        status_ = name.isEmpty() ? ScenesTab::tr("No active scene is recorded.")
            : game ? ScenesTab::tr("Game scene '%1' is now active.").arg(name)
                   : ScenesTab::tr("Scene '%1' is now active.").arg(name);
        statusColor_ = theme::FG_DIM;
        lastApply_ = name.isEmpty() ? QString() : ScenesTab::tr("<b>Last apply:</b> %1<br>Trigger: %2 (centurion-gamemode; per-component results are in its own log)")
            .arg(name.toHtmlEscaped(), game ? ScenesTab::tr("game start/exit") : ScenesTab::tr("external"));
        steps_.clear();
        rejected_.clear();
    });
}

namespace {
/// A small window at a key: a title and rows that scroll. A click beside it or Esc closes it.
class DetailPopup final : public QFrame {
public:
    DetailPopup(QWidget *parent, const QString &title, const QString &html) : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint) {
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_TranslucentBackground);  // round corners: the card inside is what one sees
        auto *all = new QVBoxLayout(this);
        all->setContentsMargins(0, 0, 0, 0);
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("trayCard"));
        all->addWidget(card);
        auto *v = new QVBoxLayout(card);
        v->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_L);
        v->setSpacing(theme::GAP_S);
        auto *head = new QLabel(title);
        head->setProperty("role", "cardTitle");
        head->setAlignment(Qt::AlignCenter);
        v->addWidget(head);
        auto *text = new QLabel(html);
        text->setObjectName(QStringLiteral("applyDetails"));
        text->setTextFormat(Qt::RichText);
        text->setWordWrap(true);
        text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        text->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        auto *scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidget(text);
        scroll->viewport()->setAutoFillBackground(false);
        text->setAutoFillBackground(false);
        v->addWidget(scroll, 1);
        ensurePolished();
        text->ensurePolished();
        head->ensurePolished();
        const int room = WIDE - 2 * theme::GAP_L - 2, bar = 14;
        const int high = text->heightForWidth(room - bar);
        scroll->setFixedHeight(std::min(high, 340));
        setFixedWidth(WIDE);
        adjustSize();
    }
    /// Centred on `key`: below it, or above it where there is no room below.
    void open(const QWidget *key) {
        const QRect at(key->mapToGlobal(QPoint(0, 0)), key->size()), area = key->screen()->availableGeometry();
        QPoint p(at.center().x() - width() / 2, at.bottom() + theme::GAP_S);
        if (p.y() + height() > area.bottom()) p.setY(at.top() - theme::GAP_S - height());
        p.setX(std::clamp(p.x(), area.left(), std::max(area.left(), area.right() - width())));
        p.setY(std::max(p.y(), area.top()));
        move(p);
        show();
    }
private:
    static constexpr int WIDE = 460;
};

using namespace sceneflow;
constexpr int TILE = 54, TILE_TOP = 7, TILE_GAP = 4;

/// A scene as its picture with the name below, in up to two lines.
class SceneTile final : public QStyledItemDelegate {
public:
    explicit SceneTile(QListView *list) : QStyledItemDelegate(list), list_(list) {}
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return list_->gridSize(); }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem o = option;
        initStyleOption(&o, index);  // the item's font and colour
        const QRect cell = option.rect.adjusted(2, 2, -2, -2);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const bool selected = o.state & QStyle::State_Selected;
        if (selected || o.state & QStyle::State_MouseOver) {
            p->setPen(selected ? QPen(QColor(QLatin1String(theme::BORDER))) : QPen(Qt::NoPen));
            p->setBrush(QColor(QLatin1String(selected ? theme::BG3 : theme::BG2)));
            p->drawRoundedRect(QRectF(cell).adjusted(.5, .5, -.5, -.5), 7, 7);
        }
        const QImage tile = sceneicons::scene(index.data(IconRole).toString(), index.data(AccentRole).toString(),
                                              qRound(TILE * p->device()->devicePixelRatioF()), index.data(BadgeRole).toInt());
        p->drawImage(QRect(cell.center().x() - TILE / 2, cell.top() + TILE_TOP, TILE, TILE), tile);
        p->setFont(o.font);
        p->setPen(o.palette.color(QPalette::Text));
        const QString name = index.data(Qt::DisplayRole).toString();
        QTextLayout layout(name, o.font);
        QTextOption wrap;
        wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(wrap);
        layout.beginLayout();
        QTextLine line = layout.createLine();
        line.setLineWidth(cell.width() - 6);
        const int first = line.textLength();
        layout.endLayout();
        const QFontMetrics metrics(o.font);
        QRect row(cell.left() + 3, cell.top() + TILE_TOP + TILE + TILE_GAP, cell.width() - 6, metrics.height());
        p->drawText(row, Qt::AlignCenter, name.left(first).trimmed());
        if (first < name.size())
            p->drawText(row.translated(0, metrics.height()), Qt::AlignCenter,
                        metrics.elidedText(name.mid(first).trimmed(), Qt::ElideRight, row.width()));
        p->restore();
    }
private:
    const QListView *const list_;
};

/// Equal cells over the whole width. List mode that wraps, not icon mode: a drag changes the order.
class SceneGrid final : public QListWidget {
public:
    SceneGrid() {
        setFlow(QListView::LeftToRight);
        setWrapping(true);
        setResizeMode(QListView::Adjust);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setMouseTracking(true);
        setItemDelegate(new SceneTile(this));
    }
protected:
    void doItemsLayout() override {
        fit();
        QListWidget::doItemsLayout();
    }
    void resizeEvent(QResizeEvent *event) override {
        fit();
        QListWidget::resizeEvent(event);
    }
    void changeEvent(QEvent *event) override {
        QListWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) fit();
    }
private:
    void fit() {
        const QRect area = contentsRect();
        const int columns = std::clamp(area.width() / 84, 2, 4), height = TILE_TOP + TILE + TILE_GAP + 2 * fontMetrics().height() + 9;
        int shown = 0;
        for (int i = 0; i < count(); ++i) shown += !isRowHidden(i);
        // "As needed" keeps the bar's width free on the right even without a bar.
        const auto bar = (shown + columns - 1) / columns * height > area.height() ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff;
        if (bar != verticalScrollBarPolicy()) setVerticalScrollBarPolicy(bar);
        // Qt wraps a row that would fill the width to the last pixel.
        if (const QSize cell((viewport()->width() - 1) / columns, height); cell != gridSize()) setGridSize(cell);
    }
};

/// Rows whose height EvenFields sets: a text that wraps in one of them does not size the page by its width.
class FieldRows final : public QWidget {
public:
    bool hasHeightForWidth() const override { return false; }
};

/// Experimental: the two field panels beside Last Apply share one width of labels and keys and one height of rows.
/// The rows grow with the panels, up to ROW.
class EvenFields final : public QObject {
public:
    struct Side { QGroupBox *box; QGridLayout *grid; };
    /// `first` and `last` are the keys at the end of a row, `both` stands where a row has one key in place of the two.
    EvenFields(QObject *parent, Side left, Side right, QList<QWidget *> first, QList<QWidget *> last, QList<QWidget *> both)
        : QObject(parent), sides_{left, right}, first_(std::move(first)), last_(std::move(last)), both_(std::move(both)) {
        for (const Side &s : sides_) {
            s.box->installEventFilter(this);
            s.grid->parentWidget()->installEventFilter(this);
        }
    }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) align();
        return false;
    }
private:
    static constexpr int ROW = 46;
    static int widest(const QList<QWidget *> &keys) {
        int w = 0;
        for (const QWidget *key : keys) w = std::max(w, key->sizeHint().width());
        return w;
    }
    void align() {
        const int gap = sides_[0].grid->horizontalSpacing(), last = widest(last_);
        const int first = std::max(widest(first_), widest(both_) - gap - last);
        for (QWidget *key : first_) key->setFixedWidth(first);
        for (QWidget *key : last_) key->setFixedWidth(last);
        for (QWidget *key : both_) key->setFixedWidth(first + gap + last);
        int label = 0, most = 1, field = 0, room = QWIDGETSIZE_MAX;
        QMap<int, int> need[2];  // the rows in use, with the height of a text that wraps
        for (int i = 0; i < 2; ++i) {
            const auto [box, grid] = sides_[i];
            for (int n = 0; n < grid->count(); ++n) {
                const auto *item = grid->itemAt(n);
                if (item->isEmpty()) continue;
                int row, column, rows, columns;
                grid->getItemPosition(n, &row, &column, &rows, &columns);
                if (column == 0) label = std::max(label, item->sizeHint().width());
                int &high = need[i][row];
                if (item->hasHeightForWidth()) high = std::max(high, item->heightForWidth(item->geometry().width()));
                else field = std::max(field, item->sizeHint().height());
            }
            most = std::max(most, int(need[i].size()));
            const QMargins m = box->layout()->contentsMargins();
            room = std::min(room, box->contentsRect().height() - m.top() - m.bottom() - theme::GAP_XS);
        }
        for (int i = 0; i < 2; ++i) {
            QGridLayout *grid = sides_[i].grid;
            const int space = grid->verticalSpacing(), even = std::max(field, std::min(ROW, (room + space) / most) - space);
            int least = -space;
            // Only a new value: Qt answers even the same one with another LayoutRequest, which brings us back here without end.
            if (grid->columnMinimumWidth(0) != label) grid->setColumnMinimumWidth(0, label);
            for (int row = 0; row < grid->rowCount(); ++row) {
                const bool on = need[i].contains(row);
                if (const int high = on ? std::max(even, need[i][row]) : 0; grid->rowMinimumHeight(row) != high) grid->setRowMinimumHeight(row, high);
                if (on) least += std::max(field, need[i][row]) + space;
            }
            grid->parentWidget()->setMinimumHeight(least);  // less than the rows have now: the panels can shrink again
        }
    }
    const Side sides_[2];
    const QList<QWidget *> first_, last_, both_;
};
}  // namespace

/// The last apply: a ring with the share of steps that went through, how each kind ended, the names of the steps that
/// are fine and, at the bottom edge, the key to the exceptions with their reasons.
class ScenesTab::ApplyCard final : public QGroupBox {
public:
    ApplyCard(QLabel *plain, QLabel *none) : QGroupBox(ScenesTab::tr("Last Apply")), plain_(plain), none_(none) {
        glyphs::title(this, "check");
        setProperty("tint", "gpu");
        auto *v = new QVBoxLayout(this);
        v->setSpacing(theme::GAP_S);
        ring_ = new dials::Ring(theme::OK, 100);
        head_ = text();
        head_->setAlignment(Qt::AlignCenter);
        counts_ = text();
        trouble_ = new QPushButton;
        trouble_->setObjectName(QStringLiteral("applyExceptions"));
        trouble_->hide();
        QObject::connect(trouble_, &QPushButton::clicked, trouble_, [this] {
            (new DetailPopup(trouble_, ScenesTab::tr("Rejected or unconfirmed options"), details_))->open(trouble_);
        });
        fine_ = text();
        fine_->setAlignment(Qt::AlignCenter);
        for (QLabel *l : {none_, plain_}) l->setAlignment(Qt::AlignCenter);
        v->addWidget(ring_, 0, Qt::AlignHCenter);
        for (QLabel *l : {head_, none_, plain_, counts_, fine_}) v->addWidget(l);
        v->addStretch(1);
        v->addWidget(trouble_, 0, Qt::AlignHCenter);
    }
    void show(const SceneTabState &state) {
        using namespace sceneapplysummary;
        const bool steps = !state.steps_.isEmpty(), refused = !steps && !state.rejected_.isEmpty();
        head_->setVisible(steps || refused);
        counts_->setVisible(steps);
        plain_->setVisible(!steps && !refused && !state.lastApply_.isEmpty());
        none_->setVisible(!steps && state.lastApply_.isEmpty());
        if (!steps) {
            ring_->setValue(std::nullopt, QString());
            fine_->hide();
            trouble_->setVisible(refused);
            if (!refused) return;
            // Nothing ran at all: the ring stays empty and the reason waits behind the key.
            head_->setText(state.stepsHead_);
            ring_->setInk(theme::DANGER);
            ring_->setValue(0, scenes::outcomeLabel(QStringLiteral("rejected")));
            details_ = state.rejected_.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
            trouble_->setText(ScenesTab::tr("Why it was rejected…"));
            trouble_->setToolTip(ScenesTab::tr("Click for the reasons"));
            return;
        }
        QList<std::pair<QString, int>> kinds;
        QHash<QString, Bucket> of;
        QStringList trouble, troubled, names, details;
        int through = 0;
        for (const auto &s : state.steps_) {
            const Bucket b = bucket(s.state.toStdString());
            of.insert(s.outcome, b);
            const auto kind = std::find_if(kinds.begin(), kinds.end(), [&](const auto &k) { return k.first == s.outcome; });
            if (kind == kinds.end()) kinds.append({s.outcome, 1});
            else ++kind->second;
            through += b == Bucket::Applied;
            if (b != Bucket::Applied || s.state == QLatin1String("partly_verified"))
                troubled << s.name, trouble << QStringLiteral("<p style='margin:0 0 10px 0'><span style='color:%1'>%2</span> <b>%3</b> <span style='color:%4'>%5</span>%6</p>")
                                .arg(QLatin1String(ink(b)), mark(b), s.name.toHtmlEscaped(), QLatin1String(theme::MUTED), s.outcome.toHtmlEscaped(),
                                     s.detail.isEmpty() ? QString() : QStringLiteral("<br>") + s.detail.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
            else names << s.name;
            if (!s.detail.isEmpty()) details << s.name + QStringLiteral(": ") + shortened(s.detail);
        }
        const int all = int(state.steps_.size());
        ring_->setInk(through == all ? theme::OK : theme::WARN);
        ring_->setValue(double(through) / all, QStringLiteral("%1 / %2").arg(through).arg(all));
        head_->setText(state.stepsHead_);
        QString rows;
        for (const auto &[outcome, n] : std::as_const(kinds))
            rows += QStringLiteral("<tr><td style='color:%1; padding-right:8px'>%2</td><td align='right' style='padding-right:8px'><b>%3</b></td><td>%4</td></tr>")
                        .arg(QLatin1String(ink(of.value(outcome))), mark(of.value(outcome))).arg(n).arg(outcome.toHtmlEscaped());
        counts_->setText(QStringLiteral("<table align='center' cellspacing='0' cellpadding='2'>") + rows + QStringLiteral("</table>"));
        details_ = trouble.join(QString());
        trouble_->setText(ScenesTab::tr("Rejected or unconfirmed: %1…").arg(trouble.size()));
        trouble_->setToolTip(troubled.join(QStringLiteral(" · ")) + QLatin1Char('\n') + ScenesTab::tr("Click for the reasons"));
        trouble_->setVisible(!trouble.isEmpty());
        QString list;
        for (int i = 0; i < names.size(); ++i) {
            if (i % 3 == 0) list += i ? QStringLiteral("</tr><tr>") : QStringLiteral("<tr>");
            // A last row that is not full stays even: one name in the middle, two at the sides.
            if (names.size() > 3 && names.size() % 3 && i == names.size() - 1) list += QStringLiteral("<td></td>");
            list += QStringLiteral("<td style='padding:3px 12px'><span style='color:%1'>✓</span> %2</td>").arg(QLatin1String(theme::OK), names[i].toHtmlEscaped());
        }
        fine_->setText(QStringLiteral("<table align='center' cellspacing='0' cellpadding='0'>") + list + QStringLiteral("</tr></table>"));
        fine_->setVisible(!names.isEmpty());
        fine_->setToolTip(details.join(QLatin1Char('\n')));
    }
    /// As high as the texts are at this width; their own hints assume a narrower one and made a low window scroll.
    QSize minimumSizeHint() const override {
        return {QGroupBox::minimumSizeHint().width(), layout()->minimumHeightForWidth(width())};
    }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QGroupBox::resizeEvent(event);
        if (event->size().width() != event->oldSize().width()) updateGeometry();
    }
private:
    static QLabel *text() {
        auto *l = new QLabel;
        l->setWordWrap(true);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return l;
    }
    static const char *ink(sceneapplysummary::Bucket b) {
        return b == sceneapplysummary::Bucket::Applied ? theme::OK : b == sceneapplysummary::Bucket::Failed ? theme::DANGER : theme::WARN;
    }
    static QString mark(sceneapplysummary::Bucket b) {
        using sceneapplysummary::Bucket;
        return b == Bucket::Applied ? QStringLiteral("✓") : b == Bucket::Failed ? QStringLiteral("✗") : b == Bucket::Deferred ? QStringLiteral("⏳") : QStringLiteral("–");
    }
    dials::Ring *ring_;
    QLabel *head_, *counts_, *fine_, *plain_, *none_;
    QPushButton *trouble_;  // opens details_
    QString details_;
};

ScenesTab::ScenesTab(MainWindow *win, SceneTabState *state) : win_(win), eng_(win->scenes()), state_(state) {
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(10);

    // Experimental: the scenes as cards around the selected one, under them what it sets and what its last apply did.
    const bool studio = theme::experimentalEnabled();
    auto *leftHost = studio ? nullptr : new QWidget;
    QVBoxLayout *left = nullptr, *ll = nullptr;
    if (!studio) {
        left = new QVBoxLayout(leftHost);
        root->addWidget(leftHost);
        left->setSpacing(6);
        // ── left: scene list ──
        auto *listBox = new QGroupBox(tr("Scenes"));
        glyphs::title(listBox, "list");
        left->addWidget(listBox, 1);
        ll = new QVBoxLayout(listBox);
    }
    sceneSearch_ = new QLineEdit;
    sceneSearch_->setPlaceholderText(tr("Search scenes…"));
    sceneSearch_->setClearButtonEnabled(true);
    if (ll) ll->addWidget(sceneSearch_);
    auto *flow = studio ? new SceneFlow : nullptr;
    if (studio) list_ = flow;
    else list_ = new SceneGrid;
    list_->setDragDropMode(QAbstractItemView::InternalMove);
    list_->setDefaultDropAction(Qt::MoveAction);
    connect(list_->model(), &QAbstractItemModel::rowsMoved, this, [this] {
        if (filling_) return;
        QStringList order;
        for (int i=0; i<list_->count(); ++i) order << list_->item(i)->data(Qt::UserRole).toString();
        QSettings(scenes::dir()+"/.cards.ini",QSettings::IniFormat).setValue("order",order);
    });
    connect(sceneSearch_, &QLineEdit::textChanged, this, &ScenesTab::filterList);
    list_->setFrameShape(QFrame::NoFrame);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);  // long names elide instead
    list_->setStyleSheet(QStringLiteral("QListWidget { background: transparent; border: none; padding: 0; outline: none; }"));
    theme::bindPresentation(list_, [list=list_] {
        const QSignalBlocker blocker(list);
        for (int i=0; i<list->count(); ++i) {
            auto *item=list->item(i);
            const int role=item->data(ColorRole).toInt();
            if (role) item->setForeground(QColor(QLatin1String(role==1 ? theme::OK : role==2 ? theme::FG : theme::FG_DIM)));
        }
    });
    if (ll) ll->addWidget(list_, 1);
    auto *diagnose = new QPushButton(tr("Health && conflicts…"));
    if (ll) ll->addWidget(diagnose);
    connect(diagnose,&QPushButton::clicked,this,&ScenesTab::healthReport);
    auto *stackRow = studio ? nullptr : new QHBoxLayout;
    auto *push = new QPushButton(tr("Push"));
    auto *pop = new QPushButton(tr("Return"));
    push->setToolTip(tr("Apply the selected saved scene temporarily"));
    pop->setToolTip(tr("Apply the previous scene from this session"));
    if (ll) { stackRow->addWidget(push); stackRow->addWidget(pop); ll->addLayout(stackRow); }
    connect(push,&QPushButton::clicked,this,[this] {
        if (loaded_.name.isEmpty() || (hasUnappliedChanges() ? !saveCurrent() : !matchesDisk())) return;
        eng_->pushScene(loaded_.name);
    });
    connect(pop,&QPushButton::clicked,eng_,&SceneEngine::popScene);
    auto *add = new QPushButton(tr("New scene…"));
    if (ll) ll->addWidget(add);
    auto *io = studio ? nullptr : new QHBoxLayout;
    if (io) io->setSpacing(4);
    auto *exp = new QPushButton(tr("Export…"));
    auto *imp = new QPushButton(tr("Import…"));
    exp->setToolTip(tr("Save scenes, Optimizations presets, game-launch settings and every CPU / GPU curve profile to one file"));
    imp->setToolTip(tr("Load a file made with Export… (backup, reinstall, another machine of the same model)"));
    if (io) {
        for (QPushButton *b : {exp, imp}) { b->setObjectName("btnMini"); io->addWidget(b); }
        ll->addLayout(io);
    }
    connect(exp, &QPushButton::clicked, this, [this] {
        const QString def = QDir::homePath() + "/centurion-" + QDate::currentDate().toString(Qt::ISODate) + ".centurion.json";
        const QString path = QFileDialog::getSaveFileName(this, tr("Export settings"), def, tr("Centurion bundle (*.centurion.json *.json)"));
        if (path.isEmpty()) return;
        QString err;
        const QString r = bundle::exportTo(path, &err);
        setStatus(r.isEmpty() ? tr("Export failed: %1").arg(err) : r + "  →  " + path, r.isEmpty() ? theme::DANGER : theme::OK);
    });
    auto &lock = unlock::Manager::instance();
    imp->setEnabled(lock.unlocked());
    connect(&lock, &unlock::Manager::changed, imp, &QPushButton::setEnabled);
    connect(imp, &QPushButton::clicked, this, [this] {
        const auto session = unlock::Manager::instance().writeSession();
        if (!session) return;
        const QString path = QFileDialog::getOpenFileName(this, tr("Import settings"), QDir::homePath(), tr("Centurion bundle (*.centurion.json *.json)"));
        if (path.isEmpty()) return;
        if (!unlock::Manager::instance().canWrite(session)) return;
        importSettings(path);
    });
    dup_ = new QPushButton(tr("Copy…"));
    dup_->setToolTip(tr("Duplicate this scene under a new name"));
    del_ = new QPushButton(tr("Delete"));
    del_->setObjectName("btnDanger");
    if (leftHost) leftHost->setFixedWidth(190);

    // ── right: editor + automatic switching ──
    auto *right = new QVBoxLayout;
    right->setSpacing(6);
    QGridLayout *g = nullptr, *surroundings = nullptr;
    QGroupBox *performancePanel = nullptr, *lightPanel = nullptr;
    if (studio) {
        const auto panel = [](const QString &title, const char *glyph, const char *tint, QGridLayout *&fields) {
            auto *box = new QGroupBox(title);
            glyphs::title(box, glyph);
            box->setProperty("tint", tint);
            auto *v = new QVBoxLayout(box);
            v->setSizeConstraint(QLayout::SetNoConstraint);
            auto *rows = new FieldRows;
            fields = new QGridLayout(rows);
            fields->setContentsMargins(0, 0, 0, 0);
            v->addSpacing(theme::GAP_XS);
            v->addWidget(rows);
            v->addStretch(1);
            return box;
        };
        performancePanel = panel(tr("Performance"), "power", "accent", g);
        lightPanel = panel(tr("Light, display and shortcut"), "display", "purple", surroundings);
        editor_ = new QWidget;
    } else {
        root->addLayout(right, 1);
        editorBox_ = new QGroupBox(tr("Scene"));
        editor_ = editorBox_;
        g = new QGridLayout(editorBox_);
        right->addWidget(editor_);
    }
    for (QGridLayout *grid : {g, surroundings}) {
        if (!grid) continue;
        grid->setHorizontalSpacing(10);
        grid->setVerticalSpacing(studio ? theme::GAP_S : 6);
        grid->setColumnStretch(1, 1);
    }
    int row = 0;
    auto addRow = [&](const QString &label, QWidget *w, const QString &tip) {
        auto *l = muted(label);
        l->setToolTip(tip);
        if (label != tr("Advanced")) w->setProperty("sceneField",true);
        w->setToolTip(tip);
        g->addWidget(l, row, 0);
        g->addWidget(w, row++, 1, 1, 3);
    };
    profile_ = new QComboBox;
    addRow(tr("Power profile"), profile_, tr("Platform profile set first. Firmware limits below only take effect in Custom."));

    // One line whatever the scene holds, so the panels keep their size from scene to scene; the values open below it.
    fwSummary_ = new SummaryButton;
    fwSummary_->setObjectName("btnMini");
    fwSummary_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);  // its text must not widen the column
    fwSummary_->setMinimumWidth(110);
    fwLabel_ = new QLabel;
    // A rich-text table: no word wrap (QLabel under-measures a wrapped table and cut its last row off).
    fwLabel_->setWordWrap(false);
    fwLabel_->setTextFormat(Qt::RichText);
    fwLabel_->setMargin(theme::GAP_M);
    auto *fwMenu = new QMenu(fwSummary_);
    auto *fwValues = new QWidgetAction(fwMenu);
    fwValues->setDefaultWidget(fwLabel_);
    fwMenu->addAction(fwValues);
    fwSummary_->setMenu(fwMenu);
    fwCapture_ = new QPushButton(tr("Capture current"));
    fwCapture_->setObjectName("btnMini");
    fwCapture_->setToolTip(tr("Store the firmware attributes as they are right now (set them in Firmware Attributes first)."));
    fwClear_ = new QPushButton(tr("Clear"));
    fwClear_->setObjectName("btnMini");
    g->addWidget(muted(tr("Firmware limits")), row, 0);
    g->addWidget(fwSummary_, row, 1);
    g->addWidget(fwCapture_, row, 2);
    g->addWidget(fwClear_, row++, 3);
    fan_ = new QComboBox;
    fan_->addItem(tr("Unchanged"), -1);
    fan_->addItem(tr("Auto (EC fan curve)"), 0);
    fan_->addItem(tr("Turbo (EC full speed)"), 1);
    fanTableLabel_ = new QLabel;
    fanTableLabel_->setWordWrap(true);
    fanClear_ = new QPushButton(tr("Clear"));
    fanClear_->setObjectName("btnMini");
    fanTableLabel_->setToolTip(tr("Custom-mode EC fan curve (10 temperature steps, level 1-10). Stored by Capture current above; "
                               "applied only while the scene uses the Custom power profile."));
    g->addWidget(muted(tr("Fan curve")), row, 0);
    g->addWidget(fanTableLabel_, row, 1, 1, 2);
    g->addWidget(fanClear_, row++, 3);
    addRow(tr("Fan boost"), fan_, tr("EC Full Speed flag (the Turbo fan switch). Applied before the power profile and checked again after it; Capture current reads it too."));

    if (win_->ryzen() || win_->intel()) {
        cpu_ = new QComboBox;
        addRow(win_->ryzen() ? tr("CPU curve (Ryzen)") : tr("CPU undervolt (Intel)"), cpu_,
               tr("A profile saved in the CPU tab. Reset sets every offset back to 0."));
        if (win_->ryzen()) {
            // An info mark beside the row's name: it keeps its place while hidden, so nothing moves.
            auto *note = new QToolButton;
            note->setObjectName("infoMark");
            note->setText(QStringLiteral("i"));
            note->setAccessibleName(tr("CPU curve in Custom mode"));
            const QString hint = QStringLiteral("<qt>%1</qt>").arg(RyzenAdvanced::customHint().toHtmlEscaped());  // rich text wraps
            note->setToolTip(hint);
            QSizePolicy keep = note->sizePolicy();
            keep.setRetainSizeWhenHidden(true);
            note->setSizePolicy(keep);
            connect(note, &QToolButton::clicked, note, [note, hint] {
                QToolTip::showText(note->mapToGlobal(QPoint(0, note->height())), hint, note);
            });
            auto *name = g->itemAtPosition(row - 1, 0)->widget();
            auto *cell = new QWidget;
            auto *cl = new QHBoxLayout(cell);
            cl->setContentsMargins(0, 0, 0, 0);
            cl->setSpacing(4);
            g->replaceWidget(name, cell);
            cl->addWidget(name, 1);
            cl->addWidget(note);
            const auto update = [this,note] {
                const auto selected = profile_->currentData().toString();
                note->setVisible(decode(cpu_->currentData().toString()).kind == scenes::Choice::Profile
                    && (selected.isEmpty() ? pp::Watcher::instance().current().value_or(QString()) : selected) == "custom");
            };
            connect(cpu_,&QComboBox::currentIndexChanged,this,update);
            connect(profile_,&QComboBox::currentIndexChanged,this,update);
            connect(&pp::Watcher::instance(),&pp::Watcher::changed,this,update);
            update();
        }
    }
    // Always laid out, shown only while there is an NVIDIA tab: the dGPU can
    // come back after start-up ("Bring NVIDIA back"), and the row with it.
    gpu_ = new QComboBox(this);
    addRow(tr("GPU curve (NVIDIA)"), gpu_, tr("A profile saved in the NVIDIA tab. Reset clears the curve offsets."));
    gpuLabel_ = qobject_cast<QLabel *>(g->itemAtPosition(row - 1, 0)->widget());
    const auto showGpuRow = [this] {
        const bool on = win_->nvidia() != nullptr;
        gpu_->setVisible(on);
        if (gpuLabel_) gpuLabel_->setVisible(on);
    };
    showGpuRow();
    connect(win_, &MainWindow::nvidiaTabAdded, this, [this, showGpuRow] {
        showGpuRow();
        fillOptions();
        // The GPU profiles exist now: the editor's choice stops showing as "(missing)", and stays selected.
        filling_ = true;
        fillChoice(gpu_, win_->nvidia()->profileNames(), tr("Reset curve"), decode(gpu_->currentData().toString()));
        filling_ = false;
    });
    tuning_ = new QComboBox;
    addRow(tr("Optimizations"), tuning_,
           tr("An Optimizations preset. Switching presets restores every knob the new one does not set, "
           "so nothing from the previous scene lingers. A running game's tuning is never touched."));
    auto *performance = g;
    if (surroundings) { g = surroundings; row = 0; }
    if (win_->lighting()) {
        lightProfile_ = new QComboBox;
        lightProfile_->addItem(tr("Unchanged"), -1);
        for (int p = lighting::MIN_PROFILE; p <= lighting::MAX_PROFILE; ++p) lightProfile_->addItem(tr("Profile %1").arg(p), p);
        lightBright_ = new QComboBox;
        lightBright_->addItem(tr("Unchanged"), -1);
        lightBright_->addItem(tr("Off"), 0);
        for (int b = 1; b <= lighting::MAX_BRIGHTNESS; ++b) lightBright_->addItem(tr("Brightness %1").arg(b), b);
        auto *lh = new QWidget;
        auto *ll = new QHBoxLayout(lh);
        ll->setContentsMargins(0, 0, 0, 0);
        ll->addWidget(lightProfile_, 1);
        ll->addWidget(lightBright_, 1);
        addRow(tr("Keyboard lighting"), lh, tr("A lighting profile of the keyboard controller (edit them in the Lighting tab) "
                                        "and its brightness. With a live effect, brightness scales only the stream (0 = dark, 9 = full). Stored profiles require lighting access."));
    }
    if (lighting::zone4Present()) {
        zone4Label_ = new QLabel;
        zone4Label_->setWordWrap(true);
        zone4Capture_ = new QPushButton(tr("Capture"));
        zone4Capture_->setObjectName("btnMini");
        zone4Capture_->setToolTip(tr("Store the 4-zone settings the Lighting tab last applied (effect, colours, speed, brightness)."));
        zone4Clear_ = new QPushButton(tr("Clear"));
        zone4Clear_->setObjectName("btnMini");
        g->addWidget(muted(tr("4-zone lighting")), row, 0);
        g->addWidget(zone4Label_, row, 1);
        g->addWidget(zone4Capture_, row, 2);
        g->addWidget(zone4Clear_, row++, 3);
        connect(zone4Capture_, &QPushButton::clicked, this, [this] {
            const QString ini = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/zone4.ini");
            if (!QFileInfo::exists(ini)) { setStatus(tr("Apply a 4-zone setting in the Lighting tab first."), theme::WARN); return; }
            QSettings st(ini, QSettings::IniFormat);
            QJsonArray cols;
            for (int i = 0; i < 4; ++i) cols.append(QColor(st.value(QStringLiteral("zone4/color%1").arg(i), QStringLiteral("#ffffff")).toString()).name().mid(1));
            zone4_ = QJsonObject{{"effect", st.value("zone4/effect", "static").toString()},
                                 {"brightness", st.value("zone4/brightness", 2).toInt()},
                                 {"speed", st.value("zone4/speed", 2).toInt()},
                                 {"right_to_left", st.value("zone4/right_to_left", false).toBool()},
                                 {"colors", cols}};
            updateZone4Label();
            updateDirty();
        });
        connect(zone4Clear_, &QPushButton::clicked, this, [this] { zone4_ = {}; updateZone4Label(); updateDirty(); });
    }
    if (const int max = HomeTab::kbdBacklightMax(); max > 0) {
        kbdLevel_ = new QComboBox;
        kbdLevel_->addItem(tr("Unchanged"), -1);
        kbdLevel_->addItem(tr("Off"), 0);
        for (int i = 1; i <= max; ++i) kbdLevel_->addItem(max == 1 ? tr("On") : tr("Level %1").arg(i), i);
        addRow(tr("Keyboard light"), kbdLevel_, tr("White keyboard backlight level (the same setting Fn+Space cycles)."));
    }
    // Always laid out; shown when the firmware reported Over Drive (Home probes it) or the scene already sets it.
    panelOd_ = new QComboBox;
    panelOd_->addItem(tr("Unchanged"), -1);
    panelOd_->addItem(tr("On"), 1);
    panelOd_->addItem(tr("Off"), 0);
    addRow(tr("Panel Over Drive"), panelOd_, tr("Faster pixel response of the internal panel (less ghosting, a little overshoot). "
                                         "Offered where the firmware reports it."));
    panelOdLabel_ = g->itemAtPosition(row - 1, 0)->widget();
    refresh_ = new QComboBox;
    addRow(tr("Refresh rate"), refresh_, tr("Internal panel refresh rate at its current resolution, set as you through the desktop's own tool "
                                     "(KDE kscreen-doctor, wlr-randr or X11 xrandr). A lower rate saves noticeable power on battery."));
    refreshLabel_ = g->itemAtPosition(row - 1, 0)->widget();
    command_ = new QLineEdit;
    command_->setPlaceholderText(tr("optional, e.g.  pactl set-card-profile …"));
    addRow(tr("Run command"), command_, tr("Runs as you, without a shell, after everything else except the screen brightness — for things "
                                    "this app does not manage itself (audio profile, a script…)."));
    // Screen brightness: the very last step, after the command. Shown where there is a backlight (or the scene sets one).
    screenBright_ = new QSpinBox;
    screenBright_->setRange(0, 100);
    screenBright_->setSingleStep(5);
    screenBright_->setSuffix(QStringLiteral(" %"));
    screenBright_->setSpecialValueText(tr("Unchanged"));
    auto *sbCapture = new QPushButton(tr("Capture"));
    sbCapture->setObjectName("btnMini");
    sbCapture->setToolTip(tr("Store the screen brightness as it is right now."));
    auto *sbClear = new QPushButton(tr("Clear"));
    sbClear->setObjectName("btnMini");
    screenBrightRow_ = new QWidget;
    auto *sbl = new QHBoxLayout(screenBrightRow_);
    sbl->setContentsMargins(0, 0, 0, 0);
    sbl->addWidget(screenBright_, 1);
    sbl->addWidget(sbCapture);
    sbl->addWidget(sbClear);
    addRow(tr("Screen brightness"), screenBrightRow_, tr("Internal panel backlight, set as you after the run command has been started "
                                                  "(the command may change display mode and reset it). Unchanged leaves it alone."));
    screenBright_->setToolTip(screenBrightRow_->toolTip());
    screenBrightLabel_ = g->itemAtPosition(row - 1, 0)->widget();
    connect(sbCapture, &QPushButton::clicked, this, &ScenesTab::captureScreenBrightness);
    connect(sbClear, &QPushButton::clicked, this, [this] { screenBright_->setValue(0); });

    // Global shortcut: not a step — the desktop's GlobalShortcuts portal applies the scene when it is pressed.
    shortcut_ = new QKeySequenceEdit;
    // Held down, the Copilot key is Meta+Shift (plus F23, which nothing binds): with F1 the desktop sees Meta+Shift+F1.
    auto *scCopilot = new QPushButton(tr("Copilot + F…"));
    scCopilot->setObjectName("btnMini");
    scCopilot->setToolTip(tr("Hold the keyboard's Copilot key and press F1–F12 to apply this scene.\n"
                             "The keyboard sends the Copilot key as Meta+Shift, so the field shows Meta+Shift+F1."));
    auto *copilotMenu = new QMenu(scCopilot);
    scCopilot->setMenu(copilotMenu);
    connect(copilotMenu, &QMenu::aboutToShow, this, [this, copilotMenu] {
        copilotMenu->clear();
        QHash<QString, QString> used;
        for (const QString &name : scenes::names())
            if (const auto s = scenes::load(name); s && name != loaded_.name) used.insert(s->shortcut, name);
        for (int n = 1; n <= 12; ++n) {
            const QString keys = QStringLiteral("Meta+Shift+F%1").arg(n), owner = used.value(keys);
            QAction *a = copilotMenu->addAction(QStringLiteral("Copilot + F%1").arg(n) + (owner.isEmpty() ? QString() : QStringLiteral(" — ") + owner));
            a->setEnabled(owner.isEmpty());
            connect(a, &QAction::triggered, this, [this, keys] {
                shortcut_->setKeySequence(QKeySequence::fromString(keys, QKeySequence::PortableText));
            });
        }
    });
    auto *scClear = new QPushButton(tr("Clear"));
    scClear->setObjectName("btnMini");
    shortcutNote_ = muted(QString());
    shortcutNote_->setWordWrap(true);
    auto *scRow = new QWidget;
    auto *scv = new QVBoxLayout(scRow);
    scv->setContentsMargins(0, 0, 0, 0);
    scv->setSpacing(2);
    // The desktop's own dialog for our shortcuts (portal v2): change keys where the desktop keeps them.
    shortcutConfigure_ = new QPushButton(tr("Change on desktop…"));
    shortcutConfigure_->setObjectName("btnMini");
    shortcutConfigure_->setToolTip(tr("Opens the desktop's shortcut dialog for Centurion's scene shortcuts."));
    shortcutConfigure_->setVisible(false);
    connect(shortcutConfigure_, &QPushButton::clicked, win_->shortcuts(), &GlobalShortcuts::configure);
    auto *scl = new QHBoxLayout;
    scl->addWidget(shortcut_, 1);
    scl->addWidget(scCopilot);
    scl->addWidget(scClear);
    if (!studio) scl->addWidget(shortcutConfigure_);
    scv->addLayout(scl);
    if (!studio) scv->addWidget(shortcutNote_);
    addRow(tr("Shortcut"), scRow, tr("A key combination that applies this scene from anywhere. Click the field and press the keys, then Save. "
                              "It is registered with the desktop (global-shortcuts portal), which may ask you to confirm it and "
                              "can change it later in its own shortcut settings."));
    if (studio) {  // a row of its own, so that every row has one height
        auto *noteRow = new QWidget;
        auto *nl = new QHBoxLayout(noteRow);
        nl->setContentsMargins(0, 0, 0, 0);
        nl->addWidget(shortcutNote_, 1);
        nl->addWidget(shortcutConfigure_);
        addRow(QString(), noteRow, scRow->toolTip());
    }
    for (QGridLayout *grid : {performance, g})
        for (int i=0; i<grid->count(); ++i) {
            auto *field = grid->itemAt(i)->widget();
            // The firmware summary only shows values: it opens in a locked scene too.
            if (field && field != fwSummary_ && !qobject_cast<QLabel *>(field)) field->setProperty("sceneField",true);
        }
    auto *tools = new QWidget;
    auto *toolsLayout = new QHBoxLayout(tools);
    toolsLayout->setContentsMargins(0,0,0,0);
    auto *options = new QPushButton(tr("Scene options…"));
    auto *protect = new QPushButton(tr("Lock / unlock"));
    toolsLayout->addWidget(options,1); toolsLayout->addWidget(protect);
    addRow(tr("Advanced"),tools,tr("Layers, AMD GPU, live effects, display, automatic actions and card style"));
    connect(options,&QPushButton::clicked,this,&ScenesTab::editStudio);
    connect(protect,&QPushButton::clicked,this,[this] {
        if (!unlock::Manager::instance().unlocked() || loaded_.name.isEmpty()) {
            setStatus(tr("Unlock Centurion first."),theme::WARN); return;
        }
        if (hasUnappliedChanges()) { setStatus(tr("Save or discard edits first."),theme::WARN); return; }
        const auto n = loaded_.name;
        QSettings settings(scenes::dir()+"/.cards.ini",QSettings::IniFormat);
        settings.setValue("locks/"+n,!scenes::locked(n));
        settings.sync();
        reloadList(n);
        updateDirty();
    });
    connect(scClear, &QPushButton::clicked, shortcut_, &QKeySequenceEdit::clear);
    // One combination only: the field would otherwise keep recording up to four.
    connect(shortcut_, &QKeySequenceEdit::editingFinished, this, [this] {
        if (const QKeySequence k = shortcut_->keySequence(); k.count() > 1) shortcut_->setKeySequence(QKeySequence(k[0]));
    });
    connect(shortcut_, &QKeySequenceEdit::keySequenceChanged, this, [this] {
        if (!filling_) { updateDirty(); updateShortcutNote(); }
    });
    connect(win_->shortcuts(), &GlobalShortcuts::changed, this, &ScenesTab::updateShortcutNote);

    auto *eb = studio ? nullptr : new QHBoxLayout;
    if (eb) { eb->addWidget(dup_); eb->addWidget(del_); eb->addStretch(1); }
    save_ = new QPushButton(tr("Save"));
    preview_ = new QPushButton(tr("Preview"));
    preview_->setToolTip(tr("Shows what Apply would change on this machine; writes nothing"));
    apply_ = new QPushButton(tr("Apply"));
    apply_->setObjectName("btnAccent");
    apply_->setToolTip(tr("Saves the scene if changed, then applies it"));
    auto *execution = new QPushButton(tr("Execution Log…"));
    if (eb) for (QPushButton *b : {save_, preview_, execution}) eb->addWidget(b);
    connect(execution, &QPushButton::clicked, this, [this] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("sceneExecution")); dlg.setWindowTitle(tr("Scene Execution")); dlg.resize(760, 450);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Actual transaction callbacks. A successful helper response is not independent hardware readback."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *filters = new QHBoxLayout;
        auto *all = new QCheckBox(tr("Show all events")); filters->addWidget(all);
        auto *gameOnly = new QCheckBox(tr("Game Launch only")); filters->addWidget(gameOnly);
        filters->addStretch(); layout->addLayout(filters);
        auto *tree = new QTreeWidget; tree->setColumnCount(4);
        tree->setHeaderLabels({tr("Time / Scene"),tr("Step"),tr("Result"),tr("Details")});
        tree->setAlternatingRowColors(true); tree->header()->setSectionResizeMode(QHeaderView::Interactive);
        tree->header()->resizeSection(0,210); tree->header()->resizeSection(1,130); tree->header()->resizeSection(2,180); tree->header()->setStretchLastSection(true);
        layout->addWidget(tree,1);
        auto *detail = new QPlainTextEdit; detail->setReadOnly(true); detail->setMaximumHeight(130); layout->addWidget(detail);
        connect(tree,&QTreeWidget::currentItemChanged,&dlg,[detail](QTreeWidgetItem *it,QTreeWidgetItem *){detail->setPlainText(it?it->data(0,Qt::UserRole).toString():QString());});
        const QString gameHistory = diagsrc::stateDir() + QStringLiteral("/game-scenes.json");
        tree->setUniformRowHeights(true);
        detail->setLineWrapMode(QPlainTextEdit::NoWrap);
        using StepEvent = SceneTabState::StepEvent;
        // Atomic replacements of the same length can share a millisecond timestamp.
        struct Stamp {
            quint64 device = 0, inode = 0;
            qint64 size = 0, seconds = 0, nanos = 0;
            bool operator==(const Stamp &) const = default;
        };
        struct History {
            QList<QList<StepEvent>> archived;
            QList<StepEvent> games;
            QList<Stamp> logs;
            std::optional<Stamp> game;
            bool logsChanged = false, gameChanged = false, retry = false;
        };
        // No widget references cross the thread boundary. Reuse each source
        // independently, retaining the last good snapshot on a transient failure.
        const auto load = [gameHistory](const History &previous, const auto &stopped) {
            History result;
            const auto stamp = [](const QString &path) -> std::optional<Stamp> {
                struct stat st{};
                if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
                    if (errno == ENOENT) return Stamp{};
                    return std::nullopt;
                }
                if (!S_ISREG(st.st_mode)) return std::nullopt;
                return Stamp{quint64(st.st_dev), quint64(st.st_ino), qint64(st.st_size),
                             qint64(st.st_mtim.tv_sec), qint64(st.st_mtim.tv_nsec)};
            };
            if (stopped()) return result;
            const auto log = diagsrc::savedLogPath(diagsrc::SavedLog::SceneTransactions);
            const auto current = stamp(log), rotated = stamp(log + QStringLiteral(".1"));
            if (current && rotated) result.logs = {*current, *rotated};
            else result.retry = true;
            if (!result.logs.isEmpty() && result.logs != previous.logs) {
                QList<QJsonObject> recent;
                const auto coverage = diagsrc::scanSavedLog(diagsrc::SavedLog::SceneTransactions, 512LL << 10,
                    [&](const QString &line, bool) {
                        const auto record = QJsonDocument::fromJson(line.toUtf8()).object();
                        const auto id = record["transaction_id"].toString();
                        if (id.isEmpty() || !record["t"].isDouble()) return false;
                        recent.append(record);
                        // Up to 200 live events can shadow saved transactions.
                        if (recent.size() > 300) recent.removeFirst();
                        return true;
                    }, {}, stopped);
                result.logsChanged = std::none_of(coverage.begin(), coverage.end(), [](const auto &file) {
                    return file.state == diagsrc::LogFileState::Unreadable;
                });
                if (!result.logsChanged) {
                    result.retry = true;
                    // On first open show whichever file was readable. Do not
                    // replace a complete cached archive with a partial scan.
                    if (previous.logs.isEmpty() && previous.archived.isEmpty() && !recent.isEmpty()) {
                        result.logsChanged = true;
                        result.logs.clear();
                    } else recent.clear();
                }
                for (const auto &record : std::as_const(recent)) {
                    if (stopped()) return result;
                    const auto id = record["transaction_id"].toString();
                    const auto scene = record["scene"].toString();
                    const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
                    auto &transaction = result.archived.emplaceBack();
                    // A deferred GPU completion is a component event, not a second scene apply.
                    if (!record["event"].toString().startsWith(QLatin1String("deferred_")))
                        transaction.append(StepEvent{time, id, scene, {}, record["outcome"].toString(), record["trigger"].toString()});
                    for (const auto &value : record["components"].toArray()) {
                        const auto component = value.toObject();
                        transaction.append(StepEvent{time, id, scene, component["step"].toString(),
                                                component["state"].toString(), component["detail"].toString()});
                    }
                    if (transaction.isEmpty()) result.archived.removeLast();
                }
            }
            if (stopped()) return result;
            result.game = stamp(gameHistory);
            if (!result.game) { result.retry = true; return result; }
            if (result.game != previous.game) {
                if (*result.game == Stamp{}) {
                    result.gameChanged = true;
                    return result;
                }
                const auto data = diagsrc::readRecord(gameHistory, 256 * 1024);
                const auto document = data ? QJsonDocument::fromJson(*data) : QJsonDocument{};
                if (!document.isArray()) { result.retry = true; return result; }
                result.gameChanged = true;
                const auto records = document.array();
                QHash<QByteArray, int> duplicates;
                for (qsizetype i = std::max<qsizetype>(0, records.size() - 100); i < records.size(); ++i) {
                    if (stopped()) return result;
                    const auto record = records.at(i).toObject();
                    const auto phase = record["phase"].toString();
                    if (!record["ok"].isBool() || !record["t"].isDouble()) continue;
                    const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
                    const auto reason = record["reason"].toString().section('/', 0, 0);
                    const auto rule = record["reason"].toString().section('/', 1, 1);
                    QString source;
                    if (phase == "enter") source = tr("Game Launch · game start");
                    else if (phase == "PRE" || phase == "POST") source = QStringLiteral("Game Launch · ") + phase;
                    else if (phase != "return") continue;
                    else if (reason == "pre_failed") source = tr("Game Launch · start failed, reverting scene");
                    else if (reason == "orphan") source = tr("Game Launch · launcher gone, no POST");
                    else if (reason == "post") source = tr("Game Launch · last game closed");
                    else source = tr("Game Launch · scene restored (reason unknown)");
                    if (rule == "on_ac") source += tr(" · AC power");
                    if (rule == "on_battery") source += tr(" · battery power");
                    if (rule == "before_game") source += tr(" · previous scene");
                    const auto scene = record["scene"].toString();
                    const auto from = record["from"].toString();
                    if (!from.isEmpty()) source += QStringLiteral(" · %1 → %2").arg(from, scene);
                    const auto pid = record["owner_pid"].toInteger();
                    if (pid > 0) source += QStringLiteral(" · PID %1").arg(pid);
                    const auto detail = record["detail"].toString();
                    if (!detail.isEmpty()) source += QStringLiteral(" · ") + detail;
                    // Array indices shift as old events roll off the history.
                    const auto hash = QCryptographicHash::hash(QJsonDocument(record).toJson(QJsonDocument::Compact),
                                                               QCryptographicHash::Sha256).toHex();
                    const auto id = QStringLiteral("game-launch-%1-%2").arg(QString::fromLatin1(hash)).arg(duplicates[hash]++);
                    result.games.append(StepEvent{time, id, scene, {}, record["ok"].toBool() ? QStringLiteral("returned_unverified") : QStringLiteral("partial"), source});
                    for (const auto &v : record["steps"].toArray()) {
                        const auto part = v.toObject();
                        if (!part["ok"].isBool() || part["step"].toString().isEmpty()) continue;
                        const auto stepResult = !part["ok"].toBool() ? QStringLiteral("failed")
                            : part["skipped"].toBool() ? QStringLiteral("skipped")
                            : part["pending"].toBool() ? QStringLiteral("deferred_pending") : QStringLiteral("returned_unverified");
                        result.games.append(StepEvent{time, id, scene, part["step"].toString(), stepResult, part["detail"].toString()});
                    }
                }
            }
            return result;
        };
        History cache;
        // Only expanded groups need child widgets. The detail pane keeps the full
        // text even when the visible row uses a short single-line preview.
        QHash<QTreeWidgetItem *, QList<QPair<StepEvent, QString>>> pending;
        QFutureWatcher<History> watcher;
        connect(tree, &QTreeWidget::itemExpanded, &watcher, [&pending](QTreeWidgetItem *group) {
            const auto rows = pending.take(group);
            for (const auto &row : rows) {
                const auto &e = row.first;
                auto *item = new QTreeWidgetItem(group, {e.time.section('T', 1), scenes::stepLabel(e.step), row.second, e.detail.left(256).section('\n', 0, 0)});
                item->setToolTip(3, e.detail);
                item->setData(0, Qt::UserRole, e.detail);
                if (e.state == "failed" || e.state == "approval_required" || e.state == "restore_failed" || e.state == "deferred_failed")
                    item->setForeground(2, QColor(theme::DANGER));
            }
        });
        QTimer redraw;
        redraw.setSingleShot(true);
        redraw.setInterval(75);
        const auto refresh = [this, tree, all, gameOnly, &cache, &redraw, &pending] {
            redraw.stop();
            QSet<QString> expanded;
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                const auto *item = tree->topLevelItem(i);
                if (item->isExpanded()) expanded.insert(item->toolTip(0));
            }
            auto *selected = tree->currentItem();
            auto *parent = selected && selected->parent() ? selected->parent() : selected;
            const auto selectedId = parent ? parent->toolTip(0) : QString{};
            const auto selectedStep = selected && selected != parent ? selected->text(1) : QString{};
            const auto selectedTime = selected ? selected->text(0) : QString{};
            const auto selectedDetail = selected ? selected->data(0, Qt::UserRole) : QVariant{};
            const auto scroll = tree->verticalScrollBar()->value();
            const bool initial = tree->topLevelItemCount() == 0;
            pending.clear();
            QList<StepEvent> events;
            if (!gameOnly->isChecked()) {
                events = state_->history_;
                // The live list keeps the last 200 events: a transaction whose start fell off it is
                // incomplete there, so its saved record is shown instead.
                QSet<QString> liveStarted, saved;
                for (const auto &event : std::as_const(events)) if (event.state == "started") liveStarted.insert(event.id);
                for (const auto &transaction : cache.archived) saved.insert(transaction.constFirst().id);
                events.removeIf([&](const StepEvent &event) { return saved.contains(event.id) && !liveStarted.contains(event.id); });
                QSet<QString> liveIds;
                for (const auto &event : std::as_const(events)) liveIds.insert(event.id);
                qsizetype start = cache.archived.size();
                int remaining = 100;
                while (start > 0 && remaining > 0) {
                    if (!liveIds.contains(cache.archived.at(--start).constFirst().id)) --remaining;
                }
                for (; start < cache.archived.size(); ++start) {
                    const auto &transaction = cache.archived.at(start);
                    if (!liveIds.contains(transaction.constFirst().id)) events.append(transaction);
                }
            }
            events.append(cache.games);
            // All three sources use local Qt::ISODate with second resolution.
            // Compare the fixed-width timestamps directly, preserving step order.
            std::stable_sort(events.begin(), events.end(), [](const StepEvent &a, const StepEvent &b) {
                return a.time < b.time;
            });
            QHash<QString, QTreeWidgetItem *> groups;
            QList<QTreeWidgetItem *> roots;
            QHash<QString, QString> labels;
            QHash<QString, QString> terminalStates;
            QHash<QString, QHash<QString, QString>> deferredStates;
            for (const auto &e : std::as_const(events)) {
                // Keep the latest disposition for each deferred component even
                // if the user's filter hides an intermediate event.
                if (e.step.isEmpty()) terminalStates.insert(e.id, e.state);
                else if (e.state.startsWith(QLatin1String("deferred_")))
                    deferredStates[e.id].insert(e.step, e.state);
                const bool routine = e.state == "not_needed" || e.state == "running" || e.state == "returned_ok"
                    || e.state == "deferred_running" || e.state == "restoring" || e.state == "restore_returned_ok";
                if (!all->isChecked() && routine) continue;
                auto *group = groups.value(e.id, nullptr);
                if (!group) {
                    group = new QTreeWidgetItem(QStringList{e.time + QStringLiteral("  ·  ") + e.scene});
                    group->setToolTip(0, e.id);
                    group->setData(0, Qt::UserRole, e.id);
                    groups.insert(e.id, group);
                    roots.append(group);
                }
                if (!labels.contains(e.state)) {
                    const bool unverified = e.state == "returned_ok" || e.state == "returned_unverified" || e.state == "deferred_returned_unverified";
                    labels.insert(e.state, unverified ? tr("Returned (not verified)") : scenes::outcomeLabel(e.state));
                }
                const QString label = labels.value(e.state);
                if (e.step.isEmpty()) {
                    group->setText(2, label);
                    if (!e.detail.isEmpty()) {
                        group->setText(3, e.detail.left(256));
                        group->setData(0, Qt::UserRole, e.detail);
                    }
                    if (e.state == "partial" || e.state == "partial_rollback" || e.state == "interrupted")
                        group->setForeground(2, QColor(theme::WARN));
                } else {
                    group->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
                    pending[group].append(qMakePair(e, label));
                }
            }
            // The saved initial receipt can say "pending" even when a later
            // component event completed. Reflect its final disposition in
            // the group heading as well as the expanded component rows.
            for (auto it = deferredStates.cbegin(); it != deferredStates.cend(); ++it) {
                auto *group = groups.value(it.key());
                if (!group) continue;
                const auto original = terminalStates.value(it.key());
                if (original != QLatin1String("deferred_pending") && original != QLatin1String("returned_unverified")) continue;
                bool failure = false, waiting = false;
                for (const auto &state : it.value()) {
                    failure |= state == QLatin1String("deferred_failed") || state == QLatin1String("deferred_skipped")
                            || state == QLatin1String("deferred_superseded");
                    waiting |= state == QLatin1String("deferred_pending") || state == QLatin1String("deferred_running");
                }
                if (failure) {
                    group->setText(2, scenes::outcomeLabel(QStringLiteral("partial")));
                    group->setForeground(2, QColor(theme::WARN));
                } else if (!waiting) {
                    group->setText(2, tr("Returned (not verified)"));
                }
            }
            tree->setUpdatesEnabled(false);
            tree->clear();
            tree->addTopLevelItems(roots);
            for (const auto &id : std::as_const(expanded))
                if (auto *group = groups.value(id)) group->setExpanded(true);
            if (initial && !roots.isEmpty()) roots.constLast()->setExpanded(true);
            if (auto *group = groups.value(selectedId)) {
                auto *target = group;
                if (!selectedStep.isEmpty()) {
                    for (int i = 0; i < group->childCount(); ++i) {
                        auto *row = group->child(i);
                        if (row->text(1) == selectedStep && row->text(0) == selectedTime
                            && row->data(0, Qt::UserRole) == selectedDetail) { target = row; break; }
                    }
                }
                tree->setCurrentItem(target);
            }
            if (!initial) tree->verticalScrollBar()->setValue(scroll);
            tree->setUpdatesEnabled(true);
        };
        QTimer poll;
        poll.setSingleShot(true);
        connect(&poll, &QTimer::timeout, &watcher, [&watcher, &cache, load] {
            auto promise = std::make_shared<QPromise<History>>();
            promise->start();
            watcher.setFuture(promise->future());
            // Health sweeps, SMART probes and other blocking jobs share the global pool. Queued
            // behind them this ~5 ms read waited for seconds. One private thread also keeps a
            // cancelled read of a closed window from overlapping the next one.
            static QThreadPool *const reader = [] {
                auto *pool = new QThreadPool(QCoreApplication::instance());
                pool->setMaxThreadCount(1);
                return pool;
            }();
            reader->start([promise, load, previous = cache] {
                const auto stopped = [&promise] { return promise->isCanceled(); };
                if (!stopped()) promise->addResult(load(previous, stopped));
                promise->finish();
            });
        });
        connect(&watcher, &QFutureWatcher<History>::finished, &watcher, [&] {
            if (watcher.isCanceled()) return;
            const auto snapshot = watcher.result();
            if (snapshot.logsChanged) {
                cache.logs = snapshot.logs;
                cache.archived = snapshot.archived;
            }
            if (snapshot.gameChanged) {
                cache.game = snapshot.game;
                cache.games = snapshot.games;
            }
            if (snapshot.gameChanged || (snapshot.logsChanged && !gameOnly->isChecked())) refresh();
            poll.start(snapshot.retry ? 5000 : 1000);
        });
        connect(&redraw, &QTimer::timeout, &watcher, refresh);
        connect(gameOnly, &QCheckBox::toggled, &watcher, refresh);
        connect(all, &QCheckBox::toggled, &watcher, refresh);
        const auto schedule = [&redraw, gameOnly] { if (!gameOnly->isChecked() && !redraw.isActive()) redraw.start(); };
        connect(eng_, &SceneEngine::transactionState, &watcher, schedule);
        connect(eng_, &SceneEngine::finished, &watcher, schedule);
        poll.start(0);
        if (!state_->history_.isEmpty()) redraw.start();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        dlg.exec();
        watcher.cancel();
    });
    auto *diff = new QPushButton(tr("Compare…"));
    connect(diff,&QPushButton::clicked,this,[this] {
        const QString draftName = tr("[Current draft]"); const auto draft=fromEditor();
        auto names=scenes::names(); names.prepend(draftName);
        profilediff::show(this,names,[draftName,draft](const QString &name)->std::optional<QJsonObject> {
            if(name==draftName) return scenes::sceneObject(draft);
            const auto s=scenes::load(name); if(!s) return std::nullopt; return scenes::sceneObject(*s);
        }, {}, [draftName](const QString &name) { return name == draftName ? name : presetstorage::label(name); });
    });
    if (eb) {
        eb->addWidget(diff);
        eb->addWidget(apply_);
        g->addLayout(eb, row++, 0, 1, 4);
    }

    empty_ = muted(tr("No scenes yet. A scene bundles a power profile, firmware limits, CPU and GPU curves and an "
                   "Optimizations preset (and keyboard lighting) under one name — create one with New…"));
    empty_->setWordWrap(true);
    if (!studio) right->addWidget(empty_);

    auto_ = new QCheckBox(tr("Switch scenes with the power source"));
    auto_->setToolTip(tr("Applies the chosen scene when the charger is plugged in or pulled (and at login). "
                      "A charger that stays connected under heavy load counts as AC even if the battery dips."));
    onAc_ = new QComboBox;
    onBattery_ = new QComboBox;
    power_ = muted(QString());
    resume_ = new QCheckBox(tr("Reapply the scene after waking from suspend"));
    resume_->setToolTip(tr("Firmware and the EC can reset limits during sleep. After a wake the scene for the current power source is "
                        "applied again (5 s after waking, once more 30 s later). Needs automatic switching; honours Pause and running games."));
    auto *rules = new QPushButton(tr("Automatic app and game rules…"));
    rules->setToolTip(tr("On AC power, applies a scene while an app or game runs and the scene before it when the app closes."));
    rules_ = rules;
    rulesNote_ = muted({});
    rulesNote_->setWordWrap(true);
    connect(rules, &QPushButton::clicked, this, &ScenesTab::editRules);
    connect(eng_, &SceneEngine::pausedChanged, this, &ScenesTab::updatePowerLabel);
    connect(eng_, &SceneEngine::ruleStatusChanged, this, &ScenesTab::updatePowerLabel);
    pause_ = new QPushButton;
    pause_->setCheckable(true);
    pause_->setToolTip(tr("Pause every automatic scene change (power source, login, game scene). Apply still works."));
    if (!studio) {
        auto *autoBox = new QGroupBox(tr("Automatic Switching"));
        glyphs::title(autoBox, "sync");
        auto *ag = new QGridLayout(autoBox);
        ag->setHorizontalSpacing(10);
        ag->setVerticalSpacing(6);
        ag->setColumnStretch(1, 1);
        ag->setColumnStretch(3, 1);
        ag->addWidget(auto_, 0, 0, 1, 3);
        ag->addWidget(pause_, 0, 3, Qt::AlignRight);
        ag->addWidget(muted(tr("On AC")), 1, 0);
        ag->addWidget(onAc_, 1, 1);
        ag->addWidget(muted(tr("On battery")), 1, 2);
        ag->addWidget(onBattery_, 1, 3);
        ag->addWidget(power_, 2, 0, 1, 4);
        ag->addWidget(resume_, 3, 0, 1, 4);
        ag->addWidget(rules, 4, 0, 1, 2, Qt::AlignLeft);
        ag->addWidget(rulesNote_, 4, 2, 1, 2);
        right->addWidget(autoBox);
    }
    auto syncPause = [this](bool on) {
        const QSignalBlocker b(pause_);
        pause_->setChecked(on);
        pause_->setText(on ? tr("▶ Resume scenes") : tr("⏸ Pause scenes"));
    };
    syncPause(eng_->paused());
    connect(eng_, &SceneEngine::pausedChanged, this, syncPause);
    connect(pause_, &QPushButton::toggled, this, [this, syncPause](bool on) {
        QString err;
        if (!eng_->setPaused(on, &err)) { syncPause(!on); setStatus(tr("Could not save the pause setting: %1").arg(err), theme::DANGER); }
    });
    if (mangohud::available()) {
        mangohud_ = new QCheckBox(tr("Show the active scene and power profile in games (MangoHud)"));
        mangohud_->setToolTip(tr("Adds a marked block to %1: a \"Centurion\" line read from a small file "
                              "Centurion keeps current (empty while Centurion is not running). MangoHud runs it only with legacy_layout=0, which draws just the listed "
                              "elements, so the block also lists MangoHud's default ones when your file does not. "
                              "Unticking removes the block and leaves the file as it was.").arg(mangohud::configPath()));
        mangohud_->setChecked(mangohud::enabled());
        connect(mangohud_, &QCheckBox::toggled, this, [this](bool on) {
            QString err;
            if (!mangohud::setEnabled(on, &err)) {
                const QSignalBlocker b(mangohud_);
                mangohud_->setChecked(!on);
                setStatus(tr("Could not change the MangoHud config: %1").arg(err), theme::DANGER);
                return;
            }
            win_->updateOverlay();
            setStatus(on ? tr("MangoHud shows the scene from the next game start.") : tr("MangoHud line removed."), theme::OK);
        });
        if (!studio) right->addWidget(mangohud_);
    }

    status_ = new QLabel;
    status_->setWordWrap(true);
    // Last apply, per component: a refused GPU step does not hide the fan and CPU steps that went through.
    lastApply_ = new QLabel;
    lastApply_->setWordWrap(true);
    lastApply_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lastApply_->setVisible(false);
    if (!studio) {
        right->addWidget(status_);
        right->addWidget(lastApply_);
        right->addStretch(1);
    } else {
        using namespace pageparts;
        noApply_ = muted(tr("Nothing has been applied since Centurion started. The result of each step appears here."));
        noApply_->setWordWrap(true);
        for (QGroupBox *panel : {performancePanel, lightPanel})
            for (QPushButton *key : panel->findChildren<QPushButton *>(QStringLiteral("btnMini"))) key->setObjectName(QString());
        QList<QWidget *> first{fwCapture_, sbCapture, scCopilot}, last{fwClear_, fanClear_, sbClear, scClear}, both{protect, shortcutConfigure_};
        if (zone4Capture_) { first << zone4Capture_; last << zone4Clear_; }
        if (lightBright_) both << lightBright_;
        for (QWidget *key : first + last + both)
            if (auto *line = key->parentWidget()->layout(); line != performance && line != surroundings) line->setSpacing(theme::GAP_S);
        for (QGridLayout *grid : {performance, surroundings}) grid->setHorizontalSpacing(theme::GAP_S);
        scl->setSpacing(theme::GAP_S);
        new EvenFields(this, {performancePanel, performance}, {lightPanel, surroundings}, first, last, both);
        applyCard_ = new ApplyCard(lastApply_, noApply_);
        auto *panels = new QVBoxLayout(editor_);
        panels->setContentsMargins(0, 0, 0, 0);
        panels->addWidget(new Triptych(performancePanel, applyCard_, lightPanel, 440));

        sceneSearch_->setObjectName(QStringLiteral("pillSearch"));
        sceneSearch_->setMinimumWidth(280);
        root->addLayout(right, 1);
        right->setSpacing(theme::GAP_S);
        right->addWidget((new ActionBar(strip({add, imp, exp, push}), strip({sceneSearch_}), strip({pop, diagnose, execution, pause_})))->bare());

        // Everything between the two bars scrolls in a low window.
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setObjectName(QStringLiteral("scenesWorkspace"));
        even(scroll);
        auto *page = new QWidget;
        scroll->setWidget(page);
        right->addWidget(scroll, 1);
        auto *body = new QVBoxLayout(page);
        body->setContentsMargins(0, 0, 0, 0);
        body->setSpacing(theme::GAP_M);

        auto *shelf = new QWidget;
        auto *row = new QHBoxLayout(shelf);
        row->setContentsMargins(0, 0, 0, 0);
        const auto arrow = [flow](const QString &mark, const QString &name, int by) {
            auto *key = new QPushButton(mark);
            key->setObjectName(QStringLiteral("expRound"));
            key->setFixedSize(38, 38);
            key->setProperty("arrow", true);
            key->setAccessibleName(name);
            key->setToolTip(name);
            connect(key, &QPushButton::clicked, flow, [flow, by] { flow->step(by); });
            return key;
        };
        row->addWidget(arrow(QStringLiteral("‹"), tr("Previous scene"), -1));
        row->addWidget(flow, 1);
        row->addWidget(arrow(QStringLiteral("›"), tr("Next scene"), 1));
        shelf->setMinimumHeight(150);
        shelf->setMaximumHeight(208);
        shelf_ = shelf;
        body->addWidget(shelf, 1);
        empty_->setAlignment(Qt::AlignCenter);
        empty_->setObjectName(QStringLiteral("emptyPage"));
        body->addWidget(empty_, 1);
        body->addWidget(editor_, 1);

        auto_->setText(tr("Switch with the power source"));
        auto_->setAccessibleName(tr("Switch scenes with the power source"));
        resume_->setText(tr("Reapply after suspend"));
        resume_->setAccessibleName(tr("Reapply the scene after waking from suspend"));
        rules->setText(tr("App and game rules…"));
        if (mangohud_) {
            mangohud_->setAccessibleName(mangohud_->text());
            mangohud_->setToolTip(mangohud_->text() + QLatin1Char('\n') + mangohud_->toolTip());
            mangohud_->setText(tr("Show in games (MangoHud)"));
        }
        for (QComboBox *c : {onAc_, onBattery_}) c->setMinimumWidth(112);
        rulesNote_->setWordWrap(false);
        body->addWidget(new ActionBar(new FoldRow({auto_, strip({muted(tr("On AC")), onAc_}), strip({muted(tr("On battery")), onBattery_})}, theme::GAP_M), strip({rules, rulesNote_}),
                                      strip({resume_, mangohud_}, theme::GAP_L)));
        status_->setAlignment(Qt::AlignCenter);
        status_->hide();
        right->addWidget(status_);
        apply_->setText(tr("Apply scene"));
        right->addWidget(new ActionBar(strip({del_, dup_, diff}), new Keys(preview_, apply_, save_), strip({power_})));
    }

    // ── wiring ──
    connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *it) {
        if (!filling_ && it) select(it->data(Qt::UserRole).toString());
        colorList();
    });
    connect(add, &QPushButton::clicked, this, [this] { newScene(false); });
    connect(dup_, &QPushButton::clicked, this, [this] { newScene(true); });
    connect(del_, &QPushButton::clicked, this, &ScenesTab::deleteScene);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this](bool unlocked) {
        del_->setEnabled(unlocked && list_->count() > 0);
        updateDirty();
        tuning_->hidePopup();
        refreshTuningOptions(decode(tuning_->currentData().toString()));
    });
    connect(save_, &QPushButton::clicked, this, [this] { if (saveCurrent()) setStatus(tr("Saved."), theme::OK); });
    connect(apply_, &QPushButton::clicked, this, &ScenesTab::applyCurrent);
    connect(preview_, &QPushButton::clicked, this, [this] {
        QString error;
        const auto resolved = scenes::resolve(fromEditor(),&error);
        if (!resolved) { QMessageBox::warning(this,tr("Scene dependencies"),error); return; }
        const auto s = *resolved;
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("scenePreview")); dlg.setWindowTitle(tr("Preview: %1").arg(s.name)); dlg.resize(1000,620);
        auto *layout=new QVBoxLayout(&dlg);
        auto *note=new QLabel(tr("This preview shows the requested order. Layers apply left to right, then local choices. Failed steps can leave partial changes. Optional recovery covers the power profile and brightness."));
        note->setWordWrap(true);layout->addWidget(note);
        auto *tabs=new QTabWidget; layout->addWidget(tabs,1);
        auto *table=new QTableWidget;table->setColumnCount(5);table->setHorizontalHeaderLabels({tr("Order"),tr("Component"),tr("Current"),tr("Requested"),tr("Execution notes")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setWordWrap(true);
        const auto rows=eng_->orderedPreview(s);table->setRowCount(rows.size());
        for(int r=0;r<rows.size();++r){table->setItem(r,0,new QTableWidgetItem(QString::number(r+1)));for(int c=0;c<rows[r].size();++c){auto *item=new QTableWidgetItem(rows[r][c]);item->setToolTip(rows[r][c]);table->setItem(r,c+1,item);}}
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);table->horizontalHeader()->setStretchLastSection(true);
        table->setColumnWidth(0,60);table->setColumnWidth(1,145);table->setColumnWidth(2,160);table->setColumnWidth(3,270);table->resizeRowsToContents();
        tabs->addTab(table,tr("Execution plan"));
        auto *diagnostics=new QPlainTextEdit;diagnostics->setReadOnly(true);diagnostics->setPlainText(eng_->preview(s).join(QLatin1Char('\n')));tabs->addTab(diagnostics,tr("Current dependencies"));
        auto *sim=new QWidget;auto *sv=new QVBoxLayout(sim);
        auto *desc=new QLabel(tr("Simulate the saved automatic power-source policy with hypothetical guards. No scene, command or hardware operation is executed. Time and game-profile triggers are not simulated here."));desc->setWordWrap(true);sv->addWidget(desc);
        auto *source=new QComboBox;source->addItem(tr("On AC"),true);source->addItem(tr("On battery"),false);sv->addWidget(source);
        auto *cal=new QCheckBox(tr("Calibration active"));auto *game=new QCheckBox(tr("Game owns tuning"));auto *busy=new QCheckBox(tr("Scene running"));auto *same=new QCheckBox(tr("Running scene matches target"));
        for(auto *c:{cal,game,busy,same})sv->addWidget(c);
        auto *result=new QLabel;result->setTextFormat(Qt::PlainText);result->setWordWrap(true);sv->addWidget(result);sv->addStretch(1);
        auto update=[=,this]{same->setEnabled(busy->isChecked());result->setText(eng_->sourceDryRun(source->currentData().toBool(),cal->isChecked(),game->isChecked(),busy->isChecked(),same->isChecked()));};
        connect(source,&QComboBox::currentIndexChanged,&dlg,update);for(auto *c:{cal,game,busy,same})connect(c,&QCheckBox::toggled,&dlg,update);update();
        tabs->addTab(sim,tr("Trigger dry run"));
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(buttons);connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);dlg.exec();
    });
    connect(fwCapture_, &QPushButton::clicked, this, &ScenesTab::captureFirmware);
    connect(fanClear_, &QPushButton::clicked, this, [this] { ++fanTableEdit_; fanTable_ = {}; updateFanTableLabel(); updateDirty(); });
    connect(fwClear_, &QPushButton::clicked, this, [this] { firmware_.clear(); updateFirmwareLabel(); updateDirty(); });
    for (QComboBox *c : {profile_, cpu_, gpu_, tuning_, lightProfile_, lightBright_, fan_, panelOd_, kbdLevel_, refresh_})
        if (c) connect(c, &QComboBox::currentIndexChanged, this, [this] { if (!filling_) updateDirty(); });
    connect(command_, &QLineEdit::textChanged, this, [this] { if (!filling_) updateDirty(); });
    connect(screenBright_, &QSpinBox::valueChanged, this, [this] { ++screenBrightEdit_; if (!filling_) updateDirty(); });
    connect(fan_, &QComboBox::currentIndexChanged, this, [this] { ++fanBoostEdit_; });
    connect(auto_, &QCheckBox::toggled, this, [this](bool on) { resume_->setEnabled(on); if (!filling_) storeAuto(); });
    connect(resume_, &QCheckBox::toggled, this, [this] { if (!filling_) storeAuto(); });
    for (QComboBox *c : {onAc_, onBattery_})
        connect(c, &QComboBox::currentIndexChanged, this, [this] { if (!filling_) storeAuto(); });

    connect(eng_, &SceneEngine::started, this, &ScenesTab::syncActivity);
    connect(eng_, &SceneEngine::finished, this, [this](const QString &name) {
        syncActivity();
        if (!name.isEmpty()) {
            reloadList(loaded_.name);  // marks the active scene
            refreshTuningOptions(decode(tuning_->currentData().toString()));
            updatePowerLabel();
        }
    });
    connect(eng_, &SceneEngine::transactionState, this, [this](const QString &, const QString &, const QString &step) {
        if ((step == QStringLiteral("GPU curve") || step == QStringLiteral("Reactive")) && !eng_->busy()) syncLastApply();
    });
    connect(eng_, &SceneEngine::powerSourceChanged, this, &ScenesTab::updatePowerLabel);
    connect(eng_, &SceneEngine::activeScenePartialChanged, this, [this] { reloadList(loaded_.name); });
    connect(eng_, &SceneEngine::activeSceneChanged, this, [this] {
        reloadList(loaded_.name);  // marks the active scene
        updatePowerLabel();
        syncActivity();
    });

    // Requery when the desktop reports a change; reopening the page also
    // refreshes the list for compositors that do not expose every panel mode.
    auto refreshDisplay = [this] { if (isVisible()) queryRates(); };
    auto watchScreen = [this, refreshDisplay](QScreen *screen) {
        connect(screen, &QScreen::refreshRateChanged, this, refreshDisplay);
        connect(screen, &QScreen::geometryChanged, this, refreshDisplay);
    };
    for (auto *screen : QGuiApplication::screens()) watchScreen(screen);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [watchScreen, refreshDisplay](QScreen *screen) {
        watchScreen(screen);
        refreshDisplay();
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, refreshDisplay);
    fillOptions();
    reloadAuto();
    reloadList();
    updatePowerLabel();
    if (!state_->status_.isEmpty() || !state_->lastApply_.isEmpty() || state_->applying_) syncActivity();
}

void ScenesTab::importSettings(const QString &path) {
    const auto previousAuto = scenes::loadAuto();
    bundle::importFrom(path, this, [this, previousAuto](const QString &r, bool ok) {
        if (r.isEmpty()) return;  // cancelled
        setStatus(r, ok ? theme::OK : theme::DANGER);
        if (!ok) return;
        // A bundle can be empty or partially imported. Preserve the editor,
        // including changes made while an NVIDIA helper was running.
        const auto importedAuto = scenes::loadAuto();
        if (importedAuto != previousAuto && importedAuto != eng_->autoConfig()) {
            if (QString err; !eng_->setAuto(importedAuto, &err))
                setStatus(tr("%1 Automatic switching was not reloaded: %2").arg(r, err), theme::WARN);
        }
        if (!loaded_.name.isEmpty()) {
            if (const auto current = scenes::load(loaded_.name); current && *current != loaded_) {
                if (!hasUnappliedChanges()) setEditor(*current);
                else setStatus(tr("%1 Scene '%2' changed on disk. Your draft is kept; copy it to a new scene before saving.").arg(status_->text(), loaded_.name), theme::WARN);
            }
        }
        reloadList();
        reloadAuto();
        win_->shortcuts()->sync();
    });
}

void ScenesTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    // Profiles may have been saved or deleted in other tabs meanwhile.
    Scene cur = fromEditor();
    Scene saved = loaded_;
    bool conflict = false, sceneChanged = false;
    if (!saved.name.isEmpty()) {
        if (const auto current = scenes::load(saved.name); current && *current != saved) {
            if (cur == saved) {
                setEditor(*current);
                cur = saved = *current;
                sceneChanged = true;
            } else conflict = true;
        }
    }
    // Scenes saved outside this tab (first-run wizard): the list follows, unsaved edits stay.
    QStringList shown;
    for (int i = 0; i < list_->count(); ++i) shown << list_->item(i)->data(Qt::UserRole).toString();
    const bool listChanged = sceneChanged || shown != scenes::cardOrder();
    if (listChanged) reloadList();
    fillOptions();
    if (!saved.name.isEmpty() && loaded_.name == saved.name) {
        setEditor(cur);
        loaded_ = saved;
    } else if (!loaded_.name.isEmpty()) {
        setEditor(loaded_);
    }
    updateDirty();
    if (listChanged) noteDeletedScene();
    if (conflict) setStatus(tr("Scene '%1' changed on disk. Copy your edits to a new scene or reload before saving.").arg(saved.name), theme::WARN);
    reloadAuto();
    updatePowerLabel();
    queryRates();      // panel refresh rates, including changes since the last visit
    syncExtraRows();   // Over Drive support may have been probed by Home meanwhile
}

void ScenesTab::fillOptions() {
    filling_ = true;
    const QString keepProfile = profile_->currentData().toString();
    profile_->clear();
    profile_->addItem(tr("Unchanged"), QString());
    for (const QString &p : win_->home()->offeredProfiles()) profile_->addItem(HomeTab::profileLabel(p), p);
    // Same as setEditor(): the scene's own profile stays selected even when it is not offered now.
    if (!keepProfile.isEmpty() && profile_->findData(keepProfile) < 0)
        profile_->addItem(tr("%1 (not offered)").arg(HomeTab::profileLabel(keepProfile)), keepProfile);
    profile_->setCurrentIndex(std::max(0, profile_->findData(keepProfile)));
    // Component combos are (re)filled by setEditor() with the scene's own choice kept.
    filling_ = false;
}

void ScenesTab::refreshTuningOptions(const Choice &keep) {
    const QSignalBlocker blocker(tuning_);
    auto *optimize = win_->optimize();
    fillChoice(tuning_, optimize->presetNames(), tr("Restore originals"), keep,
               [optimize](const QString &name) { return optimize->presetDisplayName(name); });
    if (unlock::Manager::instance().unlocked()) return;
    auto *model = qobject_cast<QStandardItemModel *>(tuning_->model());
    for (int i = 0; i < tuning_->count(); ++i) {
        const Choice choice = decode(tuning_->itemData(i).toString());
        if (choice.kind == Choice::Profile)
            model->item(i)->setEnabled(OptimizeTab::storeFresh(choice.name,
                optimize->presetObject(choice.name)));
    }
}

void ScenesTab::setEditor(const Scene &s) {
    ++editorRevision_;
    filling_ = true;
    int pi = profile_->findData(s.platformProfile);
    if (pi < 0 && !s.platformProfile.isEmpty()) {
        profile_->addItem(tr("%1 (not offered)").arg(HomeTab::profileLabel(s.platformProfile)), s.platformProfile);
        pi = profile_->count() - 1;
    }
    profile_->setCurrentIndex(std::max(0, pi));
    if (cpu_) {
        const QStringList names = win_->ryzen() ? win_->ryzen()->savedProfileNames() : win_->intel()->savedProfileNames();
        fillChoice(cpu_, names, win_->ryzen() ? tr("Reset (0 offset)") : tr("Reset (0 mV)"), s.cpu);
    }
    fillChoice(gpu_, win_->nvidia() ? win_->nvidia()->profileNames() : QStringList(), tr("Reset curve"), s.gpu);
    refreshTuningOptions(s.tuning);
    if (lightProfile_) {
        lightProfile_->setCurrentIndex(std::max(0, lightProfile_->findData(s.lightProfile)));
        lightBright_->setCurrentIndex(std::max(0, lightBright_->findData(s.lightBrightness)));
    }
    fan_->setCurrentIndex(std::max(0, fan_->findData(s.fanFullSpeed)));
    panelOd_->setCurrentIndex(std::max(0, panelOd_->findData(s.panelOd)));
    if (kbdLevel_) {
        if (kbdLevel_->findData(s.kbdLevel) < 0) kbdLevel_->addItem(tr("Level %1  (not offered)").arg(s.kbdLevel), s.kbdLevel);
        kbdLevel_->setCurrentIndex(std::max(0, kbdLevel_->findData(s.kbdLevel)));
    }
    studio_ = s.studio;
    zone4_ = s.zone4;
    updateZone4Label();
    fillRefresh(s.refresh);
    command_->setText(s.command);
    screenBright_->setValue(s.screenBrightness > 0 ? s.screenBrightness : 0);
    shortcut_->setKeySequence(QKeySequence::fromString(s.shortcut, QKeySequence::PortableText));
    firmware_ = s.firmware;
    fanTable_ = s.fanTable;
    updateFanTableLabel();
    if (editorBox_) editorBox_->setTitle(s.name.isEmpty() ? tr("Scene") : s.name);
    filling_ = false;
    loaded_ = s;
    syncExtraRows();
    updateFirmwareLabel();
    updateShortcutNote();
    updateDirty();
}

void ScenesTab::updateShortcutNote() {
    GlobalShortcuts *g = win_->shortcuts();
    QString t;
    if (!g->available())
        t = tr("no global-shortcut portal on this desktop — bind  centurion-gamemode SCENE \"%1\"  in its shortcut settings").arg(loaded_.name);
    else if (shortcut_->keySequence().toString(QKeySequence::PortableText) != loaded_.shortcut)
        t = tr("Save to update the desktop shortcut.");
    else if (!loaded_.shortcut.isEmpty() && g->registering())
        t = tr("Waiting for the desktop to register the shortcut. Confirm its dialog if one opens.");
    else if (const QString bound = g->trigger(loaded_.name); !bound.isEmpty())
        t = tr("Desktop binding: %1").arg(bound);
    else if (!loaded_.shortcut.isEmpty() && g->bindFailed())
        t = tr("The desktop did not confirm the shortcut. Change it on the desktop or save a different key.");
    else if (!loaded_.shortcut.isEmpty())
        t = tr("The desktop has not assigned a key.");
    shortcutNote_->setText(t.isEmpty() ? QString(QChar::Nbsp) : t);  // the line stays: the rows below keep their place
    shortcutConfigure_->setVisible(g->canConfigure());
}

Scene ScenesTab::fromEditor() const {
    Scene s;
    s.name = loaded_.name;
    s.studio = studio_;
    s.platformProfile = profile_->currentData().toString();
    s.firmware = firmware_;
    s.fanTable = fanTable_;
    s.cpu = cpu_ ? decode(cpu_->currentData().toString()) : loaded_.cpu;  // no CPU page here: keep what the scene file says
    s.gpu = decode(gpu_->currentData().toString());
    s.tuning = decode(tuning_->currentData().toString());
    if (lightProfile_) {
        s.lightProfile = lightProfile_->currentData().toInt();
        s.lightBrightness = lightBright_->currentData().toInt();
    } else {  // no keyboard here: keep what the scene file says
        s.lightProfile = loaded_.lightProfile;
        s.lightBrightness = loaded_.lightBrightness;
    }
    s.fanFullSpeed = fan_->currentData().toInt();
    s.panelOd = panelOd_->currentData().toInt();
    s.kbdLevel = kbdLevel_ ? kbdLevel_->currentData().toInt() : loaded_.kbdLevel;
    s.zone4 = zone4Label_ ? zone4_ : loaded_.zone4;
    s.refresh = refresh_->currentData().toDouble();
    s.command = command_->text().trimmed();
    s.screenBrightness = screenBright_->value() > 0 ? screenBright_->value() : -1;
    if (const QKeySequence k = shortcut_->keySequence(); !k.isEmpty()) s.shortcut = QKeySequence(k[0]).toString(QKeySequence::PortableText);
    return s;
}

void ScenesTab::updateZone4Label() {
    if (!zone4Label_) return;
    zone4Clear_->setEnabled(!zone4_.isEmpty());
    if (zone4_.isEmpty()) { zone4Label_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::MUTED), tr("Unchanged"))); return; }
    QString sw;
    for (const QJsonValue &c : zone4_.value("colors").toArray()) sw += QStringLiteral("<span style='color:#%1'>■</span>").arg(c.toString());
    zone4Label_->setText(zone4_.value("effect").toString() + tr(" · brightness %1  ").arg(zone4_.value("brightness").toInt()) + sw);
}

/// Refresh combo: Unchanged + the rates the panel offers now; the scene's own value stays selectable when it is not offered.
void ScenesTab::fillRefresh(double keep) {
    const bool was = filling_;
    filling_ = true;
    refresh_->clear();
    refresh_->addItem(tr("Unchanged"), 0.0);
    const auto digits = [](double r) { return r == std::floor(r) ? 0 : 2; };
    for (double r : rates_) refresh_->addItem(QStringLiteral("%1 Hz").arg(r, 0, 'f', digits(r)), r);
    int i = 0;
    if (keep > 0) {
        double best = 0.5;
        for (int k = 1; k < refresh_->count(); ++k)
            if (const double d = std::abs(refresh_->itemData(k).toDouble() - keep); d < best) { best = d; i = k; }
        if (i > 0) {  // the stored value, and a label that says so: opening a scene does not change it
            refresh_->setItemData(i, keep);
            refresh_->setItemText(i, QStringLiteral("%1 Hz").arg(keep, 0, 'f', digits(keep)));
        }
        if (i == 0) { refresh_->addItem(tr("%1 Hz  (not offered now)").arg(keep, 0, 'f', digits(keep)), keep); i = refresh_->count() - 1; }
    }
    refresh_->setCurrentIndex(i);
    filling_ = was;
    syncExtraRows();
}

void ScenesTab::queryRates() {
    if (ratesAsked_) { ratesRefreshPending_ = true; return; }
    ratesAsked_ = true;
    auto *p = new QProcess(this);
    consolelog::watch(p);
    const auto complete = [this, p] {
        ratesAsked_ = false;
        p->deleteLater();
        if (std::exchange(ratesRefreshPending_, false) && isVisible())
            QTimer::singleShot(0, this, &ScenesTab::queryRates);
    };
    connect(p, &QProcess::finished, this, [this, p, complete](int code, QProcess::ExitStatus exit) {
        const QJsonObject o = QJsonDocument::fromJson(p->readAllStandardOutput().trimmed()).object();
        if (exit == QProcess::NormalExit && code == 0 && o.value("ok").toBool()) {
            display_ = o;
            rates_.clear();
            for (const QJsonValue &v : o.value("rates").toArray()) {
                const double rate = v.toDouble();
                if (std::isfinite(rate) && rate > 0 && !rates_.contains(rate)) rates_ << rate;
            }
            const double keep = refresh_->currentData().toDouble();
            fillRefresh(keep);
            updateDirty();
        }
        complete();  // retry on a later visit or display change, including after failure
    });
    connect(p, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) complete();
    });
    QTimer::singleShot(10000, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(scenes::displayTool(), {QStringLiteral("list")});
}

void ScenesTab::syncExtraRows() {
    const bool od = HomeTab::panelOdSupported().value_or(false) || loaded_.panelOd >= 0;
    panelOd_->setVisible(od);
    panelOdLabel_->setVisible(od);
    const bool rr = rates_.size() > 1 || loaded_.refresh > 0;
    refresh_->setVisible(rr);
    refreshLabel_->setVisible(rr);
    const bool sb = !QDir(QStringLiteral("/sys/class/backlight")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty()
                    || loaded_.screenBrightness > 0;
    screenBrightRow_->setVisible(sb);
    screenBrightLabel_->setVisible(sb);
}

void ScenesTab::captureScreenBrightness() {
    auto *p = new QProcess(this);
    consolelog::watch(p);
    connect(p, &QProcess::finished, this, [this, p, revision = editorRevision_, edit = ++screenBrightEdit_](int, QProcess::ExitStatus) {
        const QJsonObject o = QJsonDocument::fromJson(p->readAllStandardOutput().trimmed().split('\n').last()).object();
        p->deleteLater();
        if (revision != editorRevision_) { captureDiscarded(); return; }
        if (edit != screenBrightEdit_) return;
        if (!o.value("ok").toBool()) { setStatus(tr("Could not read the screen brightness: %1").arg(o.value("error").toString("centurion-display failed")), theme::WARN); return; }
        screenBright_->setValue(std::clamp(o.value("percent").toInt(), 1, 100));
        setStatus(tr("Screen brightness %1 % captured (%2).").arg(screenBright_->value()).arg(o.value("device").toString()), theme::OK);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        setStatus(tr("centurion-display not found."), theme::DANGER);
    });
    p->start(scenes::displayTool(), {QStringLiteral("brightness")});
}

// Active scene in the theme's accent (amber in Graphite, each palette's own equivalent elsewhere), the selected
// row in the normal text colour, the rest dimmed. Set per item: a colour in the ::item stylesheet rule would win.
void ScenesTab::filterList() {
    const QString query = sceneSearch_->text().trimmed();
    for (int i = 0; i < list_->count(); ++i) {
        auto *item = list_->item(i);
        item->setHidden(item != list_->currentItem() && !(item->text() + QLatin1Char('\n') + item->data(SummaryRole).toString()).contains(query, Qt::CaseInsensitive));
    }
}

void ScenesTab::colorList() {
    filterList();
    const QString active = eng_->active();
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem *it = list_->item(i);
        const char *c = it->data(Qt::UserRole).toString() == active && !active.isEmpty() ? theme::OK
                        : it == list_->currentItem() ? theme::FG : theme::FG_DIM;
        it->setData(ColorRole, c == theme::OK ? 1 : c == theme::FG ? 2 : 3);
        it->setForeground(QColor(QLatin1String(c)));
    }
}

void ScenesTab::reloadList(const QString &selectName) {
    filling_ = true;
    const QString want = selectName.isEmpty() ? loaded_.name : selectName;
    list_->clear();
    const QStringList names = scenes::cardOrder();
    const auto a = eng_->autoConfig();
    for (const QString &n : names) {
        auto *it = new QListWidgetItem(n);
        it->setData(Qt::UserRole, n);
        it->setData(BadgeRole, (a.enabled && n == a.onAc ? sceneicons::Ac : 0) | (a.enabled && n == a.onBattery ? sceneicons::Battery : 0));
        const auto scene = scenes::load(n);
        if (scene) decorateCard(it, *scene);
        if (n == eng_->active()) {
            QFont f = it->font(); f.setBold(true); it->setFont(f);
            const bool partial = scenes::activeScenePartial();
            // Selection identity is distinct from individual step verification; retain the tooltip.
            it->setToolTip(it->toolTip() + QLatin1Char('\n')
                           + (partial ? tr("Active, but its last apply had failed steps: only partly in effect") : tr("Active")));
        }
        list_->addItem(it);
    }
    filling_ = false;
    // Unsaved edits of a scene whose file was deleted outside the app stay in the editor, without a question.
    const bool orphan = !names.contains(loaded_.name) && hasUnappliedChanges();
    const bool any = !names.isEmpty() || orphan;
    apply_->setEnabled(any && !state_->applying_);
    editor_->setVisible(any);
    if (shelf_) shelf_->setVisible(any);
    empty_->setVisible(!any);
    dup_->setEnabled(any);
    del_->setEnabled(any && !scenes::locked(want) && unlock::Manager::instance().unlocked());
    if (!any) { ++editorRevision_; loaded_ = {}; return; }
    if (orphan && want == loaded_.name) {
        list_->setCurrentRow(-1);
        colorList();
        return;
    }
    const int i = names.indexOf(want);
    list_->setCurrentRow(i < 0 ? 0 : i);  // fires select(); a no-op for the scene already loaded
    colorList();
}

void ScenesTab::noteDeletedScene() {
    if (!hasUnappliedChanges() || scenes::names().contains(loaded_.name)) return;
    setStatus(tr("Scene '%1' was deleted outside Centurion. Save to keep your unsaved changes, or choose another scene.").arg(loaded_.name), theme::WARN);
}

void ScenesTab::openScene(const QString &name) {
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->data(Qt::UserRole).toString() != name) continue;
        if (list_->item(i)->isHidden() && sceneSearch_) sceneSearch_->clear();
        list_->setCurrentRow(i);
        return;
    }
}

void ScenesTab::select(const QString &name) {
    if (name.isEmpty() || name == loaded_.name) return;
    auto restoreSelection = [this] {
        const QSignalBlocker blocked(list_);
        for (int i = 0; i < list_->count(); ++i) {
            auto *item = list_->item(i);
            if (item->data(Qt::UserRole).toString() == loaded_.name) {
                item->setHidden(false);
                list_->setCurrentItem(item);
                colorList();
                return;
            }
        }
        list_->setCurrentRow(-1);
        colorList();
    };
    if (fromEditor() != loaded_ && !loaded_.name.isEmpty()) {
        const auto r = QMessageBox::question(this, tr("Unsaved changes"), tr("Save the changes to '%1' first?").arg(loaded_.name),
                                             QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        if (r == QMessageBox::Cancel) {
            restoreSelection();
            return;
        }
        if (r == QMessageBox::Save && !saveCurrent()) {
            restoreSelection();
            return;
        }
    }
    if (auto s = scenes::load(name)) {
        setEditor(*s);
        restoreSelection();  // saving a deleted scene rebuilt the list
    } else {
        setStatus(tr("Could not load the selected scene."), theme::DANGER);
        restoreSelection();
    }
}

bool ScenesTab::hasUnappliedChanges() const {
    return !loaded_.name.isEmpty() && fromEditor() != loaded_;
}

/// Linux 7.0 renames the GameZone profiles: a scene that stores today's word for Extreme gets Performance there.
static bool changesMeaning(const QString &profile) { return profile == QLatin1String("performance") && pp::meaning(profile) != profile; }
static QString meaningNote() {
    return ScenesTab::tr("This kernel calls the Extreme profile \"performance\". From Linux 7.0 on that word means Performance: "
                         "choose the profile again after the upgrade.");
}

void ScenesTab::updateDirty() {
    const bool dirty = hasUnappliedChanges();
    const bool locked = scenes::locked(loaded_.name);
    fwCapture_->setDisabled(locked);
    fwClear_->setDisabled(locked || firmware_.isEmpty());
    fanClear_->setDisabled(locked || fanTable_.isEmpty());
    for (auto *widget : editor_->findChildren<QWidget *>()) {
        if (widget->property("sceneField").toBool()) widget->setDisabled(locked);
    }
    del_->setEnabled(!locked && !loaded_.name.isEmpty() && unlock::Manager::instance().unlocked());
    save_->setEnabled(!locked && dirty && unlock::Manager::instance().unlocked());
    if (editorBox_) editorBox_->setTitle(dirty ? tr("%1 (unsaved changes)").arg(loaded_.name) : presetstorage::label(loaded_.name));
    else static_cast<SceneFlow *>(list_)->setNote(dirty ? tr("Unsaved changes") : QString());
    // Firmware limits need Custom: say so where the choice is made.
    if (!firmware_.isEmpty() && profile_->currentData().toString() != QLatin1String("custom")) {
        const auto resolved = scenes::resolve(fromEditor());  // Custom may come from the parent or a layer
        if (!resolved || resolved->platformProfile != QLatin1String("custom"))
            setStatus(tr("Firmware limits need the Custom power profile: choose Custom above. Otherwise this step fails unless Custom is already active."), theme::WARN);
    } else if (changesMeaning(profile_->currentData().toString())) setStatus(meaningNote());
}

// Readable name and unit of a firmware attribute for the scene summary.
struct FwShown { QString name, unit; };
static FwShown fwShown(const QString &key) {
    static const struct { const char *key, *name; } KNOWN[] = {
        {"ppt_pl1_spl", QT_TRANSLATE_NOOP("ScenesTab", "CPU PL1 · sustained")}, {"ppt_pl2_sppt", QT_TRANSLATE_NOOP("ScenesTab", "CPU PL2 · short boost")}, {"ppt_pl3_fppt", QT_TRANSLATE_NOOP("ScenesTab", "CPU PL3 · fast peak")},
        {"cpu_temp", QT_TRANSLATE_NOOP("ScenesTab", "CPU temperature target")}, {"gpu_nv_ctgp", QT_TRANSLATE_NOOP("ScenesTab", "GPU cTGP")}, {"gpu_nv_ppab", QT_TRANSLATE_NOOP("ScenesTab", "GPU Dynamic Boost ceiling")},
        {"gpu_nv_cpu_boost", QT_TRANSLATE_NOOP("ScenesTab", "GPU Dynamic Boost floor")}, {"gpu_temp", QT_TRANSLATE_NOOP("ScenesTab", "GPU temperature target")},
        {"ppt_pl1_tau", QT_TRANSLATE_NOOP("ScenesTab", "CPU PL1 time window")},
        {"ppt_cpu_cl", QT_TRANSLATE_NOOP("ScenesTab", "CPU cross-load limit")}, {"gpu_nv_ac_offset", QT_TRANSLATE_NOOP("ScenesTab", "GPU AC baseline offset")},
    };
    // The firmware's own display names (sysfs), read once: they do not change while the app runs.
    static const QHash<QString, QString> display = [] {
        QHash<QString, QString> h;
        for (const FwAttr &a : FwattrTab::discover()) {
            QString n = a.displayName;
            if (const int i = n.indexOf(QStringLiteral("  (")); i > 0) n.truncate(i);  // "(missing from sysfs — via WMI)"
            n = n.trimmed();
            // Firmware names are phrased as commands ("Set the CPU cross loading power limit"): keep the noun.
            if (n.startsWith(QLatin1String("Set the "), Qt::CaseInsensitive)) n = n.mid(8);
            else if (n.startsWith(QLatin1String("Set "), Qt::CaseInsensitive)) n = n.mid(4);
            if (!n.isEmpty()) n[0] = n[0].toUpper();
            if (!n.isEmpty() && n != a.name) h.insert(a.name, n);
        }
        return h;
    }();
    FwShown f{display.value(key, key), QString()};
    for (const auto &k : KNOWN)
        if (key == QLatin1String(k.key)) { f.name = QCoreApplication::translate("ScenesTab", k.name); break; }
    if (key.contains(QLatin1String("temp"))) f.unit = QStringLiteral("°C");
    else if (key.contains(QLatin1String("tau")) || key.endsWith(QLatin1String("_time"))) f.unit = QStringLiteral("s");
    else if (key.startsWith(QLatin1String("ppt_")) || key == QLatin1String("gpu_nv_ctgp") || key == QLatin1String("gpu_nv_ppab")
             || key == QLatin1String("gpu_nv_cpu_boost") || key == QLatin1String("gpu_nv_ac_offset")) f.unit = QStringLiteral("W");
    return f;
}

void ScenesTab::updateFirmwareLabel() {
    fwClear_->setEnabled(!scenes::locked(loaded_.name) && !firmware_.isEmpty());
    fwSummary_->setDisabled(firmware_.isEmpty());
    if (firmware_.isEmpty()) {
        fwSummary_->setText(tr("Unchanged"));
        fwSummary_->setToolTip(QString());
        return;
    }
    // Every captured value, one row each: CPU limits, then GPU, then the rest (known names first, in a fixed order).
    struct Line { int group, rank; QString key; FwShown f; int value; };
    QList<Line> lines;
    static const char *const ORDER[] = {"ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl", "cpu_temp",
                                        "gpu_nv_ctgp", "gpu_nv_ppab", "gpu_nv_cpu_boost", "gpu_nv_ac_offset", "gpu_temp"};
    for (auto it = firmware_.cbegin(); it != firmware_.cend(); ++it) {
        const QString &k = it.key();
        const int group = k.startsWith(QLatin1String("cpu")) || k.startsWith(QLatin1String("ppt")) ? 0
                        : k.startsWith(QLatin1String("gpu")) || k.startsWith(QLatin1String("dgpu")) ? 1 : 2;
        int rank = int(std::size(ORDER));
        for (int i = 0; i < int(std::size(ORDER)); ++i) if (k == QLatin1String(ORDER[i])) { rank = i; break; }
        lines.append({group, rank, k, fwShown(k), it.value()});
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line &a, const Line &b) {
        return std::tie(a.group, a.rank, a.key) < std::tie(b.group, b.rank, b.key);
    });
    // Two columns, filled top to bottom (CPU limits on the left, GPU on the right when both are there).
    const int n = int(lines.size()), rows = (n + 1) / 2;
    auto cells = [](const Line &l, bool gap) {
        const QString val = l.f.unit.isEmpty() ? QString::number(l.value) : QStringLiteral("%1 %2").arg(l.value).arg(l.f.unit);
        return QStringLiteral("<td style='white-space:nowrap; padding-left:%1px'>%2</td>"
                              "<td align='right' style='white-space:nowrap; padding-left:10px'><b>%3</b></td>"
                              "<td style='white-space:nowrap; padding-left:8px; color:%4; font-size:small'>%5</td>")
            .arg(gap ? 28 : 0).arg(l.f.name.toHtmlEscaped(), val.toHtmlEscaped(), QString::fromLatin1(theme::MUTED),
                 l.key.toHtmlEscaped());
    };
    QString html = QStringLiteral("<table cellspacing='0' cellpadding='0'>");
    for (int r = 0; r < rows; ++r) {
        html += QStringLiteral("<tr>") + cells(lines[r], false);
        if (r + rows < n) html += cells(lines[r + rows], true);
        html += QStringLiteral("</tr>");
    }
    html += QStringLiteral("</table>");
    fwLabel_->setText(html);
    fwSummary_->setToolTip(html);
    fwSummary_->menu()->actions().constFirst()->setText(html);  // the menu measures its entry again only when it changes
    // The power limits at a glance; without them, how many values the list holds.
    QStringList cpu, summary;
    for (const char *key : {"ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt"})
        if (const auto it = firmware_.constFind(QLatin1String(key)); it != firmware_.cend()) cpu << QString::number(*it);
    if (!cpu.isEmpty()) summary << QStringLiteral("CPU %1 W").arg(cpu.join(QStringLiteral(" / ")));
    if (const auto it = firmware_.constFind(QStringLiteral("gpu_nv_ctgp")); it != firmware_.cend()) summary << QStringLiteral("GPU %1 W").arg(*it);
    if (summary.isEmpty()) summary << tr("Values: %1").arg(n);
    fwSummary_->setText(summary.join(QStringLiteral("  ·  ")));
}

void ScenesTab::updateFanTableLabel() {
    QStringList l;
    for (int x : fanTable_) l << QString::number(x);
    fanTableLabel_->setText(fanTable_.isEmpty() ? tr("unchanged") : l.join(QStringLiteral(" · ")));
}

QMap<QString, int> ScenesTab::firmwareSnapshot(MainWindow *win, bool *wmiUnread, QStringList *unread) {
    QMap<QString, int> fw;
    bool hasWmi = false;
    const QMap<QString, int> wmi = win->fwattr() ? win->fwattr()->wmiValues() : QMap<QString, int>();
    for (const FwAttr &a : FwattrTab::discover()) {
        if (a.viaWmi()) hasWmi = true;
        else if (!a.ranged || a.readOnly) continue;
        else if (a.current > 0) { fw.insert(a.name, a.current); continue; }
        if (unread && !wmi.contains(a.name)) *unread << a.name;
    }
    for (auto it = wmi.cbegin(); it != wmi.cend(); ++it) fw.insert(it.key(), it.value());
    if (wmiUnread) *wmiUnread = hasWmi && wmi.isEmpty();
    return fw;
}

void ScenesTab::captureDiscarded() {
    setStatus(tr("The editor was reloaded while the current value was being read, so it was not stored. Capture again."), theme::WARN);
}

void ScenesTab::captureFirmware() {
    bool wmiUnread = false;
    QStringList unread;
    const QMap<QString, int> fw = firmwareSnapshot(win_, &wmiUnread, &unread);
    if (fw.isEmpty() && unread.isEmpty()) {
        // No firmware attributes: the fan curve alone can still be captured.
        captureFanTable(QString());
        setStatus(tr("This machine exposes no writable firmware attributes."), theme::WARN);
        return;
    }
    // What could not be read keeps the value the scene has, and is named.
    QStringList missing, kept;
    for (const QString &name : std::as_const(unread))
        if (!firmware_.contains(name)) missing << fwShown(name).name;
    for (auto it = firmware_.cbegin(); it != firmware_.cend(); ++it)
        if (!fw.contains(it.key()) && !readOnlyAttr(it.key())) kept << fwShown(it.key()).name;
    firmware_.insert(fw);
    QString note = tr("Captured %1 firmware value(s).").arg(fw.size());
    if (!kept.isEmpty()) note += QLatin1Char(' ') + tr("Not readable now, saved value kept: %1.").arg(kept.join(QStringLiteral(", ")));
    if (!missing.isEmpty()) note += QLatin1Char(' ') + tr("Not readable now, not captured: %1.").arg(missing.join(QStringLiteral(", ")));
    if (wmiUnread) note += QLatin1Char(' ') + tr("The GPU cTGP/boost values were not read yet — open Firmware Attributes once and capture again to include them.");
    if (!fw.isEmpty() && profile_->currentData().toString() != QLatin1String("custom") && profile_->findData(QStringLiteral("custom")) >= 0) {
        profile_->setCurrentIndex(profile_->findData(QStringLiteral("custom")));
        note += QLatin1Char(' ') + tr("Power profile set to Custom (required for these).");
    }
    updateFirmwareLabel();
    updateDirty();
    setStatus(note, theme::OK);
    // The EC fan boost state belongs to the same custom-mode snapshot.
    privileged::run(privileged::helperPath("legion-profile-helper"), QJsonObject{{"fan_fullspeed", "get"}}, this,
                    [this, note, revision = editorRevision_, edit = ++fanBoostEdit_](const privileged::Result &r) {
                        if (!r.ok()) return;
                        if (revision != editorRevision_) { captureDiscarded(); return; }
                        if (edit != fanBoostEdit_) return;
                        fan_->setCurrentIndex(std::max(0, fan_->findData(r.json.value("on").toBool() ? 1 : 0)));
                        updateDirty();
                        setStatus(note + QLatin1Char(' ') + (r.json.value("on").toBool() ? tr("Fan boost: turbo.") : tr("Fan boost: auto.")), theme::OK);
                    });
    captureFanTable(note);
}

// The active Custom-mode fan curve (EC table) belongs to the same snapshot; machines without
// the fan-table interface answer "unsupported" and simply keep it unchanged.
void ScenesTab::captureFanTable(const QString &note) {
    privileged::run(privileged::helperPath("legion-profile-helper"), QJsonObject{{"fan_table", "get"}}, this,
                    [this, note, revision = editorRevision_, edit = ++fanTableEdit_](const privileged::Result &r) {
                        if (!r.ok()) return;
                        const QJsonArray a = r.json.value("levels").toArray();
                        if (a.size() != 10) return;
                        if (revision != editorRevision_) { captureDiscarded(); return; }
                        if (edit != fanTableEdit_) return;
                        fanTable_.clear();
                        for (const QJsonValue &v : a) fanTable_ << v.toInt();
                        updateFanTableLabel();
                        updateDirty();
                        setStatus((note.isEmpty() ? QString() : note + ' ') + tr("Fan curve captured."), theme::OK);
                    });
}

bool ScenesTab::saveCurrent() {
    if (!unlock::Manager::instance().unlocked()) { setStatus(tr("Unlock Centurion first."), theme::WARN); return false; }
    const Scene s = fromEditor();
    const auto current = scenes::load(s.name);
    if ((!current && QFileInfo::exists(scenes::dir() + '/' + s.name + ".json"))
        || (current && *current != loaded_)) {
        setStatus(tr("Scene '%1' changed on disk. Copy your edits to a new scene or reload before saving.").arg(s.name), theme::WARN);
        return false;
    }
    QString err;
    if (!scenes::save(s, &err)) { setStatus(tr("Could not save: %1").arg(err), theme::DANGER); return false; }
    loaded_ = s;
    bool listed = false;
    for (int i=0; i<list_->count(); ++i) {
        auto *it = list_->item(i);
        if (it->data(Qt::UserRole).toString() == s.name) { decorateCard(it,s); listed = true; }
    }
    if (!listed) { reloadList(s.name); reloadAuto(); }
    updateDirty();
    win_->shortcuts()->sync();
    updateShortcutNote();
    return true;
}

void ScenesTab::applyCurrent() {
    if (loaded_.name.isEmpty()) return;
    if (fromEditor() != loaded_) {
        if (!unlock::Manager::instance().unlocked()) {
            setStatus(tr("Unlock Centurion to save the scene changes before applying."), theme::WARN);
            return;
        }
        if (!saveCurrent()) return;
    } else if (!matchesDisk()) return;
    eng_->apply(loaded_.name);
}

/// The engine applies the scene file, Preview shows the editor. False when the file was changed outside meanwhile:
/// the user may reload it, and then applies what the editor shows.
bool ScenesTab::matchesDisk() {
    const auto current = scenes::load(loaded_.name);
    if (!current || *current == loaded_) return true;  // the engine reports a missing scene
    QMessageBox box(QMessageBox::Warning, tr("Scene changed on disk"),
                    tr("Scene '%1' changed on disk after it was opened here, so it would not be applied as shown. Reload it?").arg(loaded_.name),
                    QMessageBox::Cancel, this);
    auto *reload = box.addButton(tr("Reload"), QMessageBox::AcceptRole);
    box.setDefaultButton(reload);
    box.exec();
    if (box.clickedButton() != reload) return false;
    if (const auto latest = scenes::load(loaded_.name)) {
        setEditor(*latest);
        setStatus(tr("Scene '%1' was reloaded. Review it, then apply it again.").arg(loaded_.name), theme::WARN);
    }
    return false;
}

void ScenesTab::newScene(bool duplicate) {
    if (!duplicate && !loaded_.name.isEmpty() && fromEditor() != loaded_) {
        const auto choice = QMessageBox::question(this, tr("Unsaved changes"), tr("Save the changes to '%1' first?").arg(loaded_.name),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
        if (choice == QMessageBox::Cancel || (choice == QMessageBox::Save && !saveCurrent())) return;
    }
    bool ok = false;
    const QString title = duplicate ? tr("Duplicate scene") : tr("New scene");
    const QString name = QInputDialog::getText(this, title, tr("Scene name:"), QLineEdit::Normal,
                                               duplicate ? tr("%1 copy").arg(loaded_.name) : QString(), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!scenes::validName(name)) {
        QMessageBox::warning(this, title, tr("Use 1-64 characters: letters, digits, space, underscore or hyphen, starting with a letter or digit."));
        return;
    }
    if (scenes::names().contains(name)) { QMessageBox::warning(this, title, tr("A scene named '%1' already exists.").arg(name)); return; }
    Scene s = duplicate ? fromEditor() : Scene{};
    s.name = name;
    s.shortcut.clear();  // a copy does not take the same key
    QString err;
    if (!scenes::save(s, &err)) { setStatus(tr("Could not save: %1").arg(err), theme::DANGER); return; }
    loaded_ = {};  // no unsaved-changes prompt for the scene we are leaving (duplicate carries them)
    reloadList(name);
    reloadAuto();
    setStatus(duplicate ? tr("Duplicated as '%1'.").arg(name) : tr("Created '%1'. Pick what it should set, then Save.").arg(name), theme::OK);
}

void ScenesTab::deleteScene() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QString n = loaded_.name;
    if (scenes::locked(n)) { setStatus(tr("Unlock this scene first."),theme::WARN); return; }
    if (n.isEmpty()) return;
    // What still points at this scene. Scenes built on it (parent, layer) could no longer be applied: change them first.
    const auto readStudios = [] {
        QMap<QString, QJsonObject> studios;
        for (const QString &other : scenes::names())
            if (const auto s = scenes::load(other)) studios.insert(other, s->studio);
        return studios;
    };
    auto a = eng_->autoConfig();
    QList<std::pair<QString, QString>> rules;
    for (const auto &r : a.rules) rules.append({r.gameMode && r.process.isEmpty() ? QStringLiteral("GameMode") : r.process, r.scene});
    const auto deps = scenepolicy::dependents(n, readStudios(), rules, a.onAc, a.onBattery);
    const auto lines = [](const QList<scenepolicy::Reference> &refs) {
        QStringList out;
        for (const auto &r : refs) {
            switch (r.kind) {
            case scenepolicy::Ref::Parent: out << tr("%1: parent").arg(r.who); break;
            case scenepolicy::Ref::Layer: out << tr("%1: layer").arg(r.who); break;
            case scenepolicy::Ref::Workload: out << tr("%1: high load scene").arg(r.who); break;
            case scenepolicy::Ref::Rule: out << tr("Process rule: %1").arg(r.who); break;
            case scenepolicy::Ref::OnAc: out << tr("Automatic switching: on AC"); break;
            case scenepolicy::Ref::OnBattery: out << tr("Automatic switching: on battery"); break;
            }
        }
        return QStringLiteral("• ") + out.join(QStringLiteral("\n• "));
    };
    if (!deps.blocking.isEmpty()) {
        QMessageBox::warning(this, tr("Delete scene"),
                             tr("Scene '%1' cannot be deleted: these scenes are built on it and could no longer be applied. "
                                "Choose another parent or layer for them first.").arg(n) + QStringLiteral("\n\n") + lines(deps.blocking));
        return;
    }
    QString question = tr("Delete scene '%1'?\n\nThe profiles it refers to are kept.").arg(n);
    if (!deps.detachable.isEmpty())
        question += QStringLiteral("\n\n") + tr("These settings use it and will no longer refer to it:") + QStringLiteral("\n")
                    + lines(deps.detachable);
    if (QMessageBox::question(this, tr("Delete scene"), question, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    // The confirmation dialog runs an event loop. Do not overwrite a newer
    // automatic configuration with the snapshot shown in that dialog.
    if (a != eng_->autoConfig()) {
        reloadAuto();
        setStatus(tr("Automatic switching changed meanwhile. Review the scene and try deleting again."), theme::WARN);
        return;
    }
    // Nor delete a scene that another one was built on meanwhile. The check and the removal need no lock: no event
    // loop runs between them, and the editor, the import and the first-run wizard save scenes on this thread.
    const auto studios = readStudios();
    if (scenepolicy::dependents(n, studios, rules, a.onAc, a.onBattery) != deps) {
        setStatus(tr("The scenes that use '%1' changed meanwhile. Review them and try deleting again.").arg(n), theme::WARN);
        return;
    }
    const auto original = a;
    bool detached = false;
    // Detach automatic switching first: if that is refused, the scene stays and nothing points at a missing file.
    const auto before = a.rules.size();
    a.rules.erase(std::remove_if(a.rules.begin(), a.rules.end(), [&n](const scenes::Rule &r) { return r.scene == n; }), a.rules.end());
    if (a.onAc == n || a.onBattery == n || a.rules.size() != before) {
        if (a.onAc == n) a.onAc.clear();
        if (a.onBattery == n) a.onBattery.clear();
        if (QString err; !eng_->setAuto(a, &err)) {
            setStatus(tr("Could not delete scene '%1': automatic switching still uses it (%2).").arg(n, err), theme::DANGER);
            return;
        }
        detached = true;
    }
    if (!scenes::remove(n)) {
        QString message = tr("Could not delete scene '%1'.").arg(n);
        if (detached) {
            QString err;
            if (!eng_->setAuto(original, &err))
                message += QLatin1Char(' ') + tr("Could not restore automatic switching: %1").arg(err);
        }
        reloadAuto();
        reloadList();
        setStatus(message, theme::DANGER);
        return;
    }
    QStringList kept;  // locked scenes keep their (now unused) high load reference
    for (auto it = studios.cbegin(); it != studios.cend(); ++it) {
        if (it.key() == n || it.value().value("workload").toString() != n) continue;
        auto s = scenes::load(it.key());
        if (!s) continue;
        s->studio.remove("workload");
        if (!scenes::save(*s)) kept << it.key();
    }
    ++editorRevision_;
    win_->shortcuts()->sync();
    win_->optimize()->forgetGameScene(n);
    loaded_ = {};
    reloadList();
    reloadAuto();
    if (kept.isEmpty()) setStatus(tr("Deleted '%1'.").arg(n));
    else setStatus(tr("Deleted '%1'. Locked scenes still name it as their high load scene: %2").arg(n, kept.join(", ")), theme::WARN);
}

void ScenesTab::reloadAuto() {
    filling_ = true;
    const auto a = eng_->autoConfig();
    const QStringList names = scenes::names();
    for (auto [c, sel] : {std::pair{onAc_, a.onAc}, std::pair{onBattery_, a.onBattery}}) {
        c->clear();
        c->addItem(tr("— leave as is"), QString());
        for (const QString &n : names) c->addItem(presetstorage::label(n), n);
        if (!sel.isEmpty() && c->findData(sel) < 0) c->addItem(tr("%1 (missing)").arg(sel), sel);
        c->setCurrentIndex(std::max(0, c->findData(sel)));
    }
    auto_->setChecked(a.enabled);
    resume_->setChecked(a.onResume);
    resume_->setEnabled(a.enabled);
    onAc_->setEnabled(!names.isEmpty());
    onBattery_->setEnabled(!names.isEmpty());
    filling_ = false;
}

void ScenesTab::storeAuto() {
    scenes::Auto a = eng_->autoConfig();  // keeps the pause state
    a.enabled = auto_->isChecked();
    a.onResume = resume_->isChecked();
    a.onAc = onAc_->currentData().toString();
    a.onBattery = onBattery_->currentData().toString();
    QString err;
    if (!eng_->setAuto(a, &err)) {
        reloadAuto();
        setStatus(tr("Could not save the automatic switching setting: %1").arg(err), theme::DANGER);
        return;
    }
    if (a.enabled && a.onAc.isEmpty() && a.onBattery.isEmpty()) setStatus(tr("Pick a scene for AC and/or battery."), theme::WARN);
    reloadList(loaded_.name);
    updatePowerLabel();
}

/// Saves rules whose scenes may be "profile:<power profile>": a plain scene is made for each of those.
bool ScenesTab::storeRules(scenes::Auto a, bool applyAc, QString *err) {
    QHash<QString, QString> created;
    const auto resolve = [&](const QString &value) -> QString {
        if (!value.startsWith(QLatin1String("profile:"))) return value;
        if (created.contains(value)) return created.value(value);
        Scene scene;
        scene.platformProfile = value.mid(8);
        const QString name = QStringLiteral("Power profile ") + scene.platformProfile;
        scene.name = name;
        const QStringList taken = scenes::names();
        for (int i = 2; taken.contains(scene.name); ++i) scene.name = name + QStringLiteral(" %1").arg(i);
        if (!scenes::save(scene, err)) return {};
        created.insert(value, scene.name);
        return scene.name;
    };
    a.onAc = resolve(a.onAc);
    for (auto &rule : a.rules) {
        if (!err->isEmpty()) break;
        rule.scene = resolve(rule.scene);
    }
    if (err->isEmpty() && eng_->setAuto(a, err, applyAc)) return true;
    for (const auto &name : std::as_const(created)) scenes::remove(name);
    return false;
}

void ScenesTab::editRules() {
    const auto original = eng_->autoConfig();
    if (theme::experimentalEnabled()) {
        const auto store = [this](const scenes::Auto &a, QString *err) { return storeRules(a, false, err); };
        if (SceneRulesDialog(win_, eng_, store, this).exec() == QDialog::Accepted) rulesSaved();
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("sceneAppRules"));
    dlg.setWindowTitle(tr("Automatic app and game rules"));
    dlg.resize(790, 440);
    auto *layout = new QVBoxLayout(&dlg);
    auto *about = muted(tr("On AC power the first matching rule applies its scene. When the app closes, the scene that was active before is applied again. "
                           "GameMode matches games that request Feral GameMode. Select a row by its number to move or remove it."));
    about->setWordWrap(true);
    layout->addWidget(about);
    auto *enable = new QCheckBox(tr("Use these rules"));
    enable->setChecked(original.rulesEnabled);
    layout->addWidget(enable);
    auto *acRow = new QHBoxLayout;
    auto *baseline = new QComboBox;
    acRow->addWidget(new QLabel(tr("AC scene")));
    acRow->addWidget(baseline, 1);
    auto *applyAc = new QCheckBox(tr("Activate the AC scene now"));
    applyAc->setToolTip(tr("Applies the selected AC scene using the normal automatic switching checks."));
    acRow->addWidget(applyAc);
    layout->addLayout(acRow);
    const auto updateApply = [this, on = original.enabled, applyAc] {
        const bool eligible = on && eng_->powerSource().value_or(false) && !eng_->paused();
        applyAc->setEnabled(eligible);
        if (!eligible) applyAc->setChecked(false);
    };
    connect(eng_, &SceneEngine::pausedChanged, &dlg, updateApply);
    connect(eng_, &SceneEngine::powerSourceChanged, &dlg, updateApply);
    updateApply();

    QStringList offered = win_->home()->offeredProfiles();
    const QStringList known = offered;
    offered.removeAll(QStringLiteral("custom"));
    const QStringList names = scenes::names();
    QList<QPair<QString, QString>> choices;
    QSet<QString> availableProfiles;
    for (const auto &name : names) {
        const auto draft = scenes::load(name);
        const auto scene = draft ? scenes::resolve(*draft) : std::nullopt;
        if (!scene) continue;
        const QString &profile = scene->platformProfile;
        choices.append({profile.isEmpty() ? name : !known.contains(profile) ? tr("%1 (%2, not available here)").arg(name, HomeTab::profileLabel(profile))
                                                                            : tr("%1 (%2)").arg(name, HomeTab::profileLabel(profile)), name});
        availableProfiles.insert(profile);
    }
    for (const auto &profile : offered)
        if (!availableProfiles.contains(profile))
            choices.append({tr("Create a %1 scene").arg(HomeTab::profileLabel(profile)), QStringLiteral("profile:") + profile});
    const auto fillScenes = [&](QComboBox *combo, const QString &selected) {
        combo->addItem(tr("Choose a scene…"), QString());
        for (const auto &[label, value] : choices) combo->addItem(label, value);
        if (!selected.isEmpty() && combo->findData(selected) < 0)
            combo->addItem(tr("%1 (unavailable for rules)").arg(selected), selected);
        combo->setCurrentIndex(std::max(0, combo->findData(selected)));
    };
    fillScenes(baseline, original.onAc);

    auto *table = new QTableWidget(0, 3);
    table->setHorizontalHeaderLabels({tr("When"), tr("Process"), tr("Use this scene")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table, 1);
    const auto processes = std::make_shared<QStringList>();
    const auto append = [&](const scenes::Rule &rule, int kind = -1) {
        const int row = table->rowCount();
        table->insertRow(row);
        auto *when = new QComboBox;
        when->addItems({tr("Any GameMode game"), tr("An app is running"), tr("A specific GameMode game")});
        auto *process = new QComboBox;
        process->setEditable(true);
        process->setInsertPolicy(QComboBox::NoInsert);
        process->setToolTip(tr("Pick a running process or enter its exact Linux process name (up to 15 UTF-8 bytes)."));
        process->addItems(*processes);
        process->setEditText(rule.process);
        auto *target = new QComboBox;
        fillScenes(target, rule.scene);
        when->setCurrentIndex(kind >= 0 ? kind : rule.gameMode ? (rule.process.isEmpty() ? 0 : 2) : 1);
        process->setEnabled(when->currentIndex() != 0);
        connect(when, &QComboBox::currentIndexChanged, process, [process](int i) { process->setEnabled(i != 0); });
        table->setCellWidget(row, 0, when);
        table->setCellWidget(row, 1, process);
        table->setCellWidget(row, 2, target);
    };
    const auto read = [table](int row) {
        const int kind = static_cast<QComboBox *>(table->cellWidget(row, 0))->currentIndex();
        return scenes::Rule{kind == 0 ? QString() : static_cast<QComboBox *>(table->cellWidget(row, 1))->currentText().trimmed(),
                            static_cast<QComboBox *>(table->cellWidget(row, 2))->currentData().toString(), kind != 1};
    };
    for (const auto &rule : original.rules) append(rule);
    if (original.rules.isEmpty()) append({{}, {}, true});
    table->setCurrentCell(0, 0);

    const QPointer<QDialog> dialog(&dlg);
    QThreadPool::globalInstance()->start([dialog, table, processes] {
        auto names = scenes::runningRuleProcesses();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [dialog, table, processes, names = std::move(names)]() mutable {
            if (!dialog) return;
            *processes = std::move(names);
            for (int row = 0; row < table->rowCount(); ++row) {
                auto *combo = static_cast<QComboBox *>(table->cellWidget(row, 1));
                const QString value = combo->currentText();
                combo->addItems(*processes);
                combo->setEditText(value);
            }
        }, Qt::QueuedConnection);
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto *add = buttons->addButton(tr("Add rule"), QDialogButtonBox::ActionRole);
    auto *remove = buttons->addButton(tr("Remove rule"), QDialogButtonBox::ActionRole);
    auto *up = buttons->addButton(tr("Move up"), QDialogButtonBox::ActionRole);
    auto *down = buttons->addButton(tr("Move down"), QDialogButtonBox::ActionRole);
    const auto updateButtons = [=] {
        const int row = table->currentRow();
        add->setEnabled(table->rowCount() < 32);
        remove->setEnabled(row >= 0);
        up->setEnabled(row > 0);
        down->setEnabled(row >= 0 && row + 1 < table->rowCount());
    };
    connect(table, &QTableWidget::currentCellChanged, &dlg, updateButtons);
    connect(add, &QPushButton::clicked, &dlg, [&] {
        append({{}, {}, true});
        table->selectRow(table->rowCount() - 1);
        updateButtons();
    });
    connect(remove, &QPushButton::clicked, &dlg, [&] { table->removeRow(table->currentRow()); updateButtons(); });
    const auto move = [&](int offset) {
        const int from = table->currentRow(), to = from + offset;
        if (from < 0 || to < 0 || to >= table->rowCount()) return;
        QList<QPair<scenes::Rule, int>> draft;
        for (int row = 0; row < table->rowCount(); ++row)
            draft.append({read(row), static_cast<QComboBox *>(table->cellWidget(row, 0))->currentIndex()});
        draft.move(from, to);
        table->setRowCount(0);
        for (const auto &[rule, kind] : draft) append(rule, kind);
        table->setCurrentCell(to, 0);
    };
    connect(up, &QPushButton::clicked, &dlg, [&] { move(-1); });
    connect(down, &QPushButton::clicked, &dlg, [&] { move(1); });
    updateButtons();
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        auto a = eng_->autoConfig();
        a.rulesEnabled = enable->isChecked();
        a.rules.clear();
        const QString ac = baseline->currentData().toString();
        const auto usable = [&](const QString &value) {
            if (value.startsWith(QLatin1String("profile:"))) return offered.contains(value.mid(8));
            const auto scene = scenes::load(value);
            return scene && scenes::resolve(*scene).has_value();
        };
        const auto warn = [&](const QString &text) { QMessageBox::warning(&dlg, tr("Automatic app and game rules"), text); };
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto rule = read(row);
            const auto when = static_cast<QComboBox *>(table->cellWidget(row, 0))->currentIndex();
            if (rule.scene.isEmpty() && rule.process.trimmed().isEmpty()) continue;  // never filled in
            if ((when != 0 && rule.process.trimmed().isEmpty()) || rule.process.toUtf8().size() > 15 ||
                rule.process.contains(QLatin1Char('\n')) || !usable(rule.scene)) {
                table->selectRow(row);
                warn(tr("Rule %1 needs a saved scene and, when required, an exact process name of at most 15 UTF-8 bytes.").arg(row + 1));
                return;
            }
            if (std::any_of(a.rules.cbegin(), a.rules.cend(), [&rule](const scenes::Rule &earlier) {
                    return earlier.gameMode == rule.gameMode && (earlier.process == rule.process || (rule.gameMode && earlier.process.isEmpty()));
                })) {
                table->setCurrentCell(row, 0);
                warn(tr("Rule %1 is covered by an earlier rule. Move it above the general rule or remove the duplicate.").arg(row + 1));
                return;
            }
            a.rules << rule;
        }
        QString err;
        a.onAc = ac;
        if (storeRules(a, applyAc->isChecked(), &err)) {
            dlg.accept();
            return;
        }
        warn(tr("Could not save rules: %1").arg(err));
    });
    if (dlg.exec() == QDialog::Accepted) rulesSaved();
}

void ScenesTab::rulesSaved() {
    reloadAuto();
    reloadList(loaded_.name);
    updatePowerLabel();
    setStatus(tr("Automatic scene rules saved."), theme::OK);
}

void ScenesTab::updatePowerLabel() {
    const auto ac = eng_->powerSource();
    const QString active = eng_->active();
    QString t = !ac ? tr("Power source: unknown (no charger or battery reported)")
                    : *ac ? tr("Now on AC power") : tr("Now on battery");
    if (!active.isEmpty()) t += QStringLiteral("  ·  ") + tr("active scene: %1").arg(active);
    // Temperature control shows nowhere else that it lowered the profile.
    if (const auto cooling = eng_->coolingProfile(); applyCard_ && !cooling.isEmpty())
        t += QStringLiteral("  ·  ") + tr("cooling: %1 for now").arg(HomeTab::profileLabel(cooling));
    power_->setText(t);
    if (!rulesNote_) return;
    const auto a = eng_->autoConfig();
    if (a.rules.isEmpty()) rulesNote_->setText(tr("Apply a scene while an app or game runs."));
    else {
        rulesNote_->setText(tr("%n rule(s)", nullptr, a.rules.size()) + QStringLiteral(" · ") + eng_->ruleStatusText());
    }
    if (!applyCard_) return;
    // Experimental: the remark only when there is a rule; the rules themselves in the key's tooltip.
    rulesNote_->setVisible(!a.rules.isEmpty());
    QStringList list{tr("On AC power, applies a scene while an app or game runs and the scene before it when the app closes.")};
    for (const auto &r : a.rules)
        list << (!r.gameMode ? tr("An app is running") : r.process.isEmpty() ? tr("Any GameMode game") : tr("A specific GameMode game"))
                    + (r.process.isEmpty() ? QString() : QStringLiteral(" · ") + r.process) + QStringLiteral(" → ") + r.scene;
    rules_->setToolTip(list.join(QLatin1Char('\n')));
}

void ScenesTab::setStatus(const QString &msg, const char *color) {
    status_->setText(msg);
    if (applyCard_) status_->setVisible(!msg.isEmpty());
    theme::setLiveSheet(status_, [color] { return QStringLiteral("color:%1; background:transparent;").arg(color ? color : theme::FG_DIM); });
}

void ScenesTab::syncActivity() {
    apply_->setEnabled(!state_->applying_ && list_->count() > 0);
    setStatus(state_->status_, state_->statusColor_);
    syncLastApply();
}

void ScenesTab::syncLastApply() {
    if (applyCard_) { lastApply_->setText(state_->lastApply_); applyCard_->show(*state_); return; }
    lastApply_->setText(state_->lastApply_);
    lastApply_->setVisible(!state_->lastApply_.isEmpty());
}

void SceneTabState::updateLastApply(const QString &scene) {
    using namespace sceneapplysummary;
    const auto &sum = engine_->lastComponents();
    QStringList rows;
    steps_.clear();
    rejected_.clear();
    stepsHead_ = QStringLiteral("<b>%1</b> · %2 · %3").arg(scene.toHtmlEscaped(), QTime::currentTime().toString(QStringLiteral("HH:mm")), engine_->lastTrigger().toHtmlEscaped());
    for (const auto &c : sum.items()) {
        const auto b = bucket(c.state);
        if (c.state == "not_needed") continue;
        const char *color = b == Bucket::Applied ? theme::OK : b == Bucket::Failed ? theme::DANGER : theme::WARN;
        const QString mark = b == Bucket::Applied ? QStringLiteral("✓") : b == Bucket::Failed ? QStringLiteral("✗")
                           : b == Bucket::Deferred ? QStringLiteral("⏳") : QStringLiteral("–");
        const QString full = QString::fromStdString(c.detail), detail = shortened(full);
        steps_.append({scenes::stepLabel(QString::fromStdString(c.step)), QString::fromStdString(c.state), scenes::outcomeLabel(QString::fromStdString(c.state)), full.left(16384)});
        rows << QStringLiteral("<span style='color:%1'>%2</span> %3 — %4%5")
                    .arg(QLatin1String(color), mark, scenes::stepLabel(QString::fromStdString(c.step)).toHtmlEscaped(),
                         scenes::outcomeLabel(QString::fromStdString(c.state)).toHtmlEscaped(),
                         detail.isEmpty() ? QString() : QStringLiteral(": ") + detail.toHtmlEscaped());
    }
    QString head = ScenesTab::tr("<b>Last apply:</b> %1 · Trigger: %2").arg(scene.toHtmlEscaped(), engine_->lastTrigger().toHtmlEscaped());
    if (sum.mixed())
        head += QStringLiteral("<br>") + ScenesTab::tr("%1 successful steps, %2 failed. See Execution Log for recovery results.")
                                             .arg(sum.count(Bucket::Applied)).arg(sum.count(Bucket::Failed));
    if (rows.isEmpty()) lastApply_ = head;
    else lastApply_ = head + QStringLiteral("<br>") + rows.join(QStringLiteral("<br>"));
}

#include "scenestudioeditor.inc"
