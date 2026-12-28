#pragma once

#include "tunejournal.h"
#include "tunerefusal.h"
#include <QStringList>

// Interpret the helper's evidence without changing the editor or scene engine.
namespace tuneoutcome {

struct Coverage {
    QSet<QString> seen, matched;
    bool unique = true;

    void add(const QJsonObject &row) {
        const auto key = row.value("key").toString();
        if (key.isEmpty() || seen.contains(key)) {
            unique = false;
            matched.remove(key);
            return;
        }
        seen.insert(key);
        if (tunejournal::status(row) == tunereceipt::Status::Match &&
            row.value("error").toString().isEmpty() && row.value("mismatch").toArray().isEmpty())
            matched.insert(key);
    }

    bool complete() const { return unique && seen.size() == matched.size(); }
};

struct Apply {
    qint64 written = 0, refused = 0, skipped = 0, notStuck = 0;
    QStringList errors, mismatches;
    QSet<QString> confirmed;
    bool verified = false;
};

inline Apply applied(const QJsonObject &reply, const QJsonObject &requested) {
    Apply out;
    Coverage coverage;
    for (const auto &v : reply.value("results").toArray()) {
        const auto row = v.toObject();
        coverage.add(row);
        const auto key = row.value("key").toString();
        out.written += row.value("written").toInt();
        out.refused += row.value("refused").toInt();
        if (row.contains("skipped")) ++out.skipped;
        // A row that failed only by its readback has no error text: its mismatch lines say it.
        if (!row.value("ok").toBool() && !(row.value("error").toString().isEmpty() && !row.value("mismatch").toArray().isEmpty()))
            out.errors << key + ": " + row.value("error").toString();
        out.notStuck += row.value("mismatch_count").toInt();
        for (const auto &m : row.value("mismatch").toArray())
            out.mismatches << key + ": " + m.toString();
    }
    if (!reply.value("ok").toBool() || reply.value("state_error").isString()) return out;
    const auto omitted = reply.value("approval_omitted_keys").toArray();
    for (const auto &key : omitted) coverage.matched.remove(key.toString());
    for (const auto &key : coverage.matched)
        if (requested.contains(key)) out.confirmed.insert(key);
    out.verified = !requested.isEmpty() && omitted.isEmpty() && coverage.complete()
        && out.confirmed.size() == requested.size() && coverage.seen.size() == requested.size();
    return out;
}

struct Restore {
    qint64 restored = 0, deferred = 0;
    QSet<QString> confirmed;
    bool verified = false;
};

inline Restore restored(const QJsonObject &reply) {
    const auto results = reply.value("results").toArray();
    if (results.size() != 1) return {};
    const auto summary = results.first().toObject();
    Restore out;
    out.restored = summary.value("restored").toInteger();
    out.deferred = summary.value("deferred").toInteger();
    if (!reply.value("ok").toBool() || reply.value("state_error").isString()
        || !summary.value("errors").isArray() || !summary.value("errors").toArray().isEmpty()
        || (summary.contains("deferred") && summary.value("deferred").toInteger(-1) != 0)
        || !summary.value("per_key").isArray() || summary.value("restored").toInteger(-1) < 0) return out;

    Coverage coverage;
    auto remaining = out.restored;
    for (const auto &v : summary.value("per_key").toArray()) {
        const auto row = v.toObject();
        coverage.add(row);
        const auto count = row.value("restored").toInteger(-1);
        if (count <= 0 || count > remaining || count != row.value("readback_matched").toInteger(-1)) return out;
        remaining -= count;
    }
    out.verified = remaining == 0 && coverage.complete();
    if (out.verified) out.confirmed = coverage.matched;
    return out;
}

inline QSet<QString> confirmedDefaults(const QJsonObject &reply) {
    const auto expected = reply.value("snapshot").toObject().value("keys").toInteger(-1);
    const auto rows = reply.value("applied").toArray();
    if (expected <= 0 || rows.size() != expected || !reply.value("failed").isArray()
        || !reply.value("failed").toArray().isEmpty() || !restored(reply).verified) return {};
    Coverage coverage;
    for (const auto &v : rows) coverage.add(v.toObject());
    if (!coverage.complete()) return {};
    return coverage.matched;
}

struct Scene {
    QStringList exceptions, irqNotes;
    bool accepted = false;

    // Managed IRQs can refuse a mask. Keep those warnings visible without
    // making the whole scene partial solely because of IRQ steering.
    void note(const QString &key, const QString &why) {
        (key.startsWith(QLatin1String("irq.")) ? irqNotes : exceptions) << tunerefusal::Words().title(key) + QStringLiteral(": ") + why;
    }
};

inline Scene scene(const QJsonObject &reply, const QString &omittedReason) {
    Scene out;
    const auto results = reply.value("results");
    for (const auto &v : results.toArray()) {
        const auto row = v.toObject();
        // A value the kernel rounded stands, and a setting another one decides over was the user's own choice.
        const auto why = tunerefusal::code(row);
        if (why.isEmpty() || why == QLatin1String("rounded") || why == QLatin1String("held_by_system")) continue;
        out.note(row.value("key").toString(), tunerefusal::sentence(row));
    }
    const auto restore = reply.value("restored").toObject();
    for (const auto &v : restore.value("errors").toArray()) {
        const auto row = v.toObject();
        out.note(row.value("key").toString(), row.value("error").toString());
    }
    if (const auto n = restore.value("deferred").toInt(); n > 0)
        out.exceptions << tunerefusal::tr("%n earlier setting(s) could not be put back yet.", n);
    for (const auto &key : reply.value("approval_omitted_keys").toArray())
        out.note(key.toString(), omittedReason);

    // Older helpers can report applied=true but ok=false after a state save
    // failure. An unrelated IRQ warning must not turn that error into success.
    const bool rowFailure = results.isArray() && (!out.exceptions.isEmpty() || !out.irqNotes.isEmpty())
        && (!reply.value("applied").toBool() || reply.value("partial").toBool());
    out.accepted = !reply.value("state_error").isString() && reply.value("ok").isBool()
        && (reply.value("ok").toBool() || rowFailure);
    return out;
}

} // namespace tuneoutcome
