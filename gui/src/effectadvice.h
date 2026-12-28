#pragma once
// What the helper expects of a hand-set setting (describe's "effects", autotune's "advice") in words. The numbers are
// estimates from documentation and published tests: -3..3 for each autotune weight, plus is always better. Shared by both looks.
#include "autotunereport.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocale>
#include <QStringList>
#include <cstdlib>
#include <functional>

namespace effectadvice {

using Shown = std::function<QString(const QString &)>;  ///< a value the way its editor writes it

inline QString tr(const char *text) { return QCoreApplication::translate("KnobEffects", text); }

/// "throughput a little better · memory a little worse", the strongest effect first.
inline QString effects(const QJsonObject &fx) {
    static constexpr const char *KEYS[] = {"latency", "throughput", "power", "footprint", "stability", "storage"};
    static constexpr const char *GOOD[] = {QT_TRANSLATE_NOOP("KnobEffects", "a little better"), QT_TRANSLATE_NOOP("KnobEffects", "better"), QT_TRANSLATE_NOOP("KnobEffects", "much better")};
    static constexpr const char *BAD[] = {QT_TRANSLATE_NOOP("KnobEffects", "a little worse"), QT_TRANSLATE_NOOP("KnobEffects", "worse"), QT_TRANSLATE_NOOP("KnobEffects", "much worse")};
    QStringList said;
    for (int size = 3; size > 0; --size)
        for (const char *key : KEYS) {
            const int n = fx.value(QLatin1String(key)).toInt();
            if (std::abs(n) != size) continue;
            const QString name = autotunereport::objectiveName(qstrcmp(key, "footprint") == 0 ? QStringLiteral("memory") : QString::fromLatin1(key));
            said << tr(QT_TRANSLATE_NOOP("KnobEffects", "%1 %2")).arg(name, tr((n > 0 ? GOOD : BAD)[size - 1]));
        }
    return said.join(QStringLiteral(" · "));
}

/// "Raise to 1 MiB", "Switch it off".
inline QString action(const QJsonObject &move, const Shown &shown) {
    const QString dir = move.value("dir").toString(), to = shown(move.value("to").toString());
    if (dir == QLatin1String("on")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "Switch it on"));
    if (dir == QLatin1String("off")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "Switch it off"));
    if (dir == QLatin1String("up")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "Raise to %1")).arg(to);
    if (dir == QLatin1String("down")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "Lower to %1")).arg(to);
    return tr(QT_TRANSLATE_NOOP("KnobEffects", "Set to %1")).arg(to);
}

/// What is true while the feature is off, or that it has no such position. Rows with a "basis" do not speak about it.
inline QString whenOff(const QJsonObject &all) {
    const QJsonObject off = all.value("off").toObject();
    if (off.isEmpty() && all.contains("basis")) return {};
    if (off.isEmpty()) return tr(QT_TRANSLATE_NOOP("KnobEffects", "This setting has no off position."));
    return tr(QT_TRANSLATE_NOOP("KnobEffects", "When off: %1")).arg(tr(off.value("text").toString().toUtf8().constData()));
}

/// The effects speak of a step away from the kernel's default. Said only where another value is live.
inline QString basis(const QJsonObject &all, const QString &live, const Shown &shown) {
    const QString stock = all.value("stock").toString();
    if (stock.isEmpty() || live.isEmpty() || live == stock) return {};
    return tr(QT_TRANSLATE_NOOP("KnobEffects", "Now: %1, the kernel's default is %2")).arg(shown(live), shown(stock));
}

inline QString heading() { return tr(QT_TRANSLATE_NOOP("KnobEffects", "If you change it")); }
inline QString estimate() { return tr(QT_TRANSLATE_NOOP("KnobEffects", "estimate, not measured")); }

