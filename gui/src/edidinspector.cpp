#include "edidinspector.h"

#include "diagnostictools.h"
#include "diagreporttools.h"
#include "edidfields.h"
#include "theme.h"

#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTextCursor>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

using diagtools::text;

namespace {

// Read-only, common Hz axis. The band is only an explicit decoded VRR range;
// DTD marks are advertised progressive modes, not current compositor state.
class EdidTimingPlot final : public QWidget {
public:
    explicit EdidTimingPlot(QWidget *parent = nullptr) : QWidget(parent) { setMinimumHeight(86); }
    void setOffsetHandler(std::function<void(int)> handler) { offsetSelected_ = std::move(handler); }
    void setData(std::vector<edidfields::Timing> timings, int minimum, int maximum) {
        timings_ = std::move(timings); minimum_ = minimum; maximum_ = maximum; selected_ = -1; update();
    }
    void selectOffset(int offset) { selected_ = offset; update(); }
protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && offsetSelected_ && width() > 24
            && std::abs(event->position().y() - height()/2) <= 16) {
            const double high = axisMaximum();
            const edidfields::Timing *closest = nullptr;
            double distance = 8;
            for (const auto &timing : timings_) {
                const double delta = std::abs(event->position().x() - axisX(timing.refreshHz(), high));
                if (delta < distance) { closest = &timing; distance = delta; }
            }
            if (closest) {
                offsetSelected_(int(closest->offset));
                event->accept();
                return;
            }
        }
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        const QColor fg(theme::FG), accent(theme::ACCENT), info(theme::INFO);
        p.setPen(fg);
        if (timings_.empty() && maximum_ <= 0) {
            p.drawText(rect().adjusted(8, 4, -8, -4), Qt::AlignCenter | Qt::TextWordWrap,
                       QCoreApplication::translate("diag", "No verified progressive timing or explicit VRR range to plot."));
            return;
        }
        const double high = axisMaximum();
        const double left = 12, right = width() - 12;
        if (right <= left) return;
        const auto x = [&](double hz) { return axisX(hz, high); };
        const int axis = height()/2;
        p.setPen(QPen(QColor(theme::BORDER), 2)); p.drawLine(QPointF(left,axis),QPointF(right,axis));
        if (minimum_ > 0 && maximum_ >= minimum_) {
            p.setPen(QPen(info, 7, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(x(minimum_),axis-13),QPointF(x(maximum_),axis-13));
        }
        for (const auto &t : timings_) {
            const auto hz = x(t.refreshHz());
            const bool selected = selected_ >= int(t.offset) && selected_ < int(t.offset + t.length);
            p.setPen(QPen(selected ? accent : fg, selected ? 3 : 1));
            p.drawLine(QPointF(hz,axis-4),QPointF(hz,axis+(selected?15:8)));
        }
        p.setPen(fg); p.drawText(QRectF(left,axis+20,right-left,22),Qt::AlignLeft,QStringLiteral("0 Hz"));
        p.drawText(QRectF(left,axis+20,right-left,22),Qt::AlignRight,QStringLiteral("%1 Hz").arg(high,0,'f',0));
    }
private:
    double axisMaximum() const {
        double high = std::max(60.0, double(maximum_));
        for (const auto &timing : timings_) high = std::max(high, timing.refreshHz());
        return std::ceil(high / 10.0) * 10.0;
    }
    double axisX(double hz, double high) const { return 12 + hz / high * (width() - 24); }

    std::vector<edidfields::Timing> timings_;
    std::function<void(int)> offsetSelected_;
    int minimum_ = 0, maximum_ = 0, selected_ = -1;
};

}  // namespace

