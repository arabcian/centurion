#pragma once
// Named key groups for the Spectrum editor ("FPS", "My shortcuts"): a name and the controller keycodes
// it covers, kept in gui.ini as one JSON object. Strict parsing: a damaged entry is dropped, never guessed.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>

namespace keygroups {

inline constexpr int MaxGroups = 32, MaxKeys = 512, MaxName = 40;

using Groups = QMap<QString, QList<int>>;  // sorted by name, as the menu lists them

inline QString cleanName(const QString &name) {
    const QString n = name.simplified();
    return n.size() <= MaxName ? n : QString();
}

/// Keycodes 1..65535, each once, in the given order; empty when the list is not acceptable.
inline QList<int> cleanKeys(const QList<int> &keys) {
    QList<int> out;
    for (int k : keys) {
        if (k < 1 || k > 0xFFFF) return {};
        if (!out.contains(k)) out << k;
    }
    return out.size() <= MaxKeys ? out : QList<int>{};
}

inline Groups parse(const QString &json) {
    Groups out;
    const auto doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject()) return out;
    const auto o = doc.object();
    for (auto it = o.begin(); it != o.end() && out.size() < MaxGroups; ++it) {
        const QString name = cleanName(it.key());
        if (name.isEmpty() || name != it.key() || !it.value().isArray()) continue;
        QList<int> keys;
        bool ok = true;
        for (const auto &v : it.value().toArray()) {
            const double d = v.toDouble(-1);
            // Range first: int(d) of a value outside int (1e300, NaN) is undefined behaviour.
            if (!v.isDouble() || !(d >= 0 && d <= 65535) || d != int(d)) { ok = false; break; }
            keys << int(d);
        }
        keys = ok ? cleanKeys(keys) : QList<int>{};
        if (!keys.isEmpty()) out.insert(name, keys);
    }
    return out;
}

inline QString serialize(const Groups &groups) {
    QJsonObject o;
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        QJsonArray a;
        for (int k : it.value()) a.append(k);
        o.insert(it.key(), a);
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

/// The group's keys that this keyboard has (another keyboard may lack some), in the map's order.
inline QList<int> present(const QList<int> &group, const QList<int> &mapKeys) {
    QList<int> out;
    for (int k : mapKeys)
        if (group.contains(k)) out << k;
    return out;
}

} // namespace keygroups
