#pragma once
struct HomeTabTest;
// Experimental UI primitives. Presentation only: no hardware access and no polling.
// Classic mode never instantiates these widgets.
#include "glyphs.h"
#include "refreshrate.h"
#include "theme.h"
#include <numeric>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QDateTime>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QIcon>
#include <QPixmap>
#include <QPolygonF>
#include <QPen>
#include <QPushButton>
#include <QToolButton>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QVector>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <time.h>

namespace experimentalui {
/// The next titled part of a long page. Experimental: a tab of its own (`tabs` is made on the first call);
/// Classic: the title as a line of the page itself. Returns the layout the part's widgets go in.
inline QVBoxLayout *pagePart(QVBoxLayout *page, QTabWidget *&tabs, const QString &title) {
    if (!theme::experimentalEnabled()) {
        page->addWidget(new QLabel(title));
        return page;
    }
    if (!tabs) {
        tabs = new QTabWidget;
        page->addWidget(tabs, 1);
    }
    auto *part = new QWidget;
    auto *layout = new QVBoxLayout(part);
    layout->setContentsMargins(0, theme::GAP_S, 0, 0);
    layout->setSpacing(page->spacing());
    tabs->addTab(part, QString(title).remove(QStringLiteral("<b>")).remove(QStringLiteral("</b>")));
    return layout;
}

// Purpose-drawn navigation symbols: consistent 18 px line icons in all
// palettes, without icon-font or KDE-theme dependencies. One neutral stroke, or
// per-page colours when the preference is on; the navigation button carries the selection marker.
inline const char *pageColor(const QString &page) {
    if (page == "Ryzen Curve" || page == "AMD GPU") return "#ED1C24";  // same vendor colour, different symbol
    if (page == "NVIDIA Curve") return "#76B900";
    if (page == "Intel Undervolt") return "#007DC3";
    if (page == "Health" || page == "GPU") return theme::OK;
    if (page == "Memory" || page == "Scenes") return theme::PURPLE;
    if (page == "Firmware") return "#179A8C";  // teal: board-level code, apart from Optimizations' blue
    if (page == "Optimizations") return theme::INFO;
    if (page == "Lighting") return theme::WARN;
    return theme::ACCENT;
}
inline QIcon navigationIcon(const QString &page) {
    const auto draw = [&page](const char *color) {
        QPixmap px(64, 64);
        px.setDevicePixelRatio(2.0);
        px.fill(Qt::transparent);
        QPainter p(&px);
        p.scale(32.0 / 18, 32.0 / 18);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor(QString::fromLatin1(color)), 1.55,
                      Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        if (page == QLatin1String("AMD GPU")) {
            // A graphics card seen from the fan side: mounting bracket, board, one three-blade
            // fan and the PCIe edge connector. Deliberately no vendor mark.
            p.drawPolyline(QPolygonF{{3.2,2.6},{1.8,2.6},{1.8,15.6}});
            p.drawRoundedRect(QRectF(3.8, 4.2, 12.4, 8.6), 1.4, 1.4);
            const QPointF c(9.6, 8.5);
            p.drawEllipse(c, 3.1, 3.1);
            QPainterPath blades;
            for (int k = 0; k < 3; ++k) {
                const double a = k * 2.0943951;  // 120 degrees
                const auto at = [&](double r, double da) { return c + QPointF(r * std::cos(a + da), r * std::sin(a + da)); };
                blades.moveTo(at(0.9, 0));
                blades.quadTo(at(2.0, 0.55), at(2.6, 1.25));
            }
            p.drawPath(blades);
            p.drawPolyline(QPolygonF{{6.2,12.8},{6.2,15.2},{13.4,15.2},{13.4,12.8}});
            p.drawLine(QPointF(8.6, 12.8), QPointF(8.6, 15.2));
        } else if (page == QLatin1String("Ryzen Curve")) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(QString::fromLatin1(color)));
            p.drawPolygon(QPolygonF{{2,2},{16,2},{16,16},{12,12},{12,6},{6,6}});
            p.drawPolygon(QPolygonF{{2,7},{6,11},{6,12},{10,12},{14,16},{2,16}});
        } else if (page == QLatin1String("NVIDIA Curve")) {
            p.setPen(QPen(QColor(QString::fromLatin1(color)), 1.7));
            QPainterPath eye;
            eye.moveTo(1,9);
            eye.cubicTo(5,2,12,2,17,9);
            eye.cubicTo(13,15,6,16,3,10);
            eye.cubicTo(6,6,11,5,14,9);
            eye.cubicTo(11,12,8,12,7,9);
            p.drawPath(eye);
        } else if (page == QLatin1String("Firmware")) {
            // A flash/ROM package with pins on both sides and a stylised "FW" on the die.
            p.drawRoundedRect(QRectF(3.6, 2.8, 10.8, 12.4), 1.6, 1.6);
            for (double y : {5.6, 9.0, 12.4}) {
                p.drawLine(QPointF(1.4, y), QPointF(3.6, y));
                p.drawLine(QPointF(14.4, y), QPointF(16.6, y));
            }
            QPen letters = p.pen();
            letters.setWidthF(1.25);
            p.setPen(letters);
            p.drawPolyline(QPolygonF{{7.9, 6.2}, {5.6, 6.2}, {5.6, 11.8}});   // F
            p.drawLine(QPointF(5.6, 9.0), QPointF(7.4, 9.0));
            p.drawPolyline(QPolygonF{{8.6, 6.2}, {9.5, 11.8}, {10.5, 8.4}, {11.5, 11.8}, {12.4, 6.2}});  // W
        } else if (page == QLatin1String("Memory")) {
            p.drawRoundedRect(QRectF(1.5,5,15,8),1,1);
            for (int x : {4,8,12}) p.drawRect(QRectF(x,7,2,3));
            for (int x : {4,6,8,12,14}) p.drawLine(QPointF(x,13),QPointF(x,15));
        } else if (page == QLatin1String("GPU")) {
            p.drawRoundedRect(QRectF(2,4,14,10),1,1);
            p.drawEllipse(QPointF(7,9),3,3);
            p.drawLine(QPointF(12,7),QPointF(14,7));
        } else if (page == QLatin1String("Favorites")) {
            p.drawPolygon(QPolygonF{{9,2},{11,6.5},{16,7},{12.3,10.5},{13.3,15.6},
                                    {9,13.2},{4.7,15.6},{5.7,10.5},{2,7},{7,6.5}});
        } else if (page == QLatin1String("Operations")) {
            for (int y : {4,9,14}) {
                p.drawPoint(QPointF(3,y));
                p.drawLine(QPointF(6,y), QPointF(15,y));
            }
        } else if (page == QLatin1String("Collapse") || page == QLatin1String("Expand")) {
            p.drawRoundedRect(QRectF(2,3,14,12), 1.5, 1.5);
            p.drawLine(QPointF(6,3), QPointF(6,15));
            const int x = page == QLatin1String("Collapse") ? 12 : 9;
            p.drawPolyline(QPolygonF{{qreal(x),6},{qreal(21-x),9},{qreal(x),12}});
        } else if (page == QLatin1String("Home")) {
            p.drawLine(QPointF(2.8, 8.8), QPointF(9, 3.2));
            p.drawLine(QPointF(9, 3.2), QPointF(15.2, 8.8));
            p.drawRoundedRect(QRectF(4.7, 8.3, 8.6, 7), 0.7, 0.7);
            p.drawLine(QPointF(9, 15.3), QPointF(9, 11.5));
        } else if (page == QLatin1String("Health")) {
            p.drawRoundedRect(QRectF(2, 3, 14, 12), 3, 3);
            p.drawPolyline(QPolygonF{QPointF(3.6, 9), QPointF(6, 9),
                QPointF(7.5, 6), QPointF(9.5, 12), QPointF(11, 8.5), QPointF(14.5, 8.5)});
        } else if (page == QLatin1String("Intel Undervolt")) {
            p.drawRoundedRect(QRectF(4.5, 4.5, 9, 9), 1.6, 1.6);
            p.drawRect(QRectF(7.2, 7.2, 3.6, 3.6));
            for (int v : {6, 10, 13}) {
                p.drawLine(QPointF(v, 2), QPointF(v, 4.5));
                p.drawLine(QPointF(v, 13.5), QPointF(v, 16));
                p.drawLine(QPointF(2, v), QPointF(4.5, v));
                p.drawLine(QPointF(13.5, v), QPointF(16, v));
            }
        } else if (page == QLatin1String("Optimizations")) {
            for (int y : {4, 9, 14}) p.drawLine(QPointF(2.5, y), QPointF(15.5, y));
            for (const QPointF &pos : {QPointF(6, 4), QPointF(12, 9), QPointF(8, 14)}) {
                p.setBrush(QColor(QString::fromLatin1(theme::BG1)));
                p.drawEllipse(pos, 1.8, 1.8);
            }
        } else if (page == QLatin1String("Scenes")) {
            p.drawRoundedRect(QRectF(2.8, 4, 10.5, 10.3), 1.5, 1.5);
            p.drawLine(QPointF(6, 2.5), QPointF(15.3, 2.5));
            p.drawLine(QPointF(15.3, 2.5), QPointF(15.3, 12));
            p.drawLine(QPointF(5.5, 8.5), QPointF(10.8, 8.5));
        } else if (page == QLatin1String("Lighting")) {
            p.drawEllipse(QRectF(5, 3.5, 8, 8));
            p.drawLine(QPointF(6.5, 13.2), QPointF(11.5, 13.2));
            p.drawLine(QPointF(7.2, 15.2), QPointF(10.8, 15.2));
            p.drawLine(QPointF(9, 1.2), QPointF(9, 2));
            p.drawLine(QPointF(3, 5), QPointF(4, 5.5));
            p.drawLine(QPointF(14, 5.5), QPointF(15, 5));
        } else {
            p.drawRoundedRect(QRectF(3.2, 2.7, 11.6, 12.6), 2, 2);
            for (int y : {6, 9, 12}) {
                p.drawLine(QPointF(6, y), QPointF(8, y));
                p.drawLine(QPointF(10.5, y), QPointF(12.3, y));
            }
        }
        p.end();
        return px;
    };
    if (!theme::colorNavIcons()) {
        QIcon icon(draw(theme::FG_DIM));
        icon.addPixmap(draw(theme::ACCENT), QIcon::Normal, QIcon::On);  // the checked key: the current page
        return icon;
    }
    return QIcon(draw(pageColor(page)));
}

