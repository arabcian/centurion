#include "fancurvedialog.h"
#include "dither.h"
#include "onscreen.h"
#include "refreshrate.h"
#include "fanassist.h"
#include "glyphs.h"
#include "hometab.h"
#include "pageparts.h"
#include "platformprofile.h"
#include "privileged.h"
#include "sysinfo.h"
#include "theme.h"
#include "unlock.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPointer>
#include <QThreadPool>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

// Unprivileged hint only: the LENOVO_FAN_METHOD WMI block exists. The helper then
// proves the machine answers Fan_Get_Table sanely before anything is written.
bool fanCurveSupported() {
    return !QDir(QStringLiteral("/sys/bus/wmi/devices"))
                .entryList({QStringLiteral("92549549-4BDE-4F06-AC04-CE8BF898DBAA*")},
                           QDir::Dirs | QDir::NoDotAndDotDot | QDir::System).isEmpty();
}

static const QVector<int> STOCK = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
static constexpr int NEVER_C = 127;  // a step this fan's sensor does not reach

namespace fancurve {
int floorOf(int step) { return step == 7 ? 3 : step == 8 ? 5 : step == 9 ? 7 : 1; }

QVector<int> legal(QVector<int> levels) {
    for (int s = 0; s < levels.size(); ++s) {
        levels[s] = std::clamp(levels[s], floorOf(s), 10);
        if (s) levels[s] = std::max(levels[s], levels[s - 1]);
    }
    return levels;
}

bool valid(const QVector<int> &levels) { return levels.size() == 10 && legal(levels) == levels; }

QVector<int> fromText(const QString &text) {
    static const QRegularExpression number(QStringLiteral("\\d+")), other(QStringLiteral("[^\\d\\s,;:·|/\\[\\](){}-]"));
    if (text.size() > 200 || text.contains(other)) return {};
    QVector<int> out;
    for (auto it = number.globalMatch(text); it.hasNext() && out.size() <= 10;) out << it.next().captured().toInt();
    return valid(out) ? out : QVector<int>();
}

int hottestFan(const QVector<FanCurveFan> &fans) {
    int found = -1, best = -1;
    for (int i = 0; i < fans.size(); ++i) {
        if (fans[i].temp.size() != 10) continue;
        int top = 0;
        for (int t : fans[i].temp) if (t < NEVER_C) top = std::max(top, t);
        if (top > best) { best = top; found = i; }
    }
    return found;
}
}  // namespace fancurve

// ── curve widget ────────────────────────────────────────────────────────────

FanCurveWidget::FanCurveWidget(QWidget *parent) : QWidget(parent) {
    setAccessibleName(tr("Fan curve editor"));
    setMinimumSize(420, 220);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
}

void FanCurveWidget::setLevels(const QVector<int> &l) {
    if (l.size() != 10) return;
    if (l != levels_) { undo_.clear(); redo_.clear(); }
    levels_ = l;
    update();
}

void FanCurveWidget::setDraft(const QVector<int> &l) {
    if (l.size() != 10 || l == levels_) return;
    const auto before = levels_;
    levels_ = l;
    remember(before);
    update();
    Q_EMIT changed();
}

void FanCurveWidget::remember(const QVector<int> &before) {
    if (before == levels_) return;
    undo_.append(before);
    if (undo_.size() > 100) undo_.removeFirst();
    redo_.clear();
}

void FanCurveWidget::undo() {
    if (undo_.isEmpty() || drag_ >= 0) return;
    redo_.append(levels_);
    levels_ = undo_.takeLast();
    update();
    Q_EMIT changed();
}

void FanCurveWidget::redo() {
    if (redo_.isEmpty() || drag_ >= 0) return;
    undo_.append(levels_);
    levels_ = redo_.takeLast();
    update();
    Q_EMIT changed();
}

QVector<int> FanCurveWidget::shifted(int by) const {
    QVector<int> l = levels_;
    for (int &x : l) x += by;
    return fancurve::legal(l);
}

void FanCurveWidget::setLive(std::optional<double> celsius) {
    if (live_ == celsius) return;
    live_ = celsius;
    update();
}

void FanCurveWidget::setReadOnly(bool on) {
    readOnly_ = on;
    setFocusPolicy(on ? Qt::NoFocus : Qt::StrongFocus);
    setMouseTracking(!on);
    update();
}

QVector<int> FanCurveWidget::columns(int width, int gutter) {
    QVector<int> x;
    for (int i = 0; i <= 10; ++i) x << gutter + int(std::lround((width - 2.0 * gutter) * i / 10));
    return x;
}

QRectF FanCurveWidget::plot() const {
    if (!theme::experimentalEnabled()) return QRectF(rect()).adjusted(44, 14, -16, -30);
    const int line = fontMetrics().height();
    return QRectF(rect()).adjusted(gutter_, line + theme::GAP_M, -gutter_, -(line + theme::GAP_S));
}

QPointF FanCurveWidget::pos(int step, int level) const {
    const QRectF p = plot();
    if (!theme::experimentalEnabled()) return {p.left() + p.width() * step / 9.0, p.bottom() - p.height() * (level - 1) / 9.0};
    const double inset = 14;  // the top and the bottom points stay whole
    return {p.left() + p.width() * (step + 0.5) / 10, p.bottom() - inset - (p.height() - 2 * inset) * (level - 1) / 9.0};
}

int FanCurveWidget::levelAt(double y) const {
    const double low = pos(0, 1).y(), high = pos(0, 10).y();
    return std::clamp(int(std::lround(1 + 9.0 * (low - y) / (low - high))), 1, 10);
}

int FanCurveWidget::stepAt(double x) const {
    const double first = pos(0, 1).x(), last = pos(9, 1).x();
    return std::clamp(int(std::lround(9.0 * (x - first) / (last - first))), 0, 9);
}

// Keeps the curve non-decreasing: raising a point lifts the ones to its right,
// lowering it drops the ones to its left (the EC rejects nothing, so we must).
void FanCurveWidget::setPoint(int step, int level) {
    level = std::clamp(level, fancurve::floorOf(step), 10);
    if (levels_[step] == level) return;
    levels_[step] = level;
    for (int j = step + 1; j < 10; ++j) levels_[j] = std::max(levels_[j], level);
    for (int j = step - 1; j >= 0; --j) levels_[j] = std::min(levels_[j], level);
    update();
    Q_EMIT changed();
}

void FanCurveWidget::hover(int step) {
    if (hover_ == step) return;
    hover_ = step;
    update();
    Q_EMIT stepChanged(currentStep());
}

void FanCurveWidget::mousePressEvent(QMouseEvent *e) {
    if (!isEnabled() || readOnly_ || e->button() != Qt::LeftButton) return;
    dragStart_ = levels_;
    drag_ = step_ = stepAt(e->position().x());
    hover(drag_);
    setPoint(drag_, levelAt(e->position().y()));
    update();
}

