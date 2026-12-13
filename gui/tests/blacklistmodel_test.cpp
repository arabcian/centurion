// BlacklistModel: the Rules tab's blacklist tree. Same rows and order as the former QTreeWidget build,
// group text and roles, selection/expansion restore by label and address, and a large list.
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/blacklistmodel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QItemSelectionModel>
#include <QTreeView>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QString text(const QModelIndex &i) { return i.data(Qt::DisplayRole).toString(); }

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    BlacklistModel m;
    CHECK(m.rowCount() == 0);

    // Single entries and groups interleave in the order of first appearance.
    const QStringList list{"1.1.1.1", "10.0.0.0/8", "2.2.2.2", "fe80::1", "10.1.0.0/16", "3.3.3.3"};
    const QJsonObject labels{{"10.0.0.0/8", "lan"}, {"10.1.0.0/16", "lan"}, {"fe80::1", "v6 tests"}, {"9.9.9.9", "unused"}};
    m.reset(list, labels);
    CHECK(m.rowCount() == 5);
    CHECK(text(m.index(0, 0)) == "1.1.1.1");
    CHECK(text(m.index(1, 0)) == "lan  (2)");
    CHECK(m.index(1, 0).data(BlacklistModel::GroupRole).toString() == "lan");
    CHECK(m.index(1, 0).data(BlacklistModel::EntryRole).toString().isEmpty());
    CHECK(m.index(1, 0).data(Qt::FontRole).value<QFont>().bold());
    CHECK(text(m.index(2, 0)) == "2.2.2.2");
    CHECK(text(m.index(3, 0)) == "v6 tests  (1)");
    CHECK(text(m.index(4, 0)) == "3.3.3.3");
    CHECK(m.index(0, 0).data(BlacklistModel::EntryRole).toString() == "1.1.1.1");
    CHECK(m.index(0, 0).data(BlacklistModel::GroupRole).toString().isEmpty());
    const QModelIndex lan = m.index(1, 0);
    CHECK(m.hasChildren(lan) && m.rowCount(lan) == 2 && !m.hasChildren(m.index(0, 0)));
    CHECK(text(m.index(0, 0, lan)) == "10.0.0.0/8" && text(m.index(1, 0, lan)) == "10.1.0.0/16");
    CHECK(m.parent(m.index(1, 0, lan)) == lan);
    CHECK(!m.index(2, 0, lan).isValid() && !m.index(5, 0).isValid() && !m.index(0, 1).isValid());

    // Restoring by label and address after a reset that moved rows.
    CHECK(m.groupsNamed({"v6 tests", "gone"}) == QModelIndexList{m.index(3, 0)});
    QItemSelection sel = m.rowsMatching({"lan"}, {"3.3.3.3", "10.1.0.0/16", "missing"});
    CHECK(sel.size() == 3);
    CHECK(sel.contains(m.index(1, 0)) && sel.contains(m.index(4, 0)) && sel.contains(m.index(1, 0, lan)));
    CHECK(m.rowsMatching({}, {}).isEmpty());

    // A view keeps working across resets; selection restored by rowsMatching.
    QTreeView view;
    view.setModel(&m);
    view.setSelectionMode(QAbstractItemView::ExtendedSelection);
    view.show();
    QCoreApplication::processEvents();
    int resets = 0;
    QObject::connect(&m, &QAbstractItemModel::modelReset, [&resets] { ++resets; });
    m.reset(QStringList{"4.4.4.4"} + list, labels);
    CHECK(resets == 1);
    for (const QModelIndex &g : m.groupsNamed({"lan"})) view.setExpanded(g, true);
    view.selectionModel()->select(m.rowsMatching({}, {"4.4.4.4", "10.0.0.0/8"}), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    CHECK(view.isExpanded(m.index(2, 0)));
    CHECK(view.selectionModel()->selectedRows().size() == 2);
    m.reset({}, {});
    CHECK(m.rowCount() == 0 && view.selectionModel()->selectedRows().isEmpty());

    // 0 / 10k / 100k entries, unlabeled and mixed: one row object per visible row only.
    for (const int n : {0, 10000, 100000}) {
        QStringList big;
        QJsonObject lab;
        for (int i = 0; i < n; ++i) {
            big << QStringLiteral("10.%1.%2.%3").arg(i / 65536).arg(i / 256 % 256).arg(i % 256);
            if (i % 3 == 0) lab.insert(big.last(), QStringLiteral("group %1").arg(i % 7));
        }
        QElapsedTimer t;
        t.start();
        m.reset(big, {});
        CHECK(m.rowCount() == n);
        m.reset(big, lab);
        const int grouped = (n + 2) / 3;
        CHECK(m.rowCount() == n - grouped + (n ? 7 : 0));
        int children = 0;
        for (int r = 0; r < m.rowCount(); ++r) children += m.rowCount(m.index(r, 0));
        CHECK(children == grouped);
        std::printf("%d entries: two resets and a walk in %lld ms\n", n, static_cast<long long>(t.elapsed()));
    }

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