// Magnifier for the top bar's search field and the navigator, same stroke as the page icons.
inline QIcon searchIcon(const char *color) {
    QPixmap px(32, 32);
    px.setDevicePixelRatio(2.0);
    px.fill(Qt::transparent);
    QPainter p(&px);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(QString::fromLatin1(color)), 1.6, Qt::SolidLine, Qt::RoundCap));
    p.drawEllipse(QPointF(7, 7), 4.3, 4.3);
    p.drawLine(QPointF(10.3, 10.3), QPointF(13.8, 13.8));
    p.end();
    return QIcon(px);
}

// Status dot (top bar's power-profile chip): a plain dot in the profile's colour.
inline QIcon dotIcon(const QColor &color) {
    QPixmap px(20, 20);
    px.setDevicePixelRatio(2.0);
    px.fill(Qt::transparent);
    QPainter p(&px);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QPointF(5, 5), 3, 3);
    p.end();
    return QIcon(px);
}

// One compact disclosure for an advanced/rarely-used section. Reparents neither
// widgets nor operations; the caller puts its existing panel immediately after it.
// Persisting disclosure state is intentionally left to the owning page.
inline void rememberSplitter(QSplitter *splitter, const QString &key) {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("centurion"), QStringLiteral("gui"));
    const QByteArray state = settings.value(key).toByteArray();
    if (!state.isEmpty()) splitter->restoreState(state);
    QObject::connect(splitter, &QSplitter::splitterMoved, splitter,
                     [splitter, key](int, int) {
        QSettings prefs(QSettings::IniFormat, QSettings::UserScope,
                        QStringLiteral("centurion"), QStringLiteral("gui"));
        prefs.setValue(key, splitter->saveState());
    });
}

