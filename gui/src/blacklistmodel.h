#pragma once
// Health → Network → Rules: the blacklist as a tree model. Entries banned together (same label) sit
// under one group row; the rest are top-level rows, in the order the helper lists them. The model holds
// the address list itself (implicitly shared with the page's copy) and row indices per group: no object
// per address, and the view asks only for the rows it paints.
#include <QAbstractItemModel>
#include <QFont>
#include <QHash>
#include <QItemSelection>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QStringList>

class BlacklistModel : public QAbstractItemModel {
public:
    enum Roles { GroupRole = Qt::UserRole + 1, EntryRole = Qt::UserRole + 3 };

    using QAbstractItemModel::QAbstractItemModel;

    /// Replaces the contents (one model reset). `entries` is kept as is: share it with the caller's list.
    void reset(const QStringList &entries, const QJsonObject &labels) {
        beginResetModel();
        entries_ = entries;
        groups_.clear();
        top_.clear();
        QHash<QString, int> byLabel;
        for (int i = 0; i < entries_.size(); ++i) {
            const QString label = labels.value(entries_.at(i)).toString();
            if (label.isEmpty()) { top_.append(Top{i, -1}); continue; }
            auto g = byLabel.constFind(label);
            if (g == byLabel.cend()) {
                g = byLabel.insert(label, int(groups_.size()));
                groups_.append(Group{label, {}, int(top_.size())});
                top_.append(Top{-1, *g});
            }
            groups_[*g].rows.append(i);
        }
        endResetModel();
    }

    /// Group rows whose label is in `labels`.
    QModelIndexList groupsNamed(const QSet<QString> &labels) const {
        QModelIndexList out;
        for (const Group &g : groups_)
            if (labels.contains(g.label)) out.append(createIndex(g.topRow, 0, quintptr(0)));
        return out;
    }
    /// Group rows named in `labels` and entry rows listed in `entries`, in one pass.
    QItemSelection rowsMatching(const QSet<QString> &labels, const QSet<QString> &entries) const {
        QItemSelection out;
        if (labels.isEmpty() && entries.isEmpty()) return out;
        auto add = [&out](const QModelIndex &i) { out.select(i, i); };
        for (int t = 0; t < top_.size(); ++t) {
            const Top &top = top_.at(t);
            if (top.entry >= 0) {
                if (entries.contains(entries_.at(top.entry))) add(createIndex(t, 0, quintptr(0)));
                continue;
            }
            const Group &g = groups_.at(top.group);
            if (labels.contains(g.label)) add(createIndex(t, 0, quintptr(0)));
            for (int r = 0; r < g.rows.size(); ++r)
                if (entries.contains(entries_.at(g.rows.at(r)))) add(createIndex(r, 0, quintptr(top.group) + 1));
        }
        return out;
    }

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override {
        if (column != 0 || row < 0) return {};
        if (!parent.isValid()) return row < top_.size() ? createIndex(row, 0, quintptr(0)) : QModelIndex();
        if (parent.internalId() != 0) return {};
        const int g = top_.at(parent.row()).group;
        if (g < 0 || row >= groups_.at(g).rows.size()) return {};
        return createIndex(row, 0, quintptr(g) + 1);
    }
    QModelIndex parent(const QModelIndex &child) const override {
        if (!child.isValid() || child.internalId() == 0) return {};
        return createIndex(groups_.at(int(child.internalId() - 1)).topRow, 0, quintptr(0));
    }
    int rowCount(const QModelIndex &parent = {}) const override {
        if (!parent.isValid()) return int(top_.size());
        if (parent.internalId() != 0) return 0;
        const int g = top_.at(parent.row()).group;
        return g < 0 ? 0 : int(groups_.at(g).rows.size());
    }
    int columnCount(const QModelIndex & = {}) const override { return 1; }
    bool hasChildren(const QModelIndex &parent = {}) const override { return rowCount(parent) > 0; }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid()) return {};
        int entry = -1, group = -1;
        if (index.internalId() != 0) entry = groups_.at(int(index.internalId() - 1)).rows.at(index.row());
        else if (top_.at(index.row()).entry >= 0) entry = top_.at(index.row()).entry;
        else group = top_.at(index.row()).group;
        if (group >= 0) {
            const Group &g = groups_.at(group);
            if (role == Qt::DisplayRole) return QStringLiteral("%1  (%2)").arg(g.label).arg(g.rows.size());
            if (role == GroupRole) return g.label;
            if (role == Qt::FontRole) { QFont f; f.setBold(true); return f; }
            return {};
        }
        if (role == Qt::DisplayRole || role == EntryRole) return entries_.at(entry);
        return {};
    }

private:
    struct Top { int entry; int group; };                   // one of the two is -1
    struct Group { QString label; QList<int> rows; int topRow; };
    QStringList entries_;
    QList<Group> groups_;
    QList<Top> top_;
};
