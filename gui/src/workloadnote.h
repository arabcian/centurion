#pragma once
// What a goal is for and which of it a setting shows in (centurion-autotune: "workloads", "relation", "code"), in words.
// Reports of older helpers have none of these fields; every function returns nothing for them.
// The helper's own sentences are listed for translation in optimization_translation_sources.cpp.
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <utility>

namespace workloadnote {

inline QString tr(const char *text) { return QCoreApplication::translate("WorkloadNote", text); }
inline QString tr(const QString &text) { return text.isEmpty() ? QString() : tr(text.toUtf8().constData()); }

/// The labels of the goal's workloads with this relation ("direct", "indirect"): "Games", "Network traffic".
inline QString goal(const QJsonObject &report, const char *relation) {
    QStringList out;
    for (const auto &v : report.value("workloads").toArray())
        if (const QJsonObject w = v.toObject(); w.value("relation").toString() == QLatin1String(relation)) out << tr(w.value("label").toString());
    return out.join(QStringLiteral(", "));
}

/// One word for a workload, short enough for a row; an unknown one as it is.
inline QString name(const QString &key) {
    static constexpr std::pair<const char *, const char *> NAMES[] = {
        {"game", QT_TRANSLATE_NOOP("WorkloadNote", "Games")}, {"desktop", QT_TRANSLATE_NOOP("WorkloadNote", "Desktop")},
        {"compute", QT_TRANSLATE_NOOP("WorkloadNote", "Computing")}, {"storage", QT_TRANSLATE_NOOP("WorkloadNote", "Files")},
        {"network", QT_TRANSLATE_NOOP("WorkloadNote", "Network")}, {"idle", QT_TRANSLATE_NOOP("WorkloadNote", "Idle")}};
    for (const auto &[id, text] : NAMES) if (key == QLatin1String(id)) return tr(text);
    return key;
}

/// The setting's workloads by name. `relation`: only those the goal has this relation to.
inline QString names(const QJsonObject &report, const QJsonObject &row, const char *relation = nullptr) {
    QStringList out;
    for (const auto &v : row.value("workloads").toArray()) {
        bool fits = !relation;
        for (const auto &w : report.value("workloads").toArray())
            fits = fits || (w.toObject().value("key") == v && w.toObject().value("relation").toString() == QLatin1String(relation));
        if (fits) out << name(v.toString());
    }
    return out.join(QStringLiteral(", "));
}

/// What a decision was made for, for its row: "Games", "Files (on the side)". Empty where the reason itself says it: an old
/// value taken back, or a measurement that spoke for a setting the goal is not about.
inline QString chosenFor(const QJsonObject &report, const QJsonObject &decision) {
    const QString relation = decision.value("relation").toString();
    if (relation == QLatin1String("direct")) return names(report, decision, "direct");
    const QString side = relation == QLatin1String("indirect") ? names(report, decision, "indirect") : QString();
    return side.isEmpty() ? QString() : tr(QT_TRANSLATE_NOOP("WorkloadNote", "%1 (on the side)")).arg(side);
}

/// The same as a sentence for the panel beside the list.
inline QString chosenWhy(const QJsonObject &report, const QJsonObject &decision) {
    const QString relation = decision.value("relation").toString();
    if (relation == QLatin1String("direct")) return tr(QT_TRANSLATE_NOOP("WorkloadNote", "Chosen for: %1.")).arg(names(report, decision, "direct"));
    if (relation != QLatin1String("indirect")) return {};
    if (const QString side = names(report, decision, "indirect"); !side.isEmpty())
        return tr(QT_TRANSLATE_NOOP("WorkloadNote", "Chosen for what this goal touches only on the side: %1.")).arg(side);
    return tr(QT_TRANSLATE_NOOP("WorkloadNote", "This goal is not about it, but a measurement on this computer spoke for it."));
}

/// Why a setting was left out for the goal, one sentence for all of its kind.
inline QString leftWhy(const QJsonObject &skipped) { return tr(skipped.value("why").toString()); }
/// Where the setting shows instead, in the words of its family.
inline QString note(const QJsonObject &skipped) { return tr(skipped.value("note").toString()); }

}  // namespace workloadnote
