// The Execution Log of the scenes: this run's steps, the saved ones and what game launches did.
#include "diagsources.h"
#include "scenestab.h"
#include "theme.h"

#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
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
#include <cerrno>
#include <memory>
#include <optional>
#include <sys/stat.h>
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
    using StepEvent = SceneTabState::StepEvent;
    // Atomic replacements of the same length can share a millisecond timestamp.
    struct Stamp {
        quint64 device = 0, inode = 0;
        qint64 size = 0, seconds = 0, nanos = 0;
        bool operator==(const Stamp &) const = default;
    };
    struct History {
        QList<QList<StepEvent>> archived;
        QList<StepEvent> games;
        QList<Stamp> logs;
        std::optional<Stamp> game;
        bool logsChanged = false, gameChanged = false, retry = false;
    };
    // No widget references cross the thread boundary. Reuse each source
    // independently, retaining the last good snapshot on a transient failure.
    const auto load = [gameHistory](const History &previous, const auto &stopped) {
        History result;
        const auto stamp = [](const QString &path) -> std::optional<Stamp> {
            struct stat st{};
            if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
                if (errno == ENOENT) return Stamp{};
                return std::nullopt;
            }
            if (!S_ISREG(st.st_mode)) return std::nullopt;
            return Stamp{quint64(st.st_dev), quint64(st.st_ino), qint64(st.st_size),
                         qint64(st.st_mtim.tv_sec), qint64(st.st_mtim.tv_nsec)};
        };
        if (stopped()) return result;
        const auto log = diagsrc::savedLogPath(diagsrc::SavedLog::SceneTransactions);
        const auto current = stamp(log), rotated = stamp(log + QStringLiteral(".1"));
        if (current && rotated) result.logs = {*current, *rotated};
        else result.retry = true;
        if (!result.logs.isEmpty() && result.logs != previous.logs) {
            QList<QJsonObject> recent;
            const auto coverage = diagsrc::scanSavedLog(diagsrc::SavedLog::SceneTransactions, 512LL << 10,
                [&](const QString &line, bool) {
                    const auto record = QJsonDocument::fromJson(line.toUtf8()).object();
                    const auto id = record["transaction_id"].toString();
                    if (id.isEmpty() || !record["t"].isDouble()) return false;
                    recent.append(record);
                    // Up to 200 live events can shadow saved transactions.
                    if (recent.size() > 300) recent.removeFirst();
                    return true;
                }, {}, stopped);
            result.logsChanged = std::none_of(coverage.begin(), coverage.end(), [](const auto &file) {
                return file.state == diagsrc::LogFileState::Unreadable;
            });
            if (!result.logsChanged) {
                result.retry = true;
                // On first open show whichever file was readable. Do not
                // replace a complete cached archive with a partial scan.
                if (previous.logs.isEmpty() && previous.archived.isEmpty() && !recent.isEmpty()) {
                    result.logsChanged = true;
                    result.logs.clear();
                } else recent.clear();
            }
            for (const auto &record : std::as_const(recent)) {
                if (stopped()) return result;
                const auto id = record["transaction_id"].toString();
                const auto scene = record["scene"].toString();
                const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
                auto &transaction = result.archived.emplaceBack();
                // A deferred GPU completion is a component event, not a second scene apply.
                if (!record["event"].toString().startsWith(QLatin1String("deferred_")))
                    transaction.append(StepEvent{time, id, scene, {}, record["outcome"].toString(), record["trigger"].toString()});
                for (const auto &value : record["components"].toArray()) {
                    const auto component = value.toObject();
                    transaction.append(StepEvent{time, id, scene, component["step"].toString(),
                                            component["state"].toString(), component["detail"].toString()});
                }
                if (transaction.isEmpty()) result.archived.removeLast();
            }
        }
        if (stopped()) return result;
        result.game = stamp(gameHistory);
        if (!result.game) { result.retry = true; return result; }
        if (result.game != previous.game) {
            if (*result.game == Stamp{}) {
                result.gameChanged = true;
                return result;
            }
            const auto data = diagsrc::readRecord(gameHistory, 256 * 1024);
            const auto document = data ? QJsonDocument::fromJson(*data) : QJsonDocument{};
            if (!document.isArray()) { result.retry = true; return result; }
            result.gameChanged = true;
            const auto records = document.array();
            QHash<QByteArray, int> duplicates;
            for (qsizetype i = std::max<qsizetype>(0, records.size() - 100); i < records.size(); ++i) {
                if (stopped()) return result;
                const auto record = records.at(i).toObject();
                const auto phase = record["phase"].toString();
                if (!record["ok"].isBool() || !record["t"].isDouble()) continue;
                const auto time = QDateTime::fromSecsSinceEpoch(record["t"].toInteger()).toString(Qt::ISODate);
                const auto reason = record["reason"].toString().section('/', 0, 0);
                const auto rule = record["reason"].toString().section('/', 1, 1);
                QString source;
                if (phase == "enter") source = tr("Game Launch · game start");
                else if (phase == "PRE" || phase == "POST") source = QStringLiteral("Game Launch · ") + phase;
                else if (phase != "return") continue;
                else if (reason == "pre_failed") source = tr("Game Launch · start failed, reverting scene");
                else if (reason == "orphan") source = tr("Game Launch · launcher gone, no POST");
                else if (reason == "post") source = tr("Game Launch · last game closed");
                else source = tr("Game Launch · scene restored (reason unknown)");
                if (rule == "on_ac") source += tr(" · AC power");
                if (rule == "on_battery") source += tr(" · battery power");
                if (rule == "before_game") source += tr(" · previous scene");
                const auto scene = record["scene"].toString();
                const auto from = record["from"].toString();
                if (!from.isEmpty()) source += QStringLiteral(" · %1 → %2").arg(from, scene);
                const auto pid = record["owner_pid"].toInteger();
                if (pid > 0) source += QStringLiteral(" · PID %1").arg(pid);
                const auto detail = record["detail"].toString();
                if (!detail.isEmpty()) source += QStringLiteral(" · ") + detail;
                // Array indices shift as old events roll off the history.
                const auto hash = QCryptographicHash::hash(QJsonDocument(record).toJson(QJsonDocument::Compact),
                                                           QCryptographicHash::Sha256).toHex();
                const auto id = QStringLiteral("game-launch-%1-%2").arg(QString::fromLatin1(hash)).arg(duplicates[hash]++);
                result.games.append(StepEvent{time, id, scene, {}, record["ok"].toBool() ? QStringLiteral("returned_unverified") : QStringLiteral("partial"), source});
                for (const auto &v : record["steps"].toArray()) {
                    const auto part = v.toObject();
                    if (!part["ok"].isBool() || part["step"].toString().isEmpty()) continue;
                    const auto stepResult = !part["ok"].toBool() ? QStringLiteral("failed")
                        : part["skipped"].toBool() ? QStringLiteral("skipped")
                        : part["pending"].toBool() ? QStringLiteral("deferred_pending") : QStringLiteral("returned_unverified");
                    result.games.append(StepEvent{time, id, scene, part["step"].toString(), stepResult, part["detail"].toString()});
                }
            }
        }
        return result;
    };
    History cache;
    // Only expanded groups need child widgets. The detail pane keeps the full
    // text even when the visible row uses a short single-line preview.
    QHash<QTreeWidgetItem *, QList<QPair<StepEvent, QString>>> pending;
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
        QList<StepEvent> events;
        if (!gameOnly->isChecked()) {
            events = state_->history_;
            // The live list keeps the last 200 events: a transaction whose start fell off it is
            // incomplete there, so its saved record is shown instead.
            QSet<QString> liveStarted, saved;
            for (const auto &event : std::as_const(events)) if (event.state == "started") liveStarted.insert(event.id);
            for (const auto &transaction : cache.archived) saved.insert(transaction.constFirst().id);
            events.removeIf([&](const StepEvent &event) { return saved.contains(event.id) && !liveStarted.contains(event.id); });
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
        std::stable_sort(events.begin(), events.end(), [](const StepEvent &a, const StepEvent &b) {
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
    connect(&poll, &QTimer::timeout, &watcher, [&watcher, &cache, load] {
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
        reader->start([promise, load, previous = cache] {
            const auto stopped = [&promise] { return promise->isCanceled(); };
            if (!stopped()) promise->addResult(load(previous, stopped));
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