// Inspect the frozen report, never re-open a connector or change an EDID override.
void inspectEdid(QWidget *parent, const diag::Table &bytes, const QString &connector, int selectedOffset) {
    auto tr = [](const char *s) { return QCoreApplication::translate("diag", s); };
    QMap<QString, QByteArray> captures;
    QSet<QString> invalidConnectors;
    for (const auto &row : bytes.rows) {
        const QString name = row.value(0);
        if (invalidConnectors.contains(name)) continue;
        bool ok = false; const auto offset = row.value(2).toInt(&ok,16);
        auto &capture = captures[name];
        const QByteArray hex = row.value(3).toLatin1().toLower();
        const auto chunk = QByteArray::fromHex(hex);
        if (name.isEmpty() || !ok || offset != capture.size() || offset < 0 || offset >= 4096
            || chunk.isEmpty() || chunk.size() > 16 || offset + chunk.size() > 4096 || chunk.toHex(' ') != hex) {
            captures.remove(name);
            invalidConnectors.insert(name);
            continue;
        }
        capture.append(chunk);
    }
    if (captures.isEmpty() || (!connector.isEmpty() && (!captures.contains(connector)
        || selectedOffset < 0 || selectedOffset >= captures.value(connector).size()))) {
        QMessageBox::information(parent, tr("EDID Byte Inspector"), tr("The requested EDID bytes are missing or invalid."));
        return;
    }
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("edidByteInspector")); dlg.setWindowTitle(tr("EDID Byte Inspector")); dlg.resize(860, 720);
    auto *layout = new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Captured bytes only. The connector may have changed since the report was collected.")));
    if (!invalidConnectors.isEmpty())
        layout->addWidget(text(tr("Some connector captures contain invalid byte rows and were omitted.")));
    auto *selector = new QComboBox; selector->addItems(captures.keys()); layout->addWidget(selector);
    auto *summary = text(QString()); layout->addWidget(summary);
    auto *plot = new EdidTimingPlot; layout->addWidget(plot);
    auto *timingTree = new QTreeWidget; timingTree->setRootIsDecorated(false);
    timingTree->setHeaderLabels({tr("Offset"), tr("Scan mode"), tr("Active"), tr("Total"), tr("Pixel Clock (MHz)"),
        tr("Frame rate (Hz)"), tr("Field rate (Hz)"), tr("Source")});
    timingTree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    auto *split = new QSplitter(Qt::Vertical); split->addWidget(timingTree); layout->addWidget(split, 1);
    auto *bytePanel = new QWidget; auto *byteLayout = new QVBoxLayout(bytePanel); byteLayout->setContentsMargins(0,0,0,0);
    auto *offset = new QSpinBox; offset->setDisplayIntegerBase(16); offset->setPrefix(QStringLiteral("0x"));
    offset->setAccessibleName(tr("Selected byte offset")); byteLayout->addWidget(offset);
    plot->setOffsetHandler([offset](int pos) { offset->setValue(pos); });
    auto *detail = text(QString()); byteLayout->addWidget(detail);
    auto *raw = new QPlainTextEdit; raw->setReadOnly(true); raw->setLineWrapMode(QPlainTextEdit::NoWrap);
    raw->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont)); byteLayout->addWidget(raw, 1);
    split->addWidget(bytePanel); split->setSizes({170,300});
    QHash<QString, int> lastOffset;
    edidfields::Inspection inspection;
    auto update = [&] {
        const auto name = selector->currentText();
        const auto capture = captures.value(name);
        const int pos = offset->value();
        if (pos < 0 || pos >= capture.size()) return;
        lastOffset.insert(name, pos);
        QString info = tr("Byte %1 · block %2 · value %3").arg(pos).arg(pos/128).arg(QStringLiteral("0x%1").arg(quint8(capture.at(pos)),2,16,QLatin1Char('0')));
        for (const auto &field : inspection.fields) {
            const auto index = std::size_t(pos);
            if (index < field.offset || index - field.offset >= field.length) continue;
            info += QStringLiteral("\n%1 · 0x%2 + %3").arg(diagnostictools::edidFieldName(field.kind))
                .arg(qulonglong(field.offset), 4, 16, QLatin1Char('0')).arg(qulonglong(field.length));
            break;
        }
        if (std::size_t(pos/128)<inspection.blocks.size()) {
            const auto &block=inspection.blocks[std::size_t(pos/128)];
            info += QStringLiteral("\n") + (block.checksum ? tr("Checksum matches") : tr("Checksum mismatch"));
            if (!block.declared || !block.structure) info += QStringLiteral(" · ") + tr("Invalid extension boundaries or unexpected block count.");
        }
        if(capture.size()>=4096)info+=QStringLiteral("\n")+tr("Display capped at 4096 bytes; completeness is not established by this view.");
        detail->setText(info); plot->selectOffset(pos);
        const QSignalBlocker rawBlock(raw), treeBlock(timingTree);
        auto cursor=raw->textCursor(); cursor.movePosition(QTextCursor::Start); cursor.movePosition(QTextCursor::Down,QTextCursor::MoveAnchor,pos/16);
        cursor.movePosition(QTextCursor::StartOfLine); cursor.movePosition(QTextCursor::Right,QTextCursor::MoveAnchor,8+(pos%16)*3);
        cursor.movePosition(QTextCursor::Right,QTextCursor::KeepAnchor,2); raw->setTextCursor(cursor); raw->ensureCursorVisible();
        timingTree->clearSelection();
        for (int i=0; i<timingTree->topLevelItemCount(); ++i) {
            auto *item=timingTree->topLevelItem(i); const int start=item->data(0,Qt::UserRole).toInt();
            if (pos>=start && pos-start<item->data(0,Qt::UserRole + 1).toInt()) { timingTree->setCurrentItem(item); break; }
        }
    };
    auto switchConnector = [&] {
        const auto name = selector->currentText();
        const auto capture = captures.value(name);
        const auto data = std::span(reinterpret_cast<const std::uint8_t *>(capture.constData()), std::size_t(capture.size()));
        inspection = edidfields::inspect(data);
        const QSignalBlocker blocker(offset), rawBlock(raw), treeBlock(timingTree);
        offset->setRange(0,int(capture.size())-1); offset->setValue(lastOffset.value(name));
        QStringList lines; for (int i=0;i<capture.size();i+=16) lines << QStringLiteral("0x%1  %2").arg(i,4,16,QLatin1Char('0')).arg(QString::fromLatin1(capture.mid(i,16).toHex(' ')).toUpper());
        raw->setPlainText(lines.join(QLatin1Char('\n')));
        auto decoded=diagnostictools::decodeEdid(capture);
        auto timings=edidfields::advertisedTimings(data);
        // The source reads one extra byte to detect a cap. A frozen report stores
        // at most 4096 bytes, so it cannot prove completeness at the cap.
        if (capture.size()>=4096 || !decoded.structuralValid) { timings.clear(); decoded.vrrMin=decoded.vrrMax=0; }
        QString status=decoded.vrrMax>0 ? tr("Explicit VRR: %1–%2 Hz (%3)").arg(decoded.vrrMin).arg(decoded.vrrMax).arg(decoded.vrrSource)
            : tr("Explicit VRR range unavailable; a general refresh range is not VRR evidence.");
        status+=QStringLiteral("\n")+tr("The table shows decoded EDID timings. Formula-based entries show their nominal rate. The plot shows progressive detailed timings and the explicit VRR range.");
        summary->setText(status); plot->setAccessibleName(status);
        timingTree->clear();
        for (const auto &t: timings) {
            const auto unavailable = QStringLiteral("—");
            const bool geometry = t.hasGeometry();
            auto *item=new QTreeWidgetItem(timingTree,{QStringLiteral("0x%1").arg(qulonglong(t.offset),4,16,QLatin1Char('0')),
                t.interlaced ? tr("Interlaced") : tr("Progressive"),
                QStringLiteral("%1 × %2").arg(t.hActive).arg(t.frameActiveLines()),
                geometry ? QStringLiteral("%1 × %2").arg(t.hActive+t.hBlank).arg(t.frameTotalLines()) : unavailable,
                geometry ? QString::number(t.pixelClockKHz/1000.0,'f',3) : unavailable,
                geometry ? QString::number(t.refreshHz(),'f',2) : tr("%1 (nominal)").arg(t.nominalRefreshHz),
                t.interlaced ? QString::number(2*t.refreshHz(),'f',2) : QStringLiteral("—"), diagnostictools::edidTimingSource(t.source)});
            item->setData(0,Qt::UserRole,int(t.offset));
            item->setData(0,Qt::UserRole + 1,int(t.length));
        }
        std::erase_if(timings, [](const edidfields::Timing &timing) { return timing.interlaced || !timing.hasGeometry(); });
        plot->setData(std::move(timings),decoded.vrrMin,decoded.vrrMax);
        update();
    };
    QObject::connect(selector,&QComboBox::currentIndexChanged,&dlg,switchConnector);
    QObject::connect(offset,&QSpinBox::valueChanged,&dlg,update);
    QObject::connect(timingTree,&QTreeWidget::itemSelectionChanged,&dlg,[&]{
        const auto items=timingTree->selectedItems(); if (!items.isEmpty()) offset->setValue(items.first()->data(0,Qt::UserRole).toInt());
    });
    QObject::connect(raw,&QPlainTextEdit::cursorPositionChanged,&dlg,[&]{
        const auto cursor=raw->textCursor(); const int column=cursor.positionInBlock();
        if(column<8) return;
        const int pos=cursor.blockNumber()*16+(column-8)/3;
        if(pos>=0 && pos<=offset->maximum() && pos!=offset->value()) offset->setValue(pos);
    });
    if (!connector.isEmpty()) {
        const QSignalBlocker blocker(selector);
        selector->setCurrentText(connector);
        lastOffset.insert(connector, selectedOffset);
    }
    switchConnector();
    auto *close=new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(close);
    auto *exportBinary=close->addButton(tr("Save captured EDID…"), QDialogButtonBox::ActionRole);
    QObject::connect(exportBinary,&QPushButton::clicked,&dlg,[&]{
        const auto captured=captures.value(selector->currentText());
        if (captured.isEmpty()) return;
        if (QMessageBox::warning(&dlg,tr("Export EDID"),
            tr("The captured bytes may contain a display serial number and may be incomplete or damaged. This saves a diagnostic copy, not a validated override. Continue?"),
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        const auto path=QFileDialog::getSaveFileName(&dlg,tr("Export EDID"),QStringLiteral("edid.bin"),tr("Binary files (*.bin)"));
        if(path.isEmpty()) return;
        // Never open the source connector or invoke a hardware helper. No
        // direct-write fallback: export must be an ordinary atomic file save.
        QSaveFile f(path); f.setDirectWriteFallback(false);
        if(!f.open(QIODevice::WriteOnly) || !f.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) ||
            f.write(captured)!=captured.size() || !f.commit()) QMessageBox::warning(&dlg,tr("Export EDID"),f.errorString());
    });
    QObject::connect(close,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
}
