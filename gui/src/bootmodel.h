#pragma once
// Diagnostics → Boot history: what the page says about the boots `health-reader {"op":"boots"}` returned. Sentences,
// sums and the split of sessions over days; no widgets, no files. tests/bootmodel_test.cpp.
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QLocale>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <optional>

namespace bootmodel {

class Text { Q_DECLARE_TR_FUNCTIONS(bootmodel) };

enum class End { Clean, Unclean, Running, Unknown };

struct Boot {
    QString id;
    qint64 start = 0;
    std::optional<qint64> duration;  ///< not known: never made up
    End end = End::Unknown;
    int events = 0;
    QMap<QString, QStringList> states;  ///< per kind, in the order they were applied ("profile:GAMING #798a048f")
    QMap<QString, QString> last;        ///< per kind, what was in effect at the end
    QMap<QString, bool> cut;            ///< the record holds only the first states of this kind
};

inline constexpr int STATES_KEPT = 8;  // boothist.rs MAX_STATES

inline End endOf(const QString &state) {
    return state == QLatin1String("clean") ? End::Clean : state == QLatin1String("unclean") ? End::Unclean
         : state == QLatin1String("running") ? End::Running : End::Unknown;
}

inline Boot parse(const QJsonObject &b) {
    Boot out;
    out.id = b.value(QStringLiteral("boot")).toString();
    out.start = qint64(b.value(QStringLiteral("start")).toDouble());
    if (b.value(QStringLiteral("duration")).isDouble()) out.duration = std::max<qint64>(0, qint64(b.value(QStringLiteral("duration")).toDouble()));
    out.end = endOf(b.value(QStringLiteral("state")).toString());
    out.events = b.value(QStringLiteral("event_total")).toInt();
    const QJsonObject curves = b.value(QStringLiteral("curves")).toObject(), values = b.value(QStringLiteral("curve_values")).toObject();
    for (auto it = curves.begin(); it != curves.end(); ++it) {
        const QStringList states = it.value().toString().split(QStringLiteral(" → "), Qt::SkipEmptyParts);
        if (states.isEmpty()) continue;
        out.states[it.key()] = states;
        out.last[it.key()] = states.last();
    }
    for (auto it = values.begin(); it != values.end(); ++it) {
        const QString state = it.value().toObject().value(QStringLiteral("state")).toString(), fp = it.value().toObject().value(QStringLiteral("fp")).toString();
        if (state.isEmpty()) continue;
        const QString full = fp.isEmpty() ? state : state + QStringLiteral(" #") + fp;
        out.cut[it.key()] = out.states.value(it.key()).size() >= STATES_KEPT && out.last.value(it.key()) != full;
        out.last[it.key()] = full;
        if (out.states.value(it.key()).isEmpty()) out.states[it.key()] = {full};
    }
    return out;
}

inline QList<Boot> parseAll(const QJsonArray &boots) {
    QList<Boot> out;
    for (const auto &v : boots) out << parse(v.toObject());
    return out;
}

// ── words ───────────────────────────────────────────────────────────────────

/// The recorded state without its fingerprint, and the fingerprint alone.
inline QString bare(const QString &state) {
    static const QRegularExpression mark(QStringLiteral(" #[0-9a-fA-F]{8}$"));
    return QString(state).remove(mark);
}
inline QString print(const QString &state) { return bare(state) == state ? QString() : state.right(8); }

/// A recorded curve state as the user knows it: the profile's name, "Stock", "All cores −18".
inline QString curveName(const QString &state) {
    const QString s = bare(state).trimmed();
    if (s.startsWith(QLatin1String("profile:"))) return s.mid(8);
    if (s == QLatin1String("reset") || s == QLatin1String("stock")) return Text::tr("Stock");
    if (s == QLatin1String("custom")) return Text::tr("Unsaved edits");
    if (s.isEmpty() || s == QLatin1String("unknown")) return Text::tr("Unknown");
    if (s.startsWith(QLatin1String("uvsearch"))) return Text::tr("Search running");
    if (s.startsWith(QLatin1String("all-core"))) {
        bool ok = false;
        const int offset = s.mid(8).trimmed().toInt(&ok);
        if (ok) return Text::tr("All cores %1").arg(offset < 0 ? QChar(0x2212) + QString::number(-offset) : offset > 0 ? QLatin1Char('+') + QString::number(offset) : QStringLiteral("0"));
    }
    return s;
}

inline QString kindName(const QString &kind) {
    if (kind == QLatin1String("cpu_co")) return Text::tr("CPU");
    if (kind == QLatin1String("cpu_uv")) return Text::tr("CPU voltage");
    if (kind == QLatin1String("gpu_curve")) return Text::tr("GPU");
    QString name = kind;
    name.replace(QLatin1Char('_'), QLatin1Char(' '));
    if (!name.isEmpty()) name[0] = name[0].toUpper();
    return name;
}

/// Kinds in the order the page shows them: processor, graphics, anything else.
inline QStringList kindsOf(const Boot &b) {
    QStringList out;
    for (const char *k : {"cpu_co", "cpu_uv", "gpu_curve"}) if (b.states.contains(QLatin1String(k))) out << QLatin1String(k);
    for (auto it = b.states.cbegin(); it != b.states.cend(); ++it) if (!out.contains(it.key())) out << it.key();
    return out;
}

/// Names that stand for more than one set of values in these boots: only those are told apart by their fingerprint.
inline QSet<QString> ambiguousNames(const QList<Boot> &boots) {
    QMap<QString, QSet<QString>> seen;
    for (const Boot &b : boots)
        for (auto it = b.states.cbegin(); it != b.states.cend(); ++it)
            for (const QString &s : it.value() + QStringList{b.last.value(it.key())})
                if (const QString fp = print(s); !fp.isEmpty()) seen[it.key() + QLatin1Char('|') + bare(s)].insert(fp);
    QSet<QString> out;
    for (auto it = seen.cbegin(); it != seen.cend(); ++it) if (it.value().size() > 1) out.insert(it.key());
    return out;
}

/// The name, followed by the end of the fingerprint where the name alone is not enough.
inline QString shownName(const QString &kind, const QString &state, const QSet<QString> &ambiguous) {
    const QString fp = print(state);
    return fp.isEmpty() || !ambiguous.contains(kind + QLatin1Char('|') + bare(state)) ? curveName(state)
         : curveName(state) + QStringLiteral(" · ") + fp.right(4);
}

struct Step { QString state; bool gap = false; };  ///< gap: something before it was not kept
/// The states of one kind from first to last; at most `most` of them, the last always among them.
inline QList<Step> trail(const Boot &b, const QString &kind, int most = STATES_KEPT + 1) {
    QList<Step> out;
    for (const QString &s : b.states.value(kind)) out.append({s});
    if (b.cut.value(kind)) out.append({b.last.value(kind), true});
    if (out.size() > most) { out.remove(most - 1, out.size() - most); out.last().gap = true; }
    return out;
}

inline QString lasted(qint64 s) {
    if (s < 60) return Text::tr("%1 s").arg(s);
    if (s < 3600) return Text::tr("%1 min").arg(s / 60);
    if (s < 48 * 3600) return Text::tr("%1 h %2 min").arg(s / 3600).arg(s / 60 % 60);
    return Text::tr("%1 d %2 h").arg(s / 86400).arg(s / 3600 % 24);
}

inline QString clock(qint64 t) { return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("HH:mm")); }