inline QToolButton *disclosure(const QString &text, QWidget *panel, bool expanded = false) {
    auto *toggle = new QToolButton;
    toggle->setObjectName(QStringLiteral("expDisclosure"));
    toggle->setText(text);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    // Full row: its top rule then spans the page like every other divider.
    toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    toggle->setCheckable(true);
    toggle->setChecked(expanded);
    panel->setVisible(expanded);
    QObject::connect(toggle, &QToolButton::toggled, panel, [panel, toggle](bool on) {
        panel->setVisible(on);
        toggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    return toggle;
}

// Graph drawn from existing samples; missing dGPU temperatures intentionally
// break the line rather than pretending an asleep GPU has a zero temperature.
/// Temperatures of the last hour. Filled whenever Home reads its sensors anyway, so the chart opens with its past.
struct TemperatureLog {
    struct Sample { qint64 ms; std::optional<double> cpu, gpu; };
    // Keep the horizontal time axis advancing over suspend as well as idle.
    struct BootClock {
        QElapsedTimer fallback;
        qint64 origin = -1;
        static qint64 now() {
            timespec ts{};
            return ::clock_gettime(CLOCK_BOOTTIME, &ts) == 0 ? qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000 : -1;
        }
        void start() { fallback.start(); origin = now(); }
        qint64 elapsed() const {
            const auto at = now();
            return origin >= 0 && at >= origin ? at - origin : fallback.elapsed();
        }
    };
    TemperatureLog() { clock.start(); }
    void append(std::optional<double> cpu, std::optional<double> gpu) {
        const qint64 now = clock.elapsed();
        samples.append({now, cpu, gpu});
        while (!samples.isEmpty() && (samples.size() > 8192 || samples.first().ms < now - 3600000)) samples.removeFirst();
    }
    QVector<Sample> samples;
    BootClock clock;
};

class TemperaturePlot : public QWidget {
public:
    explicit TemperaturePlot(QWidget *parent = nullptr, std::shared_ptr<TemperatureLog> log = nullptr)
        : QWidget(parent), log_(log ? std::move(log) : std::make_shared<TemperatureLog>()), samples_(log_->samples) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMouseTracking(true);
        setAccessibleName(QObject::tr("Temperature history"));
        setAccessibleDescription(QObject::tr("CPU and EC GPU temperatures. Missing samples and gaps are not estimated."));
    }
    QSize minimumSizeHint() const override {
        const QFontMetrics fm(legendFont());
        const int labels = fm.horizontalAdvance(QStringLiteral("12:34:56")) + 2 * fm.horizontalAdvance(QStringLiteral("CPU  105°")) + 4 * theme::GAP_XL;
        return {labels, std::max(116, 6 * fm.height() + theme::GAP_L)};
    }
    void append(std::optional<double> cpu, std::optional<double> gpu) {
        log_->append(cpu, gpu);
        update();
    }
    void setRangeMinutes(int minutes) {
        rangeMinutes_ = std::clamp(minutes, 1, 60);
        update();
    }
    /// Lowest, mean and highest reading of the shown range; nothing without a sample.
    struct Span { double low = 0, mean = 0, high = 0; };
    std::optional<Span> span(bool cpu) const {
        Span s;
        int n = 0;
        const qint64 from = log_->clock.elapsed() - qint64(rangeMinutes_) * 60000;
        for (const auto &sample : samples_) {
            const auto &value = cpu ? sample.cpu : sample.gpu;
            if (!value || sample.ms < from) continue;
            s.low = n ? std::min(s.low, *value) : *value;
            s.high = n ? std::max(s.high, *value) : *value;
            s.mean += *value;
            ++n;
        }
        if (!n) return std::nullopt;
        s.mean /= n;
        return s;
    }
    std::optional<double> latest(bool cpu) const {
        if (samples_.isEmpty() || log_->clock.elapsed() - samples_.constLast().ms > gapMs()) return std::nullopt;
        return cpu ? samples_.constLast().cpu : samples_.constLast().gpu;
    }
protected:
    void mouseMoveEvent(QMouseEvent *e) override { hoverX_ = e->position().x(); update(); }
    void leaveEvent(QEvent *e) override { QWidget::leaveEvent(e); hoverX_ = -1; update(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        // The same room at both sides, so the chart stands in the middle.
        const int side = fontMetrics().horizontalAdvance(QStringLiteral("100")) + 12;
        const int lineHeight = fontMetrics().height() + 6;
        const QRectF plot = QRectF(rect()).adjusted(side, lineHeight + theme::GAP_S, -side, -lineHeight);
        const qint64 now = log_->clock.elapsed(), rangeMs = qint64(rangeMinutes_) * 60000;
        const qint64 firstMs = now - rangeMs;
        if (plot.width() < 30 || plot.height() < 30) return;
        const QColor muted(theme::MUTED), grid(theme::BORDER_SOFT);
        const auto xOf = [&](qint64 ms) { return plot.right() - (now - ms) * plot.width() / double(rangeMs); };
        const auto yOf = [&](double t) { return plot.bottom() - (std::clamp(t, 25.0, 105.0) - 25.0) / 80.0 * plot.height(); };
        QFont caption = font();
        if (caption.pointSizeF() > 2) caption.setPointSizeF(caption.pointSizeF() - 1);
        caption.setWeight(QFont::Normal);
        p.setFont(caption);
        // Keep grid labels one line apart even with enlarged typography.
        const int labelGap = p.fontMetrics().height() + theme::GAP_XS;
        const int step = plot.height() >= 8 * labelGap ? 10 : (plot.height() >= 4 * labelGap ? 20 : 40);
        for (int t = step == 10 ? 30 : 40; t <= 100; t += step) {
            const double y = yOf(t);
            p.setPen(QPen(grid, 1, Qt::DashLine));
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            p.setPen(muted);
            p.drawText(QRectF(0, y - lineHeight / 2.0, side - 6, lineHeight), Qt::AlignRight | Qt::AlignVCenter, QString::number(t));
        }
        p.setPen(QPen(QColor(theme::BORDER), 1));
        p.drawLine(plot.bottomLeft(), plot.bottomRight());
        p.setPen(muted);
        const QRectF foot(plot.left(), plot.bottom() + 3, plot.width(), lineHeight);
        p.drawText(foot, Qt::AlignLeft, QObject::tr("-%1 min").arg(rangeMinutes_));
        p.drawText(foot, Qt::AlignRight, QObject::tr("Now"));
        const auto first = std::lower_bound(samples_.cbegin(), samples_.cend(), firstMs,
            [](const Sample &sample, qint64 ms) { return sample.ms < ms; });
        if (first == samples_.cend()) {
            p.drawText(plot, Qt::AlignCenter, QObject::tr("Waiting for sensor samples"));
            return;
        }
        const auto curve = [&](bool cpu, const QColor &color) {
            QPainterPath path;
            bool inSegment = false;
            qint64 previousMs = -1;
            for (auto it = first; it != samples_.cend(); ++it) {
                const auto &value = cpu ? it->cpu : it->gpu;
                if (!value || (previousMs >= 0 && it->ms - previousMs > gapMs())) inSegment = false;
                previousMs = it->ms;
                if (!value) continue;
                const QPointF at(xOf(it->ms), yOf(*value));
                if (inSegment) path.lineTo(at);
                else path.moveTo(at);
                inSegment = true;
            }
            p.setBrush(Qt::NoBrush);
            p.strokePath(path, QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (!inSegment || !latest(cpu)) return;
            p.setPen(Qt::NoPen);  // the live reading: a dot
            p.setBrush(color);
            p.drawEllipse(path.currentPosition(), 3, 3);
        };
        const QColor gpuInk(theme::OK), cpuInk(theme::INFO);
        curve(false, gpuInk);
        curve(true, cpuInk);

        // The line over the chart, in its middle: what the pointer is on, else the live readings.
        std::optional<double> cpu = latest(true), gpu = latest(false);
        QString when;
        if (hoverX_ >= plot.left() && hoverX_ <= plot.right()) {
            const qint64 at = now - qint64((plot.right() - hoverX_) / plot.width() * rangeMs);
            const auto nearest = std::min_element(first, samples_.cend(), [at](const Sample &a, const Sample &b) { return std::abs(a.ms - at) < std::abs(b.ms - at); });
            cpu.reset();
            gpu.reset();
            if (std::abs(nearest->ms - at) <= std::max<qint64>(gapMs(), rangeMs / 100)) { cpu = nearest->cpu; gpu = nearest->gpu; }
            when = QDateTime::currentDateTime().addMSecs(at - now).toString(QStringLiteral("HH:mm:ss"));
            p.setPen(QPen(QColor(theme::FG_DIM), 1));
            p.drawLine(QPointF(hoverX_, plot.top()), QPointF(hoverX_, plot.bottom()));
            p.setPen(Qt::NoPen);
            for (const auto &[value, ink] : {std::pair(gpu, gpuInk), std::pair(cpu, cpuInk)})
                if (value) { p.setBrush(ink); p.drawEllipse(QPointF(xOf(nearest->ms), yOf(*value)), 4, 4); }
        }
        p.setFont(legendFont());
        const QFontMetrics fm(p.font());
        const auto words = [](const char *name, const std::optional<double> &value) {
            return value ? QStringLiteral("%1  %2°").arg(QLatin1String(name)).arg(qRound(*value)) : QString::fromLatin1(name);
        };
        const QString cpuText = words("CPU", cpu), gpuText = words("GPU", gpu);
        const int dot = 16, gap = theme::GAP_XL;
        int x = (width() - (2 * dot + fm.horizontalAdvance(cpuText) + gap + fm.horizontalAdvance(gpuText)
                            + (when.isEmpty() ? 0 : fm.horizontalAdvance(when) + gap))) / 2;
        const auto say = [&](const QString &text, const QColor *mark, bool strong) {
            if (mark) {
                p.setPen(Qt::NoPen);
                p.setBrush(*mark);
                p.drawEllipse(QPointF(x + 4, lineHeight / 2.0), 3.6, 3.6);
                x += dot;
            }
            p.setPen(strong ? QColor(theme::FG) : muted);
            p.drawText(QRectF(x, 0, fm.horizontalAdvance(text) + 2, lineHeight), Qt::AlignLeft | Qt::AlignVCenter, text);
            x += fm.horizontalAdvance(text) + gap;
        };
        if (!when.isEmpty()) say(when, nullptr, true);
        say(cpuText, &cpuInk, cpu.has_value());
        say(gpuText, &gpuInk, gpu.has_value());
    }
private:
    friend struct ::HomeTabTest;
    using Sample = TemperatureLog::Sample;
    // Three readings missed in a row are a gap.
    static qint64 gapMs() { return 3 * std::max(refreshrate::HOME_MS, refreshrate::ms(refreshrate::Group::Home, refreshrate::HOME_MS)); }
    QFont legendFont() const { QFont f = font(); f.setWeight(QFont::DemiBold); return f; }
    std::shared_ptr<TemperatureLog> log_;
    QVector<Sample> &samples_;
    double hoverX_ = -1;
    int rangeMinutes_ = 5;
};

// The switches of one column. They stand one, two or three across (ColumnBox picks the count whose height comes
// closest to the neighbours'); wide cells, such as a caption with its combo box, always share a row in pairs.
class SwitchBoard final : public QGridLayout {
public:
    SwitchBoard() {
        setHorizontalSpacing(theme::GAP_S);
        setVerticalSpacing(ROW_GAP);
        for (int c = 0; c < UNITS; ++c) setColumnStretch(c, 1);
    }
    static constexpr int ROW_GAP = 6;
    // Wide cells take a row each. Those added before the first switch stay above the switches, later ones go below them.
    void add(QWidget *cell, bool wide = false) {
        (wide ? switches_.isEmpty() ? above_ : below_ : switches_).append(cell);
        arrange(across_);
    }
    int width(int across) const {
        int need = 0;
        for (const auto &[cells, count] : {std::pair(above_, 1), std::pair(switches_, across), std::pair(below_, 1)}) {
            QList<int> column(count, 0);
            for (qsizetype i = 0; i < cells.size(); ++i)
                column[i % count] = std::max(column[i % count], cells[i]->minimumSizeHint().width());
            int all = (count - 1) * horizontalSpacing();
            for (int w : std::as_const(column)) all += w;
            need = std::max(need, all);
        }
        return need;
    }
    int height(int across) const {
        int all = -ROW_GAP;
        for (const auto &[cells, count] : {std::pair(above_, 1), std::pair(switches_, across), std::pair(below_, 1)})
            for (qsizetype i = 0; i < cells.size(); i += count) {
                int row = 0;
                for (qsizetype j = i; j < std::min<qsizetype>(i + count, cells.size()); ++j)
                    row = std::max(row, cells[j]->sizeHint().height());
                all += row + ROW_GAP;
            }
        return std::max(0, all);
    }
    // The count that fits `width` with the height nearest to `beside`; without neighbours, the lowest board.
    // `widest`: as many as fit, for a board on a card of its own.
    void fit(int width, int beside, bool widest = false) {
        int best = 1;
        for (int n = 2; n <= 3; ++n)
            // On a card of its own the rows above and below may narrow; they do not decide how the switches stand.
            if ((widest ? switchesWidth(n) : this->width(n)) <= width && (widest || std::abs(height(n) - beside) < std::abs(height(best) - beside))) best = n;
        if (best != across_) arrange(best);
    }

private:
    int switchesWidth(int across) const {
        QList<int> column(across, 0);
        for (qsizetype i = 0; i < switches_.size(); ++i)
            column[i % across] = std::max(column[i % across], switches_[i]->minimumSizeHint().width());
        return std::accumulate(column.cbegin(), column.cend(), (across - 1) * horizontalSpacing());
    }
    static constexpr int UNITS = 6;  // divides by one, two and three
    void arrange(int across) {
        across_ = across;
        int row = 0;
        for (const auto &[cells, count] : {std::pair(above_, 1), std::pair(switches_, across), std::pair(below_, 1)}) {
            for (qsizetype i = 0; i < cells.size(); ++i) {
                removeWidget(cells[i]);
                addWidget(cells[i], row + int(i) / count, int(i) % count * (UNITS / count), 1, UNITS / count);
            }
            row += (int(cells.size()) + count - 1) / count;
        }
    }
    int across_ = 2;
    QList<QWidget *> above_, switches_, below_;
};

// Columns side by side while they fit, one under the other in a narrower page.
class ColumnBox final : public QWidget {
public:
    // With `panels`, each titled column is a card of its own with its title in the middle.
    explicit ColumnBox(int spacing = theme::GAP_XL, bool panels = false) : panels_(panels), row_(new QBoxLayout(QBoxLayout::LeftToRight, this)) {
        row_->setContentsMargins(0, 0, 0, 0);
        row_->setSpacing(spacing);
        // The layout's own minimum would keep the box as wide as all columns together.
        row_->setSizeConstraint(QLayout::SetNoConstraint);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    }
    void addPart(QWidget *part, int stretch = 1) {
        row_->addWidget(part, stretch);
        columns_.append({part, nullptr, nullptr});
    }
    // A titled column of caption | control rows.
    QGridLayout *addColumn(const QString &title, const char *glyph) {
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(theme::GAP_S);
        grid->setVerticalSpacing(SwitchBoard::ROW_GAP);
        grid->setColumnStretch(1, 1);
        addTitled(title, glyph, grid);
        return grid;
    }
    SwitchBoard *addSwitches(const QString &title, const char *glyph) {
        auto *board = new SwitchBoard;
        addTitled(title, glyph, board);
        columns_.last().board = board;
        return board;
    }
    // A machine without fans or batteries has no use for the empty column. Switches can still arrive later.
    void dropEmpty() {
        for (qsizetype i = columns_.size() - 1; i >= 0; --i)
            if (!columns_[i].board && !columns_[i].grid->count()) delete columns_.takeAt(i).part;
    }
    // Side by side where `width` has room for every part, else one under the other. Side by side, the columns
    // end on one line: the switches take the count across that comes closest, the rest is shared between rows.
    void fit(int width) {
        for (const Column &c : std::as_const(columns_)) if (c.grid) holdSpacing(c.grid);
        int all = -row_->spacing(), shown = 0;
        for (const Column &c : std::as_const(columns_))
            if (!c.part->isHidden()) { all += minimumWidth(c) + row_->spacing(); ++shown; }
        auto want = !stacked_ && width >= all ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        if (row_->direction() != want) {
            // A scrolling page lays itself out anew inside this very pass. Should the columns ever need another width beside
            // each other than under each other, they stay under each other instead of turning until the stack is used up.
            if (!turns_) QMetaObject::invokeMethod(this, [this] { turns_ = 0; }, Qt::QueuedConnection);
            if (++turns_ > 3) want = QBoxLayout::TopToBottom;
            if (row_->direction() != want) { row_->setDirection(want); updateGeometry(); }
        }
        const bool across = want == QBoxLayout::LeftToRight;
        const int share = (across && shown ? (width - (shown - 1) * row_->spacing()) / shown : width) - padding();
        int tallest = 0;
        for (const Column &c : std::as_const(columns_))
            if (across && c.grid && !c.board && !c.part->isHidden()) tallest = std::max(tallest, naturalHeight(c.grid));
        for (const Column &c : std::as_const(columns_))
            if (c.board) {
                c.board->fit(share, tallest, panels_);
                if (across) tallest = std::max(tallest, naturalHeight(c.grid));
            }
        for (const Column &c : std::as_const(columns_)) {
            if (!c.grid) continue;
            const int gaps = rows(c.grid) - 1;
            const int extra = across && gaps > 0 ? std::clamp((tallest - naturalHeight(c.grid)) / gaps, 0, MAX_EXTRA) : 0;
            if (c.grid->verticalSpacing() != SwitchBoard::ROW_GAP + extra) {
                c.grid->setVerticalSpacing(SwitchBoard::ROW_GAP + extra);
                updateGeometry();
            }
        }
    }
    // One under the other whatever the width (a neighbour has the other half of the page).
    void setStacked(bool on) {
        stacked_ = on;
        fit(isVisible() ? width() : on ? 0 : QWIDGETSIZE_MAX);
    }
    QSize minimumSizeHint() const override {
        int width = 0, height = 0;
        const bool across = row_->direction() == QBoxLayout::LeftToRight;
        for (const Column &c : columns_) {
            if (c.part->isHidden()) continue;
            const int need = c.part->minimumSizeHint().height();
            width = std::max(width, minimumWidth(c));
            height = across ? std::max(height, need) : height + need + (height ? row_->spacing() : 0);
        }
        return {width, height};
    }
    QSize sizeHint() const override { return minimumSizeHint(); }

protected:
    bool event(QEvent *e) override {
        // A page not shown yet has no real width to decide on.
        if (isVisible() && (e->type() == QEvent::Show || e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest))
            fit(width());
        return QWidget::event(e);
    }

private:
    struct Column { QWidget *part; QGridLayout *grid; SwitchBoard *board; };
    static constexpr int MAX_EXTRA = 3 * theme::GAP_L;  // past this the rows no longer read as one group

    void addTitled(const QString &title, const char *glyph, QGridLayout *grid) {
        auto *host = panels_ ? new QFrame : new QWidget;
        auto *column = new QVBoxLayout(host);
        if (panels_) {
            host->setProperty("homeCard", true);
            column->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
        } else {
            column->setContentsMargins(0, 0, 0, 0);
        }
        column->setSpacing(theme::GAP_S);
        auto *head = new glyphs::Caption(title, QString::fromLatin1(glyph), panels_ ? 17 : 14);
        head->setProperty("role", panels_ ? "cardTitle" : "groupTitle");
        column->addWidget(head, 0, panels_ ? Qt::AlignHCenter : Qt::Alignment());
        column->addLayout(grid);
        column->addStretch(1);
        addPart(host);
        columns_.last().grid = grid;
    }
    // Not what a board three across needs: it folds before the columns do.
    int padding() const { return panels_ ? 2 * theme::GAP_L + 2 : 0; }
    int minimumWidth(const Column &c) const {
        return c.board ? std::max(c.board->width(1), c.part->layout()->itemAt(0)->minimumSize().width()) + padding()
                       : c.part->minimumSizeHint().width();
    }
    static int rows(const QGridLayout *grid) {
        QSet<int> used;
        for (int i = 0; i < grid->count(); ++i) {
            if (grid->itemAt(i)->isEmpty()) continue;  // hidden
            int row, column, rowSpan, columnSpan;
            grid->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
            used.insert(row);
        }
        return int(used.size());
    }
    // A row of controls inside a cell takes its spacing from the grid while the grid has one spacing, else from the style. The
    // space fit() puts between the rows can make the two equal: the columns would become wider and narrower with it.
    void holdSpacing(QGridLayout *grid) const {
        for (int i = 0; i < grid->count(); ++i) {
            auto *row = qobject_cast<QBoxLayout *>(grid->itemAt(i)->layout());
            if (!row || row->property("held").toBool()) continue;
            const int now = grid->verticalSpacing();
            grid->setVerticalSpacing(SwitchBoard::ROW_GAP);
            const int own = row->spacing();  // below zero: none of its own
            grid->setVerticalSpacing(now);
            row->setSpacing(own >= 0 ? own : style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing, nullptr, this));
            row->setProperty("held", true);
        }
    }
    // Without the space fit() has put between the rows.
    static int naturalHeight(const QGridLayout *grid) {
        return grid->sizeHint().height() - std::max(0, rows(grid) - 1) * (grid->verticalSpacing() - SwitchBoard::ROW_GAP);
    }

    const bool panels_;
    QBoxLayout *row_;
    bool stacked_ = false;
    int turns_ = 0;  // changes of direction since the event loop last ran
    QList<Column> columns_;
};
}