void FanCurveWidget::mouseMoveEvent(QMouseEvent *e) {
    if (readOnly_) return;
    if (drag_ >= 0) setPoint(drag_, levelAt(e->position().y()));
    else hover(stepAt(e->position().x()));
}

void FanCurveWidget::mouseReleaseEvent(QMouseEvent *) {
    if (drag_ < 0) return;
    drag_ = -1;
    remember(dragStart_);
    update();
    Q_EMIT changed();  // undo is possible now
}

void FanCurveWidget::leaveEvent(QEvent *e) {
    QWidget::leaveEvent(e);
    if (drag_ < 0) hover(-1);
}

void FanCurveWidget::keyPressEvent(QKeyEvent *e) {
    const auto choose = [this](int step) {
        step_ = std::clamp(step, 0, 9);
        hover_ = -1;
        update();
        Q_EMIT stepChanged(step_);
    };
    const auto level = [this](int to) {
        const auto before = levels_;
        hover_ = -1;
        setPoint(step_, to);
        remember(before);
        if (before != levels_) Q_EMIT changed();
    };
    switch (readOnly_ ? 0 : e->key()) {
    case Qt::Key_Left: choose(step_ - 1); break;
    case Qt::Key_Right: choose(step_ + 1); break;
    case Qt::Key_Home: choose(0); break;
    case Qt::Key_End: choose(9); break;
    case Qt::Key_Up: level(levels_[step_] + 1); break;
    case Qt::Key_Down: level(levels_[step_] - 1); break;
    case Qt::Key_PageUp: setDraft(shifted(1)); break;
    case Qt::Key_PageDown: setDraft(shifted(-1)); break;
    default: QWidget::keyPressEvent(e);
    }
}

void FanCurveWidget::focusInEvent(QFocusEvent *e) {
    QWidget::focusInEvent(e);
    update();
    Q_EMIT stepChanged(currentStep());
}

void FanCurveWidget::focusOutEvent(QFocusEvent *e) {
    QWidget::focusOutEvent(e);
    update();
    Q_EMIT stepChanged(currentStep());
}

void FanCurveWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (theme::experimentalEnabled()) paintStudio(p);
    else paintClassic(p);
}

void FanCurveWidget::paintClassic(QPainter &p) {
    const QRectF r = plot();
    p.fillRect(rect(), QColor(theme::BG1));
    p.setPen(QPen(QColor(theme::BORDER), 1));
    for (int i = 0; i < 10; ++i) {
        const QPointF a = pos(0, i + 1), b = pos(9, i + 1);
        p.drawLine(QPointF(r.left(), a.y()), QPointF(r.right(), b.y()));
        const QPointF c = pos(i, 1);
        p.drawLine(QPointF(c.x(), r.top()), QPointF(c.x(), r.bottom()));
    }
    p.setPen(QColor(theme::MUTED));
    for (int i = 1; i <= 10; ++i)
        p.drawText(QRectF(0, pos(0, i).y() - 8, 38, 16), Qt::AlignRight | Qt::AlignVCenter, QString::number(i));
    for (int s = 0; s < 10; ++s)
        p.drawText(QRectF(pos(s, 1).x() - 20, r.bottom() + 6, 40, 16), Qt::AlignCenter, QString::number(s));
    p.drawText(QRectF(r.left(), r.bottom() + 14, r.width(), 16), Qt::AlignRight, tr("temperature step →"));

    if (hardware_.size() == 10) {
        QPolygonF ref;
        for (int s = 0; s < 10; ++s) ref << pos(s, hardware_[s]);
        p.setPen(QPen(QColor(theme::MUTED), 2, Qt::DashLine));
        p.drawPolyline(ref);
    }
    const QColor accent(theme::ACCENT);
    QPolygonF line;
    for (int s = 0; s < 10; ++s) line << pos(s, levels_[s]);
    p.setPen(QPen(accent, 2.5));
    p.drawPolyline(line);
    p.setBrush(accent);
    p.setPen(QPen(QColor(theme::BG0), 1.5));
    const int near = hasFocus() ? step_ : drag_;
    for (int s = 0; s < 10; ++s) p.drawEllipse(line[s], near == s ? 7 : 5.5, near == s ? 7 : 5.5);
}

