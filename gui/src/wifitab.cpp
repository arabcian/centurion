#include "wifitab.h"

#include "diagsources.h"
#include "glyphs.h"
#include "klogview.h"
#include "netpage.h"
#include "netparts.h"
#include "pageparts.h"
#include "pagerefresh.h"
#include "systools.h"
#include "theme.h"
#include "unlock.h"
#include "userhelper.h"
#include "wifichanneldialog.h"
#include "wifichannels.h"
#include "wifichannelview.h"
#include "wifiscan.h"

#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

using namespace netparts;

// The texts keep the translations they had on the page.
QString WifiTab::tr(const char *text, const char *comment, int n) { return NetPage::tr(text, comment, n); }

WifiTab::WifiTab(QWidget *page, std::function<void(bool)> present) : page_(page), present_(std::move(present)) {
    auto *vw = new QVBoxLayout(this);
    vw->setContentsMargins(6, 6, 6, 6);
    auto *topw = new QHBoxLayout;
    wifiIfaceLabel_ = new QLabel(tr("Adapter:"));
    wifiIface_ = new QComboBox;
    wifiIface_->setToolTip(tr("The wireless adapter to show (this machine has more than one)."));
    auto *bWifiCopy = new QPushButton(tr("Copy details"));
    glyphs::button(bWifiCopy, "copy");
    bWifiCopy->setToolTip(tr("The connection and hardware details as plain text, e.g. for a bug report."));
    topw->addWidget(wifiIfaceLabel_);
    topw->addWidget(wifiIface_);
    topw->addStretch(1);
    topw->addWidget(bWifiCopy);
    vw->addLayout(topw);
    wifiIfaceLabel_->setVisible(false);
    wifiIface_->setVisible(false);
    wifiPages_ = new QTabWidget;
    vw->addWidget(wifiPages_, 1);
    // Connection
    auto *pwc = new QWidget;
    auto *vwc = new QVBoxLayout(pwc);
    wifiText_ = new QLabel;
    wifiText_->setTextFormat(Qt::RichText);
    wifiText_->setWordWrap(true);
    wifiText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    wifiText_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    vwc->addWidget(wifiText_);
    auto *wifiNote = new QLabel(tr("Retries and failures are totals since this connection started. Refreshes every 3 s while this tab is open."));
    wifiNote->setProperty("role", "muted");
    wifiNote->setWordWrap(true);
    vwc->addWidget(wifiNote);
    vwc->addStretch(1);
    wifiPages_->addTab(pwc, tr("Connection"));
    // Hardware
    auto *pwh = new QWidget;
    auto *vwh = new QVBoxLayout(pwh);
    wifiHw_ = new QLabel;
    wifiHw_->setTextFormat(Qt::RichText);
    wifiHw_->setWordWrap(true);
    wifiHw_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    wifiHw_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    vwh->addWidget(wifiHw_);
    vwh->addStretch(1);
    wifiPages_->addTab(pwh, tr("Hardware"));
    // Nearby networks
    auto *pwn = new QWidget;
    auto *vwn = new QVBoxLayout(pwn);
    auto *rwn = new QHBoxLayout;
    wifiNetInfo_ = new QLabel;
    wifiNetInfo_->setWordWrap(true);
    wifiRescan_ = new QPushButton(tr("Rescan"));
    glyphs::button(wifiRescan_, "wifi");
    wifiRescan_->setEnabled(false);
    wifiRescan_->setToolTip(tr("Asks NetworkManager for a fresh scan. The list shows the results the system already has."));
    auto *bWifiNets = new QPushButton(tr("Refresh"));
    glyphs::button(bWifiNets, "sync");
    rwn->addWidget(wifiNetInfo_, 1);
    rwn->addWidget(wifiRescan_);
    rwn->addWidget(bWifiNets);
    auto *channelView = new QPushButton(tr("Channel View…")); glyphs::button(channelView, "curve"); rwn->addWidget(channelView);
    connect(channelView, &QPushButton::clicked, this, [this] {
        if (theme::experimentalEnabled()) { showWifiChannels(); return; }
        wifichanneldialog::show(page_, wifiScanSnapshot_, wifiScanReceived_, wifiScanTick_);
    });
    vwn->addLayout(rwn);
    wifiNets_ = makeTree({tr("Network"), tr("Signal"), tr("Channel"), tr("Band"), tr("Security"), tr("Seen"), tr("Address (BSSID)")});
    wifiNets_->setContextMenuPolicy(Qt::NoContextMenu);
    wifiNets_->setColumnWidth(0, 220);
    vwn->addWidget(wifiNets_, 1);
    auto *wifiNetNote = new QLabel(tr("Bold: the network you are connected to. A channel shared with many networks is a common cause of retries. "
                                      "Open, WEP and WPA networks are not safe to use for anything private."));
    wifiNetNote->setProperty("role", "muted");
    wifiNetNote->setWordWrap(true);
    vwn->addWidget(wifiNetNote);
    wifiPages_->addTab(pwn, tr("Nearby Networks"));
    glyphs::tabs(wifiPages_, {"wifi", "chip", "globe"});
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        // Its own tabs stand where the other tabs have their row; the texts stay as the source of Copy details.
        const auto facts = [](QVBoxLayout *page, QLabel *source) {
            source->hide();
            auto *table = new Facts({tr("Reading"), tr("Value")});
            page->insertWidget(0, table, 1);
            page->setContentsMargins(0, theme::GAP_S, 0, 0);
            page->setStretch(page->count() - 1, 0);
            return table;
        };
        wifiFacts_ = facts(vwc, wifiText_);
        wifiHwFacts_ = facts(vwh, wifiHw_);
        vwn->setContentsMargins(0, theme::GAP_S, 0, 0);
        centred({wifiNote});
        tablePage(vwn, nullptr, {wifiNetInfo_, wifiNetNote}, nullptr);
        // They belong to the list of networks, so they show it.
        for (QPushButton *key : {bWifiNets, wifiRescan_}) connect(key, &QPushButton::clicked, this, [this] { wifiPages_->setCurrentIndex(2); });
        tablePage(vw, nullptr, {}, new ActionBar(strip({wifiIfaceLabel_, wifiIface_}), new Keys(bWifiNets, wifiRescan_, channelView), bWifiCopy));
    }
    connect(wifiIface_, &QComboBox::activated, this, [this] {
        resetWifiAdapterView();
        refreshWifi();
        if (wifiPages_->currentIndex() == 1) refreshWifiHw();
        if (wifiPages_->currentIndex() == 2) refreshWifiNets();
    });
    new PageRefresh(pwh, this, [this] {
        if (unlock::Manager::instance().unlocked()) refreshWifiHw();
    });
    new PageRefresh(pwn, this, [this] {
        if (unlock::Manager::instance().unlocked()) refreshWifiNets();
    });
    connect(wifiRescan_, &QPushButton::clicked, this, &WifiTab::rescanWifi);
    connect(bWifiNets, &QPushButton::clicked, this, &WifiTab::refreshWifiNets);
    connect(bWifiCopy, &QPushButton::clicked, this, [this] {
        const auto plain = [](const QLabel *l) { QTextDocument d; d.setHtml(l->text()); return d.toPlainText().trimmed(); };
        const QString hw = plain(wifiHw_);
        QGuiApplication::clipboard()->setText(plain(wifiText_) + (hw.isEmpty() ? QString() : QStringLiteral("\n\n") + hw));
    });
    rememberColumns(wifiNets_, QStringLiteral("wifi"));
}

