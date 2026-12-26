#pragma once
// Experimental Calibration page: how far its models can be trusted, one row per phase and objective. Painting only.
#include "theme.h"

#include <QCoreApplication>
#include <QPainter>
#include <QVector>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <optional>

namespace calibrationcharts {

/// Shares from 0 to 1; what the report does not know stays empty and is never drawn as zero.
struct Score {
    QString phase, objective;
    std::optional<double> unseen, known;        ///< explained share of an unseen session, of an unseen run
    std::optional<double> hitUnseen, hitKnown;  ///< how often the 90% range held the measured value
};

enum class Trust { Unknown, Poor, Weak, Usable, Good };
inline Trust trust(const Score &s) {
    if (!s.unseen) return Trust::Unknown;
    return *s.unseen <= 0 ? Trust::Poor : *s.unseen < 0.3 ? Trust::Weak : *s.unseen < 0.6 ? Trust::Usable : Trust::Good;
}

class ScoreChart final : public QWidget {
public:
    static QString tr(const char *text) { return QCoreApplication::translate("calibrationcharts::ScoreChart", text); }
    explicit ScoreChart(QWidget *parent = nullptr) : QWidget(parent) { setAccessibleName(tr("Model quality")); }
    void setScores(const QVector<Score> &scores) {
        scores_ = scores;
        QStringList said;
        for (const Score &s : scores_) said << QStringLiteral("%1 %2: %3, %4").arg(s.phase, s.objective, percent(s.unseen), word(trust(s)));
        setAccessibleDescription(said.join(QStringLiteral("; ")));
        setMinimumHeight(minimumSizeHint().height());
        updateGeometry();
        update();
    }
    QSize minimumSizeHint() const override { return {520, int(std::max<qsizetype>(3, scores_.size() + 2)) * row()}; }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor muted(theme::MUTED), text(theme::FG), dim(theme::FG_DIM);
        if (scores_.isEmpty()) {
            p.setPen(muted);
            p.drawText(rect(), Qt::AlignCenter, tr("No fitted model yet. Run a calibration first."));
            return;
        }
        const int h = row(), gap = theme::GAP_L;
        const QFontMetrics fm(font());
        int phaseW = 0, objectiveW = 0, wordW = 0;
        for (const Score &s : scores_) {
            phaseW = std::max(phaseW, fm.horizontalAdvance(s.phase) + 8);
            objectiveW = std::max(objectiveW, fm.horizontalAdvance(s.objective) + 8);
        }
        for (Trust t : {Trust::Unknown, Trust::Poor, Trust::Weak, Trust::Usable, Trust::Good}) wordW = std::max(wordW, fm.horizontalAdvance(word(t)) + 26);
        const int numberW = fm.horizontalAdvance(QStringLiteral("100 %")) + 8;
        const double from = theme::GAP_XS + phaseW + objectiveW + 2 * gap, room = width() - from - 2 * numberW - wordW - 3 * gap;
        if (room < 80) return;
        const double first = room * 0.58, second = room - first;
        const QRectF accuracy(from, 0, first, h), range(from + first + numberW + gap, 0, second, h);
        const double verdict = width() - wordW;
        p.setPen(muted);
        const auto head = [&](double x, double w, const QString &title) {
            p.drawText(QRectF(x, 0, w, h), Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(title, Qt::ElideRight, int(w)));
        };
        head(accuracy.left(), first + numberW, tr("Predicts an unseen session"));
        head(range.left(), second + numberW, tr("90% range holds the result"));
        head(verdict, wordW, tr("Verdict"));