/// "Today", "Wednesday", else "Sunday 20 Dec".
inline QString dayName(const QDate &day, const QDate &today, const QLocale &locale) {
    const qint64 ago = day.daysTo(today);
    if (ago == 0) return Text::tr("Today");
    if (ago > 0 && ago < 7) return locale.standaloneDayName(day.dayOfWeek());
    return locale.toString(day, day.year() == today.year() ? QStringLiteral("dddd d MMM") : QStringLiteral("d MMM yyyy"));
}

inline QString fullDay(const QDate &day, const QLocale &locale) { return locale.toString(day, QStringLiteral("dddd d MMMM")); }

/// "Sunday 20 December, 08:24 – 00:04", with the second day named when the session is longer than a night.
inline QString span(const Boot &b, const QLocale &locale) {
    const QDateTime from = QDateTime::fromSecsSinceEpoch(b.start);
    QString out = fullDay(from.date(), locale) + QStringLiteral(", ") + clock(b.start);
    if (b.end == End::Running || !b.duration) return out;
    const QDateTime to = QDateTime::fromSecsSinceEpoch(b.start + *b.duration);
    return out + QStringLiteral(" – ") + (from.daysTo(to) > 1 ? locale.toString(to.date(), QStringLiteral("d MMMM")) + QLatin1Char(' ') : QString()) + clock(b.start + *b.duration);
}

