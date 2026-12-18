#pragma once
#include "incrementalrows.h"
#include "tuningnavigation.h"
#include <QHash>
#include <QRegularExpression>
#include <QAbstractTableModel>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QVariant>
#include <QSortFilterProxyModel>
#include <utility>
#include <vector>

// The Centurion knobs (tune.rs keys) that write a kernel file, from the generated navigation index.
inline QStringList knobsForPath(const QString &path) {
    struct Wildcard { QString prefix; QRegularExpression pattern; QString key; };
    struct Index { QHash<QString, QStringList> exact; QList<Wildcard> wild; };
    static const Index idx = [] {
        Index i;
        for (const auto &e : tuningnavigation::paths) {
            const QString p = QString::fromUtf8(e.path), k = QString::fromUtf8(e.key);
            if (!p.contains(QLatin1Char('*'))) { i.exact[p] << k; continue; }
            QString rx = QRegularExpression::escape(p);
            rx.replace(QStringLiteral("\\*"), QStringLiteral("[^/]*"));
            i.wild.append({p.left(p.indexOf(QLatin1Char('*'))), QRegularExpression(QStringLiteral("^") + rx + QStringLiteral("$")), k});
        }
        return i;
    }();
    QStringList out = idx.exact.value(path);
    for (const auto &entry : idx.wild)
        if (path.startsWith(entry.prefix) && entry.pattern.match(path).hasMatch() && !out.contains(entry.key))
            out << entry.key;
    return out;
}

// Identity here is a setting path within one capture scope, not physical device lifetime.
class KernelParamsModel final : public QAbstractTableModel {
public:
    enum { SearchRole = Qt::UserRole + 1, PathRole };
    explicit KernelParamsModel(QObject *parent=nullptr) : QAbstractTableModel(parent) {}
    int rowCount(const QModelIndex &parent={}) const override { return parent.isValid()?0:int(rows_.size()); }
    int columnCount(const QModelIndex &parent={}) const override { return parent.isValid()?0:4; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation!=Qt::Horizontal || role!=Qt::DisplayRole) return {};
        switch(section) {
        case 0:return QCoreApplication::translate("KernelParamsPage","Setting");
        case 1:return QCoreApplication::translate("KernelParamsPage","Value");
        case 2:return QCoreApplication::translate("KernelParamsPage","Writable");
        case 3:return QCoreApplication::translate("KernelParamsPage","Centurion knob");
        default:return {};
        }
    }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row()<0 || index.row()>=rowCount() || index.column()<0 || index.column()>=4) return {};
        const auto &r=rows_[std::size_t(index.row())];
        if (role==PathRole) return r.path;
        if (role==SearchRole) return r.path+QLatin1Char('\n')+r.value+QLatin1Char('\n')+keys(r).join(QLatin1Char(' '));
        if (role==Qt::ToolTipRole && index.column()==1) return r.value;
        if (index.column()==3 && (role==Qt::DisplayRole || role==Qt::ToolTipRole)) return knobText(keys(r), role==Qt::ToolTipRole);
        if (role!=Qt::DisplayRole) return {};
        if (index.column()==0) return r.path;
        if (index.column()==1) {
            const auto newline = r.value.indexOf(QLatin1Char('\n'));
            return newline < 0 ? r.value : r.value.left(newline) + QStringLiteral(" …");
        }
        return r.writable?QCoreApplication::translate("KernelParamsPage","yes"):QString();
    }
    bool matches(int sourceRow, const QString &needle) const {
        if (sourceRow < 0 || sourceRow >= rowCount()) return false;
        if (needle.isEmpty()) return true;
        const auto &r = rows_[std::size_t(sourceRow)];
        // Most searches match the path/value without allocating a combined
        // string or executing any wildcard regular expressions.
        if (r.path.contains(needle, Qt::CaseInsensitive) || r.value.contains(needle, Qt::CaseInsensitive)) return true;
        return keys(r).join(QLatin1Char(' ')).contains(needle, Qt::CaseInsensitive);
    }
    QModelIndex byPath(const QString &path) const {
        const auto it=std::lower_bound(rows_.begin(),rows_.end(),path,[](const Row &r,const QString &p){return r.path<p;});
        return it!=rows_.end() && it->path==path?index(int(it-rows_.begin()),0):QModelIndex{};
    }
    void clear() { if(rows_.empty()) return; beginResetModel();rows_.clear();endResetModel(); }
    // Reject malformed or ambiguous captures before altering the previous view.
    bool replace(const QJsonArray &entries) {
        if(entries.size()>65000) return false;
        std::vector<Row> next; next.reserve(std::size_t(entries.size()));
        for(const auto &v:entries) {
            if(!v.isObject()) return false;
            const auto o=v.toObject(); const auto p=o.value(QStringLiteral("p")), val=o.value(QStringLiteral("v")), w=o.value(QStringLiteral("w"));
            if(!p.isString() || !val.isString() || !w.isBool() || p.toString().isEmpty()) return false;
            next.push_back({p.toString(),val.toString(),w.toBool(),false,{}});
        }
        std::sort(next.begin(),next.end(),[](const Row&a,const Row&b){return a.path<b.path;});
        std::vector<QString> oldKeys,newKeys;
        oldKeys.reserve(rows_.size());newKeys.reserve(next.size());
        for(const auto &r:rows_) oldKeys.push_back(r.path);
        for(const auto &r:next) newKeys.push_back(r.path);
        const auto edits=incrementalrows::plan(oldKeys,newKeys);
        if(!edits.valid) return false;
        // Avoid pathological quadratic shifts for highly fragmented replacements.
        // Ordinary value-only and small structural updates never reset the model.
        if(edits.remove.size()+edits.insert.size()>128) {
            beginResetModel();rows_=std::move(next);endResetModel();return true;
        }
        for(auto it=edits.remove.rbegin();it!=edits.remove.rend();++it) {
            beginRemoveRows({},int(it->first),int(it->first+it->count-1));
            rows_.erase(rows_.begin()+it->first,rows_.begin()+it->first+it->count);endRemoveRows();
        }
        for(const auto &r:edits.insert) {
            beginInsertRows({},int(r.first),int(r.first+r.count-1));
            rows_.insert(rows_.begin()+r.first,next.begin()+r.first,next.begin()+r.first+r.count);endInsertRows();
        }
        int firstChanged = -1, lastChanged = -1;
        for(std::size_t i=0;i<next.size();++i) {
            if(rows_[i].value==next[i].value && rows_[i].writable==next[i].writable) continue;
            rows_[i].value=std::move(next[i].value);
            rows_[i].writable=next[i].writable;
            if (firstChanged < 0) firstChanged = int(i);
            lastChanged = int(i);
        }
        // One notification for the changed span avoids a proxy resort per row
        // when thousands of counters change on a full /sys refresh.
        if (firstChanged >= 0)
            Q_EMIT dataChanged(index(firstChanged, 0), index(lastChanged, 2),
                               {Qt::DisplayRole, Qt::ToolTipRole, SearchRole});
        return true;
    }
