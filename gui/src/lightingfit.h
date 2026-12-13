#pragma once
// Fitting a profile into the controller's one 960-byte report. Only static single-colour effects are
// merged, and only where the merge cannot change what a key shows through effect order: the keys that
// move must not be covered by any effect between the two. Same-colour merges change nothing on the
// keyboard; near-colour merges change the moved keys' colour and are only proposed, never applied silently.
#include "lighting.h"
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>

namespace lightingfit {

inline constexpr int MaxKeysPerEffect = 255;

/// One colour group taken into another. `from` keeps its pre-merge colour for the report.
struct Step { QColor from, into; int keys = 0, bytes = 0; };

struct Plan {
    QList<lighting::Effect> effects;
    QList<Step> steps;
    QList<int> changedKeys;  // keys whose colour differs from the original draft
    int bytesSaved = 0;
    bool fits = false;
};

inline bool solid(const lighting::Effect &e) {
    return e.type == lighting::Static && e.colorMode == lighting::ColorList && e.colors.size() == 1 && !e.allKeys()
        && !e.keys.isEmpty();
}

/// Redmean-weighted distance: close to how far apart two colours look, cheap, no colour-space conversion.
inline double distance(const QColor &a, const QColor &b) {
    const double r = (a.red() + b.red()) / 2.0, dr = a.red() - b.red(), dg = a.green() - b.green(), db = a.blue() - b.blue();
    return std::sqrt((2 + r / 256) * dr * dr + 4 * dg * dg + (2 + (255 - r) / 256) * db * db);
}

/// Whether the keys of effect `moved` may jump to the position of effect `target` (either direction)
/// without passing under or over an effect that also lights them.
inline bool clearBetween(const QList<lighting::Effect> &fx, int moved, int target) {
    const QSet<int> keys(fx[moved].keys.cbegin(), fx[moved].keys.cend());
    for (int k = std::min(moved, target) + 1; k < std::max(moved, target); ++k) {
        if (fx[k].allKeys()) return false;
        for (int key : fx[k].keys)
            if (keys.contains(key)) return false;
    }
    return true;
}

/// Effect `from` merged into effect `into`: keys appended in order, duplicates dropped. Returns bytes saved.
inline int mergeInto(QList<lighting::Effect> &fx, int from, int into) {
    const int before = lighting::encodedLen(fx);
    for (int key : fx[from].keys)
        if (!fx[into].keys.contains(key)) fx[into].keys << key;
    fx.removeAt(from);
    return before - lighting::encodedLen(fx);
}

/// Index pair (from, into) for merging effects i < j, or {-1, -1} when neither direction is safe.
/// The smaller group moves, so the larger one keeps its colour and its place.
inline std::pair<int, int> safeMerge(const QList<lighting::Effect> &fx, int i, int j) {
    // The report counts an effect's keys in one byte: a merge past 255 keys would make the list unwritable.
    QSet<int> together(fx[i].keys.cbegin(), fx[i].keys.cend());
    for (int key : fx[j].keys) together.insert(key);
    if (together.size() > MaxKeysPerEffect) return {-1, -1};
    const bool jSmaller = fx[j].keys.size() <= fx[i].keys.size();
    const int small = jSmaller ? j : i, large = jSmaller ? i : j;
    if (clearBetween(fx, small, large)) return {small, large};
    if (clearBetween(fx, large, small)) return {large, small};
    return {-1, -1};
}

/// Same-colour static effects merged wherever that is safe. Nothing changes on the keyboard.
inline int mergeSameColour(QList<lighting::Effect> &fx) {
    int saved = 0;
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < fx.size() && !again; ++i)
            for (int j = i + 1; j < fx.size() && !again; ++j) {
                if (!solid(fx[i]) || !solid(fx[j]) || fx[i].colors != fx[j].colors) continue;
                const auto [from, into] = safeMerge(fx, i, j);
                if (from < 0) continue;
                saved += mergeInto(fx, from, into);
                again = true;
            }
    }
    return saved;
}

/// The colour each key of a static effect shows (later effects paint over earlier ones).
inline QHash<int, QColor> staticColours(const QList<lighting::Effect> &fx) {
    QHash<int, QColor> out;
    for (const auto &e : fx) {
        // An all-keys effect covers every key: what was under it does not show, so it cannot count as
        // changed (it used to be listed among the keys that change colour).
        if (e.allKeys()) { out.clear(); continue; }
        for (int key : e.keys) {
            if (solid(e)) out.insert(key, e.colors.first());
            else out.remove(key);
        }
    }
    return out;
}

/// Same-colour merges first, then the closest colour pairs, one at a time, until the list fits `limit`.
inline Plan plan(const QList<lighting::Effect> &draft, int limit = lighting::REPORT_LEN) {
    Plan p;
    p.effects = draft;
    const int start = lighting::encodedLen(draft);
    if (const int same = mergeSameColour(p.effects); same > 0) p.steps.append({QColor(), QColor(), 0, same});
    while (lighting::encodedLen(p.effects) > limit) {
        double best = std::numeric_limits<double>::infinity();
        int bestFrom = -1, bestInto = -1, bestKeys = 0;
        for (int i = 0; i < p.effects.size(); ++i)
            for (int j = i + 1; j < p.effects.size(); ++j) {
                if (!solid(p.effects[i]) || !solid(p.effects[j])) continue;
                const auto [from, into] = safeMerge(p.effects, i, j);
                if (from < 0) continue;
                const double d = distance(p.effects[from].colors.first(), p.effects[into].colors.first());
                const int keys = int(p.effects[from].keys.size());
                if (d < best || (d == best && keys < bestKeys)) { best = d; bestFrom = from; bestInto = into; bestKeys = keys; }
            }
        if (bestFrom < 0) break;  // nothing left that can be merged safely
        const QColor from = p.effects[bestFrom].colors.first(), into = p.effects[bestInto].colors.first();
        p.steps.append({from, into, bestKeys, mergeInto(p.effects, bestFrom, bestInto)});
    }
    const auto before = staticColours(draft), after = staticColours(p.effects);
    for (auto it = before.cbegin(); it != before.cend(); ++it)
        if (after.value(it.key()) != it.value()) p.changedKeys << it.key();
    std::sort(p.changedKeys.begin(), p.changedKeys.end());
    p.bytesSaved = start - lighting::encodedLen(p.effects);
    p.fits = lighting::encodedLen(p.effects) <= limit;
    return p;
}

} // namespace lightingfit