inline QString endWords(End end) {
    switch (end) {
    case End::Clean: return Text::tr("shut down normally");
    case End::Unclean: return Text::tr("ended without a shutdown");
    case End::Running: return Text::tr("running now");
    case End::Unknown: break;
    }
    return Text::tr("end not known");
}

/// One sentence on how it ended.
inline QString outcome(const Boot &b) {
    const QString length = b.duration ? lasted(*b.duration) : QString();
    switch (b.end) {
    case End::Clean: return length.isEmpty() ? Text::tr("Shut down normally.") : Text::tr("Shut down normally after %1.").arg(length);
    case End::Unclean: return length.isEmpty() ? Text::tr("The computer stopped without shutting down: a crash, a hang or a power loss.")
                                               : Text::tr("The computer stopped without shutting down after %1: a crash, a hang or a power loss.").arg(length);
    case End::Running: return Text::tr("Running since %1.").arg(clock(b.start));
    case End::Unknown: break;
    }
    return Text::tr("How this boot ended was not recorded.");
}

/// Under the start in the list.
inline QString lengthWords(const Boot &b) {
    const QString length = b.duration ? lasted(*b.duration) : QString();
    if (b.end == End::Running) return length.isEmpty() ? Text::tr("running now") : Text::tr("running for %1").arg(length);
    if (b.end == End::Unclean) return length.isEmpty() ? Text::tr("no shutdown") : Text::tr("%1, no shutdown").arg(length);
    return length.isEmpty() ? Text::tr("length not known") : length;
}

/// The curves in effect at the end, without fingerprints: "GAMING, STABLE". Empty: none was applied.
inline QString lastNames(const Boot &b) {
    QStringList out;
    for (const QString &k : kindsOf(b)) out << kindName(k) + QLatin1Char(' ') + curveName(b.last.value(k));
    return out.join(QStringLiteral(", "));
}

/// How often the curves changed after the first one.
inline QString changesWords(const Boot &b) {
    int n = 0;
    bool more = false;
    for (auto it = b.states.cbegin(); it != b.states.cend(); ++it) { n += int(it.value().size()) - 1; more |= b.cut.value(it.key()); }
    if (n <= 0) return {};
    return more ? Text::tr("%1+ changes").arg(n) : n == 1 ? Text::tr("1 change") : Text::tr("%1 changes").arg(n);
}

/// The row of the list as one sentence, for screen readers.
inline QString sentence(const Boot &b, const QDate &today, const QLocale &locale) {
    QStringList out{dayName(QDateTime::fromSecsSinceEpoch(b.start).date(), today, locale) + QLatin1Char(' ') + clock(b.start), endWords(b.end)};
    if (b.duration) out << lasted(*b.duration);
    if (!b.states.isEmpty()) out << lastNames(b);
    if (b.events) out << Text::tr("%1 kernel event(s)").arg(b.events);
    return out.join(QStringLiteral(", "));
}