/// Count only saved Wi-Fi events tied to this boot's full identity.
static int wifiEventsThisBoot() {
    static QString cachedBoot;
    static QList<QPair<qint64, QDateTime>> cachedFiles;
    static int count = 0;
    const auto boot = diagsrc::bootId().toLower();
    if (!klogview::fullBootId(boot)) return 0;
    QList<QPair<qint64, QDateTime>> files;
    for (const auto &name : {QStringLiteral("/health.log.1"), QStringLiteral("/health.log")}) {
        const QFileInfo file(diagsrc::stateDir() + name);
        files.append({file.size(), file.lastModified()});
    }
    if (boot == cachedBoot && files == cachedFiles) return count;

    QSet<quint64> sequences;
    const auto coverage = diagsrc::scanSavedLog(diagsrc::SavedLog::Health, LOG_TAIL, [&](const QString &record, bool) {
        const auto line = diagsrc::parseLine(record);
        if (!line || line->kind.isEmpty()) return false;
        if (line->boot == boot && line->kind == QLatin1String("wifi")) sequences.insert(line->seq);
        return true;
    });
    count = int(sequences.size());
    cachedBoot.clear();
    if (std::none_of(coverage.cbegin(), coverage.cend(), [](const auto &file) {
            return file.state == diagsrc::LogFileState::Unreadable;
        })) {
        cachedBoot = boot;
        cachedFiles = std::move(files);
    }
    return count;
}

QJsonObject WifiTab::wifiReq(const char *op) const {
    const auto iface = wifiIface_->currentText();
    QJsonObject request{{"op", QLatin1String(op)}, {"iface", iface}};
    if (QLatin1String(op) != QLatin1String("wifi")) {
        const auto stamp = wifiAdapterStamp(iface);
        if (!stamp.isEmpty()) request.insert(QStringLiteral("adapter_stamp"), stamp);
    }
    return request;
}

