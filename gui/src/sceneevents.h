#pragma once
// What the Execution Log of the scenes shows: one line per step of an apply, from this run, from the saved
// transactions and from the game launches. No widgets: load() runs on a thread of its own.
#include <QHash>
#include <QList>
#include <QString>

#include <functional>
#include <optional>

namespace sceneevents {

/// `step` is empty for the outcome of the whole transaction `id`.
struct Event { QString time, id, scene, step, state, detail; };
// Atomic replacements of the same length can share a millisecond timestamp.
struct Stamp {
    quint64 device = 0, inode = 0;
    qint64 size = 0, seconds = 0, nanos = 0;
    bool operator==(const Stamp &) const = default;
};
struct History {
    QList<QList<Event>> archived;
    QList<Event> games;
    QList<Stamp> logs;
    std::optional<Stamp> game;
    bool logsChanged = false, gameChanged = false, retry = false;
};

/// Reuses each source independently, retaining the last good snapshot on a transient failure.
History load(const QString &gameHistory, const History &previous, const std::function<bool()> &stopped);

/// One list by time: this run's steps, up to 100 saved transactions that are not in them, and the game launches.
/// The live list keeps the last 200 events: a transaction whose start fell off it is incomplete there, so its
/// saved record is taken instead.
QList<Event> merged(QList<Event> live, const QList<QList<Event>> &archived, const QList<Event> &games);

/// The saved initial receipt can say "pending" even when a later component event completed. What came of such
/// transactions, by id; those still waiting, and those whose receipt already says more, are left out.
enum class Later { Partial, Returned };
QHash<QString, Later> laterOutcomes(const QList<Event> &events);

}  // namespace sceneevents
