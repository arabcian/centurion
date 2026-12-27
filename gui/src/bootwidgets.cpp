#include "bootwidgets.h"
#include "cardgrid.h"
#include "charts.h"
#include "coregrid.h"
#include "curvevalues.h"
#include "experimentalui.h"
#include "i18n.h"
#include "verdict.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QHelpEvent>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QToolTip>
#include <cmath>

namespace bootwidgets {
using namespace bootmodel;

namespace {
class Words { Q_DECLARE_TR_FUNCTIONS(bootwidgets) };

QLocale locale() { return QLocale(i18n::effective()); }

verdict::Sign signOf(End end) {
    return end == End::Clean ? verdict::Sign::Tick : end == End::Unclean ? verdict::Sign::Cross : end == End::Running ? verdict::Sign::Play : verdict::Sign::Query;
}

const char *const &kindInk(const QString &kind) { return kind.startsWith(QLatin1String("gpu")) ? theme::OK : theme::INFO; }

/// A curve's name in a small rounded frame. Stock stands without a colour.
int pillWidth(const QFontMetrics &fm, const QString &text, int most) { return std::min(most, fm.horizontalAdvance(text) + 20); }
void paintPill(QPainter &p, const QRectF &box, const QString &text, const QString &kind, bool stock) {
    const QColor ink = dials::token(stock ? theme::FG_DIM : kindInk(kind));
    p.setPen(QPen(dials::alpha(ink, 0.45), 1));
    p.setBrush(dials::alpha(ink, stock ? 0.06 : 0.16));
    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
    p.setPen(dials::token(theme::FG));
    p.drawText(box, Qt::AlignCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, int(box.width()) - 14));
}
bool isStock(const QString &state) { const QString s = bare(state); return s == QLatin1String("reset") || s == QLatin1String("stock"); }

QFont smallFont(const QFont &from, double by = 0.9, int weight = QFont::Normal) {
    QFont f = from;
    f.setPointSizeF(from.pointSizeF() * by);
    f.setWeight(QFont::Weight(weight));
    return f;
}

/// The curves of one kind one after another, on as many lines as they need.
class Trail final : public QWidget {
public:
    Trail(const Boot &boot, const QSet<QString> &ambiguous)
        : note_(boot.end == End::Running ? Words::tr("in effect now") : Words::tr("in effect at the end")) {
        for (const QString &kind : kindsOf(boot))
            for (const Step &s : trail(boot, kind))
                pills_.append({kind, shownName(kind, s.state, ambiguous), s.state, s.gap, isStock(s.state), {}});
        QStringList all;
        for (const Pill &p : std::as_const(pills_)) all << kindName(p.kind) + QLatin1Char(' ') + p.text;
        setAccessibleName(all.join(QStringLiteral(", ")));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {400, minimumHeight()}; }
    QSize minimumSizeHint() const override { return {200, minimumHeight()}; }
protected:
    void resizeEvent(QResizeEvent *) override { place(); }
    void changeEvent(QEvent *e) override { QWidget::changeEvent(e); if (e->type() == QEvent::FontChange) place(); }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::ToolTip) {
            for (const Pill &p : std::as_const(pills_))
                if (p.box.contains(static_cast<QHelpEvent *>(e)->pos())) { QToolTip::showText(static_cast<QHelpEvent *>(e)->globalPos(), p.state.toHtmlEscaped(), this); return true; }
            QToolTip::hideText();
            return true;
        }
        return QWidget::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QFont small = smallFont(font());
        const QFont bold = smallFont(font(), 0.9, QFont::DemiBold);
        for (int i = 0; i < pills_.size(); ++i) {
            const Pill &it = pills_.at(i);
            const bool first = !i || pills_.at(i - 1).kind != it.kind, last = i + 1 == pills_.size() || pills_.at(i + 1).kind != it.kind;
            p.setFont(small);
            p.setPen(dials::token(theme::FG_DIM));
            if (first) p.drawText(QRectF(0, it.box.top(), label_, it.box.height()), Qt::AlignLeft | Qt::AlignVCenter, kindName(it.kind));
            else p.drawText(QRectF(it.box.left() - (it.gap ? GAP_LONG : GAP), it.box.top(), it.gap ? GAP_LONG : GAP, it.box.height()), Qt::AlignCenter, it.gap ? QStringLiteral("→ … →") : QStringLiteral("→"));
            if (last) p.drawText(QRectF(it.box.right() + 8, it.box.top(), width() - it.box.right() - 8, it.box.height()), Qt::AlignLeft | Qt::AlignVCenter, note_);
            p.setFont(bold);
            paintPill(p, it.box, it.text, it.kind, it.stock);
        }
    }
