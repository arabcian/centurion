#pragma once
// Automatic process rules: which scene the current observations select. First matching rule wins.
// A rule whose observation is missing makes the whole decision unknown: a lower-priority rule must not
// match in its place, and "no match" (back to the baseline) must not be concluded either.
#include <QSet>
#include <QString>
#include <optional>

namespace scenerules {

struct Decision {
    bool known = false;
    bool blockedByGame = false;  // unknown because the GameMode sample is missing (else the process sample)
    QString scene;               // empty + known = no rule matches
};

template <typename Rules>
Decision decide(const Rules &rules, const std::optional<QSet<QString>> &processes, const std::optional<QSet<QString>> &games) {
    for (const auto &r : rules) {
        const auto &sample = r.gameMode ? games : processes;
        if (!sample) return {false, r.gameMode, {}};
        if ((r.gameMode && r.process.isEmpty()) ? !sample->isEmpty() : sample->contains(r.process)) return {true, false, r.scene};
    }
    return {true, false, {}};
}

} // namespace scenerules
