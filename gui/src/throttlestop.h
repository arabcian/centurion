#pragma once
// The voltage offsets of a ThrottleStop.ini. Same parse as intel_uv::parse_throttlestop / undervolt.py:
// [ThrottleStop] FIVRVoltage{plane}{profile}=hex.
#include <QList>
#include <QString>
#include <QStringList>

namespace throttlestop {

struct Offset { QString plane; double mv; };

/// The non-zero offsets of `profile` (0-3), in the order of the file; `plane` as in the Intel profiles.
inline QList<Offset> parse(const QString &text, int profile) {
    const QStringList keys{"core", "gpu", "cache", "uncore", "analogio"};  // plane index order
    QList<Offset> out;
    bool inSec = false;
    for (const QString &raw : text.split('\n')) {
        const QString l = raw.trimmed();
        if (l.startsWith('[')) { inSec = l.compare("[ThrottleStop]", Qt::CaseInsensitive) == 0; continue; }
        const int eq = l.indexOf('=');
        if (!inSec || eq < 0) continue;
        const QString k = l.left(eq).trimmed();
        for (int plane = 0; plane < keys.size(); ++plane) {
            if (k.compare(QStringLiteral("FIVRVoltage%1%2").arg(plane).arg(profile), Qt::CaseInsensitive) != 0) continue;
            QString hex = l.mid(eq + 1).trimmed();
            if (hex.startsWith("0x", Qt::CaseInsensitive)) hex = hex.mid(2);
            bool okh = false;
            const quint64 v = hex.toULongLong(&okh, 16);
            if (!okh || v == 0) continue;
            int t = int(((v & 0xFFFFFFFFull) >> 21) & 0x7FF);
            if (t >= 0x400) t -= 0x800;
            out.append({keys[plane], qRound(t / 1.024 * 10.0) / 10.0});
        }
    }
    return out;
}

}  // namespace throttlestop