void WifiTab::resetWifiAdapterView() {
    ++wifiAdapterRevision_;
    ++wifiScanRevision_;
    wifiLinkStamp_.clear();
    wifiScanSnapshot_ = {};
    wifiScanReceived_ = {};
    wifiScanTick_.reset();
    wifiScanState_ = wifichannels::Scan::Changed;
    wifiScanError_.clear();
    wifiScanAwaited_ = false;
    setWifiText({});
    setWifiHardware({});
    wifiNetInfo_->clear();
    wifiNets_->clear();
    wifiCanRescan_ = false;
    wifiRescan_->setEnabled(false);
    tellWifiChannels();
}

/// The cached results as the Channel View takes them, with the ages of this moment.
wifichannels::Scan WifiTab::wifiChannels() const {
    wifichannels::Scan out;
    out.state = wifiScanState_;
    out.error = wifiScanError_;
    out.iface = wifiIface_->currentText();
    out.canRescan = wifiCanRescan_;
    out.scanning = wifiRescanBusy_ || wifiScanAwaited_;
    if (out.state == wifichannels::Scan::NoTool) out.error = systools::installCommand(QStringLiteral("iw"));
    if (out.state != wifichannels::Scan::Ready) return out;
    const auto stamp = str(wifiScanSnapshot_, "adapter_stamp");
    if (!stamp.isEmpty() && stamp != wifiAdapterStamp(str(wifiScanSnapshot_, "iface"))) {
        out.state = wifichannels::Scan::Changed;
        return out;
    }
    out.iface = str(wifiScanSnapshot_, "iface");
    out.received = wifiScanReceived_;
    const auto now = bootTick(), dump = wifiSeen(wifiScanSnapshot_.value(QStringLiteral("dump_completed_boottime_ms")));
    for (const QJsonValue &v : wifiScanSnapshot_.value(QStringLiteral("networks")).toArray()) {
        const QJsonObject o = v.toObject();
        wifichannels::Net n;
        n.ssid = str(o, "ssid");
        n.bssid = str(o, "bssid");
        const auto freq = o.value(QStringLiteral("freq"));
        if (freq.isDouble() && wifiage::band(freq.toDouble()) >= 0) n.freq = freq.toInt();
        n.channel = int(std::clamp<qint64>(o.value(QStringLiteral("channel")).toInteger(0), 0, 1000));
        const auto signal = o.value(QStringLiteral("signal_dbm"));
        if (wifiSignal(signal)) n.signal = signal.toDouble();
        n.age = wifiage::ageFromSnapshot(wifiSeen(o.value(QStringLiteral("seen_ms"))), wifiSeen(o.value(QStringLiteral("seen_boottime_ms"))), dump, wifiScanTick_, now);
        n.associated = o.value(QStringLiteral("associated")).toBool();
        n.range = wifiRange(o);
        if (n.range) {
            n.source = str(o.value(n.range->second ? QStringLiteral("channel_80p80") : QStringLiteral("channel_range")).toObject(), "source");
            if (n.source.isEmpty() || n.source == QLatin1String("VHT operation")) n.source = tr("VHT operation");
            else if (n.source == QLatin1String("HT operation")) n.source = tr("HT operation");
            else if (n.source == QLatin1String("HE operation")) n.source = tr("HE operation");
            else if (n.source == QLatin1String("EHT operation")) n.source = tr("EHT operation");
        }
        out.nets.append(n);
    }
    out.total = wifiScanSnapshot_.value(QStringLiteral("total")).toInteger(out.nets.size());
    return out;
}

/// The button stands on every Wi-Fi tab, also before Nearby Networks was open for the first time. So the window reads
/// the results the system already has by itself. It starts no scan.
void WifiTab::showWifiChannels() {
    WifiChannelView view(page_);
    wifiScanChanged_ = [this, &view] { view.setScan(wifiChannels()); };
    connect(&view, &WifiChannelView::refreshWanted, this, &WifiTab::refreshWifiNets);
    connect(&view, &WifiChannelView::rescanWanted, this, &WifiTab::rescanWifi);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, &view, [&view](bool open) { if (!open) view.reject(); });
    tellWifiChannels();
    refreshWifiNets();
    view.exec();
    wifiScanChanged_ = {};
}

void WifiTab::setWifiText(const QString &lines) {
    wifiText_->setText(lines);
    if (wifiFacts_) wifiFacts_->setLines(lines);
}

void WifiTab::setWifiHardware(const QString &lines) {
    wifiHw_->setText(lines);
    if (wifiHwFacts_) wifiHwFacts_->setLines(lines);
}

void WifiTab::refreshWifi() {
    if (wifiStatusBusy_) return;
    wifiStatusBusy_ = true;
    const auto revision = wifiAdapterRevision_;
    const auto iface = wifiIface_->currentText();
    const auto stamp = wifiAdapterStamp(iface);
    userhelper::runProgram(helper(), {}, wifiReq("wifi"), this, [this, revision, iface, stamp](const QJsonObject &w) {
        wifiStatusBusy_ = false;
        if (revision != wifiAdapterRevision_ || iface != wifiIface_->currentText()) {
            if (isVisible()) refreshWifi();
            return;
        }
        if (!stamp.isEmpty() && iface == str(w, "iface") && stamp != wifiAdapterStamp(iface)) {
            setWifiText(tr("The wireless adapter changed during capture."));
            return;
        }
        applyWifi(w);
    }, 6000);
}