void FanCurveWidget::paintStudio(QPainter &p) {
    using dials::alpha;
    using dials::token;
    const QRectF r = plot();
    const bool light = dials::light();
    if (!isEnabled()) p.setOpacity(0.55);
    const QColor accent = token(theme::ACCENT), text = token(theme::FG), dim = token(theme::FG_DIM), muted = token(theme::MUTED);
    const int line = fontMetrics().height();
    QFont small = font();
    small.setPointSizeF(std::max(7.0, font().pointSizeF() - 1));

    QPainterPath well;
    well.addRoundedRect(r, 14, 14);
    p.fillPath(well, dials::pit());
    p.setPen(QPen(alpha(text, light ? 0.16 : 0.10), 1));
    p.drawPath(well);
    p.save();
    p.setClipPath(well);

    // The column the pointer or the keyboard is on, through the whole height: the table below lights the same one.
    const int near = drag_ >= 0 ? drag_ : currentStep();
    const double column = r.width() / 10;
    if (near >= 0) p.fillRect(QRectF(r.left() + near * column, r.top(), column, r.height()), alpha(accent, light ? 0.12 : 0.10));
    p.setPen(QPen(alpha(text, light ? 0.10 : 0.07), 1));
    for (int l = 1; l <= 10; ++l) p.drawLine(QPointF(r.left(), pos(0, l).y()), QPointF(r.right(), pos(0, l).y()));

    // Under these levels the helper writes nothing: the three hottest steps keep a floor.
    const QColor danger = token(theme::DANGER);
    for (int s = 7; s < 10; ++s) {
        const double top = (pos(s, fancurve::floorOf(s)).y() + pos(s, fancurve::floorOf(s) - 1).y()) / 2;
        const QRectF zone(r.left() + s * column, top, column, r.bottom() - top);
        p.fillRect(zone, alpha(danger, light ? 0.12 : 0.10));
        p.fillRect(zone, QBrush(alpha(danger, light ? 0.30 : 0.26), Qt::BDiagPattern));
        p.setPen(QPen(alpha(danger, 0.55), 1));
        p.drawLine(zone.topLeft(), zone.topRight());
    }

    QPolygonF points;
    for (int s = 0; s < 10; ++s) points << pos(s, levels_[s]);
    // The first and the last level hold beyond the ends.
    QPainterPath curve(QPointF(r.left(), points.first().y()));
    for (const QPointF &at : std::as_const(points)) curve.lineTo(at);
    curve.lineTo(r.right(), points.last().y());
    QPainterPath area = curve;
    area.lineTo(r.right(), r.bottom());
    area.lineTo(r.left(), r.bottom());
    area.closeSubpath();
    dither::fill(p, area, r.top(), r.bottom(), alpha(accent, light ? 0.34 : 0.30), alpha(accent, 0.03), theme::ground());

    if (hardware_.size() == 10 && hardware_ != levels_) {
        QPainterPath stored(QPointF(r.left(), pos(0, hardware_[0]).y()));
        for (int s = 0; s < 10; ++s) stored.lineTo(pos(s, hardware_[s]));
        stored.lineTo(r.right(), pos(9, hardware_[9]).y());
        p.strokePath(stored, QPen(dim, 1.6, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    }

    // Where the temperature is now, on the steps of the fan under the chart.
    double liveX = -1;
    if (live_ && axis_ && axis_->temp.size() == 10) {
        const auto &t = axis_->temp;
        liveX = r.left() + 6;
        for (int s = 0; s < 10 && t[s] < NEVER_C && *live_ >= t[s]; ++s) {
            const bool next = s < 9 && t[s + 1] < NEVER_C && t[s + 1] > t[s];
            liveX = pos(s, 1).x() + (next ? column * std::clamp((*live_ - t[s]) / (t[s + 1] - t[s]), 0.0, 1.0) : 0);
        }
        p.setPen(QPen(token(theme::INFO), 1.6, Qt::DotLine));
        p.drawLine(QPointF(liveX, r.top()), QPointF(liveX, r.bottom()));
    }
    dials::glow(p, curve, isEnabled() ? accent : muted, 2.4, 0.8);
    p.restore();

    for (int s = 0; s < 10; ++s) {
        const bool hot = s == near && !readOnly_;
        const double size = hot ? 7.5 : 5.5;
        if (hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(alpha(accent, 0.28));
            p.drawEllipse(points[s], size + 6, size + 6);
        }
        p.setBrush(isEnabled() ? accent : muted);
        p.setPen(QPen(light ? QColor(Qt::white) : token(theme::BG0), 2));
        p.drawEllipse(points[s], size, size);
        if (!hot) continue;
        // The level itself, in a bubble that stays inside the chart.
        const QString label = tr("Level %1").arg(levels_[s]);
        QFont strong = font();
        strong.setWeight(QFont::DemiBold);
        const QFontMetrics fm(strong);
        const QSizeF box(fm.horizontalAdvance(label) + 20, fm.height() + 8);
        const bool below = points[s].y() - box.height() - 18 < r.top();
        QRectF bubble(points[s].x() - box.width() / 2, below ? points[s].y() + 16 : points[s].y() - box.height() - 16, box.width(), box.height());
        bubble.moveLeft(std::clamp(bubble.left(), r.left() + 4, r.right() - box.width() - 4));
        p.setBrush(token(theme::BG2));
        p.setPen(QPen(alpha(accent, 0.8), 1));
        p.drawRoundedRect(bubble, 10, 10);
        p.setFont(strong);
        p.setPen(text);
        p.drawText(bubble, Qt::AlignCenter, label);
        p.setFont(font());
    }

    // Both sides carry a scale: the level at the left, what it means for the fan of this axis at the right.
    const QRectF left(0, 0, r.left() - 10, line), right(r.right() + 10, 0, width() - r.right() - 10, line);
    p.setFont(small);
    for (int l = 1; l <= 10; ++l) {
        const double y = pos(0, l).y() - line / 2.0;
        p.setPen(dim);
        p.drawText(left.translated(0, y), Qt::AlignRight | Qt::AlignVCenter, QString::number(l));
        if (axis_ && axis_->rpm.size() == 10) p.drawText(right.translated(0, y), Qt::AlignLeft | Qt::AlignVCenter, QString::number(axis_->rpm[l - 1]));
    }
    p.setPen(muted);
    p.drawText(left, Qt::AlignRight | Qt::AlignVCenter, tr("Level"));
    if (axis_) p.drawText(right, Qt::AlignLeft | Qt::AlignVCenter, tr("RPM"));
    for (int s = 0; s < 10; ++s) {
        const bool reached = axis_ && axis_->temp.size() == 10 && axis_->temp[s] < NEVER_C;
        p.setPen(s == near && !readOnly_ ? text : dim);
        p.drawText(QRectF(r.left() + s * column, r.bottom() + theme::GAP_XS, column, line), Qt::AlignCenter,
                   !axis_ ? tr("Step %1").arg(s) : reached ? tr("%1 °C").arg(axis_->temp[s]) : QStringLiteral("—"));
    }
    if (liveX >= 0) {
        const QString now = tr("CPU %1 °C now").arg(std::lround(*live_));
        const double wide = p.fontMetrics().horizontalAdvance(now) + 4;
        p.setPen(token(theme::INFO));
        p.drawText(QRectF(std::clamp(liveX - wide / 2, r.left(), r.right() - wide), 0, wide, line), Qt::AlignCenter, now);
    }
    if (hasFocus() && !readOnly_) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(alpha(accent, 0.8), 1.4));
        p.drawRoundedRect(r, 14, 14);
    }
}

// ── dialog ──────────────────────────────────────────────────────────────────

FanCurveDialog::FanCurveDialog(const QString &helper, const QString &profile, QWidget *parent)
    : QDialog(parent), helper_(helper) {
    setWindowTitle(tr("Fan Curve (Custom Mode)"));
    setAttribute(Qt::WA_DeleteOnClose);

    curve_ = new FanCurveWidget;
    table_ = new QTableWidget;
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionMode(QAbstractItemView::NoSelection);
    table_->verticalHeader()->setVisible(false);
    const bool studio = theme::experimentalEnabled();
    response_ = studio ? new pageparts::Line : new QLabel;
    response_->setWordWrap(!studio);
    status_ = studio ? new pageparts::Line : new QLabel;  // one line there: a longer message must not move the chart
    status_->setWordWrap(!studio);
    status_->setTextFormat(studio ? Qt::PlainText : Qt::RichText);
    reload_ = new QPushButton(tr("Reload"));
    reload_->setToolTip(tr("Read the table the EC holds now."));
    apply_ = new QPushButton(tr("Apply"));
    assist_ = new QPushButton(tr("Assistant…"));
    assist_->setToolTip(tr("Propose a curve for a noise level and set the firmware's temperature limits with it."));
    if (studio) buildStudio();
    else buildClassic();

    connect(curve_, &FanCurveWidget::changed, this, &FanCurveDialog::draftChanged);
    connect(reload_, &QPushButton::clicked, this, &FanCurveDialog::load);
    connect(apply_, &QPushButton::clicked, this, [this] {
        if (unlock::Manager::instance().unlocked()) apply();
        else unlock::Manager::instance().requestUnlock(this);
    });
    connect(assist_, &QPushButton::clicked, this, &FanCurveDialog::openAssistant);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] { setBusy(busy_); });
    for (const auto &[keys, forward] : {std::pair{QKeySequence(QKeySequence::Undo), false}, std::pair{QKeySequence(QKeySequence::Redo), true}})
        connect(new QShortcut(keys, this), &QShortcut::activated, this, [this, forward = forward] {
            if (!curve_->isEnabled()) return;
            if (forward) curve_->redo();
            else curve_->undo();
        });
    liveTimer_ = new QTimer(this);
    refreshrate::follow(liveTimer_, refreshrate::Group::Home, refreshrate::HOME_MS);
    connect(liveTimer_, &QTimer::timeout, this, &FanCurveDialog::refreshLive);
    showProfile(profile);
    refreshTable();
    load();
}

