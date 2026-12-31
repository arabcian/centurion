#pragma once
// CPPC ranks (highest_perf) of the cores of an X3D processor, seen as in frequency mode; see RyzenTab::refreshCppc().
#include <QList>
#include <QSet>
#include <algorithm>
#include <functional>
#include <numeric>
#include <optional>

namespace cppcranks {

using Ranks = QList<std::optional<int>>;  // of one CCD, by core

inline bool complete(const Ranks &l) {
    return !l.isEmpty() && std::all_of(l.begin(), l.end(), [](const auto &v) { return v.has_value(); });
}

// True if `snap` and `live` rank the cores of one CCD the same way. A mode switch lifts or lowers a
// CCD's ranks and may clip the best ones to one value (ties), but never swaps two cores: a strict
// order in one with the opposite strict order in the other means the record is from another
// firmware state, and it is dropped.
inline bool sameOrder(const Ranks &live, const Ranks &snap) {
    if (live.size() != snap.size()) return false;
    for (int i = 0; i < live.size(); ++i)
        for (int j = 0; j < live.size(); ++j)
            if (live[i] && live[j] && snap[i] && snap[j] && *live[i] > *live[j] && *snap[i] < *snap[j]) return false;
    return true;
}

struct View {
    enum Source { Live, Recorded, Exchanged };
    Ranks shown;
    Source source = Live;
    QSet<int> tied = {};  // Exchanged: cores the mode clipped to one rank, so that their order is not known
};

/// Cache mode reverses which CCD firmware ranks first. The frequency-mode view of one CCD is its `record`, as long as
/// that has the order of the `live` ranks. Without one it is the change reversed: the CCD keeps its own core order and
/// takes the rank values of the `other` CCD (its k-th best core gets the other CCD's k-th best value), which needs both
/// read, with the same core count. Else the live ranks.
inline View inFrequencyMode(const Ranks &live, const Ranks &record, const Ranks &other) {
    if (complete(record) && sameOrder(live, record)) return {record, View::Recorded};
    if (!complete(live) || !complete(other) || live.size() != other.size()) return {live};
    View out{live, View::Exchanged};
    QList<int> vals;
    for (const auto &v : other) vals << *v;
    std::sort(vals.begin(), vals.end(), std::greater<>());
    QList<int> order(live.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return *live[x] > *live[y]; });
    for (int k = 0; k < order.size();) {
        int e = k;
        while (e + 1 < order.size() && *live[order[e + 1]] == *live[order[k]]) ++e;
        for (int j = k; j <= e; ++j) {
            out.shown[order[j]] = vals[k];
            if (e > k) out.tied.insert(order[j]);
        }
        k = e + 1;
    }
    return out;
}

}  // namespace cppcranks
