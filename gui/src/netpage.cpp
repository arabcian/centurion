#include "pageparts.h"
#include "tablefit.h"
#include "onscreen.h"
#include "pagerefresh.h"
#include "glyphs.h"
#include "outputtables.h"
#include "netpage.h"
#include "blacklistmodel.h"
#include "blocklog.h"
#include "consolelog.h"

#include "blocklistsubs.h"
#include "charts.h"
#include "diagsources.h"
#include "netfirewall.h"
#include "netlookup.h"
#include "privileged.h"
#include "systools.h"
#include "theme.h"
#include "unlock.h"
#include "workspacestate.h"
#include "socketbind.h"
#include "processidentity.h"
#include "klogview.h"
#include "userhelper.h"
#include "wifichannelview.h"

#include <sys/stat.h>

#include <QCheckBox>
#include <QCollator>
#include <QComboBox>
#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QDate>
#include <QDateEdit>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QMetaType>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QGraphicsView>
#include <QGraphicsScene>
#include <QGraphicsItem>
#include <QPen>
#include <QBrush>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHash>
#include <QHideEvent>
#include <QHostAddress>
#include <QHostInfo>
#include <QLocale>
#include <QJsonDocument>
#include <QLabel>
#include <QStackedLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMap>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSet>
#include <QShowEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <deque>
#include <time.h>
#include <unistd.h>
#include <pwd.h>

static constexpr int POLL_MS = 3000;
#ifndef CENTURION_CONN_LOG  // tests read their own file
#define CENTURION_CONN_LOG "/var/log/centurion/connections.log"
#endif
static const char *const CONN_LOG = CENTURION_CONN_LOG;
static constexpr int LOG_TAB = 2, MAX_LOG_ROWS = 3000, TRAFFIC_DAYS_SHOWN = 30;
static constexpr qint64 LOG_TAIL = 512 * 1024;  // of an existing log, only the end is loaded
enum { IdxRole = Qt::UserRole, KeyRole, ExeRole, IpRole, SortRole, PidRole, UidRole, RecordedConnectionRole, ArrivalRole };

static QString helper() { return privileged::helperPath(QStringLiteral("netguard-helper")); }
static QString str(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toString(); }
static QString endpoint(const QString &ip, int port) {
    return (ip.contains(QLatin1Char(':')) ? QLatin1Char('[') + ip + QLatin1Char(']') : ip) + QLatin1Char(':') + QString::number(port);
}
static QString userName(uint uid) {
    const passwd *p = ::getpwuid(uid);
    return p ? QString::fromLocal8Bit(p->pw_name) : QString::number(uid);
}
static QString baseName(const QString &path) {
    return path.mid(std::max(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\'))) + 1);
}

// Row that sorts by what the column holds, not by its text: numbers (PID, port) numerically,
// "ip", "ip:port" and "[v6]:port" by address then port, a SortRole value (the log's time) by that value.
// The parsed text of the column last sorted on is kept with the row, so a sort parses each row once.
class SortItem : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &o) const override {
        const int c = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(c, SortRole), b = o.data(c, SortRole);
        if (a.isValid() && b.isValid()) {
            if (a.metaType().id() == QMetaType::LongLong && b.metaType().id() == QMetaType::LongLong) {
                if (a.toLongLong() != b.toLongLong()) return a.toLongLong() < b.toLongLong();
                return data(c, ArrivalRole).toULongLong() < o.data(c, ArrivalRole).toULongLong();
            }
            return a.toDouble() < b.toDouble();
        }
        const auto *other = dynamic_cast<const SortItem *>(&o);
        Key parsed;
        const Key &x = keyOf(c), &y = other ? other->keyOf(c) : (parsed = key(o.text(c)));
        if (x.rank != y.rank) return x.rank < y.rank;
        if (x.rank == 0) return x.num < y.num;
        if (x.rank == 1) {
            if (x.v6 != y.v6) return !x.v6;
            const int r = std::memcmp(x.bytes.data(), y.bytes.data(), x.v6 ? 16 : 4);
            return r ? r < 0 : x.port < y.port;
        }
        static QCollator col = [] { QCollator k; k.setNumericMode(true); k.setCaseSensitivity(Qt::CaseInsensitive); return k; }();
        return col.compare(text(c), o.text(c)) < 0;
    }
    void setData(int column, int role, const QVariant &value) override {
        if (column == keyColumn_ && (role == Qt::DisplayRole || role == Qt::EditRole)) keyColumn_ = -1;
        QTreeWidgetItem::setData(column, role, value);
    }

private:
    struct Key { int rank = 2; double num = 0; bool v6 = false; std::array<uchar, 16> bytes{}; int port = 0; };
    mutable Key key_;
    mutable int keyColumn_ = -1;
    const Key &keyOf(int c) const {
        if (keyColumn_ != c) { key_ = key(text(c)); keyColumn_ = c; }
        return key_;
    }
    static Key key(const QString &t) {
        Key k;
        bool ok = false;
        k.num = t.toDouble(&ok);
        if (ok) { k.rank = 0; return k; }
        QString ip = t;
        if (t.startsWith(QLatin1Char('['))) {
            const int e = t.indexOf(QStringLiteral("]:"));
            if (e > 0) { ip = t.mid(1, e - 1); k.port = t.mid(e + 2).toInt(); }
        } else if (t.count(QLatin1Char(':')) == 1) {
            const int e = t.indexOf(QLatin1Char(':'));
            ip = t.left(e);
            k.port = t.mid(e + 1).toInt();
        }
        QHostAddress h;
        if (!h.setAddress(ip)) return k;
        k.rank = 1;
        k.v6 = h.protocol() == QAbstractSocket::IPv6Protocol;
        if (k.v6) {
            const Q_IPV6ADDR a = h.toIPv6Address();
            std::memcpy(k.bytes.data(), a.c, 16);
        } else {
            const quint32 a = h.toIPv4Address();
            for (int i = 0; i < 4; ++i) k.bytes[i] = uchar((a >> (8 * (3 - i))) & 0xff);
        }
        return k;
    }
};

static QString humanBytes(qint64 bytes) { return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeIecFormat); }

// A tuple, not concatenated strings: distinct processes and endpoints must not
// inherit each other's selection during a refresh. This is a snapshot identity,
// not proof that a socket still exists when an action executes. New helpers
// add kernel cookie, namespace and process lifetime; old helpers retain the tuple.
static QString connectionKey(const QJsonObject &c) {
    QJsonArray key;
    for (const char *field : {"proto", "local", "lport", "remote", "rport", "pid", "uid", "exe"})
        key.append(c.value(QLatin1String(field)));
    for (const char *field : {"boot_id", "netns", "family", "socket_cookie", "socket_inode", "process_start_ticks", "process_exe"})
        key.append(c.value(QLatin1String(field)));
    return QString::fromUtf8(QJsonDocument(key).toJson(QJsonDocument::Compact));
}

static void rememberColumns(QTreeWidget *tree, const QString &id) {
    // Old global widths are migration input only; subsequent preferences are shell-local.
    const auto legacy = workspace::settings().value(QStringLiteral("network/columns/v1/") + id).toList();
    // Traffic changes its column semantics with aggregation mode; do not restore a sort for it.
    workspace::rememberHeader(tree, workspace::key(theme::experimentalEnabled(), QStringLiteral("network/") + id),
                              id != QStringLiteral("traffic") && tree->isSortingEnabled(), legacy);
}

static QTreeWidget *makeTree(const QStringList &cols) {
    auto *t = new QTreeWidget;
    t->setColumnCount(cols.size());
    t->setHeaderLabels(cols);
    t->setRootIsDecorated(false);
    t->setAlternatingRowColors(true);
    t->setUniformRowHeights(true);
    t->header()->setStretchLastSection(true);
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    return t;
}

static QString wifiAdapterStamp(const QString &iface) {
    if (iface.isEmpty() || iface == QLatin1String(".") || iface == QLatin1String("..")
        || iface.contains(QLatin1Char('/')) || iface.contains(QChar::Null)) return {};
    const QString path = QStringLiteral("/sys/class/net/") + iface;
    const QByteArray encoded = QFile::encodeName(path);
    struct stat before{}, after{};
    if (::stat(encoded.constData(), &before) != 0) return {};
    QFile indexFile(path + QStringLiteral("/ifindex"));
    if (!indexFile.open(QIODevice::ReadOnly)) return {};
    bool valid = false;
    const uint index = indexFile.read(32).trimmed().toUInt(&valid);
    if (!valid || !index || ::stat(encoded.constData(), &after) != 0
        || before.st_dev != after.st_dev || before.st_ino != after.st_ino) return {};
    return QStringLiteral("%1:%2:%3").arg(qulonglong(before.st_dev)).arg(qulonglong(before.st_ino)).arg(index);
}

static std::optional<wifiage::Tick> wifiBootTick() {
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return {};
    const auto sec = static_cast<wifiage::Tick>(ts.tv_sec);
    if (sec > (std::numeric_limits<wifiage::Tick>::max() - 999) / 1000) return {};
    return sec * 1000 + static_cast<wifiage::Tick>(ts.tv_nsec / 1000000);
}
static std::optional<wifiage::Tick> wifiSeen(const QJsonValue &value) {
    return value.isDouble() ? wifiage::integer(value.toDouble()) : std::nullopt;
}
static bool wifiSignal(const QJsonValue &value) {
    return value.isDouble() && wifiage::validSignal(value.toDouble());
}

static std::optional<wifiage::Ranges> wifiRange(const QJsonObject &network) {
    const auto primary = network.value(QStringLiteral("freq"));
    if (!primary.isDouble()) return {};
    const auto op = network.value(QStringLiteral("channel_range")).toObject();
    const auto split = network.value(QStringLiteral("channel_80p80")).toObject();
    if (!split.isEmpty()) {
        const auto first = split.value(QStringLiteral("primary_center_mhz"));
        const auto second = split.value(QStringLiteral("secondary_center_mhz"));
        if (!op.isEmpty() || !first.isDouble() || !second.isDouble()) return {};
        const auto source = str(split, "source");
        const bool he = source == QStringLiteral("HE operation");
        if ((!source.isEmpty() && !he && source != QStringLiteral("VHT operation"))
            || (!he && wifiage::band(primary.toDouble()) != 1)) return {};
        return wifiage::split80Ranges(primary.toDouble(), first.toDouble(), second.toDouble(), he);
    }
    const auto source = str(op,"source");
    const bool he = source == QStringLiteral("HE operation"), eht = source == QStringLiteral("EHT operation");
    if (!he && !eht && source != QStringLiteral("HT operation") && source != QStringLiteral("VHT operation")) return {};
    const auto c = op.value(QStringLiteral("center_mhz")), w = op.value(QStringLiteral("width_mhz"));
    if (!c.isDouble() || !w.isDouble()) return {};
    if ((source == QStringLiteral("HT operation") && w.toDouble() > 40) ||
        (source == QStringLiteral("VHT operation") && w.toDouble() < 80)) return {};
    if (he && (wifiage::band(primary.toDouble()) == 0 || w.toDouble() > 160)) return {};
    auto range = wifiage::channelRange(primary.toDouble(), c.toDouble(), w.toDouble(), he || eht);
    if (!range) return {};
    const auto reportedMask = op.value(QStringLiteral("disabled_subchannels"));
    if (eht && !reportedMask.isDouble()) return {};
    const auto mask = reportedMask.isUndefined() ? 0 : reportedMask.toInteger(-1);
    if (mask < 0 || mask > 0xffff || (!eht && mask != 0)
        || !wifiage::validDisabledMask(*range, primary.toInt(), unsigned(mask))) return {};
    range->disabled = unsigned(mask);
    return wifiage::Ranges{*range, std::nullopt};
}