void FanCurveDialog::buildClassic() {
    resize(760, 640);
    auto *v = new QVBoxLayout(this);
    auto *intro = new QLabel(tr("One curve for all fans: each point sets the fan <b>level</b> (1–10) for a temperature "
                             "step. Every fan turns the level into its own RPM at its own sensor's temperature — see the "
                             "table. Drag a point; the curve never goes down. The EC keeps the table across reboots and "
                             "profile changes, and follows it only in the <b>Custom</b> profile (on AC)."));
    intro->setWordWrap(true);
    intro->setTextFormat(Qt::RichText);
    v->addWidget(intro);
    profileNote_ = new QLabel;
    profileNote_->setTextFormat(Qt::RichText);
    profileNote_->setWordWrap(true);
    v->addWidget(profileNote_);
    v->addWidget(curve_, 1);
    auto *legend = new QLabel(tr("Dashed: last EC table (when available) · Solid: editable draft"));
    legend->setWordWrap(true);
    v->addWidget(legend);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    v->addWidget(table_, 1);
    v->addWidget(response_);
    v->addWidget(status_);

    auto *h = new QHBoxLayout;
    stock_ = new QPushButton(tr("Stock (1…10)"));
    stock_->setToolTip(tr("Put the factory table in the editor (press Apply to write it)."));
    connect(stock_, &QPushButton::clicked, this, [this] { draft(STOCK, {}); });
    apply_->setObjectName(QStringLiteral("btnAccent"));
    auto *close = new QPushButton(tr("Close"));
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    h->addWidget(reload_);
    h->addWidget(stock_);
    h->addWidget(assist_);
    h->addStretch(1);
    h->addWidget(apply_);
    h->addWidget(close);
    v->addLayout(h);
}

void FanCurveDialog::buildStudio() {
    using namespace pageparts;
    setObjectName(QStringLiteral("fanCurveStudio"));  // its size is remembered apart from the classic window's
    resize(1080, 880);
    auto *v = new QVBoxLayout(this);
    v->setSpacing(theme::GAP_M);

    tiles_ = new ReadingTiles;
    tiles_->hide();
    v->addWidget(tiles_);

    // Why a curve that is applied may still do nothing. The line stays in every profile, so the chart keeps its size.
    profileNote_ = new Line;
    v->addWidget(profileNote_);
    // The way out stands beside the starting points and stays there too: in Custom it is lit instead of gone.
    toCustom_ = new QPushButton(tr("Switch to Custom"));
    toCustom_->setCheckable(true);
    toCustom_->setCursor(Qt::PointingHandCursor);
    toCustom_->setToolTip(tr("Changes the power profile. The EC follows this curve only there."));
    connect(toCustom_, &QPushButton::clicked, this, [this] {
        refreshCustom();  // lit only once the profile has really changed
        if (profile_ != QLatin1String("custom")) Q_EMIT customRequested();
    });

    // Starting points in the middle, small steps of the whole curve at the left, one's own curves at the right.
    QList<FanPreset> choices{{tr("Stock"), -1, 0, 0, -1, STOCK}};
    QString ignored;
    for (const FanPreset &p : FanAssistDialog::presets(&ignored)) if (p.curve.size() == 10 && choices.size() < 6) choices << p;
    auto *presetRail = rail({});
    for (const FanPreset &p : std::as_const(choices)) {
        auto *key = new QPushButton(p.name);
        key->setObjectName(QStringLiteral("segmentKey"));
        key->setCheckable(true);
        key->setCursor(Qt::PointingHandCursor);
        QStringList levels;
        for (int x : p.curve) levels << QString::number(x);
        key->setToolTip(tr("Levels %1. Nothing is written until you press Apply.").arg(levels.join(QStringLiteral(" · "))));
        presetRail->layout()->addWidget(key);
        connect(key, &QPushButton::clicked, this, [this, p] {
            draft(p.curve, tr("%1 is in the editor. Press Apply to write it.").arg(p.name));
            refreshPresets();  // a second press must not take the mark away
        });
        presets_.append({key, p.curve});
    }
    lower_ = new QPushButton(tr("Quieter"));
    lower_->setToolTip(tr("The whole curve one level down (Page Down). The three hottest steps keep their floor."));
    glyphs::button(lower_, "offset");
    raise_ = new QPushButton(tr("Cooler"));
    raise_->setToolTip(tr("The whole curve one level up (Page Up)."));
    glyphs::button(raise_, "plus");
    connect(lower_, &QPushButton::clicked, this, [this] { draft(curve_->shifted(-1), {}); });
    connect(raise_, &QPushButton::clicked, this, [this] { draft(curve_->shifted(1), {}); });
    saved_ = new QPushButton(tr("My curves"));
    saved_->setToolTip(tr("Keep curves under a name, or copy one as text to share it."));
    glyphs::button(saved_, "star");
    savedMenu_ = new QMenu(saved_);
    saved_->setMenu(savedMenu_);
    connect(savedMenu_, &QMenu::aboutToShow, this, &FanCurveDialog::refreshSaved);
    glyphs::button(assist_, "sliders");
    v->addWidget((new ActionBar(strip({lower_, raise_}), strip({presetRail, rail({toCustom_})}), strip({saved_, assist_})))->bare(HEAD_ROW));

    auto *card = new QGroupBox(tr("Level at Each Temperature Step"));
    glyphs::title(card, "curve");
    auto *column = new QVBoxLayout(card);
    column->setSpacing(theme::GAP_S);
    curve_->setMinimumHeight(230);
    curve_->setToolTip({});
    column->addWidget(curve_, 1);
    // One row per fan, its ten columns exactly under the ten points.
    table_->setObjectName(QStringLiteral("flatTable"));
    table_->setFrameShape(QFrame::NoFrame);
    table_->setShowGrid(false);
    table_->setFocusPolicy(Qt::NoFocus);
    table_->horizontalHeader()->hide();
    table_->horizontalHeader()->setMinimumSectionSize(1);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table_->setAccessibleName(tr("Speed and temperature of every fan at every step"));
    table_->viewport()->installEventFilter(this);
    connect(table_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 1 || row > fans_.size()) return;
        axisFan_ = row - 1;
        curve_->setAxis(fans_[axisFan_]);
        refreshTable();
    });
    connect(curve_, &FanCurveWidget::stepChanged, this, &FanCurveDialog::refreshTable);
    column->addWidget(table_);
    auto *hint = new Note(960);
    hint->setText(tr("Drag a point or use the arrow keys. Dashed: what the EC holds. Dotted: the CPU now. Shaded: too low, not allowed. Click a fan to see its temperatures."));
    hint->setProperty("role", "muted");
    hint->setAlignment(Qt::AlignCenter);
    column->addWidget(hint);
    v->addWidget(card, 1);

    // What the fans did after Apply. The box is always there with the same three lines, so the chart keeps its place.
    auto *measured = new QFrame;
    measured->setObjectName(QStringLiteral("healthCard"));
    auto *lines = new QVBoxLayout(measured);
    lines->setContentsMargins(theme::GAP_M, theme::GAP_S, theme::GAP_M, theme::GAP_S);
    lines->setSpacing(2);
    response_->setText(tr("Fan response after Apply"));
    lines->addWidget(response_);
    cells_ = new QHBoxLayout;
    cells_->setSpacing(theme::GAP_M);
    lines->addLayout(cells_);
    setCells({QString()});
    cell_.first().first->setText(tr("Nothing measured yet."));
    cell_.first().second->setText(tr("Apply a curve to see how the fans and the CPU react in the first 60 seconds."));
    v->addWidget(measured);
    v->addWidget(status_);

    undo_ = new QPushButton(tr("Undo"));
    redo_ = new QPushButton(tr("Redo"));
    glyphs::button(undo_, "undo");
    glyphs::button(redo_, "redo");
    connect(undo_, &QPushButton::clicked, curve_, &FanCurveWidget::undo);
    connect(redo_, &QPushButton::clicked, curve_, &FanCurveWidget::redo);
    revert_ = new QPushButton(tr("Revert"));
    revert_->setToolTip(tr("Back to the curve the EC holds."));
    glyphs::button(revert_, "history");
    connect(revert_, &QPushButton::clicked, this, [this] { draft(hw_, {}); });
    glyphs::button(reload_, "sync");
    auto *close = new QPushButton(tr("Close"));
    glyphs::button(close, "off");
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    primary(apply_);
    v->addWidget(new ActionBar(reload_, new Keys(undo_, apply_, redo_), strip({revert_, close})));
    for (auto *b : findChildren<QPushButton *>()) b->setAutoDefault(false);  // Enter in the chart must not write
    curve_->setFocus();
}

