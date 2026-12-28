#pragma once
namespace onscreen { class PollPause; }
// Health → Network: live TCP/UDP connections with their processes, an IP
// blacklist, the Wine/.exe guard (a non-whitelisted Windows program that
// opens an internet connection is cut off and logged by the centurion-netguard
// daemon — see crates/centurion-helpers/src/netguard.rs), and the switchable
// connection log (every new outbound and inbound connection, written by the
// same daemon) with an on-demand whois / reverse-DNS lookup of an address.
//
// Cost: the connection list is read by the unprivileged netguard-helper only
// while this page is on screen (every 3 s), and so is the connection log
// (new lines only, while its tab is shown); the block log is watched with
// inotify, so a new block reaches the tray without any polling. Rule changes
// go through pkexec and take effect in the running daemon at once.
// The Wi-Fi tab (connection, adapter hardware, nearby networks) appears only on a machine with a
// wireless interface and is read by the same unprivileged helper: the link every 3 s while the tab is
// shown, the adapter and the nearby networks when their page is opened or refreshed.
// Traffic (bytes per program per day) is the netguard ledger file, read directly like the connection log.
// Firewall (default policies, port rules) and Lookup (whois, DNS, port check, ping) are their own widgets.
#include <QHash>
#include <QJsonArray>
#include <QDateTime>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QWidget>
#include <functional>
#include <utility>

#include "blocklistsubs.h"
#include "traffic.h"
#include "wifiage.h"
#include "wifichannels.h"

namespace pageparts { class Facts; }
class FirewallTab;
class LookupTab;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidget;
class QMenu;
class QStackedLayout;
class QNetworkAccessManager;
class QTabWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

class NetPage : public QWidget {
    Q_OBJECT
public:
    /// `blockLog` reads and watches the block log; it outlives the page.
    explicit NetPage(class BlockLog *blockLog, QWidget *parent = nullptr);
    ~NetPage() override;

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    void runUser(const QJsonObject &req, std::function<void(const QJsonObject &)> cb, int timeoutMs = 10000);
    void runRoot(const QJsonObject &req, bool isStatus = true);
    void applyStatus(const QJsonObject &s);
    void refreshConns();
    /// connData_ or how it is shown changed: the exposure summary, then whichever table is on screen.
    void showConns();
    /// Builds the connection rows when their tab is shown and they are older than connVersion_.
    void drawConns();
    void filterConns(bool rebuilt = false, const QString &keep = QString());
    void resetBlocked();
    void showBlocked(const QStringList &keys);
    void readConnLog();
    void filterConnLog();
    void ipInfo(const QString &ip);
    void connDetails(const QString &ip, int pid, const QString &exe, qint64 uid, const QString &state, const QJsonObject &identity = {});
    void whois(const QString &ip, std::function<void(const QJsonObject &)> cb);
    void addIpActions(QMenu &m, const QString &ip);
    void refreshWifi();
    void resetWifiAdapterView();
    void applyWifi(const QJsonObject &w);
    void refreshWifiHw();
    void applyWifiHw(const QJsonObject &h);
    void refreshWifiNets();
    void applyWifiNets(const QJsonObject &n);
    void rescanWifi();
    /// A Wi-Fi request for the adapter picked in the list (empty: the helper takes the first).
    QJsonObject wifiReq(const char *op) const;
    void subscriptions();
    /// Locked: only the unlock prompt is shown and nothing is read or polled. Unlocked: the page works as usual.
    void applyLock();
    void fillTraffic();
    /// Open ports: listening sockets from the last connection snapshot, with who can reach them. The
    /// firewall's exposure summary and the status line always; the rows only while the tab is shown.
    void showPorts();
    /// Open ports → open / lan / closed / default: one inbound port in the firewall.
    void setPortState(const QString &state, const QString &snapshotKey = {});
    void inspectFirewall();
    /// Writes a list's visible rows (headers first) to a CSV file the user picks.
    void exportTree(QTreeWidget *tree, const QString &name);
    /// Whitelist and blacklist as one text file, and back (Import adds; nothing is removed).
    void exportRules();
    void importRules();
    bool loadTraffic();
    void fillSubscriptions();
    void updateSubscription(int row);
    void changeSubscription(const QString &name, const std::function<void(BlocklistSub &)> &f);
    void blacklistNetwork(const QString &ip);
    void bulkBlacklist();
    void removeBlacklisted(bool all);
    void poll();
    QJsonObject curConn() const;
    void changeList(const char *op, const char *verb, const QString &entry);

