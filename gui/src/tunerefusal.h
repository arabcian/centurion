#pragma once
// Why a setting was not written the way it was asked, in words. The helper sends a code and the facts that belong to
// it; every sentence the user reads about them is made here, and nowhere is the helper's English text compared.
#include "knobcatalog.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QStringList>
#include <functional>

namespace tunerefusal {
inline QString tr(const char *s, int n = -1) { return QCoreApplication::translate("TuneRefusal", s, nullptr, n); }

/// Every code of the helper (crates/centurion-helpers/src/tunerefusal.rs).
inline const QStringList CODES{
    QStringLiteral("out_of_range"), QStringLiteral("not_offered"), QStringLiteral("rounded"), QStringLiteral("needs_first"), QStringLiteral("conflict"),
    QStringLiteral("not_kept"), QStringLiteral("held_by_system"), QStringLiteral("busy"), QStringLiteral("refused"), QStringLiteral("safety_limit"),
    QStringLiteral("needs_confirm"), QStringLiteral("trial_expired"), QStringLiteral("suspect"), QStringLiteral("restore_failed"), QStringLiteral("not_here"),
    QStringLiteral("malformed"), QStringLiteral("off_step"), QStringLiteral("allocated_less"), QStringLiteral("unknown_key"), QStringLiteral("reverted_with")};

/// How the reader knows a setting and its values.
struct Words {
    std::function<QString(const QString &key)> title = [](const QString &key) { const QString known = knobcatalog::title(key); return known.isEmpty() ? key : known; };
    std::function<QString(const QString &key, const QJsonValue &value)> value = [](const QString &, const QJsonValue &v) { return v.toVariant().toString(); };
};

inline bool blank(const QJsonValue &v) { return v.isNull() || v.isUndefined() || (v.isString() && v.toString().isEmpty()); }

/// The code of a row, or what its counters say where it has none. Empty: it stands as asked.
/// Known only here: "unread" (written, not readable afterwards), "deferred" (its device sleeps), "left_out", "kept_by_kernel".
inline QString code(const QJsonObject &row) {
    if (const QString c = row.value("code").toString(); !c.isEmpty()) return c;
    if (!row.value("controlled_by").toString().isEmpty()) return QStringLiteral("held_by_system");
    if (row.value("policy_skipped").toInt() > 0) return QStringLiteral("held_by_system");
    if (row.value("deferred").toInt() > 0) return QStringLiteral("deferred");
    if (!row.value("skipped").toString().isEmpty()) return QStringLiteral("left_out");
    // The kernel keeps the interrupts of queues where it put them; the others were moved.
    if (row.value("key").toString().startsWith(QLatin1String("irq.")) && row.value("ok").toBool() && row.value("refused").toInt() > 0
        && row.value("error").toString().isEmpty() && row.value("mismatch").toArray().isEmpty()) return QStringLiteral("kept_by_kernel");
    if (row.value("mismatch_count").toInt() > 0 || !row.value("mismatch").toArray().isEmpty()) return QStringLiteral("not_kept");
    if (row.value("refused").toInt() > 0 || !row.value("error").toString().isEmpty()) return QStringLiteral("refused");
    if (row.value("readback_missing").toInt() > 0) return QStringLiteral("unread");
    return row.value("ok").toBool(true) ? QString() : QStringLiteral("refused");
}
/// The value stands, only not exactly as asked.
inline bool stands(const QString &code) { return code.isEmpty() || code == QLatin1String("rounded") || code == QLatin1String("allocated_less"); }
/// Nothing went wrong: there was nothing to write here, or another setting decides.
inline bool harmless(const QString &code) {
    return stands(code) || code == QLatin1String("not_here") || code == QLatin1String("held_by_system") || code == QLatin1String("left_out") || code == QLatin1String("kept_by_kernel");
}

/// The setting another one waits for, clashes with or is decided by.
inline QString partner(const QJsonObject &row) {
    if (const QString k = row.value("needs").toObject().value("key").toString(); !k.isEmpty()) return k;
    if (const QString k = row.value("controlled_by").toString(); !k.isEmpty()) return k;
    const QString by = row.value("by").toString();
    return by.contains(QLatin1Char('.')) ? by : QString();
}

/// "Allowed here: 6666 to 100000. The limit comes from the kernel."
inline QString allowed(const QJsonObject &row, const Words &words) {
    const QString key = row.value("key").toString(), by = row.value("by").toString();
    const QJsonObject limit = row.value("limit").toObject();
    const QJsonValue min = limit.value("min"), max = limit.value("max");
    QStringList out;
    if (!blank(min) && !blank(max)) out << tr("Allowed here: %1 to %2.").arg(words.value(key, min), words.value(key, max));
    else if (!blank(min)) out << tr("Allowed here: at least %1.").arg(words.value(key, min));
    else if (!blank(max)) out << tr("Allowed here: at most %1.").arg(words.value(key, max));
    if (!out.isEmpty()) {
        if (by == QLatin1String("kernel")) out << tr("The limit comes from the kernel.");
        else if (by == QLatin1String("driver")) out << tr("The limit comes from the driver.");
        else if (by == QLatin1String("firmware")) out << tr("The limit comes from the firmware.");
        else if (const QString other = partner(row); !other.isEmpty()) out << tr("The limit comes from “%1”.").arg(words.title(other));
    }
    QStringList near;
    for (const auto &v : row.value("near").toArray()) near << words.value(key, v);
    if (!near.isEmpty()) out << tr("Valid values close to it: %1.").arg(near.join(QStringLiteral(", ")));
    return out.join(QLatin1Char(' '));
}

/// What stands behind the helper's own words. They are English and technical, so they are quoted and never the only answer.
inline QString quoted(const QJsonObject &row) {
    QStringList said;
    for (const auto *field : {"error", "skipped"}) if (const QString s = row.value(QLatin1String(field)).toString(); !s.isEmpty()) said << s;
    for (const auto &m : row.value("mismatch").toArray()) said << m.toString();
    if (said.isEmpty()) switch (row.value("errno").toInt()) {
        case 0: break;
        case 1: case 13: said << tr("not permitted"); break;
        case 5: said << tr("input/output error"); break;
        case 6: case 19: said << tr("no such device"); break;
        case 16: said << tr("device busy"); break;
        case 22: said << tr("invalid value"); break;
        default: said << tr("error %1").arg(row.value("errno").toInt());
    }
    said.removeDuplicates();
    return said.join(QStringLiteral("; "));
}

/// Why, in a sentence or two, without the name of the setting. Empty: it stands as asked. `ahead`: nothing was written yet.
inline QString sentence(const QJsonObject &row, const Words &words = {}, bool ahead = false) {
    const QString why = code(row), key = row.value("key").toString(), other = partner(row), raw = quoted(row);
    if (why.isEmpty()) return {};
    const auto is = [&why](const char *c) { return why == QLatin1String(c); };
    const auto shown = [&](const char *field) { return words.value(key, row.value(QLatin1String(field))); };
    QStringList out;
    if (is("out_of_range")) out << tr("The value is outside the allowed range.") << allowed(row, words);
    else if (is("off_step")) out << tr("The value lies between two steps, and a risky setting is never rounded without asking.") << allowed(row, words);
    else if (is("malformed")) out << tr("This is not a value of this setting.") << allowed(row, words);
    else if (is("not_offered")) {
        QStringList options;
        for (const auto &o : row.value("options").toArray()) options << words.value(key, o.isObject() ? o.toObject().value("value") : o);
        out << tr("This computer does not offer this choice.");
        if (!options.isEmpty()) out << tr("Available: %1.").arg(options.join(QStringLiteral(", ")));
    }
    else if (is("rounded")) out << (blank(row.value("now")) ? tr("The kernel rounded the value.") : ahead ? tr("It will be applied as %1, because the kernel rounds it.").arg(shown("now")) : tr("Applied. The kernel rounds it to %1.").arg(shown("now")));
    else if (is("allocated_less")) out << (blank(row.value("now")) ? tr("There was not enough free memory in one piece for all of it.")
                                                                  : tr("There was not enough free memory in one piece: it became %1.").arg(shown("now")));
    else if (is("needs_first")) {
        const QJsonValue value = row.value("needs").toObject().value("value");
        out << (other.isEmpty() ? tr("Another setting has to be changed first.")
                : blank(value) ? tr("“%1” has to be switched on first.").arg(words.title(other))
                               : tr("It only works while “%1” is set to “%2”.").arg(words.title(other), words.value(other, value)));
    }
    else if (is("conflict")) out << (other.isEmpty() ? tr("The value does not go together with another setting.") : tr("The value does not go together with the one of “%1”.").arg(words.title(other))) << allowed(row, words);
    else if (is("not_kept")) {
        out << (!blank(row.value("tried")) && !blank(row.value("now")) ? tr("“%1” was written, but “%2” was read back.").arg(shown("tried"), shown("now")) : tr("The value was written, but another one was read back."))
            << tr("Another program may be changing it.");
        const int more = row.value("mismatch_count").toInt() - int(row.value("mismatch").toArray().size());
        if (more > 0 && !row.value("mismatch").toArray().isEmpty()) out << tr("%n more place(s) differ.", more);
    }
    else if (is("held_by_system"))
        out << (row.value("policy_skipped").toInt() > 0 || other == QLatin1String("wireless_pm_lock") || row.value("by") == QLatin1String("wireless_pm_lock")
                    ? tr("Skipped: the master switch for Wi-Fi and Bluetooth power management holds it off.")
                : other.isEmpty() ? tr("Skipped: another setting or the firmware decides over it.") : tr("Skipped: “%1” decides over it.").arg(words.title(other)));
    else if (is("busy")) out << tr("The device was busy, also when it was tried again.");
    else if (is("safety_limit")) out << tr("The safety check of Centurion stopped it.") << allowed(row, words);
    else if (is("needs_confirm")) out << tr("Skipped: this risky value was not tried and confirmed on this computer yet.");
    else if (is("trial_expired")) out << tr("Nobody confirmed it in time, so the old value is back.");
    else if (is("suspect")) out << tr("The computer did not shut down properly the last time this value was tried. It may have been the reason, so Centurion no longer writes it by itself.");
    else if (is("restore_failed")) out << tr("The old value could not be written back. Restarting the computer brings it back.");
    else if (is("reverted_with")) out << (other.isEmpty() ? tr("It held, but was taken back together with another setting.") : tr("It held, but was taken back together with “%1”.").arg(words.title(other)));
    else if (is("not_here")) out << tr("Skipped: this computer does not have it.");
    else if (is("unknown_key")) out << tr("Skipped: this version of Centurion does not know this setting.");
    else if (is("kept_by_kernel")) out << tr("The kernel places %n of these interrupts itself. That is no error.", row.value("refused").toInt());
    else if (is("left_out")) out << tr("Skipped.");
    else if (is("deferred")) {
        out << tr("The device sleeps, so the old value could not be written back yet. It is still saved.");
        bool audio = false;
        for (const auto &v : row.value("deferred_devices").toArray()) {
            const auto dev = v.toObject();
            out << tr("PCI device %1: %2.").arg(dev.value("pci").toString(), dev.value("runtime").toString());
            audio |= dev.value("audio").toBool() && dev.value("runtime") == QLatin1String("suspended");
        }
        out << (audio ? tr("Play a sound through it and try again meanwhile.") : tr("Try again while it is in use."));
    }
    else if (is("unread")) out << tr("The value could not be read back, so it is not certain.");
    // Also a code this version does not know.
    else {
        const QString by = row.value("by").toString();
        out << (by == QLatin1String("driver") ? tr("The driver refused the value.") : by == QLatin1String("kernel") ? tr("The kernel refused the value.") : tr("The value was refused."));
        if (raw.isEmpty()) out << tr("The reason is not known.");
    }
    if (row.value("readback_missing").toInt() > 0 && !is("unread") && !is("deferred")) out << tr("%n value(s) could not be read back.", row.value("readback_missing").toInt());
    // What the code says already is not repeated in the helper's words.
    if (!raw.isEmpty() && (!row.contains("code") || is("refused") || is("restore_failed") || !CODES.contains(why))) out << tr("Reported: “%1”").arg(raw);
    QStringList together;
    for (const auto &k : row.value("group").toArray()) if (k.toString() != key && !is("reverted_with")) together << words.title(k.toString());
    if (!together.isEmpty()) out << tr("Taken back together with: %1.").arg(together.join(QStringLiteral(", ")));
    out.removeAll(QString());
    return out.join(QLatin1Char(' '));
}

/// The one thing that helps, as a key beside the sentence.
struct Way {
    enum Kind { None, Stage, Open, Retry, Try } kind = None;
    QString label, key;
    QJsonValue value;
};
/// `risk`: the level of the setting. A value of a risky one is never offered ready to press.
inline Way way(const QJsonObject &row, int risk, const Words &words = {}) {
    const QString why = code(row), key = row.value("key").toString(), other = partner(row);
    const auto is = [&why](const char *c) { return why == QLatin1String(c); };
    if (harmless(why) || is("unknown_key")) return is("held_by_system") && !other.isEmpty() && other != QLatin1String("wireless_pm_lock") ? Way{Way::Open, tr("Open “%1”").arg(words.title(other)), other, {}} : Way{};
    if ((is("needs_first") || is("conflict") || is("reverted_with")) && !other.isEmpty()) return {Way::Open, tr("Open “%1”").arg(words.title(other)), other, {}};
    if ((is("out_of_range") || is("safety_limit")) && risk < 2) {
        const QJsonObject limit = row.value("limit").toObject();
        bool number = false;
        const qint64 tried = row.value("tried").toVariant().toLongLong(&number);
        const QJsonValue min = limit.value("min"), max = limit.value("max");
        const QJsonValue nearest = !blank(min) && tried < min.toInteger() ? min : !blank(max) && tried > max.toInteger() ? max : QJsonValue();
        if (number && !blank(nearest)) return {Way::Stage, tr("Use the nearest valid value: %1").arg(words.value(key, nearest)), key, nearest};
    }
    if (is("needs_confirm")) return {Way::Try, tr("Try it now…"), key, row.value("tried")};
    if (is("suspect")) return {Way::Try, tr("Try it all the same…"), key, row.value("tried")};
    if (is("trial_expired")) return {Way::Try, tr("Try again…"), key, row.value("tried")};
    if ((is("busy") || is("not_kept")) && !blank(row.value("tried"))) return {Way::Retry, tr("Try again"), key, row.value("tried")};
    return {Way::Open, is("not_offered") ? tr("Show the choices") : tr("Open the setting"), key, {}};
}

/// Every row of a reply that does not stand as asked, each setting once, with the value that was asked for.
/// `request`: "values", or "presets" for the approval of several.
inline QList<QJsonObject> rows(const QJsonObject &request, const QJsonObject &reply) {
    QList<QJsonObject> out;
    QSet<QString> seen;
    const QJsonObject asked = request.value("values").toObject();
    const auto add = [&](QJsonObject row) {
        const QString key = row.value("key").toString();
        if (code(row).isEmpty() || (!key.isEmpty() && seen.contains(key))) return;
        seen.insert(key);
        if (!row.contains("tried")) {
            QJsonValue v = asked.value(key);
            if (v.isUndefined()) v = request.value("presets").toObject().value(row.value("preset").toString()).toObject().value(key);
            if (v.isUndefined()) v = row.value("value");
            if (!v.isUndefined()) row.insert("tried", v);
        }
        out << row;
    };
    const auto back = [&](const QJsonArray &perKey, const QJsonArray &errors) {
        for (const auto &list : {perKey, errors}) for (const auto &v : list) {
            QJsonObject row = v.isObject() ? v.toObject() : QJsonObject{{"error", v.toString()}};
            const QString why = code(row);
            if (why.isEmpty()) continue;
            if (!row.contains("code") && why != QLatin1String("deferred") && why != QLatin1String("held_by_system")) row.insert("code", QStringLiteral("restore_failed"));
            row.remove("value");
            add(row);
        }
    };
    const auto summary = [&](const QJsonObject &o) { back(o.value("per_key").toArray(), o.value("errors").toArray()); };
    summary(reply.value("restored").toObject());
    for (const auto &v : reply.value("results").toArray()) {
        const QJsonObject row = v.toObject();
        if (row.contains("per_key") || row.contains("errors")) summary(row); else add(row);
    }
    back(reply.value("rollback_per_key").toArray(), reply.value("rollback_errors").toArray());
    for (const auto &v : reply.value("dropped").toArray()) add(v.toObject());
    for (const auto *field : {"approval_omitted_keys", "storage_omitted_keys"})
        for (const auto &k : reply.value(QLatin1String(field)).toArray()) add({{"key", k}, {"skipped", tr("not part of the approved copy, or its drive is another one")}});
    return out;
}

/// The same as text, for a message box or a log: one paragraph for each setting.
inline QString report(const QList<QJsonObject> &rows, const Words &words = {}) {
    QStringList out;
    for (const QJsonObject &row : rows) {
        const QString key = row.value("key").toString(), preset = row.value("preset").toString();
        QString line = key.isEmpty() ? QString() : words.title(key) + (words.title(key) == key ? QString() : QStringLiteral(" (%1)").arg(key));
        if (!preset.isEmpty()) line.prepend(preset + QStringLiteral(" / "));
        if (!blank(row.value("tried"))) line += QStringLiteral(" = ") + words.value(key, row.value("tried"));
        out << (line.isEmpty() ? QString() : line + QStringLiteral("\n")) + sentence(row, words);
    }
    return out.join(QStringLiteral("\n\n"));
}
}  // namespace tunerefusal