/// Where the estimate comes from ("basis"); empty where the table does not say.
inline QString origin(const QJsonObject &all) {
    const QString basis = all.value("basis").toString();
    if (basis == QLatin1String("docs")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "from documentation or source code"));
    if (basis == QLatin1String("published")) return tr(QT_TRANSLATE_NOOP("KnobEffects", "from a measurement published for another computer"));
    return {};
}
/// How often the effect shows, and what an estimate counts for in Autotune. Empty where Autotune does not weigh it.
inline QString reach(const QJsonObject &all, const QLocale &locale) {
    const QString reach = all.value("reach").toString();
    const char *said = reach == QLatin1String("always") ? QT_TRANSLATE_NOOP("KnobEffects", "It shows in everyday use, so Autotune counts %1 of the estimate.")
        : reach == QLatin1String("sometimes") ? QT_TRANSLATE_NOOP("KnobEffects", "It shows only under some load or with some devices, so Autotune counts %1 of the estimate.")
        : reach == QLatin1String("rare") ? QT_TRANSLATE_NOOP("KnobEffects", "It shows in special set-ups or when something goes wrong, so Autotune counts %1 of the estimate.") : nullptr;
    return said ? tr(said).arg(locale.toString(100 * all.value("counts").toDouble(), 'f', 0) + QStringLiteral(" %")) : QString();
}
/// Why Autotune leaves the setting to the user; empty where it does not.
inline QString byHand(const QJsonObject &all) {
    const QString why = all.value("by_hand").toString();
    return why.isEmpty() ? QString() : tr(QT_TRANSLATE_NOOP("KnobEffects", "Autotune leaves it to you: %1")).arg(tr(why.toUtf8().constData()));
}
/// What came of a weighed estimate (autotune's "estimates") that is not in the plan.
inline QString verdict(const QJsonObject &row) {
    if (const QString why = row.value("by_hand").toString(); row.value("verdict").toString() == QLatin1String("by_hand"))
        return why.isEmpty() ? tr(QT_TRANSLATE_NOOP("KnobEffects", "It is marked as risky, so you decide.")) : tr(why.toUtf8().constData());
    if (row.value("verdict").toString() == QLatin1String("small") && row.value("reach").toString() == QLatin1String("rare"))
        return tr(QT_TRANSLATE_NOOP("KnobEffects", "It shows too seldom to count."));
    static const std::pair<const char *, const char *> SAID[] = {
        {"chosen", QT_TRANSLATE_NOOP("KnobEffects", "Good enough, but estimates are switched off.")},
        {"small", QT_TRANSLATE_NOOP("KnobEffects", "Too small for these weights.")},
        {"irrelevant", QT_TRANSLATE_NOOP("KnobEffects", "Nothing this goal is for notices it.")},
        {"stability", QT_TRANSLATE_NOOP("KnobEffects", "It costs stability, which no estimate may.")},
        {"yours", QT_TRANSLATE_NOOP("KnobEffects", "You or your system changed it already.")},
        {"family", QT_TRANSLATE_NOOP("KnobEffects", "A related setting with the same effect is in the plan.")},
        {"moot", QT_TRANSLATE_NOOP("KnobEffects", "Another setting of the plan leaves it without effect.")},
        {"retired", QT_TRANSLATE_NOOP("KnobEffects", "It was taken back after trouble before.")},
        {"refused", QT_TRANSLATE_NOOP("KnobEffects", "This computer does not take the value.")}};
    for (const auto &[key, text] : SAID) if (row.value("verdict").toString() == QLatin1String(key)) return tr(text);
    return {};
}
/// The page it was read on, only when it is a web address.
inline QString source(const QJsonObject &all) {
    const QString url = all.value("source").toString();
    return url.startsWith(QLatin1String("https://")) ? url : QString();
}

/// All of it for a tooltip, one line each, not escaped. Empty for a setting without an estimate.
inline QStringList lines(const QJsonObject &all, const QString &live, const Shown &shown) {
    if (all.isEmpty()) return {};
    QStringList out{heading() + QStringLiteral(" (") + estimate() + QStringLiteral("):")};
    for (const auto &m : all.value("moves").toArray()) out << action(m.toObject(), shown) + QStringLiteral(": ") + effects(m.toObject().value("effects").toObject());
    if (const QString off = whenOff(all); !off.isEmpty()) out << off;
    if (const QString b = basis(all, live, shown); !b.isEmpty()) out << b;
    return out;
}

}  // namespace effectadvice