void FanCurveDialog::showEvent(QShowEvent *e) {
    QDialog::showEvent(e);
    if (!tiles_) return;
    // As wide as the longer of its two texts, so the row does not move when the profile changes.
    int wide = 0;
    for (const QString &text : {tr("Custom is on"), tr("Switch to Custom")}) {
        toCustom_->setText(text);
        toCustom_->ensurePolished();
        wide = std::max(wide, toCustom_->sizeHint().width());
    }
    toCustom_->setFixedWidth(wide);
    refreshCustom();
    refreshLive();
    liveTimer_->start();
}

bool FanCurveDialog::eventFilter(QObject *watched, QEvent *event) {
    if (watched == table_->viewport() && event->type() == QEvent::Resize) refreshColumns();
    return QDialog::eventFilter(watched, event);
}

/// Closing drops the draft: ask when it was never written.
void FanCurveDialog::reject() {
    if (busy_ && closeAfterApply_) return;
    if (!busy_ && dirty() && unlock::Manager::instance().unlocked()) {
        QMessageBox box(QMessageBox::Question, windowTitle(), tr("The curve in the editor was not applied. Apply it before closing?"),
                        QMessageBox::Apply | QMessageBox::Discard | QMessageBox::Cancel, this);
        box.setDefaultButton(QMessageBox::Apply);
        const int answer = box.exec();
        if (answer == QMessageBox::Apply) { closeAfterApply_ = true; apply(); return; }
        if (answer != QMessageBox::Discard) return;
    }
    QDialog::reject();
}

void FanCurveDialog::showProfile(const QString &profile) {
    const bool same = profile == profile_;
    profile_ = profile;
    if (tiles_) refreshCustom();  // whether Custom is offered may change without the profile, as on battery
    if (same) return;
    const bool custom = profile == QLatin1String("custom");
    if (tiles_) {
        profileNote_->setText(custom ? tr("The Custom profile is on. The EC follows the stored curve.")
                                     : tr("The %1 profile is on. The curve is stored, but takes effect only in Custom.").arg(HomeTab::profileLabel(profile)));
        profileNote_->setStyleSheet(QStringLiteral("color:%1").arg(QLatin1String(custom ? theme::OK : theme::WARN)));
        return;
    }
    profileNote_->setText(tr("<span style='color:%1'>Current profile is <b>%2</b> — the curve is stored "
                             "but only takes effect in Custom.</span>").arg(theme::WARN, profile.toHtmlEscaped()));
    profileNote_->setVisible(!custom);
}

void FanCurveDialog::refreshCustom() {
    const bool custom = profile_ == QLatin1String("custom");
    toCustom_->setText(custom ? tr("Custom is on") : tr("Switch to Custom"));
    toCustom_->setChecked(custom);
    toCustom_->setEnabled(custom || ((unlock::Manager::instance().unlocked() || !busy_)
                                     && pp::offeredProfiles(pp::primaryHandler()).contains(QStringLiteral("custom"))));
}

void FanCurveDialog::draft(const QVector<int> &levels, const QString &note) {
    if (!fancurve::valid(levels)) return;
    curve_->setDraft(levels);
    if (!note.isEmpty() && dirty()) status(note, theme::ACCENT);
}

void FanCurveDialog::draftChanged() {
    if (dirty()) {
        int steps = 0;
        const auto lv = curve_->levels();
        for (int s = 0; s < 10; ++s) steps += lv[s] != hw_[s];
        status(tr("%n step(s) differ from the EC. Press Apply to write them.", nullptr, steps), theme::ACCENT);
    } else if (!hw_.isEmpty()) {
        status(tr("The same curve the EC holds."));
    }
    refreshTable();
    setBusy(busy_);
}

void FanCurveDialog::openAssistant() {
    auto *a = new FanAssistDialog(fans_, this);
    a->setAttribute(Qt::WA_DeleteOnClose);
    connect(a, &QDialog::accepted, this, [this, a] {
        if (a->result().size() == 10) draft(a->result(), tr("The assistant's curve is in the editor. Press Apply to write it."));
    });
    a->open();
}

// ── curves under a name (gui.ini, fan_curves/<name>) ────────────────────────