private:
    static constexpr int GAP = 22, GAP_LONG = 48;
    struct Pill { QString kind, text, state; bool gap, stock; QRectF box; };
    void place() {
        const QFontMetrics fm(smallFont(font(), 0.9, QFont::DemiBold)), plain(smallFont(font()));
        label_ = 0;
        for (const Pill &p : std::as_const(pills_)) label_ = std::max(label_, plain.horizontalAdvance(kindName(p.kind)) + 12);
        const int tall = fm.height() + 7, note = plain.horizontalAdvance(note_) + 10;
        double x = label_, y = 0;
        for (int i = 0; i < pills_.size(); ++i) {
            Pill &p = pills_[i];
            const bool first = !i || pills_.at(i - 1).kind != p.kind, last = i + 1 == pills_.size() || pills_.at(i + 1).kind != p.kind;
            const int wide = pillWidth(fm, p.text, 180), gap = first ? 0 : p.gap ? GAP_LONG : GAP;
            if (first) { if (i) y += tall + 6; x = label_; }
            else if (x + gap + wide + (last ? note : 0) > width()) { y += tall + 6; x = label_; }
            p.box = QRectF(x + gap, y, wide, tall);
            x = p.box.right();
        }
        const int need = pills_.isEmpty() ? 0 : int(y) + tall;
        if (minimumHeight() != need) { setFixedHeight(need); updateGeometry(); }
        update();
    }
    QList<Pill> pills_;
    QString note_;
    int label_ = 0;
};

QPlainTextEdit *textBox(int height) {
    auto *box = new QPlainTextEdit;
    box->setReadOnly(true);
    box->setObjectName(QStringLiteral("terminal"));
    box->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    box->setLineWrapMode(QPlainTextEdit::NoWrap);
    box->setFixedHeight(height);
    return box;
}

/// A line that opens its text below it. The text is asked for when it is first opened.
void fold(QVBoxLayout *into, const QString &name, int height, const std::function<QString()> &text) {
    auto *box = textBox(height);
    auto *key = experimentalui::disclosure(name, box);
    QObject::connect(key, &QToolButton::toggled, box, [box, text](bool on) {
        if (!on || !box->document()->isEmpty()) return;
        constexpr int MOST = 4000;
        const QStringList lines = text().split(QLatin1Char('\n'));
        box->setPlainText(lines.size() <= MOST ? lines.join(QLatin1Char('\n'))
                                               : lines.mid(0, MOST).join(QLatin1Char('\n')) + QLatin1Char('\n') + Words::tr("Only the first %1 of %2 lines are shown.").arg(MOST).arg(lines.size()));
    });
    into->addWidget(key);
    into->addWidget(box);
}

QFrame *readingCard(const QString &name, const QString &unit, const QList<Reading> &readings, const char *const &ink, bool stopped) {
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("well"));
    auto *column = new QVBoxLayout(card);
    column->setContentsMargins(10, 8, 10, 6);
    column->setSpacing(4);
    auto *line = new QHBoxLayout;
    auto *caption = new QLabel(name);
    caption->setProperty("role", "sensorName");
    auto *value = new QLabel(pageparts::figure(locale().toString(std::round(readings.last().value)) + QLatin1Char(' ') + unit));
    value->setTextFormat(Qt::RichText);
    value->setProperty("role", "telemetryValue");
    line->addWidget(caption);
    line->addStretch(1);
    line->addWidget(value);
    column->addLayout(line);
    auto *chart = new LineChart;
    chart->setFixedHeight(84);
    chart->setAccent(&ink);
    chart->setStopped(stopped);
    chart->setAccessibleName(name);
    QVector<LineChart::Point> points;
    for (const Reading &r : readings) {
        const QString ago = r.seconds > -60 ? Words::tr("−%1 s").arg(int(-r.seconds)) : Words::tr("−%1 min").arg(int(std::round(-r.seconds / 60)));
        points.append({r.seconds, r.value, r.seconds == 0 ? stopped ? Words::tr("stopped") : Words::tr("end") : ago, r.gap});
    }
    chart->setPoints(points, unit);
    column->addWidget(chart);
    return card;
}
}  // namespace

const char *const &inkOf(End end) {
    return end == End::Clean ? theme::OK : end == End::Unclean ? theme::DANGER : end == End::Running ? theme::INFO : theme::MUTED;
}

// ── Calendar ────────────────────────────────────────────────────────────────

Calendar::Calendar(QWidget *parent) : QWidget(parent), today_(QDate::currentDate()) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumHeight(206);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Your sessions, day by day"));
}

void Calendar::setBoots(const QList<Boot> &boots) {
    boots_ = boots;
    pieces_ = pieces(boots);
    today_ = QDate::currentDate();
    first_ = today_;
    for (const Piece &p : std::as_const(pieces_)) first_ = std::min(first_, p.day);
    hover_ = -1;
    back_ = std::clamp(back_, 0, mostBack());
    update();
}

void Calendar::setShown(const QSet<QString> &ids) { shown_ = ids; update(); }

void Calendar::select(const QString &id) {
    selected_ = id;
    QString said;
    for (int i = 0; i < boots_.size(); ++i) {
        if (id.isEmpty() || boots_.at(i).id != id) continue;
        said = reading(i);
        const int ago = int(QDateTime::fromSecsSinceEpoch(boots_.at(i).start).date().daysTo(today_));
        if (ago < back_) back_ = std::clamp(ago - columns() / 4, 0, mostBack());
        else if (ago >= back_ + columns()) back_ = std::clamp(ago - columns() * 3 / 4, 0, mostBack());
        break;
    }
    setAccessibleDescription(said);
    update();
}

QRectF Calendar::plot() const {
    const QFontMetrics fm(smallFont(font()));
    return QRectF(rect()).adjusted(theme::GAP_L + fm.horizontalAdvance(QStringLiteral("24:00")) + 8, 16 + QFontMetrics(font()).height() + 7, -theme::GAP_L, -fm.height() - 12);
}