        const double bottom = h + scores_.size() * h;
        const auto hitX = [&](double v) { return range.left() + std::clamp((v - 0.5) / 0.5, 0.0, 1.0) * range.width(); };
        QColor zone(theme::OK);
        zone.setAlphaF(0.12F);
        p.setPen(Qt::NoPen);
        p.setBrush(zone);
        p.drawRoundedRect(QRectF(hitX(0.85), h, hitX(0.95) - hitX(0.85), bottom - h), 6, 6);
        QString phase;
        for (int i = 0; i < scores_.size(); ++i) {
            const Score &s = scores_.at(i);
            const double y = h + i * h, middle = y + h / 2.0;
            if (s.phase != phase) {
                phase = s.phase;
                p.setPen(QPen(QColor(theme::BORDER_SOFT), 1));
                p.drawLine(QPointF(0, y), QPointF(width(), y));
                QFont strong = font();
                strong.setWeight(QFont::DemiBold);
                p.setFont(strong);
                p.setPen(text);
                p.drawText(QRectF(theme::GAP_XS, y, phaseW + gap, h), Qt::AlignLeft | Qt::AlignVCenter, s.phase);
                p.setFont(font());
            }
            p.setPen(dim);
            p.drawText(QRectF(theme::GAP_XS + phaseW + gap, y, objectiveW, h), Qt::AlignLeft | Qt::AlignVCenter, s.objective);
            const Trust t = trust(s);
            const QColor ink(colour(t));
            // How much of an unseen session the model explains; the thin mark is the easier test, one unseen run.
            QColor rail(theme::FG);
            rail.setAlphaF(0.08F);
            p.setPen(Qt::NoPen);
            p.setBrush(rail);
            p.drawRoundedRect(QRectF(accuracy.left(), middle - 5, first, 10), 5, 5);
            if (s.unseen && *s.unseen > 0) {
                p.setBrush(ink);
                p.drawRoundedRect(QRectF(accuracy.left(), middle - 5, std::max(10.0, std::min(1.0, *s.unseen) * first), 10), 5, 5);
            }
            if (s.known && *s.known >= 0) {
                p.setBrush(text);
                p.drawRoundedRect(QRectF(accuracy.left() + std::min(1.0, *s.known) * first - 1.5, middle - 9, 3, 18), 1.5, 1.5);
            }
            p.setPen(s.unseen ? text : muted);
            p.drawText(QRectF(accuracy.right() + 4, y, numberW - 4, h), Qt::AlignRight | Qt::AlignVCenter, percent(s.unseen));
            // How often the stated range was right: near 90% is what it promises.
            p.setPen(QPen(QColor(theme::BORDER), 1));
            p.drawLine(QPointF(range.left(), middle), QPointF(range.right(), middle));
            p.setPen(Qt::NoPen);
            if (s.hitKnown) { p.setBrush(muted); p.drawEllipse(QPointF(hitX(*s.hitKnown), middle), 3.5, 3.5); }
            if (s.hitUnseen) { p.setBrush(QColor(*s.hitUnseen < 0.85 ? theme::WARN : theme::OK)); p.drawEllipse(QPointF(hitX(*s.hitUnseen), middle), 6, 6); }
            p.setPen(s.hitUnseen ? text : muted);
            p.drawText(QRectF(range.right() + 4, y, numberW - 4, h), Qt::AlignRight | Qt::AlignVCenter, percent(s.hitUnseen));
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            p.drawEllipse(QPointF(verdict + 5, middle), 4, 4);
            p.setPen(ink);
            p.drawText(QRectF(verdict + 16, y, wordW - 16, h), Qt::AlignLeft | Qt::AlignVCenter, word(t));
        }
        p.setPen(muted);
        for (const auto &[at, label] : {std::pair{0.0, "0 %"}, std::pair{0.5, "50 %"}, std::pair{1.0, "100 %"}})
            p.drawText(QRectF(accuracy.left() + at * first - at * 60, bottom, 60, h), (at <= 0 ? Qt::AlignLeft : at < 1 ? Qt::AlignHCenter : Qt::AlignRight) | Qt::AlignVCenter, QString::fromLatin1(label));
        p.drawText(QRectF(hitX(0.9) - 40, bottom, 80, h), Qt::AlignHCenter | Qt::AlignVCenter, QStringLiteral("90 %"));
        p.drawText(QRectF(range.left(), bottom, 60, h), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("50 %"));
    }
private:
    int row() const { return std::max(32, fontMetrics().height() + 14); }
    static QString percent(const std::optional<double> &v) { return v ? QStringLiteral("%1 %").arg(qRound(100 * std::max(0.0, *v))) : QStringLiteral("—"); }
    static const char *colour(Trust t) {
        return t == Trust::Good ? theme::OK : t == Trust::Usable ? theme::INFO : t == Trust::Weak ? theme::WARN : t == Trust::Poor ? theme::DANGER : theme::MUTED;
    }
    static QString word(Trust t) {
        switch (t) {
        case Trust::Good: return tr("Reliable");
        case Trust::Usable: return tr("Usable");
        case Trust::Weak: return tr("Weak");
        case Trust::Poor: return tr("Measure again");
        default: return tr("Not known");
        }
    }
    QVector<Score> scores_;
};

}  // namespace calibrationcharts