static QSettings curveStore() { return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")); }

static QString curveText(const QVector<int> &levels) {
    QStringList l;
    for (int x : levels) l << QString::number(x);
    return l.join(QLatin1Char(' '));
}

void FanCurveDialog::refreshSaved() {
    savedMenu_->clear();
    auto store = curveStore();
    store.beginGroup(QStringLiteral("fan_curves"));
    const QStringList names = store.childKeys();
    const auto label = [](QString name) { return name.replace(QLatin1Char('&'), QStringLiteral("&&")); };
    for (const QString &name : names) {
        const auto levels = fancurve::fromText(store.value(name).toString());
        if (levels.isEmpty()) continue;
        auto *a = savedMenu_->addAction(label(name), this, [this, name, levels] { draft(levels, tr("%1 is in the editor. Press Apply to write it.").arg(name)); });
        a->setCheckable(true);
        a->setChecked(levels == curve_->levels());
        a->setEnabled(curve_->isEnabled());
    }
    if (names.isEmpty()) savedMenu_->addAction(tr("No saved curve yet"))->setEnabled(false);
    savedMenu_->addSeparator();
    savedMenu_->addAction(tr("Save this curve as…"), this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save Curve"), tr("Name of the curve:"), QLineEdit::Normal, QString(), &ok).simplified().remove(QLatin1Char('/')).remove(QLatin1Char('\\')).left(40);
        if (!ok || name.isEmpty()) return;
        auto store = curveStore();
        const QString key = QStringLiteral("fan_curves/") + name;
        if (store.contains(key) && QMessageBox::question(this, tr("Save Curve"), tr("Replace the saved curve \"%1\"?").arg(name),
                                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        store.setValue(key, curveText(curve_->levels()));
        store.sync();
        status(store.status() == QSettings::NoError ? tr("Saved as %1.").arg(name) : tr("The curve could not be saved."),
               store.status() == QSettings::NoError ? theme::OK : theme::DANGER);
    });
    if (!names.isEmpty()) {
        auto *remove = savedMenu_->addMenu(tr("Delete"));
        for (const QString &name : names) remove->addAction(label(name), this, [this, name] {
            curveStore().remove(QStringLiteral("fan_curves/") + name);
            status(tr("%1 deleted.").arg(name));
        });
    }
    savedMenu_->addSeparator();
    savedMenu_->addAction(tr("Copy as text"), this, [this] {
        QApplication::clipboard()->setText(curveText(curve_->levels()));
        status(tr("Copied: %1").arg(curveText(curve_->levels())));
    });
    auto *paste = savedMenu_->addAction(tr("Paste from text"), this, [this] {
        const auto levels = fancurve::fromText(QApplication::clipboard()->text());
        if (levels.isEmpty()) status(tr("The clipboard holds no curve: ten levels from 1 to 10 that never go down, the last three at least 3, 5 and 7."), theme::WARN);
        else draft(levels, tr("The pasted curve is in the editor. Press Apply to write it."));
    });
    paste->setEnabled(curve_->isEnabled());
}

void FanCurveDialog::refreshPresets() {
    for (const auto &[key, levels] : std::as_const(presets_)) key->setChecked(!hw_.isEmpty() && levels == curve_->levels());
}

void FanCurveDialog::setBusy(bool b) {
    busy_ = b;
    const bool unlocked = unlock::Manager::instance().unlocked();
    const bool ready = !b && !hw_.isEmpty() && !unsupported_, canEdit = ready && unlocked;
    reload_->setEnabled(!b && !unsupported_);
    curve_->setEnabled(canEdit);
    assist_->setEnabled(canEdit);
    if (!tiles_) {
        stock_->setEnabled(canEdit);
        apply_->setEnabled(canEdit && dirty());
        return;
    }
    // Locked: the one key that leads on is the PIN, not a grey Apply.
    apply_->setText(unlocked ? tr("Apply") : tr("Unlock to Edit"));
    apply_->setToolTip(unlocked ? tr("Write this curve to the EC.") : tr("The curve can be changed after you enter your PIN."));
    apply_->setEnabled(ready && (!unlocked || dirty()));
    for (const auto &preset : std::as_const(presets_)) preset.first->setEnabled(canEdit);
    lower_->setEnabled(canEdit && curve_->shifted(-1) != curve_->levels());
    raise_->setEnabled(canEdit && curve_->shifted(1) != curve_->levels());
    saved_->setEnabled(!hw_.isEmpty());
    undo_->setEnabled(canEdit && curve_->canUndo());
    redo_->setEnabled(canEdit && curve_->canRedo());
    revert_->setEnabled(canEdit && dirty());
    refreshCustom();
    refreshPresets();
}

/// Two lines per sensor: what it changed from and to, and how it got there.
void FanCurveDialog::setCells(const QStringList &keys) {
    if (cell_.keys() == keys) return;
    cell_.clear();
    while (auto *item = cells_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const QString &key : keys) {
        auto *host = new QWidget;
        auto *column = new QVBoxLayout(host);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(2);
        auto *change = new pageparts::Line, *course = new pageparts::Line;
        course->setProperty("role", "muted");
        column->addWidget(change);
        column->addWidget(course);
        cells_->addWidget(host, key.startsWith("Tccd") ? 2 : 3);  // a fan has more to say than a temperature
        cell_.insert(key, {change, course});
    }
}

void FanCurveDialog::status(const QString &msg, const char *color) {
    if (tiles_) {
        status_->setStyleSheet(color ? QStringLiteral("color:%1").arg(QLatin1String(color)) : QString());
        status_->setText(msg);
        return;
    }
    status_->setText(color ? QStringLiteral("<span style='color:%1'>%2</span>").arg(color, msg.toHtmlEscaped())
                           : msg.toHtmlEscaped());
}

void FanCurveDialog::takeReply(const QJsonObject &j) {
    QVector<int> lv;
    for (const auto &x : j.value("levels").toArray()) lv << x.toInt();
    if (lv.size() == 10) {
        const bool first = hw_.isEmpty();
        hw_ = lv;
        // A reload replaces the draft, but Undo brings it back.
        if (first) curve_->setLevels(lv);
        else curve_->setDraft(lv);
    }
    const QJsonArray fans = j.value("fans").toArray();
    if (!fans.isEmpty()) {
        fans_.clear();
        for (const auto &f : fans) {
            const QJsonObject o = f.toObject();
            FanCurveFan fc;
            fc.id = o.value("fan").toInt();
            fc.sensor = o.value("sensor").toInt();
            for (const auto &x : o.value("rpm").toArray()) fc.rpm << x.toInt();
            for (const auto &x : o.value("temp").toArray()) fc.temp << x.toInt();
            if (fc.rpm.size() == 10 && fc.temp.size() == 10) fans_ << fc;
        }
        if (axisFan_ < 0 || axisFan_ >= fans_.size()) axisFan_ = fancurve::hottestFan(fans_);
        if (axisFan_ >= 0) curve_->setAxis(fans_[axisFan_]);
    }
    if (j.contains("fan_limits")) {
        limits_.clear();
        for (const auto &x : j.value("fan_limits").toArray()) {
            const QJsonObject o = x.toObject();
            const int lo = o.value("min_rpm").toInt(), hi = o.value("max_rpm").toInt();
            if (lo > 0 && hi >= lo) limits_.insert(o.value("id").toInt(), {lo, hi});
        }
    }
    if (tiles_ && fanNow_.isEmpty() && !fans_.isEmpty()) {
        cpuRing_ = new dials::Ring(theme::DANGER, 48);
        cpuNow_ = tiles_->add(tr("CPU now"), cpuRing_, tr("The CPU's own sensor. The EC may read a different one, so its step can be one away."));
        for (const FanCurveFan &f : std::as_const(fans_)) {
            auto *rotor = new dials::Rotor;
            rotor->setMinimumSize(48, 48);
            rotor->setMaximumWidth(56);
            fanNow_.insert(f.id, {tiles_->add(tr("Fan %1 now").arg(f.id), rotor), rotor});
        }
        tiles_->show();
        refreshLive();
    }
    refreshTable();
}

void FanCurveDialog::load() {
    setBusy(true);
    status(tr("Reading the EC fan table…"));
    privileged::run(helper_, QJsonObject{{"fan_table", "get"}}, this, [this](const privileged::Result &r) {
        if (r.ok()) {
            takeReply(r.json);
            const bool partial = r.json.contains("fans_error");
            status(partial ? tr("Table read; per-fan data unavailable: %1").arg(r.json.value("fans_error").toString()) : tr("Read from the EC."),
                   partial ? theme::WARN : theme::OK);
        } else {
            unsupported_ = r.json.value("unsupported").toBool();
            status(unsupported_ ? r.message() : tr("Read failed: %1").arg(r.message()), theme::DANGER);
        }
        setBusy(false);
    });
}

// Use the owning Lenovo driver for all channels, including non-contiguous fan4.
static QMap<QString, int> responseReadings() {
    auto read = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readLine().trimmed() : QByteArray{};
    };
    QMap<QString, int> out;
    const QDir chips("/sys/class/hwmon");
    for (const auto &entry : chips.entryList({"hwmon*"}, QDir::Dirs)) {
        const QDir chip(chips.filePath(entry));
        const auto name = read(chip.filePath("name"));
        const bool cpu = name == "k10temp" || name == "zenpower";
        if (!cpu && name != "lenovo_wmi_other") continue;
        for (const auto &node : chip.entryList({cpu ? "temp*_input" : "fan*_input"}, QDir::Files)) {
            QString key = node.section('_', 0, 0);
            if (cpu) {
                key = QString::fromLatin1(read(chip.filePath(key + "_label")));
                if (!key.startsWith("Tccd")) continue;
            }
            bool ok = false;
            int value = read(chip.filePath(node)).toInt(&ok);
            if (ok) out.insert(key, value);
        }
    }
    return out;
}

void FanCurveDialog::measureResponse(const QMap<QString, int> &baseline) {
    auto *timer = new QTimer(this);
    responseTimer_ = timer;
    if (cells_) setCells(baseline.keys());
    QElapsedTimer elapsed;
    elapsed.start();
    connect(timer, &QTimer::timeout, this,
            [this, timer, elapsed, baseline, first = QMap<QString, int>{},
             recent = QMap<QString, QList<int>>{}]() mutable {
        const int seconds = int(elapsed.elapsed() / 1000);
        const auto values = responseReadings();
        QStringList lines;
        const auto show = [&](const QString &key, const QString &change, const QString &course = {}) {
            lines << change + course;
            if (!cells_) return;
            cell_[key].first->setText(change);
            cell_[key].second->setText(course.mid(2));  // without the comma that joins the two on one line
        };
        for (auto it = baseline.begin(); it != baseline.end(); ++it) {
            const auto key = it.key();
            const auto name = cells_ && key.startsWith("fan") ? tr("Fan %1").arg(key.mid(3)) : key;
            if (!values.contains(key)) {
                recent.remove(key);
                show(key, tr("%1: unavailable").arg(name));
                continue;
            }
            const int v = values[key];
            if (key.startsWith("Tccd")) {
                show(key, tr("%1: %2 → %3 °C").arg(name).arg(it.value()/1000.0).arg(v/1000.0));
                continue;
            }
            auto &window = recent[key];
            window.append(v);
            if (window.size() > 5) window.removeFirst();
            if (!first.contains(key) && qAbs(v - it.value()) >= 100) first[key] = seconds;
            QString course;
            if (first.contains(key)) course += tr(", response at %1 s").arg(first[key]);
            if (window.size() == 5) {
                const auto bounds = std::minmax_element(window.cbegin(), window.cend());
                if (*bounds.second - *bounds.first <= 100)
                    course += tr(", stable %1–%2 RPM").arg(*bounds.first).arg(*bounds.second);
            }
            show(key, tr("%1: %2 → %3 RPM").arg(name).arg(it.value()).arg(v), course);
        }
        response_->setText(tr("Measured after apply (%1 s)\n%2").arg(seconds).arg(cells_ ? QString() : lines.join("  ·  ")).trimmed());
        if (seconds >= 60) { timer->stop(); timer->deleteLater(); responseTimer_ = nullptr; }
    });
    timer->start(1000);
}

void FanCurveDialog::refreshLive() {
    if (!tiles_ || !onscreen::visible(this)) return;
    showProfile(pp::currentProfile(pp::primaryHandler()).value_or(profile_));
    if (fanNow_.isEmpty()) return;
    // The fan speeds are ACPI method calls answered by the EC: not on the GUI thread.
    QPointer<FanCurveDialog> self(this);
    QThreadPool::globalInstance()->start([self] {
        const auto cpu = sysinfo::cpuTempC();
        const auto speeds = responseReadings();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, cpu, speeds] {
            if (!self) return;
            self->curve_->setLive(cpu);
            self->cpuRing_->setValue(cpu ? std::optional<double>(*cpu / 100) : std::nullopt, cpu ? QStringLiteral("%1°").arg(std::lround(*cpu)) : QString());
            self->cpuNow_->setText(cpu ? pageparts::figure(tr("%1 °C").arg(std::lround(*cpu))) : QStringLiteral("—"));
            for (auto it = self->fanNow_.cbegin(); it != self->fanNow_.cend(); ++it) {
                const auto now = speeds.constFind(QStringLiteral("fan%1").arg(it.key()));
                it->first->setText(now != speeds.cend() ? pageparts::figure(tr("%1 RPM").arg(*now)) : QStringLiteral("—"));
                int top = self->limits_.value(it.key()).second;
                for (const FanCurveFan &f : std::as_const(self->fans_)) if (!top && f.id == it.key()) top = f.rpm.last();
                it->second->setShare(now != speeds.cend() && top > 0 ? double(*now) / top : 0);
            }
        }, Qt::QueuedConnection);
    });
}