int Calendar::columns() const {
    const int all = std::max(7, int(first_.daysTo(today_)) + 1);
    const int fit = std::clamp(int(plot().width() / 64), 7, 31);
    return std::min(all, wished_ ? std::clamp(wished_, 3, 62) : fit);
}
int Calendar::mostBack() const { return std::max(0, int(first_.daysTo(today_)) + 1 - columns()); }

void Calendar::moveTo(int back) {
    back = std::clamp(back, 0, mostBack());
    if (back == back_) return;
    back_ = back;
    hover_ = -1;
    update();
}

int Calendar::at(const QPointF &p) const {
    int hit = -1;
    double near = 5;  // a session of minutes is only 3 px high
    for (const Block &b : blocks_) {
        if (p.x() < b.box.left() || p.x() > b.box.right()) continue;
        const double away = std::max({0.0, b.box.top() - p.y(), p.y() - b.box.bottom()});
        if (away < near) { near = away; hit = b.boot; }
    }
    return hit;
}

QString Calendar::reading(int boot) const {
    const Boot &b = boots_.at(boot);
    QStringList out{span(b, bootwidgets::locale())};  // not the widget's own locale
    if (b.duration) out << lasted(*b.duration);
    out << endWords(b.end);
    return out.join(QStringLiteral(" · "));
}

void Calendar::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = plot();
    const QFont small = smallFont(font());
    const QFontMetrics fm(small);
    // The headline: the title, and at the right the legend or what is under the pointer.
    const QRectF head(theme::GAP_L, 10, width() - 2 * theme::GAP_L, QFontMetrics(font()).height() + 6);
    QFont strong = font();
    if (!theme::displayFamily().isEmpty()) strong.setFamily(theme::displayFamily());
    strong.setPointSizeF(strong.pointSizeF() * 11.0 / 9);
    strong.setWeight(QFont::DemiBold);
    p.setFont(strong);
    p.setPen(dials::token(theme::FG));
    p.drawText(head, Qt::AlignLeft | Qt::AlignVCenter, tr("Your sessions, day by day"));
    QRectF rest = head;
    rest.setLeft(head.left() + QFontMetrics(strong).horizontalAdvance(tr("Your sessions, day by day")) + theme::GAP_L);
    legend_ = {};
    p.setFont(small);
    if (hover_ >= 0 && hover_ < boots_.size()) {
        p.setPen(dials::token(theme::FG));
        p.drawText(rest, Qt::AlignRight | Qt::AlignVCenter, fm.elidedText(reading(hover_), Qt::ElideRight, int(rest.width())));
    } else {
        double x = rest.right();
        for (End end : {End::Unknown, End::Running, End::Unclean, End::Clean}) {
            const QString words = endWords(end);
            const int wide = fm.horizontalAdvance(words);
            if (x - wide - 20 < rest.left()) break;
            p.setPen(dials::token(theme::FG_DIM));
            p.drawText(QRectF(x - wide - 1, rest.top(), wide + 2, rest.height()), Qt::AlignVCenter, words);
            const QRectF swatch(x - wide - 18, rest.center().y() - 5, 12, 10);
            const QColor ink = dials::token(inkOf(end));
            p.setPen(end == End::Unknown ? QPen(ink, 1, Qt::DashLine) : QPen(Qt::NoPen));
            p.setBrush(end == End::Unknown ? QBrush(Qt::NoBrush) : QBrush(dials::alpha(ink, end == End::Clean ? 0.55 : 0.90)));
            p.drawRoundedRect(swatch, 3, 3);
            if (end == End::Unclean) legend_ = QRectF(swatch.left(), rest.top(), x - swatch.left(), rest.height());
            x = swatch.left() - theme::GAP_L;
        }
    }

    blocks_.clear();
    if (r.width() < 60 || r.height() < 30) return;
    const auto Y = [&r](double hour) { return r.top() + r.height() * hour / 24; };
    const int n = columns();
    const double wide = r.width() / n;
    const QDate last = today_.addDays(-back_), first = last.addDays(1 - n);
    const QLocale words = bootwidgets::locale();
    for (int i = 0; i < n; ++i) {
        const QDate day = first.addDays(i);
        const QRectF column(r.left() + i * wide, r.top(), wide, r.height());
        if (day.dayOfWeek() >= 6) p.fillRect(column, dials::alpha(dials::token(theme::FG), 0.025));
        QString name = day == today_ ? tr("Today") : words.toString(day, QStringLiteral("ddd d"));
        if (day.day() == 1 || (i == 0 && back_ > 0)) name = words.toString(day, QStringLiteral("d MMM"));
        if (fm.horizontalAdvance(name) > wide - 2) name = QString::number(day.day());
        p.setPen(dials::token(day == today_ ? theme::FG : theme::FG_DIM));
        p.drawText(QRectF(column.left(), r.bottom() + 4, wide, fm.height() + 2), Qt::AlignCenter, name);
    }
    for (int hour = 0; hour <= 24; hour += 6) {
        p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.08), 1));
        p.drawLine(QPointF(r.left(), Y(hour)), QPointF(r.right(), Y(hour)));
        if (hour % 12 && r.height() < 4 * fm.height()) continue;
        p.setPen(dials::token(theme::MUTED));
        p.drawText(QRectF(0, Y(hour) - fm.height() / 2.0, r.left() - 8, fm.height()), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1:00").arg(hour, 2, 10, QLatin1Char('0')));
    }
    QList<QRectF> chosen;
    for (const Piece &piece : std::as_const(pieces_)) {
        const qint64 column = first.daysTo(piece.day);
        if (column < 0 || column >= n) continue;
        const Boot &b = boots_.at(piece.boot);
        const double inset = std::min(6.0, wide * 0.09);
        QRectF box(r.left() + double(column) * wide + inset, Y(piece.from), wide - 2 * inset, std::max(3.0, Y(piece.to) - Y(piece.from) - 1));
        if (!b.duration) box.setHeight(12);
        if (box.bottom() > r.bottom()) box.moveBottom(r.bottom());
        const bool faint = !shown_.contains(b.id);
        const QColor ink = dials::token(inkOf(b.end));
        p.setOpacity(faint ? 0.25 : 1);
        const double round = std::min(5.0, box.height() / 2);
        if (!b.duration) {
            p.setBrush(dials::alpha(ink, 0.10));
            p.setPen(QPen(ink, 1.2, Qt::DashLine));
            p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), round, round);
        } else {
            p.setPen(Qt::NoPen);
            const double full = b.end == End::Clean ? piece.boot == hover_ ? 0.72 : 0.52 : piece.boot == hover_ ? 1.0 : 0.86;
            if (theme::richGraphics() && b.end == End::Running && piece.last && box.height() > 8) {  // it goes on
                QLinearGradient open(box.topLeft(), box.bottomLeft());
                open.setColorAt(0, dials::alpha(ink, full));
                open.setColorAt(std::max(0.0, 1 - 16 / box.height()), dials::alpha(ink, full));
                open.setColorAt(1, dials::alpha(ink, 0.15));
                p.setBrush(open);
            } else p.setBrush(dials::alpha(ink, full));
            p.drawRoundedRect(box, round, round);
            if (b.end == End::Unclean && piece.last && box.height() >= 13) {
                const QPointF c(box.center().x(), box.bottom() - 7);
                p.setPen(QPen(dials::light() ? QColor(Qt::white) : dials::token(theme::BG0), 1.8, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(c - QPointF(3, 3), c + QPointF(3, 3));
                p.drawLine(c + QPointF(-3, 3), c + QPointF(3, -3));
            }
        }
        p.setOpacity(1);
        blocks_.append({box, piece.boot});
        if (!selected_.isEmpty() && b.id == selected_) chosen << box;
    }
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(dials::token(theme::FG), 1.6));
    for (const QRectF &box : std::as_const(chosen)) p.drawRoundedRect(box.adjusted(-2, -2, 2, 2), 6, 6);
    if (hasFocus()) {
        p.setPen(QPen(dials::alpha(dials::token(theme::ACCENT), 0.6), 1, Qt::DotLine));
        p.drawRoundedRect(QRectF(rect()).adjusted(4, 4, -4, -4), 12, 12);
    }
}