NetPage::NetPage(BlockLog *blockLog, QWidget *parent) : QWidget(parent), blockLog_(blockLog) {
    // Nothing of this page (connections, logs, rules, Wi-Fi, firewall) is shown, read or polled until the window is unlocked.
    stack_ = new QStackedLayout(this);
    stack_->setContentsMargins(0, 0, 0, 0);
    auto *content = new QWidget;
    auto *lockedView = new QWidget;
    auto *lockedBox = new QVBoxLayout(lockedView);
    lockedBox->addStretch(1);
    if (theme::experimentalEnabled()) lockedBox->addWidget(new glyphs::Tile(QStringLiteral("lock"), 56), 0, Qt::AlignCenter);
    auto *lockedText = new QLabel(tr("Network Protection is locked.\nUnlock the window to see connections, logs and rules."));
    lockedText->setAlignment(Qt::AlignCenter);
    lockedBox->addWidget(lockedText);
    auto *unlockBtn = new QPushButton(tr("Unlock…"));
    glyphs::button(unlockBtn, "lock");
    connect(unlockBtn, &QPushButton::clicked, this, [this] { unlock::Manager::instance().requestUnlock(this); });
    lockedBox->addWidget(unlockBtn, 0, Qt::AlignCenter);
    lockedBox->addStretch(1);
    stack_->addWidget(lockedView);  // 0
    if (theme::experimentalEnabled()) {
        auto *scroll = pageparts::even(new QScrollArea);  // in a low window the page scrolls as a whole
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        content->setMinimumWidth(1);
        scroll->setWidget(content);
        stack_->addWidget(scroll);
    } else
    stack_->addWidget(content);     // 1
    auto *v = new QVBoxLayout(content);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(6);

    auto *top = new QHBoxLayout;
    status_ = new QLabel(QStringLiteral("…"));
    status_->setTextFormat(Qt::RichText);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(status_);
    guard_ = new QCheckBox(tr("Block non-whitelisted Wine / .exe programs"));
    guard_->setToolTip("A Windows program (Wine, Proton, any runner) that is not on the whitelist and opens an\n"
                       "internet connection is cut off at its first packet and written to the Blocked log.");
    lan_ = new QCheckBox(tr("LAN exempt"));
    lan_->setToolTip("Private, link-local and multicast addresses (router DNS, LAN play) are not guarded.");
    logConns_ = new QCheckBox(tr("Log connections"));
    logConns_->setToolTip("While on, the daemon writes every new connection this machine opens and every new connection\n"
                          "made to it (TCP/UDP, loopback excluded) to the Log tab, with the program behind it.\n"
                          "The same program ↔ address ↔ port is written once a minute.");
    top->addWidget(guard_);
    top->addWidget(lan_);
    top->addWidget(logConns_);
    accounting_ = new QCheckBox(tr("Traffic accounting"));
    accounting_->setToolTip(tr("Counts the bytes each program sends and receives, per day (Traffic tab).\n"
                               "A connection is counted when it closes. Totals are kept for 90 days.\n"
                               "Needs the daemon running; switching it on turns on conntrack byte counters."));
    top->addWidget(accounting_);
    if (theme::experimentalEnabled()) {
        status_->setAlignment(Qt::AlignCenter);
        v->addWidget((new pageparts::ActionBar(nullptr, new pageparts::FoldRow({guard_, lan_, logConns_, accounting_}), nullptr))->bare());
    }
    v->addLayout(top);

    tabs_ = new QTabWidget;
    v->addWidget(tabs_, 1);
    if (theme::experimentalEnabled()) {
        tabs_->setMinimumHeight(380);
        tabs_->tabBar()->setProperty("dense", true);  // nine tabs, also in a 1280 px window
    }
    auto button = [](const char *text, QBoxLayout *l, bool danger = false) {
        auto *b = new QPushButton(tr(text));
        if (danger) b->setObjectName(QStringLiteral("btnDanger"));
        l->addWidget(b);
        return b;
    };

    // ── Connections ──
    auto *pc = new QWidget;
    auto *vc = new QVBoxLayout(pc);
    vc->setContentsMargins(6, 6, 6, 6);
    auto *rc = new QHBoxLayout;
    filter_ = new QLineEdit;
    filter_->setPlaceholderText(tr("Filter (program, address)…"));
    filter_->setClearButtonEnabled(true);
    filter_->setMaximumWidth(240);
    rc->addWidget(filter_);
    listening_ = new QCheckBox(tr("Listening sockets"));
    rc->addWidget(listening_);
    connInfo_ = new QLabel;
    connInfo_->setTextFormat(Qt::PlainText);
    connInfo_->setProperty("role", "muted");
    connInfo_->setWordWrap(true);
    rc->addStretch(1);
    auto *bAll = button(QT_TR_NOOP("All users (root)"), rc);
    glyphs::button(bAll, "shield");
    bAll->setToolTip("One snapshot through pkexec: also names the processes of other users (system daemons).");
    auto *bInfoC = button(QT_TR_NOOP("IP info"), rc);
    glyphs::button(bInfoC, "globe");
    bInfoC->setToolTip("Reverse DNS and whois record (owner, network, country) of the remote address.");
    auto *bDetC = button(QT_TR_NOOP("Details"), rc);
    glyphs::button(bDetC, "note");
    bDetC->setToolTip("Process (parent chain, command line, service), the address's history in the connection log, and a link to IP info.");
    auto *connectionActions = new QHBoxLayout;
    auto *bWlC = button(QT_TR_NOOP("Whitelist program"), connectionActions);
    glyphs::button(bWlC, "ok");
    auto *bKill = button(QT_TR_NOOP("Kill connection"), connectionActions);
    glyphs::button(bKill, "stop");
    auto *bBlC = button(QT_TR_NOOP("Blacklist IP"), connectionActions, true);
    glyphs::button(bBlC, "missing");
    connectionActions->addStretch(1);
    auto *bExpC = button(QT_TR_NOOP("Export…"), connectionActions);
    glyphs::button(bExpC, "export");
    bExpC->setToolTip(tr("Save the rows shown as a CSV file."));
    vc->addLayout(rc);
    vc->addLayout(connectionActions);
    vc->addWidget(connInfo_);
    conns_ = makeTree({tr("Program"), tr("PID"), tr("Proto"), tr("Local"), tr("Remote"), tr("State"), tr("Program Today")});
    conns_->headerItem()->setToolTip(6, tr("Recorded bytes for the program path, not this process or socket. Missing data is unknown."));
    conns_->setColumnWidth(0, 220);
    conns_->setColumnWidth(3, 190);
    conns_->setColumnWidth(4, 230);
    conns_->sortByColumn(0, Qt::AscendingOrder);
    vc->addWidget(conns_, 1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        filter_->setFixedWidth(320);
        filter_->setProperty("pill", true);
        tablePage(vc, (new ActionBar(listening_, filter_, bAll))->bare(HEAD_ROW), {connInfo_}, new ActionBar(strip({bBlC, bKill}), new Keys(bInfoC, bWlC, bDetC), bExpC));
    }
    tabs_->addTab(pc, tr("Connections"));

    // ── Blocked ──
    auto *pb = new QWidget;
    auto *vb = new QVBoxLayout(pb);
    vb->setContentsMargins(6, 6, 6, 6);
    auto *rb = new QHBoxLayout;
    auto *about = new QLabel(tr("Connections the guard cut off. Whitelist the program to let it online, or blacklist the address for everything."));
    about->setProperty("role", "muted");
    about->setWordWrap(true);
    rb->addWidget(about, 1);
    auto *bWlB = button(QT_TR_NOOP("Whitelist program"), rb);
    glyphs::button(bWlB, "ok");
    auto *bWlDir = button(QT_TR_NOOP("Whitelist folder"), rb);
    glyphs::button(bWlDir, "folder");
    auto *bBlB = button(QT_TR_NOOP("Blacklist IP"), rb, true);
    glyphs::button(bBlB, "missing");
    auto *bExpB = button(QT_TR_NOOP("Export…"), rb);
    glyphs::button(bExpB, "export");
    auto *bClear = button(QT_TR_NOOP("Clear log"), rb, true);
    glyphs::button(bClear, "trash");
    vb->addLayout(rb);
    blocked_ = makeTree({tr("Last seen"), tr("Program"), tr("Destination"), tr("DNS name"), tr("Hits")});
    blocked_->setColumnWidth(0, 150);
    blocked_->setColumnWidth(1, 220);
    blocked_->setColumnWidth(2, 210);
    blocked_->setColumnWidth(3, 240);
    vb->addWidget(blocked_, 1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        auto *bInfoB = new QPushButton(tr("IP info"));
        glyphs::button(bInfoB, "globe");
        bInfoB->setToolTip(bInfoC->toolTip());
        connect(bInfoB, &QPushButton::clicked, this, [this] { if (auto *it = blocked_->currentItem()) ipInfo(it->data(0, IpRole).toString()); });
        tablePage(vb, about, {}, new ActionBar(strip({bBlB, bClear}), new Keys(bInfoB, bWlB, bWlDir), bExpB));
    }
    tabs_->addTab(pb, tr("Blocked"));

    // ── Log ──
    auto *pl = new QWidget;
    auto *vl = new QVBoxLayout(pl);
    vl->setContentsMargins(6, 6, 6, 6);
    auto *rlog = new QHBoxLayout;
    logFilter_ = new QLineEdit;
    logFilter_->setPlaceholderText(tr("Filter (program, address, port)…"));
    logFilter_->setClearButtonEnabled(true);
    logFilter_->setMaximumWidth(240);
    rlog->addWidget(logFilter_);
    logInfo_ = new QLabel;
    logInfo_->setProperty("role", "muted");
    rlog->addWidget(logInfo_, 1);
    auto *bDetL = button(QT_TR_NOOP("Details"), rlog);
    glyphs::button(bDetL, "note");
    bDetL->setToolTip(bDetC->toolTip());
    auto *bInfoL = button(QT_TR_NOOP("IP info"), rlog);
    glyphs::button(bInfoL, "globe");
    bInfoL->setToolTip(bInfoC->toolTip());
    auto *bBlL = button(QT_TR_NOOP("Blacklist IP"), rlog, true);
    glyphs::button(bBlL, "missing");
    auto *bExpL = button(QT_TR_NOOP("Export…"), rlog);
    glyphs::button(bExpL, "export");
    auto *bClearL = button(QT_TR_NOOP("Clear log"), rlog, true);
    glyphs::button(bClearL, "trash");
    vl->addLayout(rlog);
    connLog_ = makeTree({tr("Time"), tr("Dir"), tr("Program"), tr("Proto"), tr("Remote Address"), tr("Port"), tr("Note")});
    connLog_->setColumnWidth(0, 130);
    connLog_->setColumnWidth(1, 50);
    connLog_->setColumnWidth(2, 220);
    connLog_->setColumnWidth(3, 55);
    connLog_->setColumnWidth(4, 250);
    connLog_->setColumnWidth(5, 60);
    connLog_->setSortingEnabled(true);  // click a header to sort; newest first until then
    connLog_->sortByColumn(0, Qt::DescendingOrder);
    vl->addWidget(connLog_, 1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        logFilter_->setFixedWidth(320);
        logFilter_->setProperty("pill", true);
        tablePage(vl, (new ActionBar(nullptr, logFilter_, nullptr))->bare(HEAD_ROW), {logInfo_},
                  new ActionBar(strip({bBlL, bClearL}), strip({bInfoL, bDetL}), bExpL));
    }
    tabs_->addTab(pl, tr("Log"));

    // ── Rules ──
    auto *pr = new QWidget;
    auto *hr = new QHBoxLayout(pr);
    hr->setContentsMargins(6, 6, 6, 6);
    wl_ = new QListWidget;
    wl_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    apps_ = new QListWidget;
    apps_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    apps_->setToolTip(tr("Native Linux programs that may not reach the internet (LAN stays allowed while \"LAN is not internet\" is on).\n"
                         "Matched on the program's executable: a full path, a folder ending in /, or a bare file name.\n"
                         "A script run by an interpreter (python, node, bash) shows as that interpreter: block it by its full path only\n"
                         "if every script it runs may go offline. Wine / .exe programs are handled by the Wine guard and its whitelist."));
    bl_ = new QTreeView;
    blModel_ = new BlacklistModel(bl_);
    bl_->setModel(blModel_);
    bl_->setHeaderHidden(true);
    bl_->setRootIsDecorated(true);
    bl_->setAlternatingRowColors(true);
    bl_->setUniformRowHeights(true);
    bl_->header()->setStretchLastSection(true);
    bl_->setContextMenuPolicy(Qt::CustomContextMenu);
    bl_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    auto column = [&](const char *title, const char *hint, QWidget *list, QLineEdit *&edit) {
        auto *col = new QVBoxLayout;
        auto *name = new QLabel(QStringLiteral("<b>%1</b>").arg(tr(title)));
        if (theme::experimentalEnabled()) { name->setAlignment(Qt::AlignCenter); name->setMinimumHeight(pageparts::HEAD_ROW); col->setSpacing(6); }
        col->addWidget(name);
        col->addWidget(list, 1);
        auto *row = new QHBoxLayout;
        edit = new QLineEdit;
        edit->setPlaceholderText(QString::fromUtf8(hint));
        if (theme::experimentalEnabled()) {  // the field over its keys: beside them it had no room for a path
            col->addWidget(edit);
            row->setAlignment(Qt::AlignCenter);
        } else row->addWidget(edit, 1);
        col->addLayout(row);
        hr->addLayout(col, 1);
        return row;
    };
    auto *rw = column(QT_TR_NOOP("Whitelist — Windows programs allowed online"), "/path/game.exe  ·  /games/folder/  ·  game.exe", wl_, wlEdit_);
    auto *bWlAdd = button(QT_TR_NOOP("Add"), rw);
    glyphs::button(bWlAdd, "plus");
    auto *bWlBrowse = button(QT_TR_NOOP("Browse…"), rw);
    glyphs::button(bWlBrowse, "folder");
    auto *bWlDel = button(QT_TR_NOOP("Remove"), rw, true);
    glyphs::button(bWlDel, "trash");
    auto *ra = column(QT_TR_NOOP("Blocked Linux programs — kept off the internet"), "/usr/bin/curl  ·  /opt/app/  ·  firefox", apps_, appEdit_);
    auto *bAppAdd = button(QT_TR_NOOP("Add"), ra);
    glyphs::button(bAppAdd, "plus");
    auto *bAppBrowse = button(QT_TR_NOOP("Browse…"), ra);
    glyphs::button(bAppBrowse, "folder");
    auto *bAppDel = button(QT_TR_NOOP("Remove"), ra, true);
    glyphs::button(bAppDel, "trash");
    auto *rl = column(QT_TR_NOOP("Blacklist — addresses blocked for every program"), "203.0.113.7  ·  198.51.100.0/24  ·  192.0.2.10 - 192.0.2.80", bl_, blEdit_);
    auto *bBlAdd = button(QT_TR_NOOP("Add"), rl);
    glyphs::button(bBlAdd, "plus");
    auto *bBlMany = button(QT_TR_NOOP("Add many…"), rl);
    glyphs::button(bBlMany, "plus");
    bBlMany->setToolTip("Paste or load a list of addresses, CIDR blocks and ranges; they are banned as one group\n"
                        "that can be removed again with one click.");
    auto *bSubs = button(QT_TR_NOOP("Subscriptions…"), rl);
    glyphs::button(bSubs, "list");
    bSubs->setToolTip("Published address lists (e.g. FireHOL) kept as one group each. Nothing is fetched until\n"
                      "you press Update now; the update asks for the administrator password once.");
    auto *bBlDel = button(QT_TR_NOOP("Remove"), rl, true);
    glyphs::button(bBlDel, "trash");
    auto *rulesBox = new QVBoxLayout;
    auto *bRulesOut = new QPushButton(tr("Export rules…"));
    glyphs::button(bRulesOut, "export");
    bRulesOut->setToolTip(tr("Whitelist and blacklist as one text file (to keep, or to load on another machine)."));
    auto *bRulesIn = new QPushButton(tr("Import rules…"));
    glyphs::button(bRulesIn, "save");
    bRulesIn->setToolTip(tr("Adds the programs and addresses of a rules file; nothing already here is removed."));
    rulesBox->addWidget(bRulesOut);
    rulesBox->addWidget(bRulesIn);
    rulesBox->addStretch(1);
    hr->addLayout(rulesBox);
    connect(bRulesOut, &QPushButton::clicked, this, &NetPage::exportRules);
    connect(bRulesIn, &QPushButton::clicked, this, &NetPage::importRules);
    if (theme::experimentalEnabled()) {
        auto *lists = pr;
        pr = new QWidget;
        auto *vr = new QVBoxLayout(pr);
        vr->setContentsMargins(6, 6, 6, 6);
        hr->setContentsMargins(0, 0, 0, 0);
        hr->setSpacing(theme::GAP_L);
        for (int i = 0; i < 3; ++i) hr->setStretch(i, 1);
        vr->addWidget(lists, 1);
        pageparts::tablePage(vr, nullptr, {}, new pageparts::ActionBar(nullptr, pageparts::strip({bRulesOut, bRulesIn}), pageparts::strip({bSubs})));
    }
    tabs_->addTab(pr, tr("Rules"));

    // ── Wi-Fi ── (hidden until the status says this machine has a wireless interface)
    auto *pw = new QWidget;
    auto *vw = new QVBoxLayout(pw);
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
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("wifiChannelView")); dlg.setWindowTitle(tr("Wi-Fi Channel View")); dlg.resize(780, 560);
        auto *layout = new QVBoxLayout(&dlg);
        const auto stamp = str(wifiScanSnapshot_, "adapter_stamp");
        const bool changed = !stamp.isEmpty() && stamp != wifiAdapterStamp(str(wifiScanSnapshot_, "iface"));
        const QJsonObject snapshot = changed ? QJsonObject{} : wifiScanSnapshot_;
        const auto now = wifiBootTick();
        const auto dump = wifiSeen(snapshot.value(QStringLiteral("dump_completed_boottime_ms")));
        auto ageOf = [&](const QJsonObject &o) { return wifiage::ageFromSnapshot(
            wifiSeen(o.value(QStringLiteral("seen_ms"))),wifiSeen(o.value(QStringLiteral("seen_boottime_ms"))),dump,wifiScanTick_,now); };
        auto ageText = [&](const wifiage::Age &a) { return !a.ms ? tr("Age unknown") : a.observed
            ? tr("About %1 s old (kernel timestamp)").arg(static_cast<qulonglong>(*a.ms/1000))
            : tr("At least %1 s old").arg(static_cast<qulonglong>(*a.ms/1000)); };
        auto *info = new QLabel(tr("Adapter: %1 · Cached scan received: %2. Ages refer to dialog opening. Lines show advertised channel ranges.")
            .arg(str(snapshot,"iface").isEmpty() ? tr("Unknown") : str(snapshot,"iface"),
                 !changed && wifiScanReceived_.isValid() ? wifiScanReceived_.toString(Qt::ISODate) : tr("Unknown")));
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
        connect(recentOnly, &QCheckBox::toggled, &dlg, render);
        render();
        auto *legend = new QLabel(tr("Solid markers have a kernel timestamp within 60 s. Hollow markers are stale or have unconfirmed age. Overlap counts describe shared advertised intervals among the rows shown."));
        legend->setWordWrap(true); layout->addWidget(legend);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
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
    const auto addWifiTab = [this, pw] {
        wifiTab_ = tabs_->addTab(pw, tr("Wi-Fi"));
        tabs_->setTabVisible(wifiTab_, false);
    };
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
    } else addWifiTab();  // Experimental: the last tab, see below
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
    connect(wifiRescan_, &QPushButton::clicked, this, &NetPage::rescanWifi);
    connect(bWifiNets, &QPushButton::clicked, this, &NetPage::refreshWifiNets);
    connect(bWifiCopy, &QPushButton::clicked, this, [this] {
        const auto plain = [](const QLabel *l) { QTextDocument d; d.setHtml(l->text()); return d.toPlainText().trimmed(); };
        const QString hw = plain(wifiHw_);
        QGuiApplication::clipboard()->setText(plain(wifiText_) + (hw.isEmpty() ? QString() : QStringLiteral("\n\n") + hw));
    });

    // ── Traffic ── bytes per program per day (the netguard ledger; see traffic.rs)
    auto *pt = new QWidget;
    auto *vt = new QVBoxLayout(pt);
    vt->setContentsMargins(6, 6, 6, 6);
    auto *rt = new QHBoxLayout;
    trafficInfo_ = new QLabel;
    trafficInfo_->setProperty("role", "muted");
    trafficInfo_->setWordWrap(true);
    rt->addWidget(trafficInfo_, 1);
    trafficMode_ = new QComboBox;
    trafficMode_->addItem(tr("Per day"));
    trafficMode_->addItem(tr("Totals per program"));
    trafficMode_->setToolTip(tr("Totals add up the shown days for each program: who used the most data this month."));
    rt->addWidget(trafficMode_);
    auto *chartTraffic = new QPushButton(tr("Daily Traffic Charts…"));
    glyphs::button(chartTraffic, "pulse");
    rt->addWidget(chartTraffic);
    connect(chartTraffic, &QPushButton::clicked, this, [this] {
        const TrafficDays captured = trafficDays_;
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("dailyTrafficCharts")); dlg.setWindowTitle(tr("Daily Traffic Charts")); dlg.resize(760, 620);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Recorded daily totals, not instantaneous bandwidth. Missing days are not measured zeros. Chart coordinates are approximate; ≥ marks a counter at the INT64_MAX saturation limit. Totals are per program path, not per process lifetime."));
        hint->setWordWrap(true); layout->addWidget(hint);
        if (!trafficValid_) {
            auto *warning = new QLabel(tr("Traffic ledger is unavailable or invalid. No measurements can be displayed."));
            warning->setWordWrap(true); layout->addWidget(warning); layout->addStretch(1);
            auto *close = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(close);
            connect(close, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            dlg.resize(560, 0); dlg.exec(); return;
        }
        auto *range = new QHBoxLayout;
        auto *first = new QDateEdit; auto *last = new QDateEdit;
        const auto end = captured.isEmpty() ? QDate::currentDate() : QDate::fromString(captured.lastKey(), Qt::ISODate);
        const auto begin = captured.isEmpty() ? end : QDate::fromString(captured.firstKey(), Qt::ISODate);
        for (auto *edit : {first, last}) { edit->setCalendarPopup(true); edit->setDisplayFormat(QStringLiteral("yyyy-MM-dd")); edit->setDateRange(begin, end); }
        first->setDate(qMax(begin, end.addDays(1 - TRAFFIC_DAYS_SHOWN))); last->setDate(end);
        range->addWidget(new QLabel(tr("From"))); range->addWidget(first);
        range->addWidget(new QLabel(tr("To"))); range->addWidget(last);
        auto *topN = new QSpinBox; topN->setRange(1, 100); topN->setValue(20);
        range->addWidget(new QLabel(tr("Top programs"))); range->addWidget(topN); layout->addLayout(range);
        auto *program = new QComboBox; program->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        layout->addWidget(program);
        auto *metrics = new QHBoxLayout;
        auto *metric = new QComboBox; metric->addItems({tr("Sent"), tr("Received"), tr("Total"), tr("Connections")});
        metrics->addWidget(metric, 1);
        auto *unit = new QComboBox;
        unit->setObjectName(QStringLiteral("dailyTrafficUnit"));
        unit->addItem(QStringLiteral("B"), 1);
        unit->addItem(QStringLiteral("KiB"), 1024);
        unit->addItem(QStringLiteral("MiB"), 1024 * 1024);
        unit->addItem(QStringLiteral("GiB"), 1024 * 1024 * 1024);
        unit->setToolTip(tr("Binary byte units (1 KiB = 1024 B). Applies to data totals, not connection counts."));
        const QString unitKey = workspace::key(theme::experimentalEnabled(), QStringLiteral("network/dailyTrafficUnit"));
        const int savedUnit = unit->findText(workspace::settings().value(unitKey, QStringLiteral("B")).toString());
        unit->setCurrentIndex(qMax(0, savedUnit));
        auto *unitLabel = new QLabel(tr("Data unit"));
        unitLabel->setBuddy(unit);
        metrics->addWidget(unitLabel); metrics->addWidget(unit); layout->addLayout(metrics);
        auto *chart = new LineChart; layout->addWidget(chart, 1);
        auto *table = makeTree({tr("Day"), tr("Sent"), tr("Received"), tr("Total"), tr("Connections")}); layout->addWidget(table, 1);
        auto update = [=] {
            QVector<LineChart::Point> points; table->clear();
            const QString symbol = unit->currentText();
            const double divisor = unit->currentData().toDouble();
            const bool connections = metric->currentIndex() == 3;
            table->setHeaderLabels({tr("Day"), tr("Sent (%1)").arg(symbol), tr("Received (%1)").arg(symbol),
                                    tr("Total (%1)").arg(symbol), tr("Connections")});
            const auto counter = [](qint64 n, double scale) {
                const QString prefix = n == std::numeric_limits<qint64>::max() ? QStringLiteral("≥") : QString();
                return prefix + (scale == 1.0 ? QString::number(n) : QString::number(double(n) / scale, 'g', 12));
            };
            QDate previousDate;
            const QString start = first->date().toString(Qt::ISODate), finish = last->date().toString(Qt::ISODate);
            const QStringList ranked = rankTraffic(captured, start, finish).mid(0, topN->value());
            const int kind = program->currentData(Qt::UserRole + 1).toInt();
            const QString name = program->currentData().toString();
            for (auto it = captured.lowerBound(start); it != captured.cend() && it.key() <= finish; ++it) {
                const auto date = QDate::fromString(it.key(), Qt::ISODate);
                const auto &day = it.value();
                if (kind == 0 && !day.contains(name)) continue;
                if (kind == 1 && day.isEmpty()) continue;
                if (kind == 2) {
                    bool hasOther = false;
                    for (auto p = day.cbegin(); p != day.cend(); ++p) if (!ranked.contains(p.key())) { hasOther = true; break; }
                    if (!hasOther) continue;
                }
                const auto t = kind == 0 ? day.value(name) : sumTraffic(day, kind == 2 ? ranked : QStringList{});
                const qint64 total = addTrafficCounter(t.tx, t.rx);
                const qint64 value = metric->currentIndex() == 0 ? t.tx : metric->currentIndex() == 1 ? t.rx : metric->currentIndex() == 2 ? total : t.conns;
                points.append({double(date.toJulianDay()), double(value) / (connections ? 1.0 : divisor), it.key(),
                               previousDate.isValid() && previousDate.daysTo(date)>1});
                previousDate = date;
                auto *row = new SortItem({it.key(), counter(t.tx, divisor), counter(t.rx, divisor),
                                          counter(total, divisor), counter(t.conns, 1.0)});
                row->setData(1, SortRole, t.tx); row->setData(2, SortRole, t.rx); row->setData(3, SortRole, total); row->setData(4, SortRole, t.conns);
                // Retain exact stored counters even when the selected display unit is rounded.
                row->setToolTip(1, counter(t.tx, 1.0) + QStringLiteral(" B"));
                row->setToolTip(2, counter(t.rx, 1.0) + QStringLiteral(" B"));
                row->setToolTip(3, counter(total, 1.0) + QStringLiteral(" B"));
                table->addTopLevelItem(row);
            }
            chart->setPoints(points, connections ? QString() : QStringLiteral(" ") + symbol,
                             connections ? QStringLiteral("y_connections") : QStringLiteral("y_") + symbol);
        };
        auto rebuild = [=] {
            const QString selected = program->currentData().toString();
            const int previous = program->currentData(Qt::UserRole + 1).toInt();
            QSignalBlocker blocker(program);
            program->clear();
            program->addItem(tr("All recorded programs")); program->setItemData(0, 1, Qt::UserRole + 1);
            const auto names = rankTraffic(captured, first->date().toString(Qt::ISODate), last->date().toString(Qt::ISODate));
            for (const auto &name : names.mid(0, topN->value())) program->addItem(name, name);
            if (names.size() > topN->value()) { program->addItem(tr("Other programs (outside top N)")); program->setItemData(program->count() - 1, 2, Qt::UserRole + 1); }
            if (previous == 2) program->setCurrentIndex(qMax(0, program->findData(2, Qt::UserRole + 1)));
            else if (previous == 0 && !selected.isEmpty()) program->setCurrentIndex(qMax(0, program->findData(selected)));
            update();
        };
        connect(first, &QDateEdit::dateChanged, &dlg, [=](const QDate &date) { if (last->date() < date) last->setDate(date); rebuild(); });
        connect(last, &QDateEdit::dateChanged, &dlg, [=](const QDate &date) { if (first->date() > date) first->setDate(date); rebuild(); });
        connect(topN, &QSpinBox::valueChanged, &dlg, rebuild);
        connect(program, &QComboBox::currentIndexChanged, &dlg, update);
        connect(metric, &QComboBox::currentIndexChanged, &dlg, update);
        connect(unit, &QComboBox::currentIndexChanged, &dlg, [=] {
            workspace::settings().setValue(unitKey, unit->currentText());
            const auto view = chart->viewRange();
            update();
            // Changing only presentation units leaves the sample dates and zoom unchanged.
            chart->setViewRange(view.first, view.second);
        });
        rebuild();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); update(); dlg.exec();
    });
    auto *bExpT = button(QT_TR_NOOP("Export…"), rt);
    glyphs::button(bExpT, "export");
    auto *bClearT = new QPushButton(tr("Delete totals…"));
    glyphs::button(bClearT, "trash");
    rt->addWidget(bClearT);
    vt->addLayout(rt);
    trafficTree_ = makeTree({tr("Day"), tr("Program"), tr("Sent"), tr("Received"), tr("Connections")});
    trafficTree_->setColumnWidth(0, 110);
    trafficTree_->setColumnWidth(1, 300);
    trafficTree_->setColumnWidth(2, 110);
    trafficTree_->setColumnWidth(3, 110);
    vt->addWidget(trafficTree_, 1);
    if (theme::experimentalEnabled())
        pageparts::tablePage(vt, (new pageparts::ActionBar(nullptr, trafficMode_, nullptr))->bare(pageparts::HEAD_ROW), {trafficInfo_},
                             new pageparts::ActionBar(nullptr, pageparts::primary(chartTraffic), pageparts::strip({bClearT, bExpT})));
    trafficTab_ = tabs_->addTab(pt, tr("Traffic"));
    connect(trafficMode_, &QComboBox::currentIndexChanged, this, [this] { trafficSeen_ = QDateTime(); trafficTree_->clear(); fillTraffic(); });
    connect(bExpT, &QPushButton::clicked, this, [this] { exportTree(trafficTree_, QStringLiteral("traffic")); });
    connect(bClearT, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Delete traffic totals"), tr("Delete the saved traffic totals of every program and day?")) == QMessageBox::Yes)
            runRoot({{"op", "clear_traffic"}}, false);
    });

    // ── Open ports ── what this machine offers to the network (listening sockets of the last snapshot)
    auto *pp = new QWidget;
    auto *vp = new QVBoxLayout(pp);
    vp->setContentsMargins(6, 6, 6, 6);
    auto *rp = new QHBoxLayout;
    portsInfo_ = new QLabel;
    portsInfo_->setTextFormat(Qt::PlainText);
    portsInfo_->setProperty("role", "muted");
    portsInfo_->setWordWrap(true);
    rp->addWidget(portsInfo_, 1);
    auto *bPortOpen = new QPushButton(tr("Open"));
    glyphs::button(bPortOpen, "ok");
    auto *bPortLan = new QPushButton(tr("LAN only"));
    glyphs::button(bPortLan, "link");
    auto *bPortClose = new QPushButton(tr("Close"));
    glyphs::button(bPortClose, "missing");
    bPortClose->setObjectName(QStringLiteral("btnDanger"));
    auto *bPortDefault = new QPushButton(tr("Use default"));
    glyphs::button(bPortDefault, "history");
    bPortOpen->setToolTip(tr("Firewall: allow incoming connections to the selected port from everywhere."));
    bPortLan->setToolTip(tr("Firewall: allow the selected port from local networks only. That includes everyone on the network you are connected to, on public Wi-Fi too."));
    bPortClose->setToolTip(tr("Firewall: block incoming connections to the selected port. The program keeps running."));
    bPortDefault->setToolTip(tr("Firewall: remove this port's own rules, so the default incoming policy decides."));
    for (QPushButton *b : {bPortOpen, bPortLan, bPortClose, bPortDefault}) rp->addWidget(b);
    auto *bExpP = button(QT_TR_NOOP("Export…"), rp);
    glyphs::button(bExpP, "export");
    vp->addLayout(rp);
    ports_ = makeTree({tr("Program"), tr("Proto"), tr("Port"), tr("Bound to"), tr("Bind scope"), tr("Usually"), tr("Saved firewall"), tr("PID"), tr("UID"), tr("Family")});
    ports_->setColumnWidth(0, 200);
    ports_->setColumnWidth(3, 170);
    ports_->setColumnWidth(4, 170);
    ports_->setSortingEnabled(true);
    vp->addWidget(ports_, 1);
    auto *portsNote = new QLabel(tr("Bind scope is not proof of reachability. Routing, firewall rules, network namespaces and IPv6-only socket options may change access. "
                                    "Port actions affect the protocol and port, not just the selected address or process. "
                                    "All users (root) on the Connections tab can identify more socket owners."));
    portsNote->setProperty("role", "muted");
    portsNote->setWordWrap(true);
    vp->addWidget(portsNote);
    if (theme::experimentalEnabled())
        pageparts::tablePage(vp, portsInfo_, {portsNote}, new pageparts::ActionBar(bPortClose, new pageparts::Keys(bPortLan, bPortOpen, bPortDefault), bExpP));
    portsTab_ = tabs_->addTab(pp, tr("Open Ports"));
    connect(bExpP, &QPushButton::clicked, this, [this] { exportTree(ports_, QStringLiteral("open-ports")); });
    connect(bPortOpen, &QPushButton::clicked, this, [this] { setPortState(QStringLiteral("open")); });
    connect(bPortLan, &QPushButton::clicked, this, [this] { setPortState(QStringLiteral("lan")); });
    connect(bPortClose, &QPushButton::clicked, this, [this] { setPortState(QStringLiteral("closed")); });
    connect(bPortDefault, &QPushButton::clicked, this, [this] { setPortState(QStringLiteral("default")); });

    // ── Firewall ── default policies and port rules (firewall.rs)
    firewall_ = new FirewallTab;
    firewallTab_ = tabs_->addTab(firewall_, tr("Firewall"));
    connect(firewall_, &FirewallTab::changeRequested, this, [this](QJsonObject req) {
        req.insert(QStringLiteral("op"), QStringLiteral("firewall"));
        runRoot(req);
    });
    connect(firewall_, &FirewallTab::inspectRequested, this, &NetPage::inspectFirewall);

    // ── Lookup ── whois, DNS, port check, ping, traceroute
    lookup_ = new LookupTab([this](const QJsonObject &req, std::function<void(const QJsonObject &)> done, int ms) { runUser(req, std::move(done), ms); });
    tabs_->addTab(lookup_, tr("Lookup"));
    if (theme::experimentalEnabled()) addWifiTab();
    glyphs::tabs(tabs_, {"link", "missing", "list", "checklist", "pulse", "plug", "shield", "lens", "wifi"});

    rememberColumns(conns_, QStringLiteral("connections"));
    rememberColumns(blocked_, QStringLiteral("blocked"));
    rememberColumns(connLog_, QStringLiteral("log"));
    rememberColumns(wifiNets_, QStringLiteral("wifi"));
    rememberColumns(trafficTree_, QStringLiteral("traffic"));
    rememberColumns(ports_, QStringLiteral("ports"));

    // ── wiring ──
    connect(guard_, &QCheckBox::toggled, this, [this](bool on) { runRoot({{"op", "set"}, {"guard", on}}); });
    connect(lan_, &QCheckBox::toggled, this, [this](bool on) { runRoot({{"op", "set"}, {"allow_lan", on}}); });
    connect(logConns_, &QCheckBox::toggled, this, [this](bool on) { runRoot({{"op", "set"}, {"log_conns", on}}); });
    connect(accounting_, &QCheckBox::toggled, this, [this](bool on) { runRoot({{"op", "set"}, {"traffic", on}}); });
    connect(logFilter_, &QLineEdit::textChanged, this, &NetPage::filterConnLog);
    auto logIp = [this] { auto *it = connLog_->currentItem(); return it ? it->data(0, IpRole).toString() : QString(); };
    auto detConn = [this](const QJsonObject &c) {
        connDetails(str(c, "remote"), c.value(QLatin1String("pid")).toInt(), str(c, "exe"), c.value(QLatin1String("uid")).toInteger(-1), str(c, "state"), c);
    };
    auto detLog = [this](QTreeWidgetItem *it) {
        if (it) connDetails(it->data(0, IpRole).toString(), it->data(0, PidRole).toInt(), it->data(0, ExeRole).toString(), it->data(0, UidRole).toLongLong(), QString());
    };
    connect(bDetC, &QPushButton::clicked, this, [this, detConn] { detConn(curConn()); });
    connect(bDetL, &QPushButton::clicked, this, [this, detLog] { detLog(connLog_->currentItem()); });
    connect(conns_, &QTreeWidget::itemDoubleClicked, this, [this, detConn] { detConn(curConn()); });
    connect(bInfoC, &QPushButton::clicked, this, [this] { ipInfo(str(curConn(), "remote")); });
    connect(bInfoL, &QPushButton::clicked, this, [this, logIp] { ipInfo(logIp()); });
    connect(connLog_, &QTreeWidget::itemDoubleClicked, this, [detLog](QTreeWidgetItem *it) { detLog(it); });
    connect(bBlL, &QPushButton::clicked, this, [this, logIp] { changeList("blacklist", "add", logIp()); });
    connect(bExpC, &QPushButton::clicked, this, [this] { exportTree(conns_, QStringLiteral("connections")); });
    connect(bExpB, &QPushButton::clicked, this, [this] { exportTree(blocked_, QStringLiteral("blocked")); });
    connect(bExpL, &QPushButton::clicked, this, [this] { exportTree(connLog_, QStringLiteral("connection-log")); });
    connect(bClearL, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Clear log", "Delete the connection log?") == QMessageBox::Yes) runRoot({{"op", "clear_conn_log"}}, false);
    });
    connect(filter_, &QLineEdit::textChanged, this, [this] { filterConns(); });
    connect(listening_, &QCheckBox::toggled, this, [this] { filterConns(); });
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        drawConns();  // what was received already, before the next answer
        showPorts();
        poll();
    });
    connect(bAll, &QPushButton::clicked, this, [this] {
        const auto generation = connViewGeneration_, request = ++connRootGeneration_;
        const auto started = wifiBootTick();
        privileged::run(helper(), QJsonObject{{"op", "list"}}, this, [this, generation, request, started](const privileged::Result &r) {
            if (generation != connViewGeneration_ || request != connRootGeneration_ || !isVisible()) return;
            if (!r.ok() || !r.json.value(QLatin1String("conns")).isArray()) { connSnapshotError_ = tr("Helper failed"); showConns(); QMessageBox::warning(this, "Network", r.message()); return; }
            viaRoot_ = true;  // kept until the page is hidden; the 3 s refresh would drop the names again
            connSnapshotTime_ = QDateTime::currentDateTime();
            connSnapshotTick_ = started;
            connSnapshotError_.clear();
            connData_ = r.json.value(QLatin1String("conns")).toArray();
            showConns();
        });
    });
    auto wlConn = [this](const QJsonObject &c) {
        if (!connSnapshotFresh()) { QMessageBox::warning(this, tr("Network"), tr("Connection snapshot expired. Refresh before changing rules.")); return; }
        int matches = 0;
        for (const auto &v : std::as_const(connData_)) if (connectionKey(v.toObject()) == connectionKey(c)) ++matches;
        if (matches != 1) return;
        if (!c.value(QLatin1String("wine")).toBool()) { QMessageBox::information(this, "Network", "Select a connection of a Wine / .exe program (shown in purple)."); return; }
        changeList("whitelist", "add", str(c, "exe"));
    };
    auto killConn = [this](const QJsonObject &c) {
        if (!connSnapshotFresh()) { QMessageBox::warning(this, tr("Network"), tr("Connection snapshot expired. Refresh before changing rules.")); return; }
        int matches = 0;
        for (const auto &v : std::as_const(connData_)) if (connectionKey(v.toObject()) == connectionKey(c)) ++matches;
        if (matches != 1) return;
        if (str(c, "remote").isEmpty()) return;
        runRoot({{"op", "kill"}, {"proto", c.value(QLatin1String("proto"))}, {"lport", c.value(QLatin1String("lport"))},
                 {"remote", c.value(QLatin1String("remote"))}, {"rport", c.value(QLatin1String("rport"))}}, false);
    };
    connect(bWlC, &QPushButton::clicked, this, [this, wlConn] { wlConn(curConn()); });
    connect(bBlC, &QPushButton::clicked, this, [this] { changeList("blacklist", "add", str(curConn(), "remote")); });
    connect(bKill, &QPushButton::clicked, this, [this, killConn] { killConn(curConn()); });

    // Right-click menus. Everything an action needs is copied when the menu opens: the lists refresh under it.
    auto menuFor = [this](QTreeWidget *t, std::function<void(QMenu &, QTreeWidgetItem *)> build) {
        connect(t, &QWidget::customContextMenuRequested, this, [t, build](const QPoint &pos) {
            QTreeWidgetItem *it = t->itemAt(pos);
            if (!it) return;
            QMenu m(t);
            build(m, it);
            if (!m.isEmpty()) m.exec(t->viewport()->mapToGlobal(pos));
        });
    };
    menuFor(conns_, [this, wlConn, killConn, detConn](QMenu &m, QTreeWidgetItem *it) {
        const int idx = it->data(0, IdxRole).toInt();
        if (idx < 0 || idx >= connData_.size()) return;
        const QJsonObject c = connData_.at(idx).toObject();
        if (it->data(0, KeyRole).toString() != connectionKey(c)) return;
        const bool wine = c.value(QLatin1String("wine")).toBool();
        if (!str(c, "remote").isEmpty()) {
            m.addAction(QStringLiteral("Details…"), this, [detConn, c] { detConn(c); });
            m.addAction(tr("Preview saved firewall rules…"), this, [this, c] { firewall_->previewConnection(c); });
            addIpActions(m, str(c, "remote"));
            m.addSeparator();
            m.addAction(QStringLiteral("Kill connection"), this, [killConn, c] { killConn(c); });
        }
        if (wine) m.addAction(QStringLiteral("Whitelist program"), this, [wlConn, c] { wlConn(c); });
        // A native program: keep it off the internet (its executable, as the kernel reports it).
        else if (str(c, "exe").startsWith(QLatin1Char('/')))
            m.addAction(tr("Block this program online"), this, [this, exe = str(c, "exe")] { changeList("block_apps", "add", exe); });
    });
    menuFor(blocked_, [this](QMenu &m, QTreeWidgetItem *it) {
        const QString exe = it->data(0, ExeRole).toString();
        addIpActions(m, it->data(0, IpRole).toString());
        m.addSeparator();
        bool listed = false;  // cut off by the program block list, not the Wine guard
        for (int i = 0; i < apps_->count(); ++i) {
            const QString e = apps_->item(i)->text();
            listed = listed || e == exe || (e.endsWith(QLatin1Char('/')) && exe.startsWith(e))
                     || (!e.contains(QLatin1Char('/')) && e.compare(exe.section(QLatin1Char('/'), -1), Qt::CaseInsensitive) == 0);
        }
        if (listed) {
            m.addAction(tr("Remove from blocked Linux programs"), this, [this, exe] {
                QJsonArray rm;
                for (int i = 0; i < apps_->count(); ++i) {
                    const QString e = apps_->item(i)->text();
                    if (e == exe || (e.endsWith(QLatin1Char('/')) && exe.startsWith(e))
                        || (!e.contains(QLatin1Char('/')) && e.compare(exe.section(QLatin1Char('/'), -1), Qt::CaseInsensitive) == 0)) rm.append(e);
                }
                runRoot({{"op", "block_apps"}, {"remove", rm}});
            });
            return;
        }
        m.addAction(QStringLiteral("Whitelist program"), this, [this, exe] { changeList("whitelist", "add", exe); });
        if (exe.startsWith(QLatin1Char('/')))
            m.addAction(QStringLiteral("Whitelist folder"), this, [this, exe] { changeList("whitelist", "add", exe.left(exe.lastIndexOf(QLatin1Char('/')) + 1)); });
    });
    menuFor(connLog_, [this](QMenu &m, QTreeWidgetItem *it) {
        const QString ip = it->data(0, IpRole).toString(), exe = it->data(0, ExeRole).toString();
        const int pid = it->data(0, PidRole).toInt();
        const qint64 uid = it->data(0, UidRole).toLongLong();
        m.addAction(QStringLiteral("Details…"), this, [=, this] { connDetails(ip, pid, exe, uid, QString()); });
        addIpActions(m, ip);
        const auto recorded = it->data(0, RecordedConnectionRole).toJsonObject();
        if (!recorded.isEmpty()) m.addAction(tr("Preview saved firewall rules…"), this, [this, recorded] { firewall_->previewConnection(recorded); });
    });
    menuFor(ports_, [this](QMenu &m, QTreeWidgetItem *it) {
        const QString key = it->data(0, KeyRole).toString();
        if (key.isEmpty()) return;
        m.addAction(tr("Open"), this, [this, key] { setPortState(QStringLiteral("open"), key); });
        m.addAction(tr("LAN only"), this, [this, key] { setPortState(QStringLiteral("lan"), key); });
        m.addAction(tr("Close"), this, [this, key] { setPortState(QStringLiteral("closed"), key); });
        m.addAction(tr("Use default"), this, [this, key] { setPortState(QStringLiteral("default"), key); });
    });
    connect(bl_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const QModelIndex it = bl_->indexAt(pos);
        if (!it.isValid()) return;
        QMenu m(bl_);
        const QString entry = it.data(BlacklistModel::EntryRole).toString();
        m.addAction(blModel_->hasChildren(it) ? QStringLiteral("Remove group") : bl_->selectionModel()->selectedRows().size() > 1 ? QStringLiteral("Remove selected") : QStringLiteral("Remove"),
                    this, [this] { removeBlacklisted(false); });
        if (!entry.isEmpty()) {
            if (!entry.contains(QLatin1Char('/'))) m.addAction(QStringLiteral("IP info"), this, [this, entry] { ipInfo(entry); });
            m.addAction(QStringLiteral("Copy"), this, [entry] { QGuiApplication::clipboard()->setText(entry); });
        }
        m.addSeparator();
        m.addAction(QStringLiteral("Remove all…"), this, [this] { removeBlacklisted(true); });
        m.exec(bl_->viewport()->mapToGlobal(pos));
    });
    auto blockedData = [this](int role) { auto *it = blocked_->currentItem(); return it ? it->data(0, role).toString() : QString(); };
    connect(bWlB, &QPushButton::clicked, this, [this, blockedData] { changeList("whitelist", "add", blockedData(ExeRole)); });
    connect(bWlDir, &QPushButton::clicked, this, [this, blockedData] {
        const QString exe = blockedData(ExeRole);
        if (exe.startsWith(QLatin1Char('/'))) changeList("whitelist", "add", exe.left(exe.lastIndexOf(QLatin1Char('/')) + 1));
    });
    connect(bBlB, &QPushButton::clicked, this, [this, blockedData] { changeList("blacklist", "add", blockedData(IpRole)); });
    connect(bClear, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Clear log", "Delete the log of blocked connections?") == QMessageBox::Yes) runRoot({{"op", "clear_log"}}, false);
    });
    auto addFrom = [this](const char *op, QLineEdit *e) { changeList(op, "add", e->text().trimmed()); e->clear(); };
    connect(bWlAdd, &QPushButton::clicked, this, [=, this] { addFrom("whitelist", wlEdit_); });
    connect(wlEdit_, &QLineEdit::returnPressed, this, [=, this] { addFrom("whitelist", wlEdit_); });
    connect(bBlAdd, &QPushButton::clicked, this, [=, this] { addFrom("blacklist", blEdit_); });
    connect(blEdit_, &QLineEdit::returnPressed, this, [=, this] { addFrom("blacklist", blEdit_); });
    connect(bWlBrowse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, "Windows program", QDir::homePath(), "Windows programs (*.exe *.EXE);;All files (*)");
        if (!f.isEmpty()) changeList("whitelist", "add", f);
    });
    connect(bAppAdd, &QPushButton::clicked, this, [=, this] { addFrom("block_apps", appEdit_); });
    connect(appEdit_, &QLineEdit::returnPressed, this, [=, this] { addFrom("block_apps", appEdit_); });
    connect(bAppBrowse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Program to keep offline"), QStringLiteral("/usr/bin"));
        if (!f.isEmpty()) changeList("block_apps", "add", QFileInfo(f).canonicalFilePath().isEmpty() ? f : QFileInfo(f).canonicalFilePath());
    });
    connect(bAppDel, &QPushButton::clicked, this, [this] {
        QJsonArray a;
        for (const QListWidgetItem *it : apps_->selectedItems()) a.append(it->text());
        if (!a.isEmpty()) runRoot({{"op", "block_apps"}, {"remove", a}});
    });
    connect(bWlDel, &QPushButton::clicked, this, [this] {
        QJsonArray a;
        for (const QListWidgetItem *it : wl_->selectedItems()) a.append(it->text());
        if (!a.isEmpty()) runRoot({{"op", "whitelist"}, {"remove", a}});
    });
    connect(bBlDel, &QPushButton::clicked, this, [this] { removeBlacklisted(false); });
    connect(bBlMany, &QPushButton::clicked, this, &NetPage::bulkBlacklist);
    connect(bSubs, &QPushButton::clicked, this, &NetPage::subscriptions);

    timer_ = new QTimer(this);
    timer_->setInterval(POLL_MS);
    connect(timer_, &QTimer::timeout, this, [this] {
        if (pause_->skip()) return;
        if (tabs_->currentIndex() == LOG_TAB) readConnLog();
        else if (tabs_->currentIndex() == trafficTab_) fillTraffic();
        else if (!viaRoot_) refreshConns();
    });
    wifiTimer_ = new QTimer(this);
    wifiTimer_->setInterval(POLL_MS);
    connect(wifiTimer_, &QTimer::timeout, this, [this] { if (!pause_->skip()) refreshWifi(); });
    pause_ = new onscreen::PollPause(this, [this] { timer_->stop(); wifiTimer_->stop(); }, [this] { if (isVisible()) poll(); });

    // Block log: read and watched by the Health tab's BlockLog (tray alerts work before this page exists).
    connect(blockLog_, &BlockLog::reset, this, &NetPage::resetBlocked);
    connect(blockLog_, &BlockLog::updated, this, &NetPage::showBlocked);
    showBlocked(blockLog_->keysOldestFirst());

    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this](bool) { applyLock(); });
    stack_->setCurrentIndex(unlock::Manager::instance().unlocked() ? 1 : 0);
}

