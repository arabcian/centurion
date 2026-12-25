#pragma once
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <cstring>
#include <dlfcn.h>
#include <optional>
#include <utility>

// ── NVML (dlopen; opened only while the NVIDIA tab is visible or a test asked for live readings) ─────────────────────
// Holding NVML open keeps /dev/nvidia* open, which keeps the dGPU out of
// runtime D3cold. The Python tab initialised NVML at startup and never let
// go; here it is shut down whenever the tab is hidden.
class Nvml {
public:
    /// `pciAddress`: that GPU only ("0000:01:00.0"); empty = the first one.
    static Nvml *open(const QByteArray &pciAddress = {}) {
        void *h = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return nullptr;
        auto *n = new Nvml(h, pciAddress);
        if (!n->ok_) { delete n; return nullptr; }
        return n;
    }
    ~Nvml() { if (shutdown_) shutdown_(); dlclose(lib_); }
    std::optional<unsigned> temp() { unsigned v; return temp_ && temp_(dev_, 0, &v) == 0 ? std::optional(v) : std::nullopt; }
    std::optional<unsigned> powerMw() { unsigned v; return power_ && power_(dev_, &v) == 0 ? std::optional(v) : std::nullopt; }
    /// The limit the driver enforces now (the lowest of every source it knows), not a firmware setting.
    std::optional<unsigned> enforcedLimitMw() { unsigned v; return limit_ && limit_(dev_, &v) == 0 ? std::optional(v) : std::nullopt; }
    std::optional<unsigned> clock(unsigned type) { unsigned v; return clock_ && clock_(dev_, type, &v) == 0 ? std::optional(v) : std::nullopt; }
    /// Bytes of video memory in use, by every process.
    std::optional<unsigned long long> memoryUsed() {
        unsigned long long m[3]{};  // nvmlMemory_t: total, free, used
        return memory_ && memory_(dev_, m) == 0 ? std::optional(m[2]) : std::nullopt;
    }
    struct Usage { unsigned gpu, memory; };
    std::optional<Usage> usage() {
        Usage u{};
        if (usage_ && !usage_(dev_, &u) && u.gpu <= 100 && u.memory <= 100) return u;
        return {};
    }
    std::optional<unsigned> state() {
        unsigned n;
        if (state_ && !state_(dev_, &n) && n <= 15) return n;
        return {};
    }
    const QString &uuid() const { return uuid_; }
    std::optional<unsigned> architecture() { unsigned v; return arch_ && arch_(dev_, &v) == 0 ? std::optional(v) : std::nullopt; }
    std::optional<unsigned long long> eventReasons() {
        unsigned long long v; return reasons_ && reasons_(dev_, &v) == 0 ? std::optional(v) : std::nullopt;
    }
    struct PowerMizer { unsigned current, mode, supported; };  // nvmlDevicePowerMizerModes_v1_t
    std::optional<PowerMizer> powerMizer() {
        PowerMizer m{}; return pm_ && pm_(dev_, &m) == 0 ? std::optional(m) : std::nullopt;
    }
private:
    Nvml(void *h, const QByteArray &pciAddress) : lib_(h) {
        auto sym = [&](const char *n) { return dlsym(lib_, n); };
        auto init = reinterpret_cast<int (*)()>(sym("nvmlInit_v2"));
        auto byIdx = reinterpret_cast<int (*)(unsigned, void **)>(sym("nvmlDeviceGetHandleByIndex_v2"));
        shutdown_ = reinterpret_cast<int (*)()>(sym("nvmlShutdown"));
        temp_ = reinterpret_cast<int (*)(void *, unsigned, unsigned *)>(sym("nvmlDeviceGetTemperature"));
        power_ = reinterpret_cast<int (*)(void *, unsigned *)>(sym("nvmlDeviceGetPowerUsage"));
        limit_ = reinterpret_cast<int (*)(void *, unsigned *)>(sym("nvmlDeviceGetEnforcedPowerLimit"));
        clock_ = reinterpret_cast<int (*)(void *, unsigned, unsigned *)>(sym("nvmlDeviceGetClockInfo"));
        memory_ = reinterpret_cast<int (*)(void *, unsigned long long *)>(sym("nvmlDeviceGetMemoryInfo"));
        usage_ = reinterpret_cast<decltype(usage_)>(sym("nvmlDeviceGetUtilizationRates"));
        state_ = reinterpret_cast<decltype(state_)>(sym("nvmlDeviceGetPerformanceState"));
        const auto getUuid = reinterpret_cast<int (*)(void *, char *, unsigned)>(sym("nvmlDeviceGetUUID"));
        arch_ = reinterpret_cast<int (*)(void *, unsigned *)>(sym("nvmlDeviceGetArchitecture"));
        reasons_ = reinterpret_cast<int (*)(void *, unsigned long long *)>(sym("nvmlDeviceGetCurrentClocksEventReasons"));
        if (!reasons_) reasons_ = reinterpret_cast<int (*)(void *, unsigned long long *)>(sym("nvmlDeviceGetCurrentClocksThrottleReasons"));
        pm_ = reinterpret_cast<int (*)(void *, PowerMizer *)>(sym("nvmlDeviceGetPowerMizerMode_v1"));
        if (!init || !byIdx || init() != 0) { shutdown_ = nullptr; return; }
        const auto byPci = reinterpret_cast<int (*)(const char *, void **)>(sym("nvmlDeviceGetHandleByPciBusId_v2"));
        ok_ = pciAddress.isEmpty() ? byIdx(0, &dev_) == 0 : byPci && byPci(pciAddress.constData(), &dev_) == 0;
        char id[96]{};
        if (ok_ && getUuid && getUuid(dev_, id, sizeof(id)) == 0)
            uuid_ = QString::fromLatin1(id, strnlen(id, sizeof(id)));
    }
    void *lib_, *dev_ = nullptr;
    bool ok_ = false;
    int (*shutdown_)() = nullptr;
    int (*temp_)(void *, unsigned, unsigned *) = nullptr;
    int (*power_)(void *, unsigned *) = nullptr;
    int (*limit_)(void *, unsigned *) = nullptr;
    int (*clock_)(void *, unsigned, unsigned *) = nullptr;
    int (*memory_)(void *, unsigned long long *) = nullptr;
    int (*usage_)(void *, Usage *) = nullptr;
    int (*state_)(void *, unsigned *) = nullptr;
    QString uuid_;
    int (*arch_)(void *, unsigned *) = nullptr;
    int (*reasons_)(void *, unsigned long long *) = nullptr;
    int (*pm_)(void *, PowerMizer *) = nullptr;
};