void FanCurveDialog::apply() {
    if (!unlock::Manager::instance().unlocked()) return;
    const QVector<int> lv = curve_->levels();
    QJsonArray a;
    for (int x : lv) a << x;
    setBusy(true);
    if (responseTimer_) { delete responseTimer_; responseTimer_ = nullptr; }
    if (!cells_) response_->clear();
    const auto baseline = responseReadings();
    status(tr("Writing the fan table…"));
    privileged::run(helper_, QJsonObject{{"fan_table", "set"}, {"levels", a}}, this, [this, baseline](const privileged::Result &r) {
        const bool close = std::exchange(closeAfterApply_, false);
        if (r.ok()) {
            takeReply(r.json);
            status(profile_ == QLatin1String("custom") ? tr("Written and verified. The EC follows it now.")
                                                       : tr("Written and verified. The EC follows it in the Custom profile."), theme::OK);
            if (close) { busy_ = false; QDialog::reject(); return; }
            if (!baseline.isEmpty()) measureResponse(baseline);
            else (cells_ ? cell_.first().first : response_)->setText(tr("Fan response sensors unavailable."));
        } else {
            status(tr("Write failed: %1").arg(r.message()), theme::DANGER);
        }
        setBusy(false);
    });
}

/// The table's ten step columns under the chart's ten points, whatever the width.
void FanCurveDialog::refreshColumns() {
    if (!tiles_ || table_->columnCount() != 12) return;
    int side = fontMetrics().horizontalAdvance(QStringLiteral("1700–5200")) + 2 * theme::GAP_M;
    side = std::max(side, fontMetrics().horizontalAdvance(tr("Sensor %1").arg(10)) + 2 * theme::GAP_M);
    curve_->setGutter(side);
    const auto x = FanCurveWidget::columns(table_->viewport()->width(), side);
    table_->setColumnWidth(0, x.first());
    for (int s = 0; s < 10; ++s) table_->setColumnWidth(s + 1, x[s + 1] - x[s]);
    table_->setColumnWidth(11, table_->viewport()->width() - x.last());
}

