#pragma once
// After an automatic scene switch: what to do about a platform profile that no longer reads as the
// scene's. Pure, so the ownership rules are testable without the scene engine.
#include <QString>
#include <optional>

namespace profileverify {

enum class Action {
    Nothing,        // unreadable, or already the expected profile
    KeepCustom,     // Custom chosen outside the scene: a manual choice, never overridden
    KeepTlp,        // TLP assigns platform profiles: its change on the charger event stands
    Reapply,        // rewrite the profile only, with "expect" = the observed one
};

inline Action decide(const std::optional<QString> &current, const QString &expected, bool tlpManages) {
    if (!current || current->isEmpty() || expected.isEmpty() || *current == expected) return Action::Nothing;
    if (*current == QLatin1String("custom")) return Action::KeepCustom;
    if (tlpManages) return Action::KeepTlp;
    return Action::Reapply;
}

} // namespace profileverify