private:
    static QString label(const QString &key) {
        for (const auto &e : tuningnavigation::entries)
            if (key == QLatin1String(e.key)) return QCoreApplication::translate("OptimizationLabels", e.label);
        return key;
    }
    // Display: the knob's label (+N when several knobs write the same file). Tooltip: every key and label.
    static QString knobText(const QStringList &keys, bool tip) {
        if (keys.isEmpty()) return {};
        if (tip) {
            QStringList lines;
            for (const QString &k : keys) lines << QStringLiteral("%1 — %2").arg(k, label(k));
            return lines.join(QLatin1Char('\n'));
        }
        if (keys.size() > 1 && keys.first().startsWith(QLatin1String("sched.feat_")))
            return QCoreApplication::translate("KernelParamsPage", "%n scheduler feature bits", nullptr, int(keys.size()));
        return keys.size() == 1 ? label(keys.first()) : QStringLiteral("%1 (+%2)").arg(label(keys.first())).arg(keys.size() - 1);
    }
    struct Row {
        QString path, value;
        bool writable;
        mutable bool keysReady = false;
        mutable QStringList knobKeys;
    };
    static const QStringList &keys(const Row &row) {
        if (!row.keysReady) {
            row.knobKeys = knobsForPath(row.path);
            row.keysReady = true;
        }
        return row.knobKeys;
    }
    std::vector<Row> rows_;
};

// Source rows are already ordered by path. Avoid repeatedly materializing
// QVariant strings for comparisons in the default sort and for filtering.
class KernelParamsProxy final : public QSortFilterProxyModel {
public:
    explicit KernelParamsProxy(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {}
    void setNeedle(const QString &needle) {
        if (needle_ == needle) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        needle_ = needle;
        endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
        needle_ = needle;
        invalidateFilter();
#endif
    }
protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &parent) const override {
        Q_UNUSED(parent);
        const auto *model = static_cast<const KernelParamsModel *>(sourceModel());
        return model && model->matches(sourceRow, needle_);
    }
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override {
        if (left.column() == 0 && right.column() == 0) return left.row() < right.row();
        return QSortFilterProxyModel::lessThan(left, right);
    }
private:
    QString needle_;
};