static QString wifiStandard(const QString &s, const QString &band) {
    if (s == QLatin1String("be")) return NetPage::tr("Wi-Fi 7 (802.11be)");
    if (s == QLatin1String("ax")) return band == QLatin1String("6") ? NetPage::tr("Wi-Fi 6E (802.11ax)") : NetPage::tr("Wi-Fi 6 (802.11ax)");
    if (s == QLatin1String("ac")) return NetPage::tr("Wi-Fi 5 (802.11ac)");
    if (s == QLatin1String("n")) return NetPage::tr("Wi-Fi 4 (802.11n)");
    if (s == QLatin1String("legacy")) return NetPage::tr("802.11a/b/g (old, slow)");
    return {};
}

static QString wifiDuration(qint64 s) {
    if (s >= 86400) return NetPage::tr("%1 d %2 h").arg(s / 86400).arg(s % 86400 / 3600);
    if (s >= 3600) return NetPage::tr("%1 h %2 min").arg(s / 3600).arg(s % 3600 / 60);
    return NetPage::tr("%1 min").arg(qMax<qint64>(1, s / 60));
}

/// "<b>Label:</b> value" for the plain-text lines of the Wi-Fi pages (the Copy button turns them into text).
static QString wifiLine(const QString &label, const QString &value) {
    return QStringLiteral("<b>%1:</b> %2").arg(label.toHtmlEscaped(), value);
}

