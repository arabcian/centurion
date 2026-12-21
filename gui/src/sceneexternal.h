#pragma once
#include <QJsonObject>
#include <QString>

namespace sceneexternal {
enum class Notice { None, TerminalReceipt, LegacyChange };

// The game hook publishes ownership first and results later. Each receipt
// identifies one terminal event within its generation, independent of name.
inline Notice notice(const QJsonObject &state, const QString &seenReceipt,
                     bool validScene, bool sameScene, bool changedPartial) {
    if (!validScene) return Notice::None;
    const auto generation = state.value("scene_generation").toString();
    const auto result = state.value("external_result").toObject();
    const auto receipt = result.value("receipt").toString();
    if (!generation.isEmpty() && !receipt.isEmpty() && receipt != seenReceipt
        && result.value("generation").toString() == generation) return Notice::TerminalReceipt;
    if (result.isEmpty() && state.value("external_pending").toString() != generation
        && (!sameScene || (changedPartial && state.value("partial").toBool()))) return Notice::LegacyChange;
    return Notice::None;
}
}