void FanCurveDialog::refreshTable() {
    const QVector<int> lv = curve_->levels();
    curve_->setHardwareLevels(hw_);
    const QColor dim(theme::MUTED), changed(theme::ACCENT), warn(theme::WARN);
    const auto put = [this](int row, int col, const QString &t, const QColor *c = nullptr, const QString &tip = {}) {
        auto *it = table_->item(row, col);
        if (!it) {
            it = new QTableWidgetItem;
            it->setTextAlignment(Qt::AlignCenter);
            table_->setItem(row, col, it);
        }
        it->setText(t);
        it->setToolTip(tip);
        it->setData(Qt::ForegroundRole, c ? QVariant(QBrush(*c)) : QVariant());
        return it;
    };
    const auto level = [&](int s) {
        const bool diff = hw_.size() == 10 && hw_[s] != lv[s];
        return std::pair{diff ? QStringLiteral("%1 → %2").arg(hw_[s]).arg(lv[s]) : QString::number(lv[s]), diff};
    };
    const auto cell = [&](int k, int s) {
        struct { int rpm; bool never, outside; QString tip; } c{};
        const FanCurveFan &f = fans_[k];
        c.rpm = f.rpm[lv[s] - 1];
        c.never = f.temp[s] >= NEVER_C;
        const auto lim = limits_.constFind(f.id);
        c.outside = lim != limits_.cend() && (c.rpm < lim->first || c.rpm > lim->second);
        if (c.outside)
            c.tip = tr("%1 RPM is outside the firmware's range for this fan (%2–%3 RPM): "
                       "the table data may not match this machine.").arg(c.rpm).arg(lim->first).arg(lim->second);
        else if (c.never) c.tip = tr("This fan's sensor never reaches this step (127 °C).");
        return c;
    };
    if (tiles_) {
        const int rows = 1 + int(fans_.size());
        if (table_->rowCount() != rows || table_->columnCount() != 12) {
            table_->clear();
            table_->setRowCount(rows);
            table_->setColumnCount(12);
            const int line = fontMetrics().height();
            int tall = 0;
            for (int r = 0; r < rows; ++r) {
                table_->setRowHeight(r, r ? 2 * line + theme::GAP_S : line + theme::GAP_S);
                tall += table_->rowHeight(r);
            }
            table_->setFixedHeight(tall + 2 * table_->frameWidth());
            refreshColumns();
        }
        QFont strong = font();
        strong.setWeight(QFont::DemiBold);
        const QColor lit = dials::alpha(QColor(theme::ACCENT), 0.12);
        const int near = curve_->currentStep();
        put(0, 0, tr("Level"), &dim);
        put(0, 11, limits_.isEmpty() ? QString() : tr("RPM range"), &dim, tr("What the firmware allows for this fan."));
        for (int s = 0; s < 10; ++s) {
            const auto [text, diff] = level(s);
            put(0, s + 1, text, diff ? &changed : nullptr)->setFont(strong);
            table_->item(0, s + 1)->setBackground(s == near ? QBrush(lit) : QBrush());
        }
        for (int k = 0; k < fans_.size(); ++k) {
            const FanCurveFan &f = fans_[k];
            const bool axis = k == axisFan_;
            const QString tip = axis ? tr("Its temperatures stand under the chart.") : tr("Click to put this fan's temperatures under the chart.");
            put(k + 1, 0, tr("Fan %1").arg(f.id) + QLatin1Char('\n') + tr("Sensor %1").arg(f.sensor), axis ? &changed : nullptr, tip)->setFont(axis ? strong : font());
            put(k + 1, 11, limits_.contains(f.id) ? QStringLiteral("%1–%2").arg(limits_[f.id].first).arg(limits_[f.id].second) : QString(), &dim,
                tr("What the firmware allows for this fan."));
            for (int s = 0; s < 10; ++s) {
                const auto c = cell(k, s);
                put(k + 1, s + 1, QString::number(c.rpm) + QLatin1Char('\n') + (c.never ? QStringLiteral("—") : tr("%1 °C").arg(f.temp[s])),
                    c.outside ? &warn : c.never ? &dim : nullptr, c.tip)->setBackground(s == near ? QBrush(lit) : QBrush());
            }
        }
        return;
    }
    table_->clear();
    table_->setRowCount(10);
    table_->setColumnCount(2 + fans_.size());
    QStringList hdr{tr("Step"), tr("Level")};
    for (const FanCurveFan &f : std::as_const(fans_)) {
        QString h = tr("Fan %1 (sensor %2)").arg(f.id).arg(f.sensor);
        if (limits_.contains(f.id)) h += QLatin1Char('\n') + tr("%1–%2 RPM").arg(limits_[f.id].first).arg(limits_[f.id].second);
        hdr << h;
    }
    table_->setHorizontalHeaderLabels(hdr);
    for (int k = 0; k < fans_.size(); ++k)
        if (limits_.contains(fans_[k].id))
            table_->horizontalHeaderItem(2 + k)->setToolTip(tr("The firmware's RPM range for this fan (WMI fan limits): the EC table's "
                                                               "lowest and highest level should stay inside it."));
    for (int s = 0; s < 10; ++s) {
        put(s, 0, QString::number(s));
        const auto [text, diff] = level(s);
        put(s, 1, text, diff ? &changed : nullptr);
        for (int k = 0; k < fans_.size(); ++k) {
            const auto c = cell(k, s);
            put(s, 2 + k, tr("%1 RPM @ %2").arg(c.rpm).arg(c.never ? QStringLiteral("—") : tr("%1 °C").arg(fans_[k].temp[s])),
                c.outside ? &warn : c.never ? &dim : nullptr, c.tip);
        }
    }
}