void Calendar::resizeEvent(QResizeEvent *e) { QWidget::resizeEvent(e); back_ = std::clamp(back_, 0, mostBack()); }

void Calendar::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton) { QWidget::mousePressEvent(e); return; }
    dragX_ = e->position().x();
    dragBack_ = back_;
    dragged_ = false;
}
void Calendar::mouseMoveEvent(QMouseEvent *e) {
    if (dragX_ && (dragged_ || std::abs(e->position().x() - *dragX_) > 6)) {
        dragged_ = true;
        setCursor(Qt::ClosedHandCursor);
        moveTo(dragBack_ + int(std::round((e->position().x() - *dragX_) / (plot().width() / columns()))));
        return;
    }
    const int hit = at(e->position());
    setCursor(hit >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (hit != hover_) { hover_ = hit; update(); }
}
void Calendar::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton || !dragX_) { QWidget::mouseReleaseEvent(e); return; }
    dragX_.reset();
    setCursor(Qt::ArrowCursor);
    if (dragged_) return;
    if (const int hit = at(e->position()); hit >= 0) Q_EMIT picked(boots_.at(hit).id);
}
void Calendar::leaveEvent(QEvent *e) { QWidget::leaveEvent(e); hover_ = -1; update(); }

void Calendar::wheelEvent(QWheelEvent *e) {
    const double turn = std::abs(e->angleDelta().x()) > std::abs(e->angleDelta().y()) ? e->angleDelta().x() : e->angleDelta().y();
    if (!turn) { e->ignore(); return; }
    wheel_ += turn / 120;
    const int steps = int(wheel_);
    if (e->modifiers() & Qt::ControlModifier) {
        if (steps) { wheel_ -= steps; wished_ = std::clamp(columns() - 2 * steps, 3, 62); back_ = std::clamp(back_, 0, mostBack()); hover_ = -1; update(); }
        e->accept();
        return;
    }
    // At either end the page around it scrolls.
    if ((turn > 0 && back_ >= mostBack()) || (turn < 0 && back_ <= 0)) { wheel_ = 0; e->ignore(); return; }
    if (steps) { wheel_ -= steps; moveTo(back_ + steps * std::max(1, columns() / 7)); }
    e->accept();
}