/// Shows the link and the station counters with plain warnings; the raw numbers come with the answer.
void WifiTab::applyWifi(const QJsonObject &w) {
    if (!w.value(QStringLiteral("present")).isBool()) {
        const auto error = str(w, "error");
        setWifiText(error.isEmpty() ? tr("No answer from the helper.") : error.toHtmlEscaped());
        return;
    }
    const bool present = w.value(QLatin1String("present")).toBool();
    present_(present);
    if (!present) {
        resetWifiAdapterView();
        wifiScanState_ = wifichannels::Scan::NoAdapter;
        tellWifiChannels();
        return;
    }
    const QString iface = str(w, "iface").toHtmlEscaped();
    QStringList names;
    for (const QJsonValue &x : w.value(QLatin1String("ifaces")).toArray()) names << x.toString();
    if (names.isEmpty()) names << str(w, "iface");
    const auto previousIface = wifiIface_->currentText();
    { const QSignalBlocker b(wifiIface_);
      QStringList have;
      for (int i = 0; i < wifiIface_->count(); ++i) have << wifiIface_->itemText(i);
      if (have != names) { wifiIface_->clear(); wifiIface_->addItems(names); }
      wifiIface_->setCurrentText(str(w, "iface")); }
    const auto scanStamp = str(wifiScanSnapshot_, "adapter_stamp");
    const auto liveStamp = wifiAdapterStamp(wifiIface_->currentText());
    const bool adapterChanged = previousIface != wifiIface_->currentText()
        || (!scanStamp.isEmpty() && scanStamp != liveStamp)
        || (!wifiLinkStamp_.isEmpty() && wifiLinkStamp_ != liveStamp);
    if (adapterChanged) {
        resetWifiAdapterView();
        if (page_->isVisible() && wifiPages_->currentIndex() == 1) refreshWifiHw();
        if (page_->isVisible() && (wifiPages_->currentIndex() == 2 || wifiScanChanged_)) refreshWifiNets();
    }
    wifiLinkStamp_ = liveStamp;
    wifiIface_->setVisible(names.size() > 1);
    wifiIfaceLabel_->setVisible(names.size() > 1);
    if (!w.value(QLatin1String("ok")).toBool()) {
        setWifiText(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), str(w, "error").toHtmlEscaped()));
        return;
    }
    if (!w.value(QLatin1String("iw")).toBool()) {
        setWifiText(tr("Install <code>iw</code> to read the Wi-Fi link of %1.").arg(iface));
        return;
    }
    if (!w.value(QLatin1String("connected")).toBool()) {
        setWifiText(tr("%1: not connected to a Wi-Fi network.").arg(iface));
        return;
    }
    const auto num = [&w](const char *k, int prec) {
        const QJsonValue v = w.value(QLatin1String(k));
        return v.isNull() || v.isUndefined() ? QStringLiteral("—") : QString::number(v.toDouble(), 'f', prec);
    };
    const auto has = [&w](const char *k) { const QJsonValue v = w.value(QLatin1String(k)); return !v.isNull() && !v.isUndefined(); };
    QStringList warn;
    for (const QJsonValue &x : w.value(QLatin1String("warn")).toArray()) warn << x.toString();
    QStringList lines;
    lines << tr("Connected to <b>%1</b> on %2.").arg(str(w, "ssid").toHtmlEscaped(), iface);
    if (!str(w, "bssid").isEmpty()) lines << wifiLine(tr("Access point"), str(w, "bssid").toHtmlEscaped());
    if (has("connected_secs")) lines << wifiLine(tr("Connected for"), wifiDuration(w.value(QLatin1String("connected_secs")).toInteger()));
    const QString signal = num("signal_dbm", 0);
    lines << (has("signal_dbm") ? tr("Signal <b>%1 dBm</b>").arg(signal) : tr("Signal unavailable"))
                 + (has("signal_avg_dbm") ? tr(" (average %1 dBm)").arg(num("signal_avg_dbm", 0)) : QString())
                 + (warn.contains(QStringLiteral("weak_signal")) ? QStringLiteral(" <span style='color:%1'>%2</span>")
                                                                      .arg(QLatin1String(theme::WARN), tr("weak")) : QString());
    QStringList where;
    if (has("channel")) where << tr("channel %1").arg(num("channel", 0));
    if (!str(w, "band").isEmpty()) where << tr("%1 GHz band").arg(str(w, "band"));
    if (has("width_mhz")) where << tr("%1 MHz wide").arg(num("width_mhz", 0));
    if (!where.isEmpty()) lines << wifiLine(tr("Channel"), where.join(QStringLiteral(" · ")));
    const QString std = wifiStandard(str(w, "standard"), str(w, "band"));
    if (!std.isEmpty()) lines << wifiLine(tr("Standard"), std.toHtmlEscaped());
    lines << tr("Link rate: %1 Mb/s down, %2 Mb/s up").arg(num("rx_mbps", 1), num("tx_mbps", 1));
    if (!str(w, "rx_mode").isEmpty() || !str(w, "tx_mode").isEmpty())
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::MUTED),
                     tr("Down: %1 · Up: %2").arg(str(w, "rx_mode").toHtmlEscaped(), str(w, "tx_mode").toHtmlEscaped()));
    if (has("expected_mbps")) lines << wifiLine(tr("Estimated usable speed"), tr("%1 Mb/s").arg(num("expected_mbps", 0)));
    if (has("tx_power_dbm")) lines << wifiLine(tr("Transmit power"), tr("%1 dBm").arg(num("tx_power_dbm", 1)));
    if (w.value(QStringLiteral("station_available")).toBool(true)) {
        lines << wifiLine(tr("Data this connection"), tr("%1 received, %2 sent")
                              .arg(humanBytes(w.value(QLatin1String("rx_bytes")).toInteger()), humanBytes(w.value(QLatin1String("tx_bytes")).toInteger())));
    } else {
        lines << tr("Station counters unavailable for this access point.");
    }
    if (has("retry_pct") && has("fail_pct"))
        lines << tr("Retries: %1 % of transmitted packets · failed: %2 %").arg(num("retry_pct", 1), num("fail_pct", 1));
    if (const int lost = w.value(QLatin1String("beacon_loss")).toInt())
        lines << wifiLine(tr("Beacons lost"), QStringLiteral("%1 <span style='color:%2'>%3</span>")
                              .arg(lost).arg(QLatin1String(theme::MUTED), tr("(the access point's signal dropped out now and then)")));
    if (warn.contains(QStringLiteral("weak_signal"))) lines << tr("Weak signal: move closer to the access point or check the antenna.");
    if (warn.contains(QStringLiteral("retries"))) lines << tr("Many retries: the channel is busy or the link is marginal.");
    if (warn.contains(QStringLiteral("failed"))) lines << tr("Many failed transmissions: packets are being lost on this link.");
    const int fw = wifiEventsThisBoot();
    if (fw)
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN),
                     tr("%n Wi-Fi firmware event(s) from this boot found in saved logs (Health → Monitor).", nullptr, fw));
    if (warn.isEmpty() && !fw && wifiSignal(w.value(QStringLiteral("signal_dbm"))) && w.value(QStringLiteral("tx_packets")).toInteger() > 0)
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::OK), tr("The link looks healthy."));
    setWifiText(lines.join(QStringLiteral("<br>")));
}

void WifiTab::refreshWifiHw() {
    const auto hardware = ++wifiHardwareRevision_;
    const auto adapter = wifiAdapterRevision_;
    const auto request = wifiReq("wifi_hw");
    userhelper::runProgram(helper(), {}, request, this, [this, hardware, adapter, request](const QJsonObject &h) {
        if (hardware != wifiHardwareRevision_ || adapter != wifiAdapterRevision_) return;
        const auto iface = str(request, "iface");
        const auto expected = str(request, "adapter_stamp");
        const auto reported = str(h, "adapter_stamp");
        const auto live = wifiAdapterStamp(str(h, "iface"));
        if (h.value(QStringLiteral("ok")).toBool() && h.value(QStringLiteral("present")).toBool()
            && ((!iface.isEmpty() && iface != str(h, "iface")) || (!expected.isEmpty() && expected != live)
                || (!reported.isEmpty() && reported != live))) {
            setWifiHardware(tr("The wireless adapter changed during capture."));
            return;
        }
        applyWifiHw(h);
    }, 8000);
}