void NetPage::applyLock() {
    const bool open = unlock::Manager::instance().unlocked();
    stack_->setCurrentIndex(open ? 1 : 0);
    if (!isVisible()) return;
    if (open) {
        QShowEvent e;
        showEvent(&e);
    } else {
        QHideEvent e;
        hideEvent(&e);
    }
}

void NetPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (!unlock::Manager::instance().unlocked()) return;
    runUser({{"op", "status"}}, [this](const QJsonObject &s) { applyStatus(s); });
    blockLog_->watch();
    blockLog_->read(false);
    refreshWifi();  // also decides whether the Wi-Fi tab exists on this machine
    poll();
}

void NetPage::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    timer_->stop();
    wifiTimer_->stop();
    viaRoot_ = false;
    ++connViewGeneration_;
    connSnapshotTick_.reset();
}

/// The connection list and the connection log refresh only while they are what the user is looking at.
void NetPage::poll() {
    if (!unlock::Manager::instance().unlocked()) { timer_->stop(); wifiTimer_->stop(); return; }
    if (isVisible() && tabs_->currentIndex() == wifiTab_) {
        refreshWifi();
        wifiTimer_->start();
    } else {
        wifiTimer_->stop();
    }
    if (isVisible() && (tabs_->currentIndex() == 0 || tabs_->currentIndex() == portsTab_ || tabs_->currentIndex() == firewallTab_)) {
        if (!viaRoot_) refreshConns();
        else if (!connSnapshotFresh() && !connInfo_->property("snapshotExpired").toBool()) {
            filterConns();  // the root snapshot is not refreshed: only its status line says it expired
        }
        timer_->start();
    } else if (isVisible() && tabs_->currentIndex() == LOG_TAB) {
        readConnLog();
        timer_->start();
    } else if (isVisible() && tabs_->currentIndex() == trafficTab_) {
        fillTraffic();
        timer_->start();
    } else {
        timer_->stop();
    }
}

