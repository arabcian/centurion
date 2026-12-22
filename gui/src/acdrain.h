#pragma once
// Battery lost during one uninterrupted stretch on a confirmed charger. Shared by Battery Use (daily
// history) and Testing (one observation), so both count a loss by the same rules.
#include <algorithm>
#include <cmath>

namespace acdrain {

struct Stretch {
    static constexpr double NoiseWh = 0.01;
    enum class Step { Ended, Unchanged, Grew };

    bool open = false, recorded = false;
    double wh = 0, prevWh = -1, baseWh = -1;
    int pct = 0, prevPct = -1, basePct = -1;

    void begin(int percent, double energyWh) {
        *this = {};
        open = energyWh >= 0 || percent >= 0;
        basePct = prevPct = percent;
        baseWh = prevWh = energyWh;
    }

    /// The next reading (-1 = this channel did not read). `steady`: no gap or suspend since the previous one.
    /// Each channel is compared with its own value at the start of the stretch. A channel that stops
    /// reading drops out of the stretch (what it lost so far stays); the stretch ends when no channel
    /// from its start is left, after a suspend or gap and on a recharge. After Ended call begin().
    Step advance(int percent, double energyWh, bool steady) {
        const bool pctOk = percent >= 0 && basePct >= 0, whOk = energyWh >= 0 && baseWh >= 0;
        // A recharge ends the stretch: a rise since the previous reading (percent, or energy beyond noise),
        // or back above the start.
        const bool recharge = (pctOk && (percent > basePct || (prevPct >= 0 && percent > prevPct)))
            || (whOk && (energyWh > baseWh + NoiseWh || (prevWh >= 0 && energyWh > prevWh + NoiseWh)));
        if (!open || !steady || (!pctOk && !whOk) || recharge) return Step::Ended;
        if (!pctOk) basePct = -1;
        if (!whOk) baseWh = -1;
        double netWh = whOk ? baseWh - energyWh : 0;
        // A small rise is noise: offset it against the start before anything is recorded.
        if (whOk && netWh < 0) { if (!recorded) baseWh = energyWh; netWh = 0; }
        // Percent and energy are judged separately. A percent drop that the energy counter contradicts
        // (no net energy loss) is only a suspect reading: it counts once the next reading still shows it.
        const bool energyAgrees = !whOk || netWh > 0;
        const int seen = energyAgrees || prevPct < 0 ? percent : std::max(percent, prevPct);
        const int netPct = pctOk ? std::max(0, basePct - seen) : 0;
        const bool whLoss = std::round(netWh * 1e6) >= NoiseWh * 1e6;
        const bool grew = netPct > pct || (whLoss && std::round(netWh * 100) > std::round(wh * 100));
        prevWh = energyWh;
        prevPct = percent;
        if (!grew || netPct >= 50 || netWh >= 50) return Step::Unchanged;
        wh = std::max(wh, whLoss ? netWh : 0.0);
        pct = std::max(pct, netPct);
        recorded = true;
        return Step::Grew;
    }
};

}  // namespace acdrain