/// The adapter, its driver and what the radio is allowed to do. Rarely changes, so it is read when the page opens.
void WifiTab::applyWifiHw(const QJsonObject &h) {
    if (!h.value(QLatin1String("ok")).toBool()) {
        setWifiHardware(h.isEmpty() ? tr("No answer from the helper.") : str(h, "error").toHtmlEscaped());
        return;
    }
    if (!h.value(QStringLiteral("present")).toBool()) {
        setWifiHardware(tr("No wireless adapter is available."));
        return;
    }
    const auto text = [&h](const char *k) { return str(h, k).toHtmlEscaped(); };
    const auto has = [&h](const char *k) { const QJsonValue v = h.value(QLatin1String(k)); return !v.isNull() && !v.isUndefined(); };
    QStringList lines;
    const QString name = (text("vendor") + QLatin1Char(' ') + text("product")).trimmed();
    if (!name.isEmpty()) lines << wifiLine(tr("Adapter"), name);
    lines << wifiLine(tr("Interface"), text("iface") + (has("mac") ? QStringLiteral(" · ") + text("mac") : QString()));
    QStringList drv;
    if (has("driver")) drv << text("driver");
    if (has("bus")) drv << (has("slot") ? tr("%1 bus, %2").arg(text("bus"), text("slot")) : tr("%1 bus").arg(text("bus")));
    if (!drv.isEmpty()) lines << wifiLine(tr("Driver"), drv.join(QStringLiteral(" · ")));
    if (has("firmware")) lines << wifiLine(tr("Firmware"), text("firmware"));
    if (has("vendor_id") && has("device_id")) lines << wifiLine(tr("Hardware ID"), text("vendor_id") + QLatin1Char(':') + text("device_id"));
    if (has("rfkill_soft") || has("rfkill_hard")) {
        const bool hard = h.value(QLatin1String("rfkill_hard")).toBool(), soft = h.value(QLatin1String("rfkill_soft")).toBool();
        const QString state = hard ? tr("switched off by a hardware switch or key")
                            : soft ? tr("switched off in software (rfkill)") : tr("on");
        lines << wifiLine(tr("Radio"), hard || soft ? QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), state) : state);
    }
    if (has("power_save"))
        lines << wifiLine(tr("Power save"), h.value(QLatin1String("power_save")).toBool()
                              ? tr("on (saves power; can add latency spikes)") : tr("off (steady latency, more power)"))
                     + QStringLiteral(" <span style='color:%1'>%2</span>").arg(QLatin1String(theme::MUTED), tr("— change it under Optimizations → Network."));
    if (has("regdom")) {
        const QString c = str(h, "regdom");
        lines << wifiLine(tr("Regulatory country"), c == QLatin1String("00")
                              ? tr("00 (world: the most cautious channels and power; set your country to unlock more)") : c.toHtmlEscaped());
    }
    const QJsonArray bands = h.value(QLatin1String("bands")).toArray();
    if (!bands.isEmpty()) {
        lines << QStringLiteral("<b>%1</b>").arg(tr("Bands"));
        for (const QJsonValue &x : bands) {
            const QJsonObject b = x.toObject();
            QStringList gens;
            for (const QJsonValue &g : b.value(QLatin1String("standards")).toArray()) {
                const QString s = g.toString();
                gens << (s == QLatin1String("be") ? tr("Wi-Fi 7") : s == QLatin1String("ax") ? (str(b, "band") == QLatin1String("6") ? tr("Wi-Fi 6E") : tr("Wi-Fi 6"))
                       : s == QLatin1String("ac") ? tr("Wi-Fi 5") : tr("Wi-Fi 4"));
            }
            QString row = tr("%1 GHz: %n channel(s)", nullptr, b.value(QLatin1String("channels")).toInt()).arg(str(b, "band"));
            if (!b.value(QLatin1String("max_dbm")).isNull()) row += tr(", up to %1 dBm").arg(b.value(QLatin1String("max_dbm")).toDouble(), 0, 'f', 0);
            if (!gens.isEmpty()) row += QStringLiteral(" — ") + gens.join(QStringLiteral(", "));
            lines << QStringLiteral("&nbsp;&nbsp;") + row.toHtmlEscaped();
        }
    }
    QStringList modes;
    for (const QJsonValue &m : h.value(QLatin1String("modes")).toArray()) modes << m.toString();
    if (!modes.isEmpty()) lines << wifiLine(tr("Can work as"), modes.join(QStringLiteral(", ")).toHtmlEscaped());
    if (!h.value(QLatin1String("iw")).toBool())
        lines << tr("Install <code>iw</code> to read bands, regulatory country and power save.");
    setWifiHardware(lines.join(QStringLiteral("<br>")));
}

