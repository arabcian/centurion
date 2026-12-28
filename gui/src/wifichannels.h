#pragma once
// What a list of nearby Wi-Fi networks says about each band: how many networks take each channel, what the own network
// shares, and where the fewest are. Plain counting of advertised channel ranges; nobody measured the air time.
#include "wifiage.h"

#include <QDateTime>
#include <QList>
#include <QPair>
#include <QString>
#include <algorithm>
#include <optional>
#include <utility>

namespace wifichannels {

inline constexpr int BANDS = 3;
inline constexpr const char *BAND_NAMES[BANDS] = {"2.4 GHz", "5 GHz", "6 GHz"};

struct Net {
    QString ssid, bssid, source;             ///< source: which advertisement names the range, already translated
    int freq = 0;                            ///< centre of the primary channel; 0: unknown
    int channel = 0;
    std::optional<double> signal;            ///< dBm
    std::optional<wifiage::Ranges> range;    ///< missing: the width is not known
    wifiage::Age age;
    bool associated = false;

    int band() const { return freq ? wifiage::band(freq) : -1; }
    /// The kernel itself timed it, less than a minute ago.
    bool recent() const { return age.observed && age.ms && *age.ms < wifiage::staleMs; }
    QString key() const { return bssid.toLower() + QLatin1Char('/') + QString::number(freq); }
};

/// The parts of the spectrum a network takes, in MHz. Of an unknown width at least the primary 20 MHz are certain.
inline QList<QPair<int, int>> spans(const Net &n) {
    QList<QPair<int, int>> out;
    if (n.band() < 0) return out;
    if (!n.range) return {{n.freq - 10, n.freq + 10}};
    const auto add = [&out](int low, int high) { out.append({low, high}); };
    wifiage::forEachActiveSpan(n.range->first, add);
    if (n.range->second) wifiage::forEachActiveSpan(*n.range->second, add);
    return out;
}
inline bool touches(const Net &n, int low, int high) {
    const auto parts = spans(n);
    return std::any_of(parts.begin(), parts.end(), [=](const auto &s) { return s.first < high && low < s.second; });
}

/// A channel number and its centre.
struct Channel { int number, centre; };
/// The 20 MHz channels of a band; on 2.4 GHz they lie 5 MHz apart and overlap.
inline QList<Channel> channels(int band) {
    QList<Channel> out;
    if (band == 0) for (int c = 1; c <= 13; ++c) out.append({c, 2407 + 5 * c});
    if (band == 1) {
        for (int c = 36; c <= 64; c += 4) out.append({c, 5000 + 5 * c});
        for (int c = 100; c <= 144; c += 4) out.append({c, 5000 + 5 * c});
        for (int c = 149; c <= 177; c += 4) out.append({c, 5000 + 5 * c});
    }
    if (band == 2) for (int c = 1; c <= 233; c += 4) out.append({c, 5950 + 5 * c});
    return out;
}
/// Where a router is usually put: 1, 6 and 11, which do not overlap; elsewhere the blocks of 80 MHz.
struct Place { int first, last, low, high; };
inline QList<Place> places(int band) {
    QList<Place> out;
    if (band == 0) for (int c : {1, 6, 11}) out.append({c, c, 2397 + 5 * c, 2417 + 5 * c});
    if (band == 1) for (int c : {36, 52, 100, 116, 132, 149}) out.append({c, c + 12, 4990 + 5 * c, 5070 + 5 * c});
    if (band == 2) for (int c = 1; c <= 209; c += 16) out.append({c, c + 12, 5940 + 5 * c, 6020 + 5 * c});
    return out;
}

/// One entry per access point and frequency: a row that comes twice is one network.
inline QList<Net> distinct(const QList<Net> &nets) {
    QList<Net> out;
    QStringList seen;
    for (const Net &n : nets) {
        if (!n.bssid.isEmpty()) {
            if (seen.contains(n.key())) continue;
            seen.append(n.key());
        }
        out.append(n);
    }
    return out;
}
inline int countOn(const QList<Net> &nets, int low, int high) {
    return int(std::count_if(nets.begin(), nets.end(), [=](const Net &n) { return touches(n, low, high); }));
}

/// Whether a count is few, several or many. Not a measurement of the load.
enum class Crowd { None, Few, Some, Many };
inline Crowd crowd(int count) { return count <= 0 ? Crowd::None : count <= 2 ? Crowd::Few : count <= 4 ? Crowd::Some : Crowd::Many; }

struct Summary {
    int networks = 0;
    std::optional<int> shared;   ///< other networks on the channels of the own one; missing: it is not on this band
    int least = 0;               ///< other networks at the emptiest places
    QList<Place> emptiest;
    bool best = false;           ///< the own network stands at one of them already
};
inline Summary summary(const QList<Net> &all, int band) {
    Summary out;
    QList<Net> others;
    const Net *own = nullptr;
    const QList<Net> nets = distinct(all);
    for (const Net &n : nets) {
        if (n.band() != band) continue;
        ++out.networks;
        if (n.associated && !own) own = &n;
        else others.append(n);
    }
    if (own) {
        const auto mine = spans(*own);
        out.shared = int(std::count_if(others.begin(), others.end(), [&](const Net &n) {
            return std::any_of(mine.begin(), mine.end(), [&](const auto &s) { return touches(n, s.first, s.second); });
        }));
    }
    const auto spots = places(band);
    for (const Place &p : spots) {
        const int count = countOn(others, p.low, p.high);
        if (out.emptiest.isEmpty() || count < out.least) { out.least = count; out.emptiest = {p}; }
        else if (count == out.least) out.emptiest.append(p);
    }
    // Only its primary channel counts here: a wide network can reach into several places.
    out.best = own && std::any_of(out.emptiest.begin(), out.emptiest.end(), [&](const Place &p) { return own->freq > p.low && own->freq < p.high; });
    return out;
}

/// How many rows share spectrum with row `i`, as far as both widths are known. A row without an address, or one that
/// comes twice, cannot be told from another access point.
struct Overlap { int shared = 0, known = 0, unknown = 0; };
inline std::optional<Overlap> overlap(const QList<Net> &nets, qsizetype i) {
    const auto alone = [&nets](const Net &n) {
        return !n.bssid.isEmpty() && std::count_if(nets.begin(), nets.end(), [&](const Net &o) { return o.key() == n.key(); }) == 1;
    };
    const Net &me = nets.at(i);
    if (!me.range || !alone(me)) return {};
    Overlap out;
    for (qsizetype j = 0; j < nets.size(); ++j) {
        const Net &other = nets.at(j);
        if (j == i || other.band() != me.band()) continue;
        if (!other.range || !alone(other)) { ++out.unknown; continue; }
        ++out.known;
        if (wifiage::overlaps(*me.range, *other.range)) ++out.shared;
    }
    return out;
}

/// What the page knows about the last scan results it asked for.
struct Scan {
    enum State { Reading, Ready, NoAdapter, NoTool, Changed, Failed } state = Reading;
    QString iface, error;
    QDateTime received;
    QList<Net> nets;
    qint64 total = 0;        ///< in the results; the helper sends 64 at most
    bool canRescan = false, scanning = false;
};

}  // namespace wifichannels