// ── sums ────────────────────────────────────────────────────────────────────

struct Totals {
    int recorded = 0, clean = 0, unclean = 0;
    qint64 since = 0;
    std::optional<qint64> average;
    int longest = -1, lastUnclean = -1;  ///< indexes
    /// Of the boots whose end is known.
    std::optional<double> cleanShare() const { return clean + unclean ? std::optional(double(clean) / (clean + unclean)) : std::nullopt; }
};

inline Totals totals(const QList<Boot> &boots) {
    Totals t;
    qint64 sum = 0;
    int timed = 0;
    for (int i = 0; i < boots.size(); ++i) {
        const Boot &b = boots.at(i);
        ++t.recorded;
        if (b.start > 0 && (!t.since || b.start < t.since)) t.since = b.start;
        if (b.end != End::Clean && b.end != End::Unclean) continue;
        (b.end == End::Clean ? t.clean : t.unclean)++;
        if (b.end == End::Unclean && (t.lastUnclean < 0 || boots.at(t.lastUnclean).start < b.start)) t.lastUnclean = i;
        if (!b.duration) continue;
        sum += *b.duration;
        ++timed;
        if (t.longest < 0 || *boots.at(t.longest).duration < *b.duration) t.longest = i;
    }
    if (timed) t.average = sum / timed;
    return t;
}

/// The length the bars of the list are drawn against: one session of days must not turn all others into dots.
inline qint64 usualLongest(const QList<Boot> &boots) {
    QList<qint64> all;
    for (const Boot &b : boots) if (b.duration) all << *b.duration;
    if (all.isEmpty()) return 1;
    std::sort(all.begin(), all.end());
    return std::max<qint64>(1, all.at(std::min<qsizetype>(all.size() - 1, qsizetype(std::ceil(double(all.size()) * 0.95)) - 1)));
}

struct Suspect {
    QString name;  ///< empty: no curve was applied
    int ended = 0, bad = 0;
    QStringList ids;  ///< the boots that ended badly
};

/// Curves half or more of whose boots (two at least) ended without a shutdown, the worst first. The same rule as the
/// saved report. When every boot ran the same thing there is nothing to compare it with.
inline QList<Suspect> suspects(const QList<Boot> &boots) {
    QMap<QString, Suspect> by;
    for (const Boot &b : boots) {
        if (b.end != End::Clean && b.end != End::Unclean) continue;
        QStringList key;
        for (const QString &k : kindsOf(b)) key << k + QLatin1Char(' ') + b.last.value(k);
        Suspect &s = by[key.join(QLatin1Char('|'))];
        if (!key.isEmpty() && s.name.isEmpty()) {
            QStringList names;
            for (const QString &k : kindsOf(b)) names << curveName(b.last.value(k));
            s.name = names.join(QStringLiteral(" + "));
        }
        ++s.ended;
        if (b.end == End::Unclean) { ++s.bad; s.ids << b.id; }
    }
    QList<Suspect> out;
    if (by.size() < 2) return out;
    for (const Suspect &s : std::as_const(by)) if (s.bad >= 2 && s.bad * 100 / s.ended >= 50) out << s;
    std::stable_sort(out.begin(), out.end(), [](const Suspect &a, const Suspect &b) {
        const int x = a.bad * b.ended, y = b.bad * a.ended;
        return x != y ? x > y : a.bad > b.bad;
    });
    return out;
}

struct Warning { QString strong, text; QStringList ids; };
/// What the strip says about them. A bad record without any curve clears the curves.
inline std::optional<Warning> warning(const QList<Suspect> &found) {
    if (found.isEmpty()) return {};
    for (const Suspect &s : found)
        if (s.name.isEmpty())
            return Warning{Text::tr("%1 of %2 boots without any curve ended without a shutdown.").arg(s.bad).arg(s.ended),
                           Text::tr("So a curve is not the cause; look at the crash records and the hardware."), s.ids};
    const Suspect &s = found.first();
    Warning w{Text::tr("“%1” ended in a crash, hang or power loss %2 out of %3 times.").arg(s.name).arg(s.bad).arg(s.ended),
              Text::tr("This offset may be too low for some of your cores."), s.ids};
    if (found.size() > 1) w.text += QLatin1Char(' ') + Text::tr("+%1 more").arg(found.size() - 1);
    return w;
}