void Calendar::keyPressEvent(QKeyEvent *e) {
    const int key = e->key();
    if (key != Qt::Key_Left && key != Qt::Key_Right && key != Qt::Key_Home && key != Qt::Key_End) { QWidget::keyPressEvent(e); return; }
    QList<int> order;  // oldest first, what the filter shows
    for (int i = 0; i < boots_.size(); ++i) if (shown_.contains(boots_.at(i).id) && !boots_.at(i).id.isEmpty()) order << i;
    if (order.isEmpty()) return;
    std::sort(order.begin(), order.end(), [this](int a, int b) { return boots_.at(a).start < boots_.at(b).start; });
    qsizetype now = -1;
    for (qsizetype i = 0; i < order.size(); ++i) if (boots_.at(order.at(i)).id == selected_) now = i;
    const qsizetype to = key == Qt::Key_Home ? 0 : key == Qt::Key_End || now < 0 ? order.size() - 1
                       : std::clamp<qsizetype>(now + (key == Qt::Key_Left ? -1 : 1), 0, order.size() - 1);
    Q_EMIT picked(boots_.at(order.at(to)).id);
}

bool Calendar::event(QEvent *e) {
    if (e->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(e);
        if (legend_.contains(help->pos()))
            QToolTip::showText(help->globalPos(), QStringLiteral("<div style='max-width:460px;'>%1</div>").arg(
                tr("The next start found that this one was never closed: a crash, a hang or a forced power-off. Kernel events are recorded when a "
                   "boot ends normally, so such a boot has none; its last saved kernel messages and its crash records are shown instead.").toHtmlEscaped()), this);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

void Calendar::contextMenuEvent(QContextMenuEvent *e) {
    if (boots_.isEmpty()) return;
    QList<QStringList> rows;
    for (const Boot &b : std::as_const(boots_))
        rows << QStringList{QDateTime::fromSecsSinceEpoch(b.start).toString(QStringLiteral("yyyy-MM-dd HH:mm")), endWords(b.end), lastNames(b),
                            b.duration ? QString::number(*b.duration) : QString(), QString::number(b.events)};
    QMenu menu(this);
    auto *back = menu.addAction(tr("Earlier days"));
    auto *forth = menu.addAction(tr("Later days"));
    auto *reset = menu.addAction(tr("Back to today"));
    back->setEnabled(back_ < mostBack());
    forth->setEnabled(back_ > 0);
    menu.addSeparator();
    auto *table = menu.addAction(QCoreApplication::translate("ChartData", "View data table"));
    auto *csv = menu.addAction(QCoreApplication::translate("ChartData", "Export all data"));
    const auto *action = menu.exec(e->globalPos());
    if (action == back) moveTo(back_ + columns());
    else if (action == forth) moveTo(back_ - columns());
    else if (action == reset) { wished_ = 0; back_ = 0; update(); }
    else if (action == table) chartdata::table(this, {tr("Started"), tr("How it ended"), tr("Curves at the end"), tr("Seconds"), tr("Kernel events")}, rows);
    else if (action == csv) chartdata::exportRows(this, QStringLiteral("started,ended,curves,seconds,kernel_events"), rows, 3);
}

// ── Rows ────────────────────────────────────────────────────────────────────

void Rows::setBoots(const QList<Boot> &boots) {
    boots_ = boots;
    ambiguous_ = ambiguousNames(boots);
    scale_ = usualLongest(boots);
}

QSize Rows::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const {
    return {200, std::max(theme::compactDensity() ? 44 : 50, 2 * option.fontMetrics.height() + (theme::compactDensity() ? 10 : 16))};
}

void Rows::paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    QStyleOptionViewItem o = option;
    initStyleOption(&o, index);
    const QString plain = o.text;
    o.text.clear();
    o.icon = {};
    o.backgroundBrush = QBrush();
    const QWidget *w = option.widget;
    (w ? w->style() : QApplication::style())->drawControl(QStyle::CE_ItemViewItem, &o, p, w);
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const QRectF r = option.rect;
    if (index.data(ROLE_MARKED).toBool()) {
        p->setPen(Qt::NoPen);
        p->setBrush(dials::token(theme::WARN));
        p->drawRoundedRect(QRectF(r.left() + 2, r.top() + 7, 4, r.height() - 14), 2, 2);
    }
    const QFont font = option.font, small = smallFont(font), pillFont = smallFont(font, 0.87, QFont::DemiBold);
    QFont strong = font;
    strong.setWeight(QFont::DemiBold);
    const QFontMetrics fm(font), sm(small), bm(strong), pm(pillFont);
    const QVariant place = index.data(ROLE_INDEX);
    const int at = place.isValid() ? place.toInt() : -1;
    const QRectF sign(r.left() + 14, r.center().y() - 11, 22, 22);
    const double left = sign.right() + 14;
    if (at < 0 || at >= boots_.size()) {
        verdict::paintSign(*p, sign, verdict::Sign::Query, dials::token(theme::MUTED));
        p->setFont(font);
        p->setPen(dials::token(theme::FG));
        p->drawText(QRectF(left, r.top(), r.right() - left - 8, r.height()), Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(plain, Qt::ElideRight, int(r.right() - left - 8)));
        p->restore();
        return;
    }
    const Boot &b = boots_.at(at);
    const QColor ink = dials::token(inkOf(b.end));
    verdict::paintSign(*p, sign, signOf(b.end), ink);
    const QString day = dayName(QDateTime::fromSecsSinceEpoch(b.start).date(), QDate::currentDate(), locale()), time = clock(b.start);
    const double middle = r.center().y(), words = std::min(r.width() * 0.4, 10.5 * fm.height());
    p->setFont(strong);
    p->setPen(dials::token(theme::FG));
    const int dayWide = std::min(bm.horizontalAdvance(day) + 3, int(words) - fm.horizontalAdvance(time) - 6);
    p->drawText(QRectF(left, middle - fm.height() - 1, dayWide + 2, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, bm.elidedText(day, Qt::ElideRight, dayWide));
    p->setFont(font);
    p->setPen(dials::token(theme::FG_DIM));
    p->drawText(QRectF(left + dayWide + 6, middle - fm.height() - 1, words - dayWide, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, time);
    p->setFont(small);
    p->drawText(QRectF(left, middle + 1, words, sm.height()), Qt::AlignLeft | Qt::AlignVCenter, sm.elidedText(lengthWords(b), Qt::ElideRight, int(words)));

    // From the right: what the kernel reported, the graphics card's last curve, the processor's, how often they changed.
    double right = r.right() - 10;
    const double tall = pm.height() + 6;
    const double most = std::min(130.0, r.width() * 0.2), barFrom = left + words + 10;
    if (b.events) {
        const QString text = Words::tr("%1 events").arg(b.events);
        const double wide = pm.horizontalAdvance(text) + 18;
        const QRectF box(right - wide, middle - tall / 2, wide, tall);
        const QColor warn = dials::token(theme::WARN);
        p->setFont(pillFont);
        p->setPen(QPen(dials::alpha(warn, 0.5), 1));
        p->setBrush(dials::alpha(warn, 0.14));
        p->drawRoundedRect(box, 8, 8);
        p->setPen(dials::token(theme::FG));
        p->drawText(box, Qt::AlignCenter, text);
        right = box.left() - 6;
    }
    p->setFont(pillFont);
    QStringList kinds = kindsOf(b);
    for (auto it = kinds.crbegin(); it != kinds.crend(); ++it) {
        const QString text = shownName(*it, b.last.value(*it), ambiguous_);
        const double wide = pillWidth(pm, text, int(most));
        if (right - wide < barFrom) break;
        const QRectF box(right - wide, middle - tall / 2, wide, tall);
        paintPill(*p, box, text, *it, isStock(b.last.value(*it)));
        right = box.left() - 6;
    }
    p->setFont(small);
    // The bars end at one place in every row; the number of changes stands only where that leaves room for it.
    const double barTo = std::max(barFrom + 40, std::min(r.left() + r.width() * 0.60, r.right() - 250));
    if (const QString changes = changesWords(b); !changes.isEmpty() && right - sm.horizontalAdvance(changes) - 12 > barTo) {
        p->setPen(dials::token(theme::MUTED));
        p->drawText(QRectF(right - 140, r.top(), 138, r.height()), Qt::AlignRight | Qt::AlignVCenter, changes);
        right -= sm.horizontalAdvance(changes) + 6;
    }
    if (b.duration && right - 8 >= barTo) {
        const QRectF rail(barFrom, middle - 3, barTo - barFrom, 6);
        p->setPen(Qt::NoPen);
        p->setBrush(dials::pit());
        p->drawRoundedRect(rail, 3, 3);
        const double share = double(*b.duration) / double(scale_);
        QRectF lit = rail;
        lit.setWidth(std::max(4.0, rail.width() * std::min(1.0, share)));
        p->setBrush(dials::alpha(ink, b.end == End::Clean ? 0.70 : 0.95));
        p->drawRoundedRect(lit, 3, 3);
        if (share > 1.001) {  // longer than the scale: cut
            p->setPen(QPen(dials::token(theme::BG1), 2));
            for (double x : {8.0, 13.0}) p->drawLine(QPointF(lit.right() - x - 2, lit.bottom() + 1), QPointF(lit.right() - x + 2, lit.top() - 1));
        }
    }
    p->restore();
}

// ── Story ───────────────────────────────────────────────────────────────────

QWidget *emptyState(const QString &text) {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    auto *label = new QLabel(text);
    label->setProperty("role", "muted");
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    column->addWidget(label, 1);
    return page;
}

QWidget *story(const Story &s) {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    column->setSpacing(theme::GAP_S);
    const auto section = [column](const QString &name) { column->addSpacing(theme::GAP_XS); column->addWidget(cards::title(name)); };
    const auto addRecords = [column](const QList<QJsonObject> &records) {
        auto *host = new QWidget;
        auto *inside = new QVBoxLayout(host);
        inside->setContentsMargins(0, 0, 0, 0);
        inside->setSpacing(0);
        column->addWidget(host);
        auto *more = new QPushButton;
        const auto shown = std::make_shared<qsizetype>(0);
        const auto add = [=] {
            const qsizetype until = std::min(records.size(), *shown + 20);
            for (; *shown < until; ++*shown) {
                const QJsonObject e = records.at(*shown);
                const QString text = e.value(QStringLiteral("text")).toString(), kind = e.value(QStringLiteral("kind")).toString();
                const QString line = QDateTime::fromSecsSinceEpoch(qint64(e.value(QStringLiteral("t")).toDouble())).toString(QStringLiteral("HH:mm")) + QStringLiteral("  ") + recordTitle(text);
                fold(inside, line.size() > 110 ? line.left(109) + QStringLiteral("…") : line, 260, [text] { return text; });
                if (auto *key = qobject_cast<QToolButton *>(inside->itemAt(inside->count() - 2)->widget()))
                    key->setToolTip(QStringLiteral("%1 · %2 · %3").arg(e.value(QStringLiteral("name")).toString(), kind, e.value(QStringLiteral("src")).toString()));
            }
            more->setText(Words::tr("Show %1 more").arg(std::min<qsizetype>(20, records.size() - *shown)));
            more->setVisible(*shown < records.size());
        };
        column->addWidget(more, 0, Qt::AlignLeft);
        QObject::connect(more, &QPushButton::clicked, host, add);
        add();
    };
    if (s.boot.isEmpty()) {
        column->addWidget(cards::title(Words::tr("Crash records without a boot")));
        column->addWidget(cards::remark(Words::tr("The firmware kept these records, but no recorded boot was running when they were written.")));
        addRecords(s.records);
        column->addStretch(1);
        return page;
    }
    const Boot b = parse(s.boot);
    const bool bad = b.end == End::Unclean;

    // How it ended.
    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_M);
    auto *sign = new verdict::SignView(38);
    sign->set(signOf(b.end), inkOf(b.end));
    head->addWidget(sign, 0, Qt::AlignTop);
    auto *words = new QVBoxLayout;
    words->setSpacing(2);
    auto *when = cards::title(span(b, locale()));
    when->setWordWrap(true);
    words->addWidget(when);
    auto *how = new QLabel(outcome(b));
    how->setWordWrap(true);
    words->addWidget(how);
    QStringList facts;
    const QJsonObject fpdt = s.boot.value(QStringLiteral("fpdt")).toObject();
    if (fpdt.value(QStringLiteral("firmware_ms")).isDouble()) {
        facts << Words::tr("Firmware %1 s").arg(locale().toString(fpdt.value(QStringLiteral("firmware_ms")).toDouble() / 1000, 'f', 1));
        if (fpdt.value(QStringLiteral("loader_ms")).isDouble()) facts << Words::tr("boot loader %1 s").arg(locale().toString(fpdt.value(QStringLiteral("loader_ms")).toDouble() / 1000, 'f', 1));
    }
    QString said = facts.join(QStringLiteral(", ")).toHtmlEscaped();
    if (!b.id.isEmpty()) said += (said.isEmpty() ? QString() : QStringLiteral(" · ")) + QStringLiteral("<a href='copy' style='color:%1; text-decoration:none;'>%2</a>")
                                     .arg(QLatin1String(theme::ACCENT), Words::tr("Boot %1").arg(b.id.left(8)).toHtmlEscaped());
    auto *small = cards::remark(said);
    small->setTextFormat(Qt::RichText);
    small->setToolTip(b.id + QLatin1Char('\n') + Words::tr("Click to copy it."));
    QObject::connect(small, &QLabel::linkActivated, small, [id = b.id, small] {
        QApplication::clipboard()->setText(id);
        QToolTip::showText(QCursor::pos(), Words::tr("Copied"), small);
    });
    words->addWidget(small);
    head->addLayout(words, 1);
    column->addLayout(head);

    if (!b.states.isEmpty()) {
        section(Words::tr("Curves during this boot"));
        column->addWidget(new Trail(b, s.ambiguous));
        const QJsonObject values = s.boot.value(QStringLiteral("curve_values")).toObject();
        for (const QString &kind : kindsOf(b)) {
            const QJsonValue recorded = values.value(kind).toObject().value(QStringLiteral("values"));
            if (recorded.isUndefined() || recorded.isNull()) continue;
            QStringList plain;
            if (kind == QLatin1String("cpu_co")) {
                QList<std::pair<std::array<int, 3>, QJsonValue>> cores;
                const QJsonObject o = recorded.toObject();
                for (auto it = o.begin(); it != o.end(); ++it) if (const auto k = curvevalues::coKey(it.key())) cores.append({*k, it.value()});
                std::sort(cores.begin(), cores.end(), [](const auto &x, const auto &y) { return x.first < y.first; });
                QList<CoreGrid::Cell> cells;
                double full = 30;
                for (const auto &[k, v] : std::as_const(cores)) {
                    const QString group = k[1] ? QStringLiteral("CCD%1.%2").arg(k[0]).arg(k[1]) : QStringLiteral("CCD%1").arg(k[0]);
                    const double offset = v.toDouble();
                    full = std::max(full, std::abs(offset));
                    cells.append({QStringLiteral("C%1").arg(k[2]), group, v.isDouble() ? std::optional(offset) : std::nullopt,
                                  offset < 0 ? QChar(0x2212) + QString::number(-offset) : curvevalues::number(v), {}, false});
                }
                if (!cells.isEmpty()) {
                    auto *grid = new CoreGrid;
                    grid->setCells(cells, full);
                    column->addWidget(grid);
                    continue;
                }
                plain = curvevalues::lines(kind, recorded);
            } else {
                const QJsonObject o = recorded.toObject();
                for (auto it = o.begin(); it != o.end(); ++it) {
                    const auto curve = curvevalues::vfPoints(it.value());
                    if (curve.isEmpty()) { plain << curvevalues::caption(it.key()) + QStringLiteral(": ") + curvevalues::number(it.value()); continue; }
                    QVector<LineChart::Point> points;
                    for (const auto &[point, mhz] : curve) points.append({double(point), mhz, Words::tr("point %1").arg(point)});
                    auto *chart = new LineChart;
                    chart->setFixedHeight(130);
                    chart->setAccent(&theme::OK);
                    chart->setAccessibleName(Words::tr("Offsets of the GPU curve"));
                    chart->setPoints(points, QStringLiteral("MHz"), QStringLiteral("offset_mhz"));
                    column->addWidget(cards::remark(Words::tr("Offset at each point of the GPU curve")));
                    column->addWidget(chart);
                }
                if (!recorded.isObject()) plain = curvevalues::lines(kind, recorded);
            }
            if (!plain.isEmpty()) column->addWidget(cards::remark(kindName(kind) + QStringLiteral(" · ") + plain.join(QStringLiteral(" · "))));
        }
    }

    if (const QJsonArray flight = s.boot.value(QStringLiteral("flight")).toArray(); !flight.isEmpty()) {
        const int interval = s.boot.value(QStringLiteral("flight_interval")).toInt(5);
        const double seconds = flight.last().toObject().value(QStringLiteral("t")).toDouble() - flight.first().toObject().value(QStringLiteral("t")).toDouble();
        const int minutes = std::max(1, int(std::round(seconds / 60)));
        section(bad ? Words::tr("The last %1 minutes before it stopped").arg(minutes) : Words::tr("The last %1 minutes").arg(minutes));
        auto *grid = new cards::Grid(170, 4);
        const auto put = [&](const char *key, const QString &name, const QString &unit, const char *const &ink) {
            const auto r = readings(flight, QLatin1String(key), interval);
            if (!r.isEmpty()) grid->add(readingCard(name, unit, r, ink, bad));
            return !r.isEmpty();
        };
        put("cpu_c", Words::tr("CPU temperature"), QStringLiteral("°C"), theme::INFO);
        put("pkg_w", Words::tr("CPU power"), QStringLiteral("W"), theme::PURPLE);
        put("mhz", Words::tr("Clock"), QStringLiteral("MHz"), theme::ACCENT);
        put("fan", Words::tr("Fans"), QStringLiteral("RPM"), theme::OK);
        const bool gpu = put("gpu_c", Words::tr("GPU temperature"), QStringLiteral("°C"), theme::WARN);
        column->addWidget(grid);
        if (!gpu && flight.last().toObject().value(QStringLiteral("dgpu")).toString() == QLatin1String("suspended"))
            column->addWidget(cards::remark(Words::tr("The graphics card was asleep.")));
    }

    if (const QJsonObject events = s.boot.value(QStringLiteral("events")).toObject(); !events.isEmpty()) {
        section(Words::tr("Kernel events"));
        QVector<BarChart::Bar> bars;
        for (auto it = events.begin(); it != events.end(); ++it) bars.append({it.key(), it.value().toDouble(), QString::number(it.value().toInt())});
        std::stable_sort(bars.begin(), bars.end(), [](const auto &x, const auto &y) { return x.value > y.value; });
        auto *chart = new BarChart;
        chart->setInCard(&theme::WARN);
        chart->setBars(bars);
        column->addWidget(chart);
    }
    if (!s.records.isEmpty()) {
        section(Words::tr("Crash records (%1)").arg(s.records.size()));
        addRecords(s.records);
    }
    if (!s.before.isEmpty()) {
        section(Words::tr("Changed since the boot before"));
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(theme::GAP_L);
        grid->setVerticalSpacing(theme::GAP_XS);
        grid->setColumnStretch(1, 1);
        int row = 0;
        const QString length = Text::tr("Length");
        for (const Change &c : changes(s.before, s.boot)) {
            if (!c.changed || c.group == length) continue;  // no two sessions are equally long
            auto *name = cards::remark(c.group == Text::tr("Kernel events") ? c.group + QStringLiteral(" · ") + c.label : c.label == Text::tr("End") ? c.group : c.label);
            name->setWordWrap(false);
            grid->addWidget(name, row, 0);
            auto *what = new QLabel(QStringLiteral("%1  →  <b>%2</b>").arg(c.before.toHtmlEscaped(), c.after.toHtmlEscaped()));
            what->setTextFormat(Qt::RichText);
            what->setWordWrap(true);
            grid->addWidget(what, row++, 1);
        }
        if (row) column->addLayout(grid);
        else column->addWidget(cards::remark(Words::tr("Nothing changed.")));
    }
    column->addSpacing(theme::GAP_XS);
    if (bad && s.kernelMessages) fold(column, Words::tr("Last kernel messages"), 260, s.kernelMessages);
    if (s.details) fold(column, Words::tr("Details as text"), 300, s.details);
    column->addStretch(1);
    return page;
}

}  // namespace bootwidgets
