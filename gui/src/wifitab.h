#pragma once
// Network Protection → Wi-Fi: the link, the adapter's hardware and the nearby networks, read by the unprivileged
// netguard-helper. The page shows and polls it; see netpage.h.
#include "wifiage.h"
#include "wifichannels.h"

#include <QDateTime>
#include <QJsonObject>
#include <QWidget>

#include <functional>
#include <optional>

namespace pageparts { class Facts; }
class QComboBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QTreeWidget;

class WifiTab : public QWidget {
public:
    /// `page`: the page this tab is on. `present` hears with every answer whether this machine has a wireless adapter.
    WifiTab(QWidget *page, std::function<void(bool)> present);
    /// Reads the link; every answer also tells `present`.
    void refreshWifi();

private:
    static QString tr(const char *text, const char *comment = nullptr, int n = -1);
    void resetWifiAdapterView();
    void applyWifi(const QJsonObject &w);
    void refreshWifiHw();
    void applyWifiHw(const QJsonObject &h);
    void refreshWifiNets();
    void applyWifiNets(const QJsonObject &n);
    void rescanWifi();
    /// A Wi-Fi request for the adapter picked in the list (empty: the helper takes the first).
    QJsonObject wifiReq(const char *op) const;

    QWidget *page_;
    std::function<void(bool)> present_;
    void setWifiText(const QString &lines);
    void setWifiHardware(const QString &lines);
    pageparts::Facts *wifiFacts_ = nullptr, *wifiHwFacts_ = nullptr;  // Experimental: the same lines as tables
    QLabel *wifiText_;                        // link and station counters
    QComboBox *wifiIface_ = nullptr;    // adapter picker, shown only when there are several
    QLabel *wifiIfaceLabel_ = nullptr, *wifiHw_ = nullptr, *wifiNetInfo_ = nullptr;
    QTabWidget *wifiPages_ = nullptr;         // Connection / Hardware / Nearby networks
    QTreeWidget *wifiNets_ = nullptr;
    quint64 wifiAdapterRevision_ = 0, wifiHardwareRevision_ = 0;
    quint64 wifiScanRevision_ = 0;
    bool wifiStatusBusy_ = false, wifiRescanBusy_ = false, wifiCanRescan_ = false;
    QString wifiLinkStamp_;
    QJsonObject wifiScanSnapshot_;
    QDateTime wifiScanReceived_;
    std::optional<wifiage::Tick> wifiScanTick_;
    // Experimental Channel View: what the last read came to, and the open window that wants to know.
    wifichannels::Scan::State wifiScanState_ = wifichannels::Scan::Reading;
    QString wifiScanError_;
    bool wifiScanAwaited_ = false;            // a rescan was asked for and its results were not read yet
    std::function<void()> wifiScanChanged_;
    wifichannels::Scan wifiChannels() const;
    void showWifiChannels();
    void tellWifiChannels() { if (wifiScanChanged_) wifiScanChanged_(); }
    QPushButton *wifiRescan_ = nullptr;
};