/// Many laptop drivers leave the software power cap bit (0x04) set while the GPU does nothing, so "power" would
/// stand there for good. It counts only when the GPU has work (half busy or more) or draws what it is allowed to.
inline unsigned long long heldReasons(unsigned long long m, std::optional<unsigned> load, std::optional<unsigned> powerMw, std::optional<unsigned> limitMw) {
    const bool atLimit = powerMw && limitMw && *limitMw && *powerMw * 10ULL >= *limitMw * 9ULL;
    const bool idle = (m & 0x01) || (load && *load < 50);  // 0x01: the driver itself says the GPU is idle
    return idle && !atLimit ? m & ~0x04ULL : m;
}

/// NVML clock event reasons in a few words; empty when nothing holds the clocks back.
inline QString throttleText(unsigned long long m) {
    static const std::pair<unsigned long long, const char *> R[] = {
        {0x04, "power"}, {0x08, "HW slowdown"}, {0x20, "thermal"}, {0x40, "HW thermal"},
        {0x80, "power brake"}, {0x02, "app clocks"}, {0x10, "sync boost"}, {0x100, "display"}};
    QStringList out;
    for (const auto &[bit, name] : R) if (m & bit) out << QString::fromLatin1(name);
    return out.isEmpty() ? QString() : out.join(QStringLiteral(", "));
}
