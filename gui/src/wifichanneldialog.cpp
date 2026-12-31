#include "wifichanneldialog.h"

#include "netparts.h"
#include "tablefit.h"
#include "theme.h"
#include "wifiscan.h"

#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGraphicsEllipseItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHash>
#include <QLabel>
#include <QPen>
#include <QVBoxLayout>

#include <limits>

using namespace netparts;

static QString tr(const char *text) { return QCoreApplication::translate("NetPage", text); }

void wifichanneldialog::show(QWidget *parent, const QJsonObject &cached, const QDateTime &received, std::optional<wifiage::Tick> receivedTick) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("wifiChannelView")); dlg.setWindowTitle(tr("Wi-Fi Channel View")); dlg.resize(780, 560);
    auto *layout = new QVBoxLayout(&dlg);
    const auto stamp = str(cached, "adapter_stamp");
    const bool changed = !stamp.isEmpty() && stamp != wifiAdapterStamp(str(cached, "iface"));
    const QJsonObject snapshot = changed ? QJsonObject{} : cached;
    const auto now = bootTick();
    const auto dump = wifiSeen(snapshot.value(QStringLiteral("dump_completed_boottime_ms")));
    auto ageOf = [&](const QJsonObject &o) { return wifiage::ageFromSnapshot(
        wifiSeen(o.value(QStringLiteral("seen_ms"))),wifiSeen(o.value(QStringLiteral("seen_boottime_ms"))),dump,receivedTick,now); };
    auto ageText = [&](const wifiage::Age &a) { return !a.ms ? tr("Age unknown") : a.observed
        ? tr("About %1 s old (kernel timestamp)").arg(static_cast<qulonglong>(*a.ms/1000))
        : tr("At least %1 s old").arg(static_cast<qulonglong>(*a.ms/1000)); };
    auto *info = new QLabel(tr("Adapter: %1 · Cached scan received: %2. Ages refer to dialog opening. Lines show advertised channel ranges.")
        .arg(str(snapshot,"iface").isEmpty() ? tr("Unknown") : str(snapshot,"iface"),
             !changed && received.isValid() ? received.toString(Qt::ISODate) : tr("Unknown")));
    info->setTextFormat(Qt::PlainText);
    info->setWordWrap(true); layout->addWidget(info);
    auto *coverage = new QLabel;
    coverage->setTextFormat(Qt::PlainText);
    coverage->setWordWrap(true);
    layout->addWidget(coverage);
    auto *recentOnly = new QCheckBox(tr("Only observations within 60 s"));
    layout->addWidget(recentOnly);
    auto *scene = new QGraphicsScene(&dlg);
    auto *view = new QGraphicsView(scene); view->setMinimumHeight(155); layout->addWidget(view,1);
    const QPen axis{QColor(theme::FG_DIM)}, marker{QColor(theme::ACCENT)};
    auto *tree = makeTree({tr("Network"), tr("Address (BSSID)"), tr("Band"), tr("Channel"), tr("Frequency (MHz)"), tr("Signal"), tr("Age"), tr("Freshness"), tr("Width"), tr("Center (MHz)"), tr("Range source"), tr("Nominal overlaps")});
    TableFit::apply(tree, 0);
    layout->addWidget(tree,1);
    tree->sortByColumn(4, Qt::AscendingOrder);
    const auto captured = snapshot.value(QStringLiteral("networks")).toArray();
    const auto total = snapshot.value(QStringLiteral("total")).toInteger(-1);
    const auto render = [&] {
        scene->clear();
        tree->setSortingEnabled(false);
        tree->clear();
        QJsonArray nets;
        for (const auto &network : captured) {
            const auto age = ageOf(network.toObject());
            if (!recentOnly->isChecked() || (age.observed && age.ms && *age.ms < wifiage::staleMs))
                nets.append(network);
        }
        if (changed) {
            coverage->setText(tr("The cached scan was discarded because the adapter changed."));
        } else if (snapshot.isEmpty()) {
            coverage->setText(tr("No cached scan is available."));
        } else if (total > captured.size()) {
            coverage->setText(tr("Showing %1 of %2 captured rows. The helper reported %3 rows in the scan.")
                                  .arg(nets.size()).arg(captured.size()).arg(total));
        } else {
            coverage->setText(tr("Showing %1 of %2 captured rows.").arg(nets.size()).arg(captured.size()));
        }
        // Compare only unique captured BSSID/frequency rows with known intervals.
        // A duplicate key is ambiguous and not counted as another access point.
        auto key = [](const QJsonObject &o) { return str(o,"bssid").toLower() + QLatin1Char('/') + QString::number(o.value(QStringLiteral("freq")).toDouble()); };
        QHash<QString,int> occurrences;
        for (const auto &v : nets) ++occurrences[key(v.toObject())];
        auto overlapText = [&](const QJsonObject &o) {
            const auto a = wifiRange(o); const auto id = key(o);
            if (!a || str(o,"bssid").isEmpty() || occurrences.value(id) != 1) return tr("Unknown");
            int overlaps = 0, known = 0, unknown = 0;
            for (const auto &v : nets) {
                const auto other = v.toObject(); const auto otherId = key(other);
                if (otherId == id || wifiage::band(other.value(QStringLiteral("freq")).toDouble()) != a->first.bandIndex) continue;
                if (str(other,"bssid").isEmpty() || occurrences.value(otherId) != 1) { ++unknown; continue; }
                const auto b = wifiRange(other);
                if (!b) { ++unknown; continue; }
                ++known;
                if (wifiage::overlaps(*a,*b)) ++overlaps;
            }
            return tr("%1 / %2 known; %3 unknown rows").arg(overlaps).arg(known).arg(unknown);
        };
        for (int bandIndex = 0; bandIndex < 3; ++bandIndex) {
            const int lower = bandIndex == 0 ? 2400 : bandIndex == 1 ? 5150 : 5925;
            const int upper = bandIndex == 0 ? 2500 : bandIndex == 1 ? 5895 : 7125;
            const int left = bandIndex * 220 + 30;
            scene->addLine(left, 120, left+190,120,axis);
            scene->addLine(left, 15, left,120,axis);
            for (int db : {-120,-60,0}) {
                const double y = 120 - (db+127)*105.0/127;
                scene->addLine(left-3,y,left+190,y,QPen(QColor(theme::BORDER_SOFT)));
                if (bandIndex == 0) { auto *tick = scene->addText(QString::number(db)); tick->setDefaultTextColor(QColor(theme::FG_DIM)); tick->setPos(left-38,y-10); }
            }
            auto *label = scene->addText(QStringLiteral("%1–%2 MHz").arg(lower).arg(upper)); label->setDefaultTextColor(QColor(theme::FG)); label->setPos(left,123);
            for (const auto &v : nets) {
                const auto o = v.toObject(); const auto f = o.value(QStringLiteral("freq"));
                const auto signal = o.value(QStringLiteral("signal_dbm"));
                if (!f.isDouble() || wifiage::band(f.toDouble()) != bandIndex || !wifiSignal(signal)) continue;
                const double x = left + 190.0*(f.toDouble()-lower)/(upper-lower), y = 120-(signal.toDouble()+127)*105.0/127;
                const auto age = ageOf(o);
                const bool recent = age.observed && age.ms && *age.ms < wifiage::staleMs;
                const auto range = wifiRange(o);
                QString rangeText = tr("Width unknown");
                if (range) {
                    const auto &a = range->first;
                    rangeText = range->second
                        ? tr("Advertised 80 + 80 MHz (%1–%2 and %3–%4 MHz)")
                            .arg(a.low).arg(a.high).arg(range->second->low).arg(range->second->high)
                        : tr("Advertised %1 MHz (%2–%3 MHz)").arg(a.width).arg(a.low).arg(a.high);
                    if (a.disabled) {
                        QStringList frequencies;
                        for (int i = 0; i < a.width / 20; ++i)
                            if (a.disabled & (1u << i)) frequencies << QString::number(a.low + 10 + i * 20);
                        rangeText += QStringLiteral(" · ") + tr("Disabled 20 MHz subchannels (centers): %1 MHz").arg(frequencies.join(QStringLiteral(", ")));
                    }
                }
                const auto tip = QStringLiteral("%1 · %2 · %3 MHz · %4 dBm · %5 · %6")
                    .arg(str(o,"ssid"),str(o,"bssid")).arg(f.toInt()).arg(signal.toDouble())
                    .arg(ageText(age),rangeText);
                if (range) {
                    QPen span{QColor(theme::ACCENT)}; span.setWidthF(2.0); if (!recent) span.setStyle(Qt::DashLine);
                    const auto addSegment = [&](const wifiage::Range &segment) {
                        wifiage::forEachActiveSpan(segment, [&](int low, int high) {
                            const double lo = left+190.0*(low-lower)/(upper-lower);
                            const double hi = left+190.0*(high-lower)/(upper-lower);
                            scene->addLine(lo,y,hi,y,span)->setToolTip(tip.toHtmlEscaped());
                        });
                    };
                    addSegment(range->first);
                    if (range->second) addSegment(*range->second);
                }
                auto *dot = scene->addEllipse(x-3,y-3,6,6,marker,recent ? QBrush(QColor(theme::ACCENT)) : QBrush(Qt::NoBrush));
                dot->setToolTip(tip.toHtmlEscaped());
            }
        }
        for (const auto &v : nets) {
            const auto o = v.toObject();
            const auto f = o.value(QStringLiteral("freq")); const auto sig = o.value(QStringLiteral("signal_dbm"));
            const auto age = ageOf(o); const auto range = wifiRange(o);
            const bool validFreq = f.isDouble() && wifiage::band(f.toDouble()) >= 0;
            const auto channel = o.value(QStringLiteral("channel")).toInteger(-1);
            const bool signalValid = wifiSignal(sig);
            const double unknownSort = std::numeric_limits<double>::infinity();
            QString width = tr("Unknown"), centers = width, source = width;
            if (range) {
                width = range->second ? QStringLiteral("80 + 80 MHz") : QStringLiteral("%1 MHz").arg(range->first.width);
                centers = QString::number(range->first.center);
                if (range->second) centers += QStringLiteral(" / %1").arg(range->second->center);
                if (range->second) {
                    source = str(o.value(QStringLiteral("channel_80p80")).toObject(), "source");
                    if (source.isEmpty()) source = QStringLiteral("VHT operation");
                } else {
                    source = str(o.value(QStringLiteral("channel_range")).toObject(), "source");
                    if (range->first.disabled)
                        width = tr("%1 (%2 disabled)").arg(width).arg(std::popcount(range->first.disabled));
                }
            }
            if (source == QStringLiteral("HT operation")) source = tr("HT operation");
            else if (source == QStringLiteral("VHT operation")) source = tr("VHT operation");
            else if (source == QStringLiteral("HE operation")) source = tr("HE operation");
            else if (source == QStringLiteral("EHT operation")) source = tr("EHT operation");
            auto *item = new SortItem({str(o,"ssid").isEmpty() ? tr("(hidden network)") : str(o,"ssid"), str(o,"bssid"), validFreq ? str(o,"band") : tr("Unknown"),
                channel > 0 ? QString::number(channel) : tr("Unknown"),
                validFreq ? QString::number(f.toInt()) : tr("Unknown"), signalValid ? QString::number(sig.toDouble()) + QStringLiteral(" dBm") : tr("Unknown"),
                ageText(age), !age.ms ? tr("Unknown") : *age.ms >= wifiage::staleMs ? tr("Stale (≥ 60 s)") : age.observed ? tr("Observed within 60 s") : tr("Age bound below 60 s"),
                width, centers, source, overlapText(o)});
            item->setData(3, SortRole, channel > 0 ? double(channel) : unknownSort);
            item->setData(4, SortRole, validFreq ? f.toDouble() : unknownSort);
            item->setData(5, SortRole, signalValid ? sig.toDouble() : unknownSort);
            item->setData(6, SortRole, age.ms ? double(*age.ms) : unknownSort);
            item->setData(8, SortRole, range ? double(range->first.width + (range->second ? range->second->width : 0)) : unknownSort);
            item->setData(9, SortRole, range ? double(range->first.center) : unknownSort);
            tree->addTopLevelItem(item);
        }
        tree->setSortingEnabled(true);
    };
    QObject::connect(recentOnly, &QCheckBox::toggled, &dlg, render);
    render();
    auto *legend = new QLabel(tr("Solid markers have a kernel timestamp within 60 s. Hollow markers are stale or have unconfirmed age. Overlap counts describe shared advertised intervals among the rows shown."));
    legend->setWordWrap(true); layout->addWidget(legend);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
}
