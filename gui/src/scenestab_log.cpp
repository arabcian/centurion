// The Execution Log of the scenes: this run's steps, the saved ones and what game launches did.
#include "diagsources.h"
#include "sceneevents.h"
#include "scenestab.h"
#include "theme.h"

#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPromise>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <utility>

void ScenesTab::showExecutionLog() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("sceneExecution")); dlg.setWindowTitle(tr("Scene Execution")); dlg.resize(760, 450);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Actual transaction callbacks. A successful helper response is not independent hardware readback."));
    hint->setWordWrap(true); layout->addWidget(hint);
    auto *filters = new QHBoxLayout;
    auto *all = new QCheckBox(tr("Show all events")); filters->addWidget(all);
    auto *gameOnly = new QCheckBox(tr("Game Launch only")); filters->addWidget(gameOnly);
    filters->addStretch(); layout->addLayout(filters);
    auto *tree = new QTreeWidget; tree->setColumnCount(4);
    tree->setHeaderLabels({tr("Time / Scene"),tr("Step"),tr("Result"),tr("Details")});
    tree->setAlternatingRowColors(true); tree->header()->setSectionResizeMode(QHeaderView::Interactive);
    tree->header()->resizeSection(0,210); tree->header()->resizeSection(1,130); tree->header()->resizeSection(2,180); tree->header()->setStretchLastSection(true);
    layout->addWidget(tree,1);
    auto *detail = new QPlainTextEdit; detail->setReadOnly(true); detail->setMaximumHeight(130); layout->addWidget(detail);
    connect(tree,&QTreeWidget::currentItemChanged,&dlg,[detail](QTreeWidgetItem *it,QTreeWidgetItem *){detail->setPlainText(it?it->data(0,Qt::UserRole).toString():QString());});
    const QString gameHistory = diagsrc::stateDir() + QStringLiteral("/game-scenes.json");
    tree->setUniformRowHeights(true);
    detail->setLineWrapMode(QPlainTextEdit::NoWrap);
    using namespace sceneevents;
    History cache;
    // Only expanded groups need child widgets. The detail pane keeps the full
    // text even when the visible row uses a short single-line preview.
    QHash<QTreeWidgetItem *, QList<QPair<Event, QString>>> pending;
    QFutureWatcher<History> watcher;
    connect(tree, &QTreeWidget::itemExpanded, &watcher, [&pending](QTreeWidgetItem *group) {
        const auto rows = pending.take(group);
        for (const auto &row : rows) {
            const auto &e = row.first;
            auto *item = new QTreeWidgetItem(group, {e.time.section('T', 1), scenes::stepLabel(e.step), row.second, e.detail.left(256).section('\n', 0, 0)});
            item->setToolTip(3, e.detail);
            item->setData(0, Qt::UserRole, e.detail);
            if (e.state == "failed" || e.state == "approval_required" || e.state == "restore_failed" || e.state == "deferred_failed")
                item->setForeground(2, QColor(theme::DANGER));
        }
    });
    QTimer redraw;
    redraw.setSingleShot(true);
    redraw.setInterval(75);
    const auto refresh = [this, tree, all, gameOnly, &cache, &redraw, &pending] {
        redraw.stop();
        QSet<QString> expanded;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            const auto *item = tree->topLevelItem(i);
            if (item->isExpanded()) expanded.insert(item->toolTip(0));
        }
        auto *selected = tree->currentItem();
        auto *parent = selected && selected->parent() ? selected->parent() : selected;
        const auto selectedId = parent ? parent->toolTip(0) : QString{};
        const auto selectedStep = selected && selected != parent ? selected->text(1) : QString{};
        const auto selectedTime = selected ? selected->text(0) : QString{};
        const auto selectedDetail = selected ? selected->data(0, Qt::UserRole) : QVariant{};
        const auto scroll = tree->verticalScrollBar()->value();
        const bool initial = tree->topLevelItemCount() == 0;
        pending.clear();
        QList<Event> events;
        if (!gameOnly->isChecked()) {
            events = state_->history_;
            // The live list keeps the last 200 events: a transaction whose start fell off it is
            // incomplete there, so its saved record is shown instead.
            QSet<QString> liveStarted, saved;
            for (const auto &event : std::as_const(events)) if (event.state == "started") liveStarted.insert(event.id);
            for (const auto &transaction : cache.archived) saved.insert(transaction.constFirst().id);
            events.removeIf([&](const Event &event) { return saved.contains(event.id) && !liveStarted.contains(event.id); });
            QSet<QString> liveIds;
            for (const auto &event : std::as_const(events)) liveIds.insert(event.id);
            qsizetype start = cache.archived.size();
            int remaining = 100;
            while (start > 0 && remaining > 0) {
                if (!liveIds.contains(cache.archived.at(--start).constFirst().id)) --remaining;
            }
            for (; start < cache.archived.size(); ++start) {
                const auto &transaction = cache.archived.at(start);
                if (!liveIds.contains(transaction.constFirst().id)) events.append(transaction);
            }
        }
        events.append(cache.games);
        // All three sources use local Qt::ISODate with second resolution.
        // Compare the fixed-width timestamps directly, preserving step order.
        std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
            return a.time < b.time;
        });
        QHash<QString, QTreeWidgetItem *> groups;
        QList<QTreeWidgetItem *> roots;
        QHash<QString, QString> labels;
        QHash<QString, QString> terminalStates;
        QHash<QString, QHash<QString, QString>> deferredStates;
        for (const auto &e : std::as_const(events)) {
            // Keep the latest disposition for each deferred component even
            // if the user's filter hides an intermediate event.
            if (e.step.isEmpty()) terminalStates.insert(e.id, e.state);
            else if (e.state.startsWith(QLatin1String("deferred_")))
                deferredStates[e.id].insert(e.step, e.state);
            const bool routine = e.state == "not_needed" || e.state == "running" || e.state == "returned_ok"
                || e.state == "deferred_running" || e.state == "restoring" || e.state == "restore_returned_ok";
            if (!all->isChecked() && routine) continue;
            auto *group = groups.value(e.id, nullptr);
            if (!group) {
                group = new QTreeWidgetItem(QStringList{e.time + QStringLiteral("  ·  ") + e.scene});
                group->setToolTip(0, e.id);
                group->setData(0, Qt::UserRole, e.id);
                groups.insert(e.id, group);
                roots.append(group);
            }
            if (!labels.contains(e.state)) {
                const bool unverified = e.state == "returned_ok" || e.state == "returned_unverified" || e.state == "deferred_returned_unverified";
                labels.insert(e.state, unverified ? tr("Returned (not verified)") : scenes::outcomeLabel(e.state));
            }
            const QString label = labels.value(e.state);
            if (e.step.isEmpty()) {
                group->setText(2, label);
                if (!e.detail.isEmpty()) {
                    group->setText(3, e.detail.left(256));
                    group->setData(0, Qt::UserRole, e.detail);
                }
                if (e.state == "partial" || e.state == "partial_rollback" || e.state == "interrupted")
                    group->setForeground(2, QColor(theme::WARN));
            } else {
                group->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
                pending[group].append(qMakePair(e, label));
            }
        }
        // The saved initial receipt can say "pending" even when a later
        // component event completed. Reflect its final disposition in
        // the group heading as well as the expanded component rows.
        for (auto it = deferredStates.cbegin(); it != deferredStates.cend(); ++it) {
            auto *group = groups.value(it.key());
            if (!group) continue;
            const auto original = terminalStates.value(it.key());
            if (original != QLatin1String("deferred_pending") && original != QLatin1String("returned_unverified")) continue;
            bool failure = false, waiting = false;
            for (const auto &state : it.value()) {
                failure |= state == QLatin1String("deferred_failed") || state == QLatin1String("deferred_skipped")
                        || state == QLatin1String("deferred_superseded");
                waiting |= state == QLatin1String("deferred_pending") || state == QLatin1String("deferred_running");
            }
            if (failure) {
                group->setText(2, scenes::outcomeLabel(QStringLiteral("partial")));
                group->setForeground(2, QColor(theme::WARN));
            } else if (!waiting) {
                group->setText(2, tr("Returned (not verified)"));
            }
        }
        tree->setUpdatesEnabled(false);
        tree->clear();
        tree->addTopLevelItems(roots);
        for (const auto &id : std::as_const(expanded))
            if (auto *group = groups.value(id)) group->setExpanded(true);
        if (initial && !roots.isEmpty()) roots.constLast()->setExpanded(true);
        if (auto *group = groups.value(selectedId)) {
            auto *target = group;
            if (!selectedStep.isEmpty()) {
                for (int i = 0; i < group->childCount(); ++i) {
                    auto *row = group->child(i);
                    if (row->text(1) == selectedStep && row->text(0) == selectedTime
                        && row->data(0, Qt::UserRole) == selectedDetail) { target = row; break; }
                }
            }
            tree->setCurrentItem(target);
        }
        if (!initial) tree->verticalScrollBar()->setValue(scroll);
        tree->setUpdatesEnabled(true);
    };
    QTimer poll;
    poll.setSingleShot(true);
    connect(&poll, &QTimer::timeout, &watcher, [&watcher, &cache, gameHistory] {
        auto promise = std::make_shared<QPromise<History>>();
        promise->start();
        watcher.setFuture(promise->future());
        // Health sweeps, SMART probes and other blocking jobs share the global pool. Queued
        // behind them this ~5 ms read waited for seconds. One private thread also keeps a
        // cancelled read of a closed window from overlapping the next one.
        static QThreadPool *const reader = [] {
            auto *pool = new QThreadPool(QCoreApplication::instance());
            pool->setMaxThreadCount(1);
            return pool;
        }();
        reader->start([promise, gameHistory, previous = cache] {
            const auto stopped = [&promise] { return promise->isCanceled(); };
            if (!stopped()) promise->addResult(load(gameHistory, previous, stopped));
            promise->finish();
        });
    });
    connect(&watcher, &QFutureWatcher<History>::finished, &watcher, [&] {
        if (watcher.isCanceled()) return;
        const auto snapshot = watcher.result();
        if (snapshot.logsChanged) {
            cache.logs = snapshot.logs;
            cache.archived = snapshot.archived;
        }
        if (snapshot.gameChanged) {
            cache.game = snapshot.game;
            cache.games = snapshot.games;
        }
        if (snapshot.gameChanged || (snapshot.logsChanged && !gameOnly->isChecked())) refresh();
        poll.start(snapshot.retry ? 5000 : 1000);
    });
    connect(&redraw, &QTimer::timeout, &watcher, refresh);
    connect(gameOnly, &QCheckBox::toggled, &watcher, refresh);
    connect(all, &QCheckBox::toggled, &watcher, refresh);
    const auto schedule = [&redraw, gameOnly] { if (!gameOnly->isChecked() && !redraw.isActive()) redraw.start(); };
    connect(eng_, &SceneEngine::transactionState, &watcher, schedule);
    connect(eng_, &SceneEngine::finished, &watcher, schedule);
    poll.start(0);
    if (!state_->history_.isEmpty()) redraw.start();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    dlg.exec();
    watcher.cancel();
}