void WifiTab::refreshWifiNets() {
    const auto rev = ++wifiScanRevision_;
    const QString iface = wifiIface_->currentText();
    const auto request = wifiReq("wifi_scan");
    const auto expected = str(request, "adapter_stamp");
    userhelper::runProgram(helper(), {}, request, this, [this, rev, iface, expected](const QJsonObject &n) {
        if (rev != wifiScanRevision_ || iface != wifiIface_->currentText()) return;
        const auto reportedIface = str(n, "iface");
        const auto reportedStamp = str(n, "adapter_stamp");
        const auto live = wifiAdapterStamp(reportedIface);
        const bool wrongAdapter = n.value(QStringLiteral("ok")).toBool() && n.value(QStringLiteral("iw")).toBool()
            && ((!iface.isEmpty() && reportedIface != iface) || (!expected.isEmpty() && live != expected)
                || (!reportedStamp.isEmpty() && live != reportedStamp));
        const bool usable = n.value(QStringLiteral("ok")).toBool() && n.value(QStringLiteral("present")).toBool()
            && n.value(QStringLiteral("iw")).toBool() && !reportedIface.isEmpty() && !wrongAdapter
            && (!reportedStamp.isEmpty() || !expected.isEmpty());
        wifiScanSnapshot_ = usable ? n : QJsonObject();
        if (usable && reportedStamp.isEmpty() && !expected.isEmpty())
            wifiScanSnapshot_.insert(QStringLiteral("adapter_stamp"), expected);
        wifiScanReceived_ = wifiScanSnapshot_.isEmpty() ? QDateTime() : QDateTime::currentDateTimeUtc();
        wifiScanTick_ = wifiScanSnapshot_.isEmpty() ? std::nullopt : bootTick();
        using wifichannels::Scan;
        const bool answered = n.value(QStringLiteral("ok")).toBool();
        wifiScanState_ = usable ? Scan::Ready : wrongAdapter ? Scan::Changed : !answered ? Scan::Failed
                       : !n.value(QStringLiteral("present")).toBool() ? Scan::NoAdapter : !n.value(QStringLiteral("iw")).toBool() ? Scan::NoTool : Scan::Failed;
        wifiScanError_ = wifiScanState_ != Scan::Failed ? QString() : str(n, "error").isEmpty() ? tr("No answer from the helper.") : str(n, "error");
        const auto told = qScopeGuard([this] { tellWifiChannels(); });
        if (wrongAdapter) { applyWifiNets(QJsonObject{{QStringLiteral("ok"),false},{QStringLiteral("error"),tr("Selected adapter no longer matches the cached scan.")}}); return; }
        applyWifiNets(n);
    }, 8000);
}