NetPage::~NetPage() {
    // runUser's helpers are children; ~QWidget would destroy them after this destructor,
    // and ~QProcess emits finished(), whose callbacks touch members that are gone by then.
    for (QProcess *p : findChildren<QProcess *>(Qt::FindDirectChildrenOnly)) {
        disconnect(p, nullptr, this, nullptr);
        delete p;
    }
}

void NetPage::runUser(const QJsonObject &req, std::function<void(const QJsonObject &)> cb, int timeoutMs) {
    if (!QFileInfo(helper()).isExecutable()) { status_->setText(QStringLiteral("netguard-helper is not installed.")); cb({}); return; }
    auto *p = new QProcess(this);
    consolelog::watch(p, QJsonDocument(req).toJson(QJsonDocument::Compact));
    QPointer<QProcess> guard(p);
    connect(p, &QProcess::finished, this, [p, cb](int code, QProcess::ExitStatus exit) {
        const QByteArray out = p->readAllStandardOutput().trimmed();
        p->deleteLater();
        cb(exit == QProcess::NormalExit && code == 0 ? QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object() : QJsonObject{});
    });
    connect(p, &QProcess::errorOccurred, this, [p, cb](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        cb({});
    });
    QTimer::singleShot(timeoutMs, p, [guard] { if (guard && guard->state() != QProcess::NotRunning) guard->kill(); });
    p->start(helper(), {});
    p->write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    p->closeWriteChannel();
}

void NetPage::runRoot(const QJsonObject &req, bool isStatus) {
    privileged::run(helper(), req, this, [this, isStatus](const privileged::Result &r) {
        if (!r.ok()) {
            QMessageBox::warning(this, "Network", r.message());
            const QSignalBlocker b1(guard_), b2(lan_), b3(logConns_), b4(accounting_);  // put the check boxes back
            accounting_->setChecked(state_.value(QLatin1String("traffic")).toBool());
            guard_->setChecked(state_.value(QLatin1String("guard")).toBool());
            logConns_->setChecked(state_.value(QLatin1String("log_conns")).toBool());
            lan_->setChecked(state_.value(QLatin1String("allow_lan")).toBool(true));
            firewall_->restore();
            return;
        }
        if (isStatus) applyStatus(r.json);
        else blockLog_->read(false);
        viaRoot_ = false;
        if (isVisible() && tabs_->currentIndex() == LOG_TAB) readConnLog();
        else if (isVisible()) refreshConns();
    });
}

void NetPage::changeList(const char *op, const char *verb, const QString &entry) {
    if (entry.isEmpty()) return;
    runRoot({{"op", op}, {verb, QJsonArray{entry}}});
}

void NetPage::applyStatus(const QJsonObject &s) {
    if (!s.value(QLatin1String("ok")).toBool()) {
        if (!s.isEmpty()) status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), str(s, "error").toHtmlEscaped()));
        return;
    }
    // Rule changes answer without the kernel checks: keep the ones from the last full status.
    for (const char *k : {"missing", "nft"})
        if (!s.contains(QLatin1String(k)) && state_.contains(QLatin1String(k))) {
            QJsonObject m = s;
            m.insert(QLatin1String(k), state_.value(QLatin1String(k)));
            return applyStatus(m);
        }
    const bool blacklistChanged = s.value(QLatin1String("blacklist")) != state_.value(QLatin1String("blacklist"))
                                  || s.value(QLatin1String("labels")) != state_.value(QLatin1String("labels"));
    state_ = s;
    firewall_->applyStatus(s);
    const bool running = s.value(QLatin1String("running")).toBool(), guard = s.value(QLatin1String("guard")).toBool();
    const bool logging = s.value(QLatin1String("log_conns")).toBool(), traffic = s.value(QLatin1String("traffic")).toBool();
    { const QSignalBlocker b1(guard_), b2(lan_), b3(logConns_), b4(accounting_);
      accounting_->setChecked(traffic);
      guard_->setChecked(guard);
      logConns_->setChecked(logging);
      lan_->setChecked(s.value(QLatin1String("allow_lan")).toBool(true));
      lan_->setEnabled(guard || !s.value(QLatin1String("block_apps")).toArray().isEmpty()); }
    wl_->clear();
    for (const QJsonValue &x : s.value(QLatin1String("whitelist")).toArray()) wl_->addItem(x.toString());
    apps_->clear();
    for (const QJsonValue &x : s.value(QLatin1String("block_apps")).toArray()) apps_->addItem(x.toString());
    // Blacklist: entries banned together (same label) sit under one group row; the rest are single rows.
    // Rebuilt only when the list or its labels changed; the open groups and the selection carry over.
    if (blacklistChanged) {
        QSet<QString> open, pickedGroups, pickedEntries;
        for (int i = 0; i < blModel_->rowCount(); ++i) {
            const QModelIndex g = blModel_->index(i, 0);
            if (blModel_->hasChildren(g) && bl_->isExpanded(g)) open.insert(g.data(BlacklistModel::GroupRole).toString());
        }
        for (const QModelIndex &i : bl_->selectionModel()->selectedRows()) {
            if (blModel_->hasChildren(i)) pickedGroups.insert(i.data(BlacklistModel::GroupRole).toString());
            else pickedEntries.insert(i.data(BlacklistModel::EntryRole).toString());
        }
        blacklist_.clear();
        for (const QJsonValue &x : s.value(QLatin1String("blacklist")).toArray()) blacklist_ << x.toString();
        blModel_->reset(blacklist_, s.value(QLatin1String("labels")).toObject());
        for (const QModelIndex &g : blModel_->groupsNamed(open)) bl_->setExpanded(g, true);
        bl_->selectionModel()->select(blModel_->rowsMatching(pickedGroups, pickedEntries), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        blacklistIndex_ = QSet<QString>(blacklist_.cbegin(), blacklist_.cend());
    }

    QStringList lines;
    if (running) {
        lines << QStringLiteral("<span style='color:%1'>●</span> Daemon running — blacklist enforced (%2), Wine guard <b>%3</b> (%4 whitelisted), connection log <b>%5</b>")
                     .arg(QLatin1String(theme::OK)).arg(blacklist_.size()).arg(QLatin1String(guard ? "on" : "off")).arg(wl_->count())
                     .arg(QLatin1String(logging ? "on" : "off"));
        if (apps_->count()) lines.last() += tr(", %n Linux program(s) blocked", nullptr, apps_->count());
    } else {
        const bool systemd = QFileInfo::exists(QStringLiteral("/run/systemd/system"));
        lines << QStringLiteral("<span style='color:%1'>○ Daemon not running — rules are saved, nothing is enforced.</span> Start it: <code>%2</code>")
                     .arg(QLatin1String(theme::WARN), systemd ? QStringLiteral("systemctl enable --now centurion-netguard")
                                                              : QStringLiteral("rc-service centurion-netguard start &amp;&amp; rc-update add centurion-netguard default"));
    }
    // What the daemon reports as loaded differs from what is saved: it failed to load the rules, or it is a build
    // from before this setting existed (installed files are new, the running process is not).
    const QJsonObject applied = s.value(QLatin1String("applied")).toObject();
    const QString reloadState = str(s, "reload_state");
    QJsonObject firewall = s.value(QLatin1String("firewall")).toObject();
    firewall.remove(QStringLiteral("shadowed"));   // a remark of the status answer, not part of the rules
    const bool firewallDiffers = applied.contains(QLatin1String("firewall")) ? applied.value(QLatin1String("firewall")).toObject() != firewall
                                                                             : firewall.value(QLatin1String("enabled")).toBool();
    const bool legacyDiffers = applied.value(QLatin1String("guard")).toBool() != guard
        || applied.value(QLatin1String("log_conns")).toBool() != logging
        || applied.value(QLatin1String("traffic")).toBool() != traffic || firewallDiffers;
    if (running && (reloadState == QLatin1String("error") || (reloadState.isEmpty() && !str(applied, "error").isEmpty())))
        lines << QStringLiteral("<span style='color:%1'>The daemon could not load the rules: %2</span>").arg(QLatin1String(theme::DANGER), str(applied, "error").toHtmlEscaped());
    else if (running && (reloadState == QLatin1String("pending") || (reloadState.isEmpty() && legacyDiffers)))
        lines << QStringLiteral("<span style='color:%1'>The running daemon has not applied these settings — restart it: <code>%2</code></span>")
                     .arg(QLatin1String(theme::WARN), QFileInfo::exists(QStringLiteral("/run/systemd/system")) ? QStringLiteral("systemctl restart centurion-netguard")
                                                                                                             : QStringLiteral("rc-service centurion-netguard restart"));
    QStringList missing;
    for (const QJsonValue &x : s.value(QLatin1String("missing")).toArray()) missing << QStringLiteral("CONFIG_") + x.toString();
    if (!missing.isEmpty())
        lines << QStringLiteral("<span style='color:%1'>Kernel lacks: %2</span>").arg(QLatin1String(theme::DANGER), missing.join(QStringLiteral(", ")));
    if (s.contains(QLatin1String("nft")) && !s.value(QLatin1String("nft")).toBool())
        lines << QStringLiteral("<span style='color:%1'>nft not found — %2</span>").arg(QLatin1String(theme::DANGER), systools::installCommand(QStringLiteral("nft")).toHtmlEscaped());
    if (running && !str(applied, "accounting_error").isEmpty())
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), str(applied, "accounting_error").toHtmlEscaped());
    if (s.contains(QLatin1String("config_error")))
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), str(s, "config_error").toHtmlEscaped());
    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();
    for (const BlocklistSub &sub : loadBlocklistSubs(blocklistSettingsPath()))
        if (blocklistDue(sub, nowSecs))
            lines << QStringLiteral("<span style='color:%1'>●</span> %2").arg(QLatin1String(theme::WARN),
                         tr("Blocklist “%1” is due for an update — Rules → Subscriptions…").arg(sub.name.toHtmlEscaped()));
    status_->setText(lines.join(QStringLiteral("<br>")));
    showConns();  // blacklist colouring
    filterConnLog();  // "logging on/off" in the Log tab
}

/// Rereads the ledger when the file changed since the last read; true when it was read.
bool NetPage::loadTraffic() {
    const QFileInfo fi(trafficFilePath());
    const QDateTime mtime = fi.lastModified();
    if (mtime == trafficSeen_) return false;
    trafficSeen_ = mtime;
    trafficDays_.clear();
    QFile f(trafficFilePath());
    trafficReadable_ = fi.exists() && f.open(QIODevice::ReadOnly);
    trafficValid_ = false;
    if (trafficReadable_) {
        auto result = decodeTraffic(f.read(TrafficMaxBytes + 1));
        trafficValid_ = result.valid;
        trafficDays_ = std::move(result.days);
    }
    return true;
}

