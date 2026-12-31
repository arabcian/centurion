#pragma once
// What the Network Protection page and its tabs share: the lists and their rows, the helper and its answers.
#include "privileged.h"
#include "theme.h"
#include "wifiage.h"
#include "workspacestate.h"

#include <QCollator>
#include <QHeaderView>
#include <QHostAddress>
#include <QJsonObject>
#include <QLocale>
#include <QMetaType>
#include <QTreeWidget>

#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <time.h>

namespace netparts {

enum { IdxRole = Qt::UserRole, KeyRole, ExeRole, IpRole, SortRole, PidRole, UidRole, RecordedConnectionRole, ArrivalRole };
inline constexpr qint64 LOG_TAIL = 512 * 1024;  // of an existing log, only the end is loaded
inline QString helper() { return privileged::helperPath(QStringLiteral("netguard-helper")); }
inline QString str(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toString(); }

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

inline QString humanBytes(qint64 bytes) { return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeIecFormat); }

inline void rememberColumns(QTreeWidget *tree, const QString &id) {
    // Old global widths are migration input only; subsequent preferences are shell-local.
    const auto legacy = workspace::settings().value(QStringLiteral("network/columns/v1/") + id).toList();
    // Traffic changes its column semantics with aggregation mode; do not restore a sort for it.
    workspace::rememberHeader(tree, workspace::key(theme::experimentalEnabled(), QStringLiteral("network/") + id),
                              id != QStringLiteral("traffic") && tree->isSortingEnabled(), legacy);
}

inline QTreeWidget *makeTree(const QStringList &cols) {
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

/// Milliseconds since the start of the computer, sleep included.
inline std::optional<wifiage::Tick> bootTick() {
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return {};
    const auto sec = static_cast<wifiage::Tick>(ts.tv_sec);
    if (sec > (std::numeric_limits<wifiage::Tick>::max() - 999) / 1000) return {};
    return sec * 1000 + static_cast<wifiage::Tick>(ts.tv_nsec / 1000000);
}

}  // namespace netparts