// ── days ────────────────────────────────────────────────────────────────────

/// The part of a session that lies in one local day; hours as the clock on the wall showed them.
struct Piece {
    QDate day;
    double from = 0, to = 0;
    int boot = 0;
    bool first = false, last = false;
};

inline QList<Piece> pieces(const QList<Boot> &boots) {
    const auto hour = [](const QDateTime &t) { return t.time().msecsSinceStartOfDay() / 3600000.0; };
    QList<Piece> out;
    for (int i = 0; i < boots.size(); ++i) {
        const Boot &b = boots.at(i);
        if (b.start <= 0) continue;
        const QDateTime from = QDateTime::fromSecsSinceEpoch(b.start);
        if (!b.duration) { out.append({from.date(), hour(from), hour(from), i, true, true}); continue; }
        const QDateTime to = QDateTime::fromSecsSinceEpoch(b.start + *b.duration);
        for (QDate day = from.date(); day <= to.date() && from.date().daysTo(day) < 3660; day = day.addDays(1)) {
            Piece p{day, day == from.date() ? hour(from) : 0.0, day == to.date() ? hour(to) : 24.0, i, day == from.date(), day == to.date()};
            if (p.last && !p.first && p.to <= 0) { if (!out.isEmpty()) out.last().last = true; continue; }  // ended at midnight sharp
            p.to = std::max(p.to, p.from);  // the night the clock is set back
            out.append(p);
        }
    }
    return out;
}

// ── records ─────────────────────────────────────────────────────────────────

/// What a crash record is about: its first line that says something.
inline QString recordTitle(const QString &text) {
    static const QRegularExpression page(QStringLiteral(R"(^\s*(?:Panic|Oops|Emergency|Shutdown|Unknown)#\d+\s+Part\s*\d+\s*$)"), QRegularExpression::CaseInsensitiveOption),
        stamp(QStringLiteral(R"(^\s*(?:<\d+>)?\s*(?:\[\s*\d+(?:\.\d+)?\](?:\[[^\]]*\])?)?\s*)"));
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (page.match(line).hasMatch()) continue;
        const QString said = QString(line).remove(stamp).trimmed();
        if (said.size() > 2) return said;
    }
    return Text::tr("Record without readable text");
}

struct Reading { double seconds = 0, value = 0; bool gap = false; };  ///< seconds before the last sample, as a negative number
/// One reading of the flight recorder over time. A sample without it, or a pause of more than two and a half intervals,
/// breaks the line.
inline QList<Reading> readings(const QJsonArray &samples, const QString &key, int interval) {
    QList<Reading> out;
    if (samples.isEmpty()) return out;
    const double end = samples.last().toObject().value(QStringLiteral("t")).toDouble();
    double before = 0;
    bool gap = false;
    for (const auto &v : samples) {
        const QJsonObject o = v.toObject();
        const double t = o.value(QStringLiteral("t")).toDouble();
        QJsonValue r = o.value(key);
        if (r.isArray()) {  // fans: the fastest one
            double top = -1;
            for (const auto &f : r.toArray()) top = std::max(top, f.toDouble(-1));
            r = top < 0 ? QJsonValue() : QJsonValue(top);
        }
        if (!r.isDouble()) { gap = true; continue; }
        const bool late = !out.isEmpty() && interval > 0 && t - before > 2.5 * interval;
        out.append({t - end, r.toDouble(), !out.isEmpty() && (gap || late)});
        before = t;
        gap = false;
    }
    return out;
}