/// The newest TRAFFIC_DAYS_SHOWN days, programs of each day by bytes moved.
void NetPage::fillTraffic() {
    if (!loadTraffic() && trafficTree_->topLevelItemCount()) return;
    trafficTree_->clear();
    const QStringList days = trafficDays_.keys();  // ascending; the newest are at the end
    if (trafficMode_ && trafficMode_->currentIndex() == 1) {
        QMap<QString, TrafficTotal> sum;
        QString first;
        for (int i = days.size() - 1, shown = 0; i >= 0 && shown < TRAFFIC_DAYS_SHOWN; --i, ++shown) {
            first = days.at(i);
            const QMap<QString, TrafficTotal> &of = trafficDays_.value(days.at(i));
            for (auto p = of.cbegin(); p != of.cend(); ++p) {
                TrafficTotal &t = sum[p.key()];
                t.tx = addTrafficCounter(t.tx, p.value().tx);
                t.rx = addTrafficCounter(t.rx, p.value().rx);
                t.conns = addTrafficCounter(t.conns, p.value().conns);
            }
        }
        for (auto p = sum.cbegin(); p != sum.cend(); ++p) {
            auto *it = new SortItem({first.isEmpty() ? QString() : tr("since %1").arg(first), p.key(), humanBytes(p.value().tx),
                                     humanBytes(p.value().rx), QString::number(p.value().conns)});
            it->setData(2, SortRole, p.value().tx);
            it->setData(3, SortRole, p.value().rx);
            it->setData(4, SortRole, p.value().conns);
            trafficTree_->addTopLevelItem(it);
        }
        trafficTree_->setSortingEnabled(true);
        trafficTree_->sortByColumn(3, Qt::DescendingOrder);
    } else {
        trafficTree_->setSortingEnabled(false);   // per day: newest day first, in the order written below
        for (int i = days.size() - 1, shown = 0; i >= 0 && shown < TRAFFIC_DAYS_SHOWN; --i, ++shown) {
            const QString &day = days.at(i);
            QList<QPair<QString, TrafficTotal>> progs;
            const QMap<QString, TrafficTotal> &of = trafficDays_.value(day);
            for (auto p = of.cbegin(); p != of.cend(); ++p) progs << qMakePair(p.key(), p.value());
            std::sort(progs.begin(), progs.end(), [](const auto &a, const auto &b) { return addTrafficCounter(a.second.tx, a.second.rx) > addTrafficCounter(b.second.tx, b.second.rx); });
            for (const auto &pr : progs) {
                const TrafficTotal &t = pr.second;
                auto *it = new SortItem({day, pr.first, humanBytes(t.tx), humanBytes(t.rx), QString::number(t.conns)});
                it->setData(2, SortRole, t.tx);
                it->setData(3, SortRole, t.rx);
                it->setData(4, SortRole, t.conns);
                trafficTree_->addTopLevelItem(it);
            }
        }
    }
    if (!trafficReadable_ && !trafficSeen_.isNull())
        trafficInfo_->setText(tr("Cannot read %1: this account needs membership in the wheel group.").arg(trafficFilePath()));
    else if (trafficReadable_ && !trafficValid_)
        trafficInfo_->setText(tr("Traffic ledger is invalid, unsupported or too large; no counters are available."));
    else if (trafficDays_.isEmpty())
        trafficInfo_->setText(tr("No traffic recorded yet. Switch on Traffic accounting above; a program's bytes appear when its connection closes."));
    else
        trafficInfo_->setText(tr("Bytes per program per day, newest first; the last %1 days are shown. A connection is counted when it closes.").arg(TRAFFIC_DAYS_SHOWN));
}

void NetPage::refreshConns() {
    if (busy_) return;
    busy_ = true;
    const auto generation = connViewGeneration_;
    const auto started = wifiBootTick();
    runUser({{"op", "list"}}, [this, generation, started](const QJsonObject &r) {
        busy_ = false;
        if (generation != connViewGeneration_ || !isVisible() || viaRoot_) return;   // a root snapshot arrived meanwhile: it names more
        if (!r.value(QLatin1String("ok")).toBool() || !r.value(QLatin1String("conns")).isArray()) {
            connSnapshotError_ = r.isEmpty() ? tr("Helper failed") : str(r, "error");
            if (connSnapshotError_.isEmpty()) connSnapshotError_ = tr("Helper failed");
            showConns();
            return;
        }
        connSnapshotTime_ = QDateTime::currentDateTime();
        connSnapshotTick_ = started;
        connSnapshotError_.clear();
        connData_ = r.value(QLatin1String("conns")).toArray();
        showConns();
    });
}

bool NetPage::connSnapshotFresh() const {
    const auto now = wifiBootTick();
    return connSnapshotError_.isEmpty() && connSnapshotTick_ && now && processidentity::fresh(*connSnapshotTick_, *now, 15000);
}

QJsonObject NetPage::curConn() const {
    const QTreeWidgetItem *it = conns_->currentItem();
    if (!it || !it->isSelected() || it->isHidden()) return {};
    const int idx = it->data(0, IdxRole).toInt();
    if (idx < 0 || idx >= connData_.size()) return {};
    const QJsonObject c = connData_.at(idx).toObject();
    return it->data(0, KeyRole).toString() == connectionKey(c) ? c : QJsonObject();
}

void NetPage::showConns() {
    ++connVersion_;
    drawConns();
    showPorts();
}