/// Networks the system has seen, strongest first (the kernel's cached scan, not a new scan).
void WifiTab::applyWifiNets(const QJsonObject &n) {
    const auto *previous = wifiNets_->currentItem();
    const QString keep = previous && previous->isSelected() ? previous->data(0, KeyRole).toString() : QString();
    const int scroll = wifiNets_->verticalScrollBar()->value();
    wifiNets_->clear();
    QTreeWidgetItem *selected = nullptr;
    int selectedMatches = 0;
    if (!n.value(QLatin1String("ok")).toBool()) {
        wifiNetInfo_->setText(n.isEmpty() ? tr("No answer from the helper.") : str(n, "error").toHtmlEscaped());
        return;
    }
    if (!n.value(QLatin1String("present")).toBool()) {
        wifiNetInfo_->setText(tr("No wireless adapter is available."));
        wifiCanRescan_ = false;
        wifiRescan_->setEnabled(false);
        return;
    }
    if (!n.value(QLatin1String("iw")).toBool()) {
        wifiNetInfo_->setText(tr("Install <code>iw</code> to list nearby networks."));
        wifiCanRescan_ = false;
        wifiRescan_->setEnabled(false);
        return;
    }
    const bool canRescan = n.value(QLatin1String("can_rescan")).toBool();
    wifiCanRescan_ = canRescan;
    wifiRescan_->setEnabled(canRescan && !wifiRescanBusy_);
    wifiRescan_->setToolTip(canRescan ? QString() : tr("Needs NetworkManager (nmcli). The list shows the results the system already has."));
    const QJsonArray nets = n.value(QLatin1String("networks")).toArray();
    const QColor warn{QLatin1String(theme::WARN)}, bad{QLatin1String(theme::DANGER)};
    for (const QJsonValue &x : nets) {
        const QJsonObject o = x.toObject();
        const QString ssid = str(o, "ssid");
        const QJsonValue sig = o.value(QLatin1String("signal_dbm")), ch = o.value(QLatin1String("channel")), seen = o.value(QLatin1String("seen_ms"));
        const QString sec = str(o, "security");
        auto *it = new QTreeWidgetItem({ssid.isEmpty() ? tr("(hidden network)") : ssid,
                                        !wifiSignal(sig) ? QStringLiteral("—") : tr("%1 dBm").arg(sig.toDouble()),
                                        ch.isNull() ? QStringLiteral("—") : QString::number(ch.toInt()),
                                        tr("%1 GHz").arg(str(o, "band")), sec,
                                        !wifiSeen(seen) ? QStringLiteral("—") : tr("%1 s ago").arg(static_cast<qulonglong>(*wifiSeen(seen) / 1000)),
                                        str(o, "bssid")});
        if (o.value(QLatin1String("associated")).toBool()) {
            QFont f = it->font(0);
            f.setBold(true);
            for (int c = 0; c < it->columnCount(); ++c) it->setFont(c, f);
        }
        if (sec == QLatin1String("Open") || sec == QLatin1String("WEP")) it->setForeground(4, bad);
        else if (sec == QLatin1String("WPA")) it->setForeground(4, warn);
        wifiNets_->addTopLevelItem(it);
        const auto frequency = o.value(QStringLiteral("freq"));
        if (!str(o,"bssid").isEmpty() && frequency.isDouble() && wifiage::band(frequency.toDouble()) >= 0) {
            const QString key = str(o,"bssid").toLower() + QLatin1Char('/') + QString::number(frequency.toInt());
            it->setData(0, KeyRole, key);
            if (key == keep) { selected = it; ++selectedMatches; }
        }
    }
    if (selected && selectedMatches == 1) wifiNets_->setCurrentItem(selected);
    else { wifiNets_->setCurrentItem(nullptr); wifiNets_->clearSelection(); }
    wifiNets_->verticalScrollBar()->setValue(scroll);
    QString info = nets.isEmpty() ? tr("No networks in the system's scan results yet. Press Rescan.")
                                  : tr("%n network(s) seen (results the system already has).", nullptr, n.value(QLatin1String("total")).toInt());
    const QJsonObject load = n.value(QLatin1String("load")).toObject();
    if (!load.isEmpty()) {
        const int same = load.value(QLatin1String("same")).toInt(), overlap = load.value(QLatin1String("overlap")).toInt();
        info += QLatin1Char(' ') + tr("Your primary channel %1 is shared with %n other network(s)", nullptr, same).arg(load.value(QLatin1String("channel")).toInt());
        if (overlap) info += tr(", and %n more on nearby 2.4 GHz channels (primary-channel estimate)", nullptr, overlap);
        info += QLatin1Char('.');
    }
    wifiNetInfo_->setText(info);
}

/// NetworkManager does the scan (polkit lets the logged-in user ask); the list is read again a few seconds later.
void WifiTab::rescanWifi() {
    if (wifiRescanBusy_ || !wifiCanRescan_) return;
    wifiRescanBusy_ = wifiScanAwaited_ = true;
    wifiScanError_.clear();
    tellWifiChannels();
    wifiRescan_->setEnabled(false);
    wifiNetInfo_->setText(tr("Scanning…"));
    const auto rev = wifiAdapterRevision_;
    const QString iface = wifiIface_->currentText();
    const auto request = wifiReq("wifi_rescan");
    const auto expected = str(request, "adapter_stamp");
    userhelper::runProgram(helper(), {}, request, this, [this, rev, iface, expected](const QJsonObject &r) {
        wifiRescanBusy_ = false;
        wifiRescan_->setEnabled(wifiCanRescan_);
        const bool same = rev == wifiAdapterRevision_ && iface == wifiIface_->currentText();
        if (!same || !r.value(QLatin1String("ok")).toBool()) {
            wifiScanAwaited_ = false;
            if (same) wifiScanError_ = r.isEmpty() ? tr("No answer from the helper.") : str(r, "error");
            tellWifiChannels();
        }
        if (rev != wifiAdapterRevision_ || iface != wifiIface_->currentText()) return;
        if (!r.value(QLatin1String("ok")).toBool()) {
            wifiNetInfo_->setText(r.isEmpty() ? tr("No answer from the helper.") : str(r, "error").toHtmlEscaped());
            return;
        }
        const auto reported = str(r, "adapter_stamp");
        const auto stamp = reported.isEmpty() ? expected : reported;
        const auto target = iface.isEmpty() ? str(r, "iface") : iface;
        QTimer::singleShot(4000, this, [this, rev, iface, target, stamp] {
            wifiScanAwaited_ = false;
            tellWifiChannels();
            if (rev == wifiAdapterRevision_ && iface == wifiIface_->currentText()
                && (stamp.isEmpty() || stamp == wifiAdapterStamp(target))
                && !wifiRescanBusy_ && page_->isVisible() && (wifiPages_->currentIndex() == 2 || wifiScanChanged_)) refreshWifiNets();
        });
    }, 15000);
}