// ── differences ─────────────────────────────────────────────────────────────

struct Change { QString group, label, before, after; bool changed = false; };

inline QString versionName(const QString &key) {
    if (key == QLatin1String("kernel")) return Text::tr("Kernel");
    if (key == QLatin1String("bios")) return Text::tr("BIOS");
    if (key == QLatin1String("microcode")) return Text::tr("Microcode");
    if (key == QLatin1String("nvidia")) return Text::tr("NVIDIA driver");
    return key;
}

inline QList<Change> changes(const QJsonObject &before, const QJsonObject &after) {
    const Boot a = parse(before), b = parse(after);
    const QString missing = Text::tr("not recorded");
    QList<Change> out;
    const auto put = [&out](const QString &group, const QString &label, const QString &x, const QString &y) { out.append({group, label, x, y, x != y}); };
    put(Text::tr("How it ended"), Text::tr("End"), endWords(a.end), endWords(b.end));
    put(Text::tr("Length"), Text::tr("Session"), a.duration ? lasted(*a.duration) : missing, b.duration ? lasted(*b.duration) : missing);
    const auto fpdt = [&](const QJsonObject &o, const char *key) {
        const QJsonValue v = o.value(QStringLiteral("fpdt")).toObject().value(QLatin1String(key));
        return v.isDouble() ? Text::tr("%1 s").arg(v.toDouble() / 1000, 0, 'f', 1) : missing;
    };
    for (const auto &[key, label] : {std::pair("firmware_ms", Text::tr("Firmware start")), std::pair("loader_ms", Text::tr("Boot loader"))})
        if (fpdt(before, key) != missing || fpdt(after, key) != missing) put(Text::tr("Length"), label, fpdt(before, key), fpdt(after, key));
    const QSet<QString> ambiguous = ambiguousNames({a, b});
    for (const QString &k : [&] { QStringList all = kindsOf(a) + kindsOf(b); all.removeDuplicates(); return all; }()) {
        const auto name = [&](const Boot &boot) { return boot.last.contains(k) ? shownName(k, boot.last.value(k), ambiguous) : Text::tr("none applied"); };
        put(Text::tr("Curves"), kindName(k), name(a), name(b));
    }
    const QString events = Text::tr("Kernel events");
    if (a.end == End::Clean && b.end == End::Clean) {
        const QJsonObject x = before.value(QStringLiteral("events")).toObject(), y = after.value(QStringLiteral("events")).toObject();
        QStringList keys = x.keys() + y.keys();
        keys.removeDuplicates();
        keys.sort();
        put(events, Text::tr("All"), QString::number(a.events), QString::number(b.events));
        for (const QString &k : std::as_const(keys)) put(events, k, QString::number(x.value(k).toInt()), QString::number(y.value(k).toInt()));
    } else {
        const auto count = [&](const Boot &boot) { return boot.end == End::Clean ? QString::number(boot.events) : Text::tr("counted only at a normal shutdown"); };
        out.append({events, Text::tr("All"), count(a), count(b), false});
    }
    const QJsonObject x = before.value(QStringLiteral("versions")).toObject(), y = after.value(QStringLiteral("versions")).toObject();
    QStringList keys{QStringLiteral("kernel"), QStringLiteral("bios"), QStringLiteral("microcode"), QStringLiteral("nvidia")};
    for (const QString &k : x.keys() + y.keys()) if (!keys.contains(k)) keys << k;
    for (const QString &k : std::as_const(keys)) {
        const QString p = x.value(k).toString(), q = y.value(k).toString();
        if (p.isEmpty() && q.isEmpty()) continue;
        // One side without a record is not a change.
        out.append({Text::tr("Versions"), versionName(k), p.isEmpty() ? missing : p, q.isEmpty() ? missing : q, !p.isEmpty() && !q.isEmpty() && p != q});
    }
    return out;
}

}  // namespace bootmodel