/// Rebuilds the connection rows from connData_ (every connection, listening sockets too); the filter and
/// the "listening" switch only hide rows (filterConns).
void NetPage::drawConns() {
    if (!isVisible() || tabs_->currentIndex() != 0 || connsDrawn_ == connVersion_) return;
    connsDrawn_ = connVersion_;
    loadTraffic();
    const QString keep = conns_->currentItem() && conns_->currentItem()->isSelected() ? conns_->currentItem()->data(0, KeyRole).toString() : QString();
    const int scroll = conns_->verticalScrollBar()->value();
    const int sortColumn = conns_->header()->sortIndicatorSection();
    const Qt::SortOrder sortOrder = conns_->header()->sortIndicatorOrder();
    conns_->setUpdatesEnabled(false);
    conns_->setSortingEnabled(false);
    conns_->clear();
    const auto day = trafficDays_.constFind(QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")));
    const bool haveDay = trafficValid_ && day != trafficDays_.cend();
    QList<QTreeWidgetItem *> rows;
    rows.reserve(connData_.size());
    for (int i = 0; i < connData_.size(); ++i) {
        const QJsonObject c = connData_.at(i).toObject();
        const QString remote = str(c, "remote"), exe = str(c, "exe"), state = str(c, "state");
        const int pid = c.value(QLatin1String("pid")).toInt();
        QString name = str(c, "name");
        if (name.isEmpty()) name = state == QLatin1String("TIME-WAIT") ? QStringLiteral("—")
                                 : QLatin1Char('(') + userName(uint(c.value(QLatin1String("uid")).toInteger())) + QLatin1Char(')');
        const QString local = endpoint(str(c, "local"), c.value(QLatin1String("lport")).toInt());
        const QString peer = remote.isEmpty() ? QStringLiteral("*") : endpoint(remote, c.value(QLatin1String("rport")).toInt());
        const bool hasToday = haveDay && !exe.isEmpty() && day->contains(exe);
        const qint64 today = hasToday ? trafficBytes(trafficDays_, day.key(), exe) : 0;
        auto *it = new SortItem({name, pid ? QString::number(pid) : QString(), str(c, "proto").toUpper(), local, peer, state,
                                 hasToday ? humanBytes(today) : QStringLiteral("—")});
        if (hasToday) it->setData(6, SortRole, today);
        it->setData(0, IdxRole, i);
        it->setData(0, KeyRole, connectionKey(c));
        it->setData(0, ExeRole, exe);
        it->setData(0, IpRole, remote);
        it->setToolTip(0, exe + QStringLiteral("\n") + (str(c,"process_start_ticks").isEmpty() ? tr("Process lifetime unknown") : tr("Recorded process start ticks: %1").arg(str(c,"process_start_ticks"))));
        it->setToolTip(1, str(c,"socket_cookie").isEmpty() ? tr("Socket cookie unavailable") : tr("Recorded socket cookie: %1").arg(str(c,"socket_cookie")));
        const bool isWine = c.value(QLatin1String("wine")).toBool();
        const bool bl = c.value(QLatin1String("bl")).toBool() || blacklistIndex_.contains(remote);
        if (bl || isWine) {
            const QColor col(QLatin1String(bl ? theme::DANGER : theme::PURPLE));
            for (int k = 0; k < 7; ++k) it->setForeground(k, col);
        }
        rows.append(it);
    }
    conns_->addTopLevelItems(rows);
    conns_->setSortingEnabled(true);
    if (sortColumn >= 0) conns_->sortByColumn(sortColumn, sortOrder);
    // The programs holding the most remote connections: who is talking right now, at a glance.
    QHash<QString, int> perProgram;
    for (const QJsonValue &v : std::as_const(connData_)) {
        const QJsonObject c = v.toObject();
        if (!str(c, "remote").isEmpty() && !str(c, "exe").isEmpty()) ++perProgram[str(c, "exe")];
    }
    QList<QPair<int, QString>> top;
    for (auto i = perProgram.cbegin(); i != perProgram.cend(); ++i) top << qMakePair(i.value(), i.key());
    const auto n = std::min<qsizetype>(3, top.size());
    std::partial_sort(top.begin(), top.begin() + n, top.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QStringList busiest;
    for (int i = 0; i < n; ++i) busiest << QStringLiteral("%1 %2").arg(top.at(i).second).arg(top.at(i).first);
    connBusiest_ = busiest.join(QStringLiteral(", "));
    filterConns(true, keep);
    conns_->verticalScrollBar()->setValue(scroll);
    conns_->setUpdatesEnabled(true);
}

/// Applies the filter text and the "listening" switch to the rows as they are, and the status line.
/// `rebuilt`: the rows were just made again and `keep` is the key of the row that was selected.
void NetPage::filterConns(bool rebuilt, const QString &keep) {
    const QString needle = filter_->text().trimmed();
    const bool listening = listening_->isChecked();
    QTreeWidgetItem *current = conns_->currentItem() && conns_->currentItem()->isSelected() ? conns_->currentItem() : nullptr;
    const QString selected = rebuilt ? keep : current ? current->data(0, KeyRole).toString() : QString();
    QTreeWidgetItem *sel = nullptr;
    int selectionMatches = 0;
    int shown = 0, wine = 0;
    for (int i = 0; i < conns_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *it = conns_->topLevelItem(i);
        const QString remote = it->data(0, IpRole).toString();
        const bool hit = (!remote.isEmpty() || listening)
            && (needle.isEmpty() || it->text(0).contains(needle, Qt::CaseInsensitive)
                || it->data(0, ExeRole).toString().contains(needle, Qt::CaseInsensitive) || remote.contains(needle));
        it->setHidden(!hit);
        if (!hit) continue;
        ++shown;
        const int idx = it->data(0, IdxRole).toInt();
        wine += idx >= 0 && idx < connData_.size() && connData_.at(idx).toObject().value(QLatin1String("wine")).toBool();
        if (!selected.isEmpty() && it->data(0, KeyRole).toString() == selected) { sel = it; ++selectionMatches; }
    }
    if (sel && selectionMatches == 1) {
        if (sel != current) conns_->setCurrentItem(sel);
    } else if (rebuilt || current) {
        conns_->setCurrentItem(nullptr);
        conns_->clearSelection();
    }
    connInfo_->setText(QStringLiteral("%1 shown · %2 Wine%3").arg(shown).arg(wine)
                           .arg(viaRoot_ ? QStringLiteral(" · root snapshot (not refreshing)") : QString())
                       + (connBusiest_.isEmpty() ? QString() : tr(" · most connections by program path: %1").arg(connBusiest_)));
    const QString snapshot = connSnapshotTime_.isValid()
        ? tr("Snapshot: %1").arg(connSnapshotTime_.toString(Qt::ISODate)) : tr("No connection snapshot yet");
    connInfo_->setText(connInfo_->text() + QStringLiteral(" · ") + snapshot
        + (connSnapshotError_.isEmpty() ? QString() : tr(" · Refresh failed; previous data: %1").arg(connSnapshotError_)));
    const bool expired = !connSnapshotFresh();
    connInfo_->setProperty("snapshotExpired", expired);
    if (expired) connInfo_->setText(connInfo_->text() + tr(" · Snapshot expired or age unknown"));
}

void NetPage::resetBlocked() {
    blocked_->clear();
    rows_.clear();
    tabs_->setTabText(1, tr("Blocked"));
}

/// Moves the block log rows that were seen again to the top and adds the new ones (keys oldest first).
void NetPage::showBlocked(const QStringList &keys) {
    const QHash<QString, BlockLog::Row> &log = blockLog_->rows();
    for (const QString &key : keys) {
        const auto v = log.constFind(key);
        if (v == log.cend()) continue;
        QTreeWidgetItem *it = rows_.value(key);
        if (!it) {
            it = new QTreeWidgetItem({v->when, baseName(v->exe), v->dest, v->host, QString::number(v->hits)});
            it->setData(0, KeyRole, key);
            it->setData(0, ExeRole, v->exe);
            it->setData(0, IpRole, v->dst);
            it->setToolTip(1, v->exe);
            rows_.insert(key, it);
        } else {
            blocked_->takeTopLevelItem(blocked_->indexOfTopLevelItem(it));
            it->setText(0, v->when);
            it->setText(4, QString::number(v->hits));
        }
        blocked_->insertTopLevelItem(0, it);  // newest first
    }
    while (blocked_->topLevelItemCount() > BlockLog::MAX_ROWS) {
        QTreeWidgetItem *old = blocked_->takeTopLevelItem(blocked_->topLevelItemCount() - 1);
        rows_.remove(old->data(0, KeyRole).toString());
        delete old;
    }
    tabs_->setTabText(1, rows_.isEmpty() ? tr("Blocked") : tr("Blocked (%1)").arg(rows_.size()));
}

// The newest MAX_LOG_ROWS records with a remote address among the whole lines of f from `from` on,
// oldest first; `end` becomes the end of the last whole line. Read backwards in blocks, so a large
// backlog costs about the records kept, not its size. netguard writes lines of a few hundred bytes
// (a path and a host name, JSON-escaped, are well under 32 KiB): a line over 64 KiB is skipped unparsed.
static std::deque<QJsonObject> newestConnRecords(QFile &f, qint64 from, qint64 &end) {
    static constexpr qsizetype BLOCK = 64 << 10, MAX_LINE = 64 << 10;
    std::deque<QJsonObject> out;
    const auto take = [&](const QByteArray &line) {
        if (line.size() > MAX_LINE) return;
        QJsonObject record = QJsonDocument::fromJson(line).object();
        if (!str(record, "remote").isEmpty()) out.push_front(std::move(record));
    };
    qint64 pos = f.size(), stop = from;
    if (pos < from) { end = 0; return {}; }
    // Include one byte before the initial window so a record starting exactly
    // on the boundary survives. Never commit the cursor past an incomplete line.
    const bool clipped = from == 0 && pos > LOG_TAIL;
    if (clipped) from = pos - LOG_TAIL - 1;
    QByteArray carry;     // the end of a line that starts in an earlier block
    bool whole = false;   // a line end was found: what follows the last one is half-written
    bool skip = false;    // carry outgrew MAX_LINE
    while (pos > from && out.size() < size_t(MAX_LOG_ROWS)) {
        const qint64 n = qMin<qint64>(BLOCK, pos - from);
        pos -= n;
        const QByteArray block = f.seek(pos) ? f.read(n) : QByteArray();
        if (block.size() != n) return {};  // changed under us: the next read starts over or retries
        qsizetype right = block.size();
        for (qsizetype nl = block.lastIndexOf('\n'); nl >= 0 && out.size() < size_t(MAX_LOG_ROWS);
             nl = nl > 0 ? block.lastIndexOf('\n', nl - 1) : -1) {
            if (!whole) stop = pos + nl + 1;
            else if (!skip) take(block.mid(nl + 1, right - nl - 1) + carry);
            whole = true;
            carry.clear();
            skip = false;
            right = nl;
        }
        if (whole && !skip) {
            carry.prepend(block.left(right));
            if (carry.size() > MAX_LINE) { carry.clear(); skip = true; }
        }
    }
    if (!clipped && pos == from && whole && !skip && out.size() < size_t(MAX_LOG_ROWS)) take(carry);  // the line at `from`
    end = stop;
    return out;
}

/// Appends the lines the daemon wrote since the last look (newest on top).
void NetPage::readConnLog() {
    QFile f{QLatin1String(CONN_LOG)};
    struct stat st{};
    const bool opened = f.open(QIODevice::ReadOnly) && fstat(f.handle(), &st) == 0;
    const std::pair<quint64, quint64> id{st.st_dev, st.st_ino};
    if (!opened || f.size() < connPos_ || id != connLogFile_) {  // cleared, rotated or replaced: start over
        connLog_->clear();
        ++connLogRevision_;
        connPos_ = 0;
        connLogFile_ = id;
        if (!opened) { filterConnLog(); return; }
    }
    if (f.size() == connPos_) { filterConnLog(); return; }
    // Keep the newest records of a backlog before allocating any tree items.
    // A poll after a busy session can otherwise build thousands of discarded rows.
    const auto recent = newestConnRecords(f, connPos_, connPos_);
    connSequence_ += recent.size();
    quint64 sequence = connSequence_;
    QList<QTreeWidgetItem *> fresh;
    fresh.reserve(recent.size());
    for (auto record = recent.crbegin(); record != recent.crend(); ++record) {
        const auto &o = *record;
        const QString remote = str(o, "remote"), exe = str(o, "exe");
        const bool in = str(o, "dir") == QLatin1String("in"), blocked = o.value(QLatin1String("blocked")).toBool();
        const bool closed = in && !o.value(QLatin1String("open")).toBool(true);
        const int pid = o.value(QLatin1String("pid")).toInt();
        QString name = baseName(exe);
        if (name.isEmpty()) name = o.value(QLatin1String("uid")).isDouble() ? QLatin1Char('(') + userName(uint(o.value(QLatin1String("uid")).toInteger())) + QLatin1Char(')')
                                                                             : QStringLiteral("—");
        QString note = str(o, "host");
        if (blocked && str(o, "by") == QLatin1String("firewall")) note = tr("blocked by the firewall");
        else if (blocked) note = QStringLiteral("blocked by the Wine guard");
        else if (o.value(QLatin1String("existing")).toBool()) note = QStringLiteral("already open when logging started");
        else if (closed) note = QStringLiteral("no listener on this port");
        else if (!note.isEmpty()) note = QStringLiteral("DNS query: ") + note;
        auto *it = new SortItem({QDateTime::fromSecsSinceEpoch(o.value(QLatin1String("ts")).toInteger()).toString(QStringLiteral("MM-dd HH:mm:ss")),
                                        in ? QStringLiteral("← in") : QStringLiteral("→ out"), name, str(o, "proto").toUpper(), remote,
                                        QString::number(o.value(QLatin1String(in ? "lport" : "rport")).toInt()), note});
        it->setData(0, IpRole, remote);
        it->setData(0, RecordedConnectionRole, QJsonObject{{"dir", o.value("dir")}, {"proto", o.value("proto")}, {"remote", o.value("remote")}, {"lport", o.value("lport")}, {"rport", o.value("rport")}});
        it->setData(0, PidRole, pid);
        it->setData(0, ExeRole, exe);
        it->setData(0, UidRole, o.value(QLatin1String("uid")).toInteger(-1));
        it->setData(0, SortRole, o.value(QLatin1String("ts")).toInteger());
        it->setData(0, ArrivalRole, sequence--);
        it->setToolTip(2, pid ? tr("%1 (pid %2)").arg(exe).arg(pid) : exe);
        it->setToolTip(5, in ? tr("local port; the peer used port %1").arg(o.value(QLatin1String("rport")).toInt())
                             : QStringLiteral("remote port; local port %1").arg(o.value(QLatin1String("lport")).toInt()));
        if (blocked || in) {
            const QColor col(QLatin1String(blocked ? theme::DANGER : closed ? theme::WARN : theme::OK));
            for (int k = 0; k < 7; ++k) it->setForeground(k, col);
        }
        fresh.append(it);
    }
    if (!fresh.isEmpty()) {
        QHeaderView *h = connLog_->header();
        const int sc = h->sortIndicatorSection();
        const Qt::SortOrder so = h->sortIndicatorOrder();
        connLog_->setUpdatesEnabled(false);
        connLog_->setSortingEnabled(false);
        connLog_->insertTopLevelItems(0, fresh);
        ++connLogRevision_;
        if (connLog_->topLevelItemCount() > MAX_LOG_ROWS) {  // drop the oldest, whatever the current order is
            connLog_->sortItems(0, Qt::DescendingOrder);
            while (connLog_->topLevelItemCount() > MAX_LOG_ROWS) delete connLog_->takeTopLevelItem(connLog_->topLevelItemCount() - 1);
            h->setSortIndicator(sc, so);
        }
        connLog_->setSortingEnabled(true);  // re-sorts by the clicked column
        connLog_->setUpdatesEnabled(true);
    }
    filterConnLog();
}

void NetPage::filterConnLog() {
    const QString needle = logFilter_->text().trimmed();
    if (connLogFilteredRevision_ != connLogRevision_ || connLogFilteredNeedle_ != needle) {
        int shown = 0, inbound = 0;
        for (int i = 0; i < connLog_->topLevelItemCount(); ++i) {
            QTreeWidgetItem *it = connLog_->topLevelItem(i);
            bool hit = needle.isEmpty();
            for (int k = 1; k < 7 && !hit; ++k) hit = it->text(k).contains(needle, Qt::CaseInsensitive);
            it->setHidden(!hit);
            shown += hit;
            inbound += hit && it->text(1).startsWith(QChar(0x2190));
        }
        connLogFilteredRevision_ = connLogRevision_;
        connLogFilteredNeedle_ = needle;
        connLogShown_ = shown;
        connLogInbound_ = inbound;
    }
    const int shown = connLogShown_, inbound = connLogInbound_;
    const bool on = state_.value(QLatin1String("log_conns")).toBool(), running = state_.value(QLatin1String("running")).toBool();
    const bool active = state_.value(QLatin1String("applied")).toObject().value(QLatin1String("log_conns")).toBool();
    logInfo_->setText(QStringLiteral("%1 shown · %2 inbound · logging %3").arg(shown).arg(inbound)
                          .arg(!on ? QStringLiteral("off") : !running ? QStringLiteral("on, but the daemon is not running")
                               : active ? QStringLiteral("on") : QStringLiteral("on, but not active in the running daemon — restart it")));
}

// ── Details: process (from /proc), the address's history in the connection log, link to IP info ──
static QByteArray procFile(int pid, const char *name) {
    QFile f(QStringLiteral("/proc/%1/%2").arg(pid).arg(QLatin1String(name)));
    return f.open(QIODevice::ReadOnly) ? f.read(65537) : QByteArray();
}
static QString procCmd(int pid) {
    QByteArray b = procFile(pid, "cmdline");
    b.replace('\0', ' ');
    return QString::fromLocal8Bit(b).trimmed();
}
struct ProcStat { QString comm, state; int ppid = 0; qint64 start = 0; std::optional<uint64_t> ticks; bool ok = false; };
static ProcStat procStat(int pid) {
    ProcStat s;
    const QByteArray b = procFile(pid, "stat");
    if (b.size() > 65536) return s;
    s.ticks = processidentity::startTicks(std::string_view(b.constData(), size_t(b.size())), uint64_t(pid));
    if (!s.ticks || *s.ticks > uint64_t(std::numeric_limits<qint64>::max())) return s;
    const int l = b.indexOf('('), r = b.lastIndexOf(')');
    if (l < 0 || r < l) return s;
    s.comm = QString::fromLocal8Bit(b.mid(l + 1, r - l - 1));
    const QList<QByteArray> f = b.mid(r + 2).split(' ');
    if (f.size() < 20) return s;
    s.state = QString::fromLatin1(f[0]);
    s.ppid = f[1].toInt();
    qint64 btime = 0;
    QFile st(QStringLiteral("/proc/stat"));
    if (st.open(QIODevice::ReadOnly))
        for (const QByteArray &ln : st.readAll().split('\n'))
            if (ln.startsWith("btime ")) btime = ln.mid(6).toLongLong();
    const auto seconds = qint64(*s.ticks) / qMax(1L, sysconf(_SC_CLK_TCK));
    if (btime < 0 || seconds > std::numeric_limits<qint64>::max() - btime) return s;
    s.start = btime > 0 ? btime + seconds : 0;
    s.ok = true;
    return s;
}
static QString duration(qint64 s) {
    if (s < 120) return QStringLiteral("%1 s").arg(s);
    if (s < 7200) return QStringLiteral("%1 min").arg(qRound(s / 60.0));
    if (s < 172800) return QStringLiteral("%1 h").arg(qRound(s / 360.0) / 10.0);
    return QStringLiteral("%1 d").arg(qRound(s / 8640.0) / 10.0);
}

void NetPage::connDetails(const QString &ip, int pid, const QString &exe, qint64 uid, const QString &state, const QJsonObject &identity) {
    if (ip.isEmpty()) return;
    QStringList out;
    const auto when = [](qint64 t) { return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")); };

    // Never enrich a historical PID or a legacy tuple with a current process.
    out << QStringLiteral("== Process ==");
    const ProcStat ps = pid > 0 && !str(identity,"process_start_ticks").isEmpty() ? procStat(pid) : ProcStat();
    auto readExe = [pid] {
        if (pid <= 0) return QByteArray{};
        const auto path = QStringLiteral("/proc/%1/exe").arg(pid).toLocal8Bit();
        QByteArray buf(4096, '\0');
        const auto n = ::readlink(path.constData(), buf.data(), size_t(buf.size()));
        if (n <= 0 || n >= buf.size()) return QByteArray{};
        buf.resize(qsizetype(n)); return buf;
    };
    QFile bootFile(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    const QByteArray boot = bootFile.open(QIODevice::ReadOnly) ? bootFile.read(64).trimmed() : QByteArray{};
    const auto expectedBoot = str(identity,"boot_id").toUtf8(), expectedTicks = str(identity,"process_start_ticks").toUtf8(), expectedExe = str(identity,"process_exe").toUtf8();
    const auto matches = [&](const ProcStat &stat, const QByteArray &actualExe) {
        return stat.ok && klogview::fullBootId(QString::fromLatin1(boot)) &&
            processidentity::matches(expectedBoot.toStdString(), boot.toStdString(), expectedTicks.toStdString(), stat.ticks,
                                     expectedExe.toStdString(), actualExe.toStdString());
    };
    const bool alive = ps.ok && matches(ps, readExe());
    if (pid <= 0) out << QStringLiteral("No process known for this connection (short-lived, or owned by another user: use \"All users (root)\").");
    else if (!alive) out << tr("PID %1: current process lifetime cannot be verified; live details withheld.").arg(pid);
    if (!exe.isEmpty()) out << QStringLiteral("Program:   %1").arg(exe);
    if (uid >= 0) out << QStringLiteral("User:      %1 (uid %2)").arg(userName(uint(uid))).arg(uid);
    if (alive) {
        const auto firstLiveLine = out.size();
        out << QStringLiteral("PID:       %1   state %2   name %3").arg(pid).arg(ps.state, ps.comm);
        if (ps.start > 0 && ps.start <= QDateTime::currentSecsSinceEpoch()) out << QStringLiteral("Started:   %1 (%2 ago)").arg(when(ps.start), duration(QDateTime::currentSecsSinceEpoch() - ps.start));
        out << QStringLiteral("Command:   %1").arg(procCmd(pid));
        const QString cwd = QFileInfo(QStringLiteral("/proc/%1/cwd").arg(pid)).symLinkTarget();
        if (!cwd.isEmpty()) out << QStringLiteral("Work dir:  %1").arg(cwd);
        const QString cg = QString::fromLocal8Bit(procFile(pid, "cgroup")).trimmed().section(QLatin1Char('\n'), -1).section(QLatin1Char(':'), 2);
        if (!cg.isEmpty() && cg != QLatin1String("/")) out << QStringLiteral("Cgroup:    %1").arg(cg);
        out << tr("Current parent chain (not historical ownership):");
        int cur = ps.ppid;
        for (int depth = 0; cur > 0 && depth < 12; ++depth) {
            const ProcStat pp = procStat(cur);
            if (!pp.ok || !pp.ticks || *pp.ticks > *ps.ticks) break;
            const auto cmd = procCmd(cur);
            const auto check = procStat(cur);
            if (!check.ok || check.ticks != pp.ticks) break;
            out << QStringLiteral("  %1 (pid %2)  %3").arg(pp.comm).arg(cur).arg(cmd);
            cur = pp.ppid;
        }
        if (!matches(procStat(pid), readExe())) {
            while (out.size() > firstLiveLine) out.removeLast();
            out << tr("Process changed while reading; live details discarded.");
        }
    }
    if (!state.isEmpty() && state.at(0).isUpper()) out << QStringLiteral("TCP state: %1").arg(state);

    // History of this address in the connection log (needs "Log connections" on).
    struct Hit { qint64 ts; QString prog, dir, host, port; };
    QList<Hit> hits;
    for (const char *suffix : {".1", ""}) {
        QFile f(QLatin1String(CONN_LOG) + QLatin1String(suffix));
        if (!f.open(QIODevice::ReadOnly)) continue;
        while (!f.atEnd()) {
            const QJsonObject o = QJsonDocument::fromJson(f.readLine()).object();
            if (str(o, "remote") != ip) continue;
            const bool in = str(o, "dir") == QLatin1String("in");
            hits.append({o.value(QLatin1String("ts")).toInteger(), baseName(str(o, "exe")), str(o, "dir"), str(o, "host"),
                         QString::number(o.value(QLatin1String(in ? "lport" : "rport")).toInt())});
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.ts < b.ts; });
    out << QString() << QStringLiteral("== History of %1 in the connection log ==").arg(ip);
    if (hits.isEmpty()) {
        out << QStringLiteral("No entries. Turn on \"Log connections\" (Log tab) to record new connections with their program.");
    } else {
        QMap<QString, int> progs, ports;
        QSet<QString> names;
        int outCount = 0;
        for (const Hit &h : hits) {
            ++progs[h.prog.isEmpty() ? QStringLiteral("(unknown)") : h.prog];
            ++ports[h.port];
            outCount += h.dir != QLatin1String("in");
            if (!h.host.isEmpty()) names.insert(h.host);
        }
        out << QStringLiteral("%1 connections (%2 outbound, %3 inbound), first %4, last %5").arg(hits.size()).arg(outCount).arg(hits.size() - outCount).arg(when(hits.first().ts), when(hits.last().ts));
        QList<qint64> gaps;
        for (int i = 1; i < hits.size(); ++i)
            if (hits[i].ts > hits[i - 1].ts) gaps << hits[i].ts - hits[i - 1].ts;
        if (gaps.size() >= 2) {
            std::sort(gaps.begin(), gaps.end());
            out << QStringLiteral("Rhythm:    median gap %1 (shortest %2, longest %3)").arg(duration(gaps.at(gaps.size() / 2)), duration(gaps.first()), duration(gaps.last()));
        }
        QStringList pl, ql;
        for (auto i = progs.constBegin(); i != progs.constEnd(); ++i) pl << QStringLiteral("%1 ×%2").arg(i.key()).arg(i.value());
        for (auto i = ports.constBegin(); i != ports.constEnd(); ++i) ql << QStringLiteral("%1 ×%2").arg(i.key()).arg(i.value());
        out << QStringLiteral("Programs:  %1").arg(pl.join(QStringLiteral(", ")));
        out << QStringLiteral("Ports:     %1").arg(ql.join(QStringLiteral(", ")));
        if (!names.isEmpty()) out << QStringLiteral("DNS names asked for before connecting: %1").arg(QStringList(names.values()).join(QStringLiteral(", ")));
        out << QStringLiteral("Most recent:");
        for (int i = hits.size() - 1; i >= qMax(0, hits.size() - 8); --i)
            out << QStringLiteral("  %1  %2  %3  port %4").arg(when(hits[i].ts), hits[i].dir == QLatin1String("in") ? QStringLiteral("←") : QStringLiteral("→"), hits[i].prog, hits[i].port);
    }

    auto *d = new QDialog(this);
    d->setObjectName(QStringLiteral("connectionDetails"));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(tr("Connection Details — ") + ip);
    d->resize(760, 560);
    auto *v = new QVBoxLayout(d);
    auto *txt = new outputtables::View;
    txt->setText(out.join(QLatin1Char('\n')));
    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *bInfo = box->addButton(QStringLiteral("IP info…"), QDialogButtonBox::ActionRole);
    auto *bCopy = box->addButton(QStringLiteral("Copy"), QDialogButtonBox::ActionRole);
    connect(bInfo, &QPushButton::clicked, this, [this, ip] { ipInfo(ip); });
    connect(bCopy, &QPushButton::clicked, d, [txt] { QGuiApplication::clipboard()->setText(txt->copyText()); });
    connect(box, &QDialogButtonBox::rejected, d, &QDialog::close);
    v->addWidget(txt, 1);
    v->addWidget(box);
    d->show();
}

/// Reverse DNS (system resolver) and the registry record (whois, through the unprivileged helper) of one address.
void NetPage::ipInfo(const QString &ip) {
    if (ip.isEmpty()) return;
    auto *d = new QDialog(this);
    d->setObjectName(QStringLiteral("ipInfo"));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(tr("IP Info — ") + ip);
    d->resize(640, 520);
    auto *v = new QVBoxLayout(d);
    auto *head = new QLabel;
    head->setTextFormat(Qt::RichText);
    head->setTextInteractionFlags(Qt::TextSelectableByMouse);
    head->setWordWrap(true);
    auto *raw = new outputtables::View;
    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *bBl = box->addButton(QStringLiteral("Blacklist IP"), QDialogButtonBox::ActionRole);
    bBl->setObjectName(QStringLiteral("btnDanger"));
    connect(bBl, &QPushButton::clicked, this, [this, ip] { changeList("blacklist", "add", ip); });
    auto *bFull = box->addButton(tr("Full lookup…"), QDialogButtonBox::ActionRole);
    connect(bFull, &QPushButton::clicked, d, [this, d, ip] { tabs_->setCurrentWidget(lookup_); lookup_->whois(ip); d->close(); });
    auto *bNet = box->addButton(QStringLiteral("Blacklist network…"), QDialogButtonBox::ActionRole);
    bNet->setObjectName(QStringLiteral("btnDanger"));
    connect(bNet, &QPushButton::clicked, this, [this, ip] { blacklistNetwork(ip); });
    connect(box, &QDialogButtonBox::rejected, d, &QDialog::close);
    v->addWidget(head);
    v->addWidget(raw, 1);
    v->addWidget(box);

    // The two lookups finish in any order; each fills its part of the header.
    auto parts = std::make_shared<QStringList>(QStringList{QStringLiteral("…"), QStringLiteral("looking up the registry record…")});
    auto render = [head, parts, ip] {
        head->setText(QStringLiteral("<b>%1</b><br>Reverse DNS: %2<br>%3").arg(ip.toHtmlEscaped(), parts->at(0), parts->at(1)));
    };
    render();
    QHostInfo::lookupHost(ip, d, [parts, render, ip](const QHostInfo &h) {
        (*parts)[0] = h.error() == QHostInfo::NoError && !h.hostName().isEmpty() && h.hostName() != ip ? h.hostName().toHtmlEscaped() : QStringLiteral("none");
        render();
    });
    QPointer<QDialog> alive(d);
    auto show = [alive, raw, parts, render](const QJsonObject &r) {
        if (!alive) return;
        if (!r.value(QLatin1String("ok")).toBool()) {
            (*parts)[1] = QStringLiteral("<span style='color:%1'>whois: %2</span>").arg(QLatin1String(theme::DANGER),
                              (r.isEmpty() ? QStringLiteral("no answer from the helper") : str(r, "error")).toHtmlEscaped());
        } else {
            QStringList rows;
            for (const QJsonValue &x : r.value(QLatin1String("summary")).toArray())
                rows << QStringLiteral("<tr><td>%1:&nbsp;&nbsp;</td><td><b>%2</b></td></tr>").arg(x.toArray().at(0).toString().toHtmlEscaped(), x.toArray().at(1).toString().toHtmlEscaped());
            const QString server = str(r, "server");
            (*parts)[1] = QStringLiteral("<table>%1</table>%2").arg(rows.join(QString()),
                              server.isEmpty() ? QString() : QStringLiteral("<span style='color:%1'>source: %2</span>").arg(QLatin1String(theme::MUTED), server.toHtmlEscaped()));
            raw->setText(str(r, "raw"));
        }
        render();
    };
    d->show();
    whois(ip, show);
}

/// Registry record of an address, asked once per session.
void NetPage::whois(const QString &ip, std::function<void(const QJsonObject &)> cb) {
    if (whois_.contains(ip)) { cb(whois_.value(ip)); return; }
    runUser({{"op", "whois"}, {"ip", ip}}, [this, ip, cb](const QJsonObject &r) {
        if (r.value(QLatin1String("ok")).toBool()) whois_.insert(ip, r);
        cb(r);
    }, 25000);
}

/// The address entries of every right-click menu.
void NetPage::addIpActions(QMenu &m, const QString &ip) {
    if (ip.isEmpty()) return;
    const bool v6 = ip.contains(QLatin1Char(':'));
    const QString subnet = v6 ? ip + QStringLiteral("/64") : ip.section(QLatin1Char('.'), 0, 2) + QStringLiteral(".0/24");  // the helper clears the host bits
    m.addAction(QStringLiteral("IP info"), this, [this, ip] { ipInfo(ip); });
    m.addAction(tr("Full lookup…"), this, [this, ip] { tabs_->setCurrentWidget(lookup_); lookup_->whois(ip); });
    m.addAction(QStringLiteral("Copy address"), this, [ip] { QGuiApplication::clipboard()->setText(ip); });
    m.addSeparator();
    m.addAction(QStringLiteral("Blacklist ") + ip, this, [this, ip] { changeList("blacklist", "add", ip); });
    m.addAction(v6 ? QStringLiteral("Blacklist its /64 subnet") : QStringLiteral("Blacklist subnet ") + subnet, this, [this, subnet] { changeList("blacklist", "add", subnet); });
    m.addAction(QStringLiteral("Blacklist the owner's whole network…"), this, [this, ip] { blacklistNetwork(ip); });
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

QJsonObject NetPage::wifiReq(const char *op) const {
    const auto iface = wifiIface_->currentText();
    QJsonObject request{{"op", QLatin1String(op)}, {"iface", iface}};
    if (QLatin1String(op) != QLatin1String("wifi")) {
        const auto stamp = wifiAdapterStamp(iface);
        if (!stamp.isEmpty()) request.insert(QStringLiteral("adapter_stamp"), stamp);
    }
    return request;
}

void NetPage::resetWifiAdapterView() {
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
wifichannels::Scan NetPage::wifiChannels() const {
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
    const auto now = wifiBootTick(), dump = wifiSeen(wifiScanSnapshot_.value(QStringLiteral("dump_completed_boottime_ms")));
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
void NetPage::showWifiChannels() {
    WifiChannelView view(this);
    wifiScanChanged_ = [this, &view] { view.setScan(wifiChannels()); };
    connect(&view, &WifiChannelView::refreshWanted, this, &NetPage::refreshWifiNets);
    connect(&view, &WifiChannelView::rescanWanted, this, &NetPage::rescanWifi);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, &view, [&view](bool open) { if (!open) view.reject(); });
    tellWifiChannels();
    refreshWifiNets();
    view.exec();
    wifiScanChanged_ = {};
}

void NetPage::setWifiText(const QString &lines) {
    wifiText_->setText(lines);
    if (wifiFacts_) wifiFacts_->setLines(lines);
}

void NetPage::setWifiHardware(const QString &lines) {
    wifiHw_->setText(lines);
    if (wifiHwFacts_) wifiHwFacts_->setLines(lines);
}

void NetPage::refreshWifi() {
    if (wifiStatusBusy_) return;
    wifiStatusBusy_ = true;
    const auto revision = wifiAdapterRevision_;
    const auto iface = wifiIface_->currentText();
    const auto stamp = wifiAdapterStamp(iface);
    userhelper::runProgram(helper(), {}, wifiReq("wifi"), this, [this, revision, iface, stamp](const QJsonObject &w) {
        wifiStatusBusy_ = false;
        if (revision != wifiAdapterRevision_ || iface != wifiIface_->currentText()) {
            if (isVisible() && tabs_->currentIndex() == wifiTab_) refreshWifi();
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
void NetPage::applyWifi(const QJsonObject &w) {
    if (wifiTab_ < 0) return;
    if (!w.value(QStringLiteral("present")).isBool()) {
        const auto error = str(w, "error");
        setWifiText(error.isEmpty() ? tr("No answer from the helper.") : error.toHtmlEscaped());
        return;
    }
    const bool present = w.value(QLatin1String("present")).toBool();
    tabs_->setTabVisible(wifiTab_, present);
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
        if (isVisible() && wifiPages_->currentIndex() == 1) refreshWifiHw();
        if (isVisible() && (wifiPages_->currentIndex() == 2 || wifiScanChanged_)) refreshWifiNets();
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

void NetPage::refreshWifiHw() {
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
void NetPage::applyWifiHw(const QJsonObject &h) {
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

void NetPage::refreshWifiNets() {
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
        wifiScanTick_ = wifiScanSnapshot_.isEmpty() ? std::nullopt : wifiBootTick();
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
void NetPage::applyWifiNets(const QJsonObject &n) {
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
void NetPage::rescanWifi() {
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
                && !wifiRescanBusy_ && isVisible() && (wifiPages_->currentIndex() == 2 || wifiScanChanged_)) refreshWifiNets();
        });
    }, 15000);
}

/// Bans the registered block the address sits in (whois range), as one group named after its owner.
void NetPage::blacklistNetwork(const QString &ip) {
    whois(ip, [this, ip](const QJsonObject &r) {
        if (!r.value(QLatin1String("ok")).toBool()) {
            QMessageBox::warning(this, "Blacklist network", r.isEmpty() ? tr("No answer from the whois lookup.") : str(r, "error"));
            return;
        }
        QString range, cidr, org, net;
        for (const QJsonValue &x : r.value(QLatin1String("summary")).toArray()) {
            const QString k = x.toArray().at(0).toString(), v = x.toArray().at(1).toString();
            if (k == QLatin1String("Range")) range = v;
            else if (k == QLatin1String("CIDR")) cidr = v;
            else if (k == QLatin1String("Organisation")) org = v;
            else if (k == QLatin1String("Network")) net = v;
        }
        QStringList entries;
        if (!range.isEmpty()) entries << range;  // the registered block itself; a route can be far wider
        else for (const QString &c : cidr.split(QLatin1Char(','), Qt::SkipEmptyParts)) entries << c.trimmed();
        if (entries.isEmpty() || str(r, "server").isEmpty()) {
            QMessageBox::information(this, "Blacklist network", tr("The registry record of %1 names no address range.").arg(ip));
            return;
        }
        const QString label = (net.isEmpty() || org.isEmpty() ? net + org : net + QStringLiteral(" — ") + org).left(64);
        if (QMessageBox::question(this, "Blacklist network", tr("Block this whole range for every program?\n\n%1\n%2\n\nIt is added as one group; remove the group in Rules to undo it.")
                                      .arg(entries.join(QStringLiteral(", ")), label)) != QMessageBox::Yes) return;
        runRoot({{"op", "blacklist"}, {"add", QJsonArray::fromStringList(entries)}, {"label", label.isEmpty() ? ip : label}});
    });
}

/// Changes one subscription in gui.ini and redraws the window's list.
void NetPage::changeSubscription(const QString &name, const std::function<void(BlocklistSub &)> &f) {
    const QString path = blocklistSettingsPath();
    QList<BlocklistSub> subs = loadBlocklistSubs(path);
    for (BlocklistSub &s : subs) if (s.name == name) f(s);
    saveBlocklistSubs(path, subs);
    fillSubscriptions();
}

void NetPage::fillSubscriptions() {
    if (!subList_) return;
    subList_->clear();
    for (const BlocklistSub &s : loadBlocklistSubs(blocklistSettingsPath())) {
        QString state;
        if (!s.error.isEmpty()) state = tr("failed: %1").arg(s.error);
        else if (s.updated) state = tr("%1 addresses, updated %2").arg(s.entries).arg(QDateTime::fromSecsSinceEpoch(s.updated).toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        else state = tr("never updated");
        subList_->addItem(QStringLiteral("%1  (every %2 h) — %3").arg(s.name, QString::number(s.hours), state));
    }
}

/// Fetches the list over HTTPS in this process (the daemon never goes online), then replaces the group in one
/// blacklist request: new entries added, entries the new list no longer has removed. A failed fetch, an invalid
/// entry or a refused request leaves the blacklist as it was.
void NetPage::updateSubscription(int row) {
    const QList<BlocklistSub> subs = loadBlocklistSubs(blocklistSettingsPath());
    if (row < 0 || row >= subs.size()) return;
    const QString name = subs.at(row).name;
    if (!nam_) nam_ = new QNetworkAccessManager(this);
    QNetworkRequest rq{QUrl(subs.at(row).url)};
    rq.setTransferTimeout(30000);
    QNetworkReply *reply = nam_->get(rq);
    auto body = std::make_shared<QByteArray>();
    connect(reply, &QIODevice::readyRead, reply, [reply, body] {
        if (body->size() <= BLOCKLIST_MAX_BYTES) body->append(reply->readAll());
        if (body->size() > BLOCKLIST_MAX_BYTES) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, body, name] {
        reply->deleteLater();
        const auto fail = [this, name](const QString &msg) { changeSubscription(name, [&msg](BlocklistSub &s) { s.error = msg; }); };
        if (body->size() > BLOCKLIST_MAX_BYTES) return fail(tr("The list is larger than 8 MB."));
        if (reply->error() != QNetworkReply::NoError) return fail(reply->errorString());
        const ParsedBlocklist p = parseBlocklist(*body);
        if (!p.error.isEmpty()) return fail(p.error);
        // "replace": the helper drops the group's old entries before adding these, so an entry written
        // differently from its stored form (a range, a non-canonical CIDR) is not removed again.
        privileged::run(helper(), QJsonObject{{"op", "blacklist"}, {"add", QJsonArray::fromStringList(p.entries)}, {"label", name}, {"replace", true}, {"public_only", true}}, this,
            [this, name, count = p.entries.size()](const privileged::Result &r) {
                if (!r.ok()) return changeSubscription(name, [&r](BlocklistSub &s) { s.error = r.message(); });
                applyStatus(r.json);
                const int applied = count - r.json.value(QLatin1String("skipped")).toInt();   // local and reserved ranges are left out
                changeSubscription(name, [applied](BlocklistSub &s) {
                    s.error.clear();
                    s.entries = applied;
                    s.updated = QDateTime::currentSecsSinceEpoch();
                });
            });
    });
}

/// Rules → Subscriptions…: the list of published lists, add / update now / remove.
void NetPage::subscriptions() {
    if (subList_) { subList_->window()->raise(); return; }
    auto *d = new QDialog(this);
    d->setObjectName(QStringLiteral("blocklistSubscriptions"));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(tr("Blocklist Subscriptions"));
    d->resize(600, 440);
    auto *v = new QVBoxLayout(d);
    auto *hint = new QLabel(tr("A published list (one address, CIDR block or range per line) is banned as one named group. "
                               "Nothing is downloaded until you press Update now. A failed download or an invalid entry keeps the list as it was. "
                               "Example: https://iplists.firehol.org/files/firehol_level1.netset"));
    hint->setWordWrap(true);
    hint->setProperty("role", "muted");
    v->addWidget(hint);
    subList_ = new QListWidget;
    v->addWidget(subList_, 1);
    fillSubscriptions();
    auto *form = new QFormLayout;
    auto *name = new QLineEdit;
    name->setMaxLength(64);
    name->setPlaceholderText(tr("FireHOL level 1"));
    auto *url = new QLineEdit;
    url->setPlaceholderText(QStringLiteral("https://…"));
    auto *every = new QComboBox;
    every->addItem(tr("Daily"), 24);
    every->addItem(tr("Weekly"), 168);
    every->addItem(tr("Monthly"), 720);
    every->setCurrentIndex(1);
    form->addRow(tr("Name"), name);
    form->addRow(tr("Address"), url);
    form->addRow(tr("Update every"), every);
    v->addLayout(form);
    auto *row = new QHBoxLayout;
    auto *bAdd = new QPushButton(tr("Add"));
    glyphs::button(bAdd, "plus");
    auto *bNow = new QPushButton(tr("Update now"));
    glyphs::button(bNow, "sync");
    auto *bDel = new QPushButton(tr("Remove"));
    glyphs::button(bDel, "trash");
    bDel->setObjectName(QStringLiteral("btnDanger"));
    row->addWidget(bAdd);
    row->addWidget(bNow);
    row->addStretch(1);
    row->addWidget(bDel);
    v->addLayout(row);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    v->addWidget(box);
    connect(box, &QDialogButtonBox::rejected, d, &QDialog::close);
    connect(bAdd, &QPushButton::clicked, d, [this, name, url, every] {
        BlocklistSub s;
        s.name = name->text().trimmed();
        s.url = url->text().trimmed();
        s.hours = every->currentData().toInt();
        const QList<BlocklistSub> subs = loadBlocklistSubs(blocklistSettingsPath());
        QString err;
        if (s.name.isEmpty()) err = tr("Give the list a name.");
        else if (!blocklistUrlOk(s.url)) err = tr("The address must start with https:// and name a host.");
        else for (const BlocklistSub &o : subs) if (o.name == s.name) err = tr("A list named %1 already exists.").arg(s.name);
        if (!err.isEmpty()) { QMessageBox::warning(this, tr("Blocklist Subscriptions"), err); return; }
        QList<BlocklistSub> next = subs;
        next << s;
        saveBlocklistSubs(blocklistSettingsPath(), next);
        fillSubscriptions();
        name->clear();
        url->clear();
    });
    connect(bNow, &QPushButton::clicked, d, [this] { if (subList_ && subList_->currentRow() >= 0) updateSubscription(subList_->currentRow()); });
    connect(bDel, &QPushButton::clicked, d, [this] {
        if (!subList_ || subList_->currentRow() < 0) return;
        const QList<BlocklistSub> subs = loadBlocklistSubs(blocklistSettingsPath());
        const BlocklistSub s = subs.value(subList_->currentRow());
        if (QMessageBox::question(this, tr("Blocklist Subscriptions"), tr("Remove %1 and stop banning its addresses?").arg(s.name)) != QMessageBox::Yes) return;
        QList<BlocklistSub> next = subs;
        next.removeAt(subList_->currentRow());
        saveBlocklistSubs(blocklistSettingsPath(), next);
        fillSubscriptions();
        runRoot({{"op", "blacklist"}, {"drop_groups", QJsonArray{s.name}}});
    });
    d->show();
}

/// Paste or load a list; it is banned as one named group.
void NetPage::bulkBlacklist() {
    QDialog d(this);
    d.setObjectName(QStringLiteral("blacklistMany"));
    d.setWindowTitle(tr("Blacklist Many Addresses"));
    d.resize(520, 420);
    auto *v = new QVBoxLayout(&d);
    auto *hint = new QLabel(tr("One entry per line (commas work too): an address, a CIDR block, or a range \"first - last\". Text after # is ignored."));
    hint->setWordWrap(true);
    v->addWidget(hint);
    auto *text = new QPlainTextEdit;
    text->setPlaceholderText(QStringLiteral("203.0.113.7\n198.51.100.0/24\n192.0.2.10 - 192.0.2.80\n2001:db8::/32"));
    v->addWidget(text, 1);
    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Group:")));
    auto *label = new QLineEdit(QStringLiteral("Bulk ") + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    label->setToolTip(tr("The entries are listed under this name in Rules; removing the group removes them all."));
    row->addWidget(label, 1);
    auto *bFile = new QPushButton(tr("Load file…"));
    glyphs::button(bFile, "folder");
    row->addWidget(bFile);
    v->addLayout(row);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    v->addWidget(box);
    connect(box, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    connect(bFile, &QPushButton::clicked, &d, [&d, text, label] {
        const QString path = QFileDialog::getOpenFileName(&d, tr("Address list"), QDir::homePath());
        QFile f(path);
        if (path.isEmpty() || !f.open(QIODevice::ReadOnly)) return;
        text->setPlainText(QString::fromUtf8(f.read(1 << 20)));
        label->setText(QFileInfo(path).completeBaseName());
    });
    if (d.exec() != QDialog::Accepted) return;
    static const QRegularExpression dash(QStringLiteral("\\s*-\\s*")), sep(QStringLiteral("[,;\\s]+")), note(QStringLiteral("\\s;.*$"));
    QJsonArray add;
    const QStringList lines = text->toPlainText().split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = raw.section(QLatin1Char('#'), 0, 0).remove(note).replace(dash, QStringLiteral("-"));  // "a - b" stays one token
        for (const QString &tok : line.split(sep, Qt::SkipEmptyParts)) add.append(tok);
    }
    if (!add.isEmpty()) runRoot({{"op", "blacklist"}, {"add", add}, {"label", label->text().trimmed()}});
}

/// Removes the selected entries; a selected group takes all of its entries with it.
void NetPage::removeBlacklisted(bool all) {
    if (all) {
        if (blacklist_.isEmpty() || QMessageBox::question(this, "Blacklist", tr("Remove all %1 blacklist entries?").arg(blacklist_.size())) != QMessageBox::Yes) return;
        runRoot({{"op", "blacklist"}, {"remove_all", true}});
        return;
    }
    QSet<QString> pick;
    QJsonArray groups;   // a group lets go of its entries; one that another group also lists stays
    for (const QModelIndex &it : bl_->selectionModel()->selectedRows()) {
        if (blModel_->hasChildren(it)) groups.append(it.data(BlacklistModel::GroupRole).toString());
        else pick.insert(it.data(BlacklistModel::EntryRole).toString());
    }
    pick.remove(QString());
    if (!pick.isEmpty() || !groups.isEmpty())
        runRoot({{"op", "blacklist"}, {"remove", QJsonArray::fromStringList(QStringList(pick.cbegin(), pick.cend()))}, {"drop_groups", groups}});
}

namespace {
// Well-known ports of desktop services: what a listening port usually is.
QString portService(const QString &proto, int port) {
    static const QHash<int, const char *> TCP = {
        {22, "SSH"}, {53, "DNS"}, {80, "HTTP"}, {111, "rpcbind (NFS)"}, {139, "Samba (NetBIOS)"}, {443, "HTTPS"}, {445, "Samba / SMB"},
        {631, "CUPS printing"}, {2049, "NFS"}, {3000, "development web server"}, {3306, "MySQL / MariaDB"}, {3389, "RDP remote desktop"},
        {5432, "PostgreSQL"}, {5900, "VNC remote desktop"}, {6379, "Redis"}, {6881, "BitTorrent"}, {8080, "HTTP (alternate)"},
        {8384, "Syncthing web UI"}, {9090, "Cockpit"}, {11434, "Ollama"}, {22000, "Syncthing"}, {24800, "Barrier / Synergy"},
        {27036, "Steam Remote Play"}, {27040, "Steam download sharing"}, {57621, "Spotify Connect"}, {47984, "Sunshine streaming"},
        {47989, "Sunshine streaming"}, {7070, "AnyDesk"}, {5037, "ADB (Android)"}};
    static const QHash<int, const char *> UDP = {
        {53, "DNS"}, {67, "DHCP server"}, {68, "DHCP client"}, {123, "NTP"}, {137, "NetBIOS name"}, {138, "NetBIOS datagram"},
        {1900, "SSDP / UPnP discovery"}, {5353, "mDNS (Avahi)"}, {5355, "LLMNR"}, {27036, "Steam Remote Play"}, {3478, "STUN (calls)"},
        {21027, "Syncthing discovery"}, {22000, "Syncthing (QUIC)"}, {51820, "WireGuard"}, {41641, "Tailscale"}, {57621, "Spotify Connect"},
        {6881, "BitTorrent DHT"}};
    if (port >= 1714 && port <= 1764) return QStringLiteral("KDE Connect / GSConnect");
    const auto &table = proto == QLatin1String("udp") ? UDP : TCP;
    const auto it = table.constFind(port);
    return it == table.constEnd() ? QString() : QString::fromLatin1(it.value());
}

QString bindScope(socketbind::Bind bind) {
    using socketbind::Scope;
    switch (bind.scope) {
    case Scope::Loopback: return NetPage::tr("Loopback only");
    case Scope::Wildcard: return bind.family == 4 ? NetPage::tr("IPv4 wildcard") : NetPage::tr("IPv6 wildcard (dual-stack unknown)");
    case Scope::LinkLocal: return NetPage::tr("Link-local address");
    case Scope::Private: return NetPage::tr("Private / unique-local address");
    case Scope::Shared: return NetPage::tr("Shared address space");
    case Scope::Multicast: return NetPage::tr("Multicast address");
    case Scope::Specific: return NetPage::tr("Specific address");
    default: return NetPage::tr("Unknown bind scope");
    }
}
}  // namespace

// The kernel's range for ephemeral (client) ports: an unconnected UDP socket there is a program's own
// client socket (DNS, QUIC, games), not a service someone is meant to reach.
static QPair<int, int> ephemeralPorts() {
    QFile f(QStringLiteral("/proc/sys/net/ipv4/ip_local_port_range"));
    const QStringList v = f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).simplified().split(QLatin1Char(' ')) : QStringList();
    bool a = false, b = false;
    const int lo = v.value(0).toInt(&a), hi = v.value(1).toInt(&b);
    return a && b && lo > 0 && hi >= lo ? qMakePair(lo, hi) : qMakePair(32768, 60999);
}

void NetPage::showPorts() {
    if (!ports_) return;
    static const QPair<int, int> eph = ephemeralPorts();
    const bool draw = isVisible() && tabs_->currentIndex() == portsTab_ && portsDrawn_ != connVersion_;
    if (draw) portsDrawn_ = connVersion_;
    // Rebuilt every 3 s: keep the selected row and the scroll position.
    const QString keep = draw && ports_->currentItem() && ports_->currentItem()->isSelected() ? ports_->currentItem()->data(0, KeyRole).toString() : QString();
    const int scroll = ports_->verticalScrollBar()->value();
    const int sortColumn = ports_->header()->sortIndicatorSection();
    const Qt::SortOrder sortOrder = ports_->header()->sortIndicatorOrder();
    if (draw) {
        ports_->setUpdatesEnabled(false);
        ports_->setSortingEnabled(false);
        ports_->clear();
    }
    QTreeWidgetItem *sel = nullptr;
    int exposed = 0, total = 0, clients = 0, unknown = 0, selectionMatches = 0;
    QStringList exposedServices;
    for (const QJsonValue &v : std::as_const(connData_)) {
        const QJsonObject c = v.toObject();
        if (!str(c, "remote").isEmpty()) continue;   // connected sockets are on the Connections tab
        const QString proto = str(c, "proto"), local = str(c, "local"), state = str(c, "state");
        if (proto == QLatin1String("tcp") && state != QLatin1String("LISTEN")) continue;
        const int port = c.value(QLatin1String("lport")).toInt();
        if (port <= 0 || port > 65535 || (proto != QLatin1String("tcp") && proto != QLatin1String("udp"))) continue;
        const auto uid = c.value(QLatin1String("uid")).toInteger(-1);
        QString name = str(c, "name");
        if (name.isEmpty()) name = uid >= 0 && uid <= 0xffffffffLL ? QLatin1Char('(') + userName(uint(uid)) + QLatin1Char(')') : tr("Unknown owner");
        const auto bind = socketbind::classify(local.toStdString());
        const bool bound = socketbind::potentiallyNonlocal(bind);
        if (bind.scope == socketbind::Scope::Unknown) ++unknown;
        const bool outside = bound;
        QString usually = portService(proto, port);
        const bool client = proto == QLatin1String("udp") && usually.isEmpty() && port >= eph.first && port <= eph.second;
        if (client) usually = tr("Possible UDP client (ephemeral port)");
        if (client) ++clients;
        if (outside) {
            ++exposed;
            if (c.value(QLatin1String("fw_default")).toBool()) exposedServices << QStringLiteral("%1: %2 %3 (%4)").arg(usually.isEmpty() ? name : usually, proto).arg(port).arg(name);
        }
        ++total;
        if (!draw) continue;
        const QString key = connectionKey(c);
        const QString where = bindScope(bind);
        // This is the helper's saved-config assessment, not an effective ruleset trace.
        const QString fw = str(c, "fw");
        const bool conditional = !fw.isEmpty() && c.value(QLatin1String("fw_conditional")).toBool();
        QString wall = fw == QLatin1String("open") ? tr("open") : fw == QLatin1String("lan") ? tr("LAN only")
                       : fw == QLatin1String("blocked") ? tr("closed") : fw == QLatin1String("off") ? tr("off") : tr("Unknown saved policy");
        if (conditional) wall += QStringLiteral(" *");
        const auto pid = c.value(QLatin1String("pid")).toInteger();
        const QString family = bind.family == 4 ? QStringLiteral("IPv4") : bind.family == 6
            ? (bind.mapped ? tr("IPv6 (IPv4-mapped)") : QStringLiteral("IPv6")) : tr("Unknown bind scope");
        auto *it = new SortItem({name, proto.toUpper(), QString::number(port), local, where, usually, wall,
            pid > 0 ? QString::number(pid) : QStringLiteral("—"), uid >= 0 && uid <= 0xffffffffLL ? QString::number(uid) : QStringLiteral("—"), family});
        it->setToolTip(6, tr("Saved policy reported in the socket snapshot; effective access has not been tested."));
        if (conditional) it->setToolTip(6, it->toolTip(6) + QLatin1Char(' ') + tr("A rule limited to certain addresses or an interface also applies to this port."));
        it->setToolTip(0, str(c, "exe"));
        it->setData(0, KeyRole, key);
        it->setData(7, SortRole, double(pid));
        it->setData(8, SortRole, double(uid));
        if (outside && bind.scope == socketbind::Scope::Wildcard)
            for (int k = 0; k < it->columnCount(); ++k) it->setForeground(k, QColor(QLatin1String(theme::WARN)));
        ports_->addTopLevelItem(it);
        if (!keep.isEmpty() && key == keep) { sel = it; ++selectionMatches; }
    }
    if (draw) {
        ports_->setSortingEnabled(true);
        if (sortColumn >= 0) ports_->sortByColumn(sortColumn, sortOrder);
        if (sel && selectionMatches == 1) ports_->setCurrentItem(sel);
        else { ports_->setCurrentItem(nullptr); ports_->clearSelection(); }
        ports_->verticalScrollBar()->setValue(scroll);
        ports_->setUpdatesEnabled(true);
    }
    exposedServices.removeDuplicates();
    firewall_->setExposed(exposedServices);
    portsInfo_->setText(tr("%1 unconnected socket(s); %2 non-loopback binds; %3 unknown bind scopes. Orange marks wildcard binds, not confirmed exposure. "
                           "From the connection snapshot; this tab requests updates every 3 s unless using a root snapshot.").arg(total).arg(exposed).arg(unknown)
                        + (clients ? QLatin1Char(' ') + tr("%1 UDP socket(s) may be clients; an ephemeral port alone is not proof.").arg(clients) : QString())
                        + QStringLiteral(" · ") + (connSnapshotTime_.isValid() ? tr("Snapshot: %1").arg(connSnapshotTime_.toString(Qt::ISODate)) : tr("No connection snapshot yet"))
                        + (connSnapshotError_.isEmpty() ? QString() : tr(" · Refresh failed; previous data: %1").arg(connSnapshotError_))
                        + (connSnapshotFresh() ? QString() : tr(" · Snapshot expired or age unknown")));
}

void NetPage::setPortState(const QString &state, const QString &snapshotKey) {
    const QTreeWidgetItem *it = ports_->currentItem();
    if (snapshotKey.isEmpty() && (!it || !it->isSelected() || it->isHidden())) { QMessageBox::information(this, tr("Firewall"), tr("Select a port first.")); return; }
    const QString key = snapshotKey.isEmpty() ? it->data(0, KeyRole).toString() : snapshotKey;
    // A captured tuple may include a cookie and lifetime fields; it does not prove the socket is still live.
    // Never silently retarget a context-menu action to the newly selected row.
    const auto resolve = [&]() -> QJsonObject {
        if (key.isEmpty() || !connSnapshotError_.isEmpty() || !connSnapshotTime_.isValid() || !connSnapshotFresh()) return {};
        QJsonObject matched;
        for (const auto &v : std::as_const(connData_)) {
            const auto c = v.toObject();
            if (connectionKey(c) != key || !str(c, "remote").isEmpty()) continue;
            const auto p = str(c, "proto");
            const auto n = c.value(QLatin1String("lport")).toInt();
            if ((p != QLatin1String("tcp") && p != QLatin1String("udp")) || n <= 0 || n > 65535 ||
                (p == QLatin1String("tcp") && str(c, "state") != QLatin1String("LISTEN"))) continue;
            if (!matched.isEmpty()) return {};
            matched = c;
        }
        return matched;
    };
    const auto target = resolve();
    if (target.isEmpty()) { QMessageBox::warning(this, tr("Firewall"), tr("Socket snapshot is unavailable, changed or ambiguous. Refresh and select again.")); return; }
    const QString proto = str(target, "proto");
    const int port = target.value(QLatin1String("lport")).toInt();
    const auto revision = state_.value("firewall").toObject();
    if (state_.contains("config_error") || !revision.value("rules").isArray()) { QMessageBox::warning(this,tr("Firewall"),tr("Saved firewall configuration is unavailable. Refresh first.")); return; }
    auto canonical = revision; canonical.remove(QStringLiteral("shadowed"));
    QJsonObject req{{"op", "firewall"}, {"expected_firewall", canonical}, {"port", QJsonObject{{"proto", proto}, {"port", port}, {"state", state}}}};
    if (state != QLatin1String("default") && !state_.value(QLatin1String("firewall")).toObject().value(QLatin1String("enabled")).toBool()) {
        if (QMessageBox::question(this, tr("Firewall"), tr("The firewall is off, so this rule would do nothing. Turn it on? Rules already saved on the Firewall tab take effect too.")) != QMessageBox::Yes) return;
        req.insert(QStringLiteral("enabled"), true);
    }
    if (revision != state_.value("firewall").toObject()) { QMessageBox::warning(this,tr("Firewall"),tr("Saved firewall configuration changed. Refresh and review first.")); return; }
    if (resolve() != target) { QMessageBox::warning(this, tr("Firewall"), tr("Socket snapshot is unavailable, changed or ambiguous. Refresh and select again.")); return; }
    runRoot(req);
}

void NetPage::inspectFirewall() {
    privileged::run(helper(), QJsonObject{{"op", "fw_inspect"}}, this, [this](const privileged::Result &r) {
        if (!r.ok()) { QMessageBox::warning(this, tr("Firewall"), r.message()); return; }
        firewall_->showInspection(r.json);
    });
}

void NetPage::exportTree(QTreeWidget *tree, const QString &name) {
    const QString file = QFileDialog::getSaveFileName(this, tr("Export"),
        QDir::homePath() + QStringLiteral("/centurion-%1-%2.csv").arg(name, QDate::currentDate().toString(Qt::ISODate)),
        tr("CSV files (*.csv);;All files (*)"));
    if (file.isEmpty()) return;
    auto cell = [](QString t) {
        // A cell a spreadsheet would run as a formula ("=…", "+…", "@…") is kept as text.
        if (!t.isEmpty() && (t.at(0) == QLatin1Char('=') || t.at(0) == QLatin1Char('+') || t.at(0) == QLatin1Char('@') || t.at(0) == QLatin1Char('\t')))
            t.prepend(QLatin1Char('\''));
        if (t.contains(QLatin1Char(',')) || t.contains(QLatin1Char('"')) || t.contains(QLatin1Char('\n')))
            t = QLatin1Char('"') + t.replace(QLatin1Char('"'), QStringLiteral("\"\"")) + QLatin1Char('"');
        return t;
    };
    QStringList lines, head;
    for (int c = 0; c < tree->columnCount(); ++c) head << cell(tree->headerItem()->text(c));
    lines << head.join(QLatin1Char(','));
    std::function<void(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *it) {
        if (!it->isHidden()) {
            QStringList row;
            for (int c = 0; c < tree->columnCount(); ++c) row << cell(it->text(c));
            lines << row.join(QLatin1Char(','));
        }
        for (int i = 0; i < it->childCount(); ++i) walk(it->child(i));
    };
    for (int i = 0; i < tree->topLevelItemCount(); ++i) walk(tree->topLevelItem(i));
    QFile f(file);
    const bool open = f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    if (open) f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // as the record it comes from
    if (!open || f.write((lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8()) < 0 || !f.flush())
        QMessageBox::warning(this, tr("Export"), tr("Cannot write %1: %2").arg(file, f.errorString()));
}

void NetPage::exportRules() {
    const QString file = QFileDialog::getSaveFileName(this, tr("Export rules"),
        QDir::homePath() + QStringLiteral("/centurion-netguard-rules.txt"), tr("Text files (*.txt);;All files (*)"));
    if (file.isEmpty()) return;
    // [whitelist], [blacklist] (single entries) and one [blacklist: <label>] per group, so groups survive a round trip.
    QStringList out{QStringLiteral("# Centurion network protection rules, %1").arg(QDateTime::currentDateTime().toString(Qt::ISODate)),
                    QStringLiteral("[whitelist]")};
    for (int i = 0; i < wl_->count(); ++i) out << wl_->item(i)->text();
    const QJsonObject labels = state_.value(QLatin1String("labels")).toObject();
    QMap<QString, QStringList> groups;
    QStringList single;
    for (const QString &b : std::as_const(blacklist_)) {
        const QString l = labels.value(b).toString().simplified().remove(QLatin1Char(']'));
        if (l.isEmpty()) single << b; else groups[l] << b;
    }
    out << QString() << QStringLiteral("[blacklist]") << single;
    for (auto g = groups.cbegin(); g != groups.cend(); ++g) out << QString() << QStringLiteral("[blacklist: %1]").arg(g.key()) << g.value();
    // One rule per line. The default policies are not exported: importing must not change them.
    out << QString() << QStringLiteral("[firewall]");
    for (const QJsonValue &r : state_.value(QLatin1String("firewall")).toObject().value(QLatin1String("rules")).toArray()) {
        QJsonObject o = r.toObject();
        o.remove(QStringLiteral("id"));
        out << QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    }
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Export rules"), tr("Cannot write %1: %2").arg(file, f.errorString()));
        return;
    }
    if (f.write((out.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8()) < 0 || !f.flush())
        QMessageBox::warning(this, tr("Export rules"), tr("Cannot write %1: %2").arg(file, f.errorString()));
}

namespace {
// What netguard's parse_nets accepts: an address, a CIDR block, or "a - b" / "a-b" of one family.
bool validNetEntry(const QString &e) {
    QHostAddress a;
    if (a.setAddress(e)) return true;
    if (e.contains(QLatin1Char('/'))) {
        const auto net = QHostAddress::parseSubnet(e);
        return !net.first.isNull() && net.second >= 0;
    }
    const int dash = e.indexOf(QLatin1Char('-'));
    if (dash <= 0) return false;
    QHostAddress lo, hi;
    return lo.setAddress(e.left(dash).trimmed()) && hi.setAddress(e.mid(dash + 1).trimmed()) && lo.protocol() == hi.protocol();
}
}  // namespace

void NetPage::importRules() {
    const QString file = QFileDialog::getOpenFileName(this, tr("Import rules"), QDir::homePath(), tr("Text files (*.txt);;All files (*)"));
    if (file.isEmpty()) return;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text) || f.size() > (8 << 20)) {
        QMessageBox::warning(this, tr("Import rules"), tr("Cannot read %1.").arg(file));
        return;
    }
    QJsonArray white, rules;
    QMap<QString, QJsonArray> black;   // label ("" = single entries) → entries
    QString section, label;
    QSet<QString> have;
    for (int i = 0; i < wl_->count(); ++i) have.insert(wl_->item(i)->text());
    for (const QString &b : std::as_const(blacklist_)) have.insert(b);
    int invalid = 0, added = 0;
    for (const QString &raw : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
        const QString l = raw.trimmed();
        if (l.isEmpty() || l.startsWith(QLatin1Char('#'))) continue;
        if (l.startsWith(QLatin1Char('[')) && l.endsWith(QLatin1Char(']'))) {
            const QString inner = l.mid(1, l.size() - 2).trimmed();
            section = inner.section(QLatin1Char(':'), 0, 0).trimmed().toLower();
            label = inner.contains(QLatin1Char(':')) ? inner.section(QLatin1Char(':'), 1).trimmed().left(64) : QString();
            continue;
        }
        if (have.contains(l)) continue;
        if (section == QLatin1String("whitelist")) {
            if (l.size() > 512) { ++invalid; continue; }
            white.append(l);
        } else if (section == QLatin1String("blacklist")) {
            if (!validNetEntry(l)) { ++invalid; continue; }
            black[label].append(l);
        } else if (section == QLatin1String("firewall")) {
            const QJsonObject rule = QJsonDocument::fromJson(l.toUtf8()).object();
            if (rule.isEmpty()) { ++invalid; continue; }
            rules.append(rule);
        } else {
            ++invalid;   // outside a known section
            continue;
        }
        have.insert(l);
        ++added;
    }
    if (!added) {
        QMessageBox::information(this, tr("Import rules"), tr("Nothing new in %1 (sections [whitelist] and [blacklist]).").arg(file)
                                 + (invalid ? QLatin1Char('\n') + tr("%1 line(s) were not valid rules and are skipped.").arg(invalid) : QString()));
        return;
    }
    int blackCount = 0;
    for (const QJsonArray &a : std::as_const(black)) blackCount += a.size();
    QString ask = tr("Add %1 whitelisted program(s) and %2 blacklisted address(es)?").arg(white.size()).arg(blackCount);
    if (!rules.isEmpty()) ask += QLatin1Char('\n') + tr("Also add %1 firewall rule(s).").arg(rules.size());
    if (invalid) ask += QLatin1Char('\n') + tr("%1 line(s) were not valid rules and are skipped.").arg(invalid);
    if (QMessageBox::question(this, tr("Import rules"), ask) != QMessageBox::Yes) return;
    // One request after the other (each rewrites the daemon's configuration); the first failure stops the rest.
    QList<QJsonObject> reqs;
    if (!white.isEmpty()) reqs << QJsonObject{{"op", "whitelist"}, {"add", white}};
    if (!rules.isEmpty()) reqs << QJsonObject{{"op", "firewall"}, {"add", rules}};
    for (auto b = black.cbegin(); b != black.cend(); ++b) {
        QJsonObject r{{"op", "blacklist"}, {"add", b.value()}};
        if (!b.key().isEmpty()) r.insert(QStringLiteral("label"), b.key());
        reqs << r;
    }
    // The step holds itself only weakly (no reference cycle); the pending callback keeps it alive.
    auto next = std::make_shared<std::function<void(int)>>();
    *next = [this, reqs, weak = std::weak_ptr<std::function<void(int)>>(next)](int i) {
        privileged::run(helper(), reqs.at(i), this, [this, reqs, self = weak.lock(), i](const privileged::Result &r) {
            if (!r.ok()) {
                QMessageBox::warning(this, tr("Import rules"), tr("Stopped after %1 of %2 step(s): %3").arg(i).arg(reqs.size()).arg(r.message()));
                runUser({{"op", "status"}}, [this](const QJsonObject &st) { applyStatus(st); });
                return;
            }
            if (i + 1 < reqs.size() && self) (*self)(i + 1);
            else applyStatus(r.json);
        });
    };
    (*next)(0);
}