    QLabel *status_, *connInfo_;
    QCheckBox *guard_, *lan_, *logConns_, *accounting_, *listening_;
    QTabWidget *tabs_;
    QStackedLayout *stack_ = nullptr;
    void setWifiText(const QString &lines);
    void setWifiHardware(const QString &lines);
    pageparts::Facts *wifiFacts_ = nullptr, *wifiHwFacts_ = nullptr;  // Experimental: the same lines as tables
    QLabel *wifiText_;                        // Wi-Fi tab: link and station counters
    class QComboBox *wifiIface_ = nullptr;    // adapter picker, shown only when there are several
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
    class QPushButton *wifiRescan_ = nullptr;
    QTimer *wifiTimer_;
    int wifiTab_ = -1;
    QPointer<QListWidget> subList_;           // open Subscriptions window
    QNetworkAccessManager *nam_ = nullptr;
    QLineEdit *filter_, *logFilter_, *wlEdit_, *blEdit_, *appEdit_;
    QLabel *logInfo_;
    QTreeWidget *conns_, *blocked_, *connLog_;
    class QTreeView *bl_;                     // groups (entries banned together) with their entries
    class BlacklistModel *blModel_;
    QTreeWidget *trafficTree_;
    QLabel *trafficInfo_;
    int trafficTab_ = -1;
    class QComboBox *trafficMode_ = nullptr; // per day / totals per program
    QTreeWidget *ports_ = nullptr;
    QLabel *portsInfo_ = nullptr;
    int portsTab_ = -1;
    FirewallTab *firewall_ = nullptr;
    LookupTab *lookup_ = nullptr;
    int firewallTab_ = -1;
    TrafficDays trafficDays_;                 // Traffic ledger, reread when the file changed
    QDateTime trafficSeen_;
    bool trafficReadable_ = false, trafficValid_ = false;
    QListWidget *wl_;
    QListWidget *apps_;  // native Linux programs kept off the internet (netguard block_apps)
    QStringList blacklist_;
    QSet<QString> blacklistIndex_;  // blacklist_ for exact lookups, rebuilt only when the list changes
    QTimer *timer_;
    class BlockLog *blockLog_;
    QJsonArray connData_;
    quint64 connVersion_ = 0, connsDrawn_ = 0, portsDrawn_ = 0;  // what each table last showed of connData_
    QDateTime connSnapshotTime_;
    std::optional<wifiage::Tick> connSnapshotTick_;
    quint64 connViewGeneration_ = 0, connRootGeneration_ = 0;
    bool connSnapshotFresh() const;
    QString connSnapshotError_;
    QString connBusiest_;                     // "most connections by program", computed when connData_ changes
    QJsonObject state_;                       // last full status (kernel checks included)
    QHash<QString, QTreeWidgetItem *> rows_;  // block log: program|proto|dst|port → row (shown part of blockLog_)
    QHash<QString, QJsonObject> whois_;       // address → registry answer, for this session
    qint64 connPos_ = 0;
    quint64 connSequence_ = 0;  // stable tie-breaker for timestamps with second resolution
    std::pair<quint64, quint64> connLogFile_{};  // device and inode connPos_ is a position in
    // Connection log: rows change only in readConnLog; the filter pass reruns when they or the filter text changed.
    quint64 connLogRevision_ = 0, connLogFilteredRevision_ = ~quint64(0);
    QString connLogFilteredNeedle_;
    int connLogShown_ = 0, connLogInbound_ = 0;
    bool busy_ = false, viaRoot_ = false;
};
