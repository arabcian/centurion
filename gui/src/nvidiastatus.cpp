#include "nvidiastatus.h"

#include <dlfcn.h>

// ── NvAPI temperatures (hotspot, VRAM) — in-process, only while visible ─────
// Same sources as `nvcurve sensors` (crates/nvcurve/src/hal/sensors.rs):
// thermal channel 9 = hotspot up to Ada, channel 15 = GDDR6/6X memory.
// Blackwell is read by the root sensor stream only. All values are range-checked.
class NvApiTemps {
public:
    static NvApiTemps *open() {
        void *h = dlopen("libnvidia-api.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return nullptr;
        auto *t = new NvApiTemps(h);
        if (!t->gpu_) { delete t; return nullptr; }
        return t;
    }
    ~NvApiTemps() {
        if (auto unload = fn<int (*)()>(0xD22BDD7E); unload && gpu_) unload();
        dlclose(lib_);
    }
    std::optional<int> hotspot() { return channel(9); }
    std::optional<int> vram() { return channel(15); }
private:
    struct Therm { unsigned version; int mask; int values[40]; };
    static_assert(sizeof(Therm) == 168);

    template <typename F> F fn(unsigned id) { return qi_ ? reinterpret_cast<F>(qi_(id)) : nullptr; }
    explicit NvApiTemps(void *h) : lib_(h) {
        qi_ = reinterpret_cast<void *(*)(unsigned)>(dlsym(lib_, "nvapi_QueryInterface"));
        auto init = fn<int (*)()>(0x0150E828);
        auto enumGpus = fn<int (*)(void **, unsigned *)>(0xE5AC921F);
        if (!init || !enumGpus || init() != 0) return;
        void *gpus[64] = {};
        unsigned n = 0;
        if (enumGpus(gpus, &n) == 0 && n > 0) gpu_ = gpus[0];
        therm_ = fn<int (*)(void *, Therm *)>(0x65FE3AAD);
    }
    bool thermRead(int mask, Therm &t) {
        t = Therm{};
        t.version = unsigned(sizeof(Therm)) | (2u << 16);
        t.mask = mask;
        return therm_ && therm_(gpu_, &t) == 0;
    }
    std::optional<int> channel(int i) {
        if (!therm_) return std::nullopt;
        if (mask_ == 0) {  // widest channel mask the driver accepts, probed once
            Therm t;
            if (!thermRead(1, t)) { therm_ = nullptr; return std::nullopt; }
            mask_ = 1;
            for (int b = 1; b < 31 && thermRead(mask_ | (1 << b), t); ++b) mask_ |= 1 << b;
        }
        Therm t;
        if (!thermRead(mask_, t)) return std::nullopt;
        const int c = t.values[i] / 256;
        return c > 0 && c < 255 ? std::optional(c) : std::nullopt;
    }
    void *lib_, *gpu_ = nullptr;
    void *(*qi_)(unsigned) = nullptr;
    int (*therm_)(void *, Therm *) = nullptr;
    int mask_ = 0;
};

NvidiaStatusWorker::NvidiaStatusWorker() = default;
NvidiaStatusWorker::~NvidiaStatusWorker() = default;

void NvidiaStatusWorker::sample(quint64 generation, bool readPm, bool readTemps) {
    if (generation != wantedGeneration_.load()) return;
    NvidiaStatusSample s;
    s.pmQueried = readPm;
    // A missing driver at first show is not a permanent failure. The GUI
    // applies a bounded delay between attempts and only polls an awake GPU.
    if (!attempted_) { attempted_ = true; nvml_.reset(Nvml::open()); }
    if (!nvml_) attempted_ = false;
    if (generation != wantedGeneration_.load()) return;
    if (nvml_) {
        s.available = true;
        s.uuid = nvml_->uuid();
        s.usage = nvml_->usage();
        s.state = nvml_->state();
        s.temp = nvml_->temp();
        s.power = nvml_->powerMw();
        s.limit = nvml_->enforcedLimitMw();
        s.clock = nvml_->clock(0).value_or(0);
        s.memClock = nvml_->clock(2);
        s.reasons = nvml_->eventReasons();
        if (readPm) s.pm = nvml_->powerMizer();
        if (generation != wantedGeneration_.load()) return;
        if (!tempsTried_) {
            tempsTried_ = true;
            blackwell_ = nvml_->architecture().value_or(0) >= 10;
            // Blackwell private-register reads are exclusively owned by the
            // root sensor stream, which serializes with GPU writes.
            if (!blackwell_) temps_.reset(NvApiTemps::open());
        }
        s.blackwell = blackwell_;
        s.tempsAvailable = bool(temps_);
        if (temps_ && readTemps) {
            s.tempsQueried = true;
            s.hotspot = temps_->hotspot();
            s.vram = temps_->vram();
        }
    }
    if (generation == wantedGeneration_.load()) Q_EMIT sampled(generation, s);
}

void NvidiaStatusWorker::voltageClock(quint64 generation, quint64 token) {
    // Read the frequency *after* the voltage subprocess completes, as before.
    if (generation != wantedGeneration_.load()) return;
    Q_EMIT voltageClockReady(generation, token, nvml_ ? nvml_->clock(0).value_or(0) : 0);
}

void NvidiaStatusWorker::close() {
    temps_.reset();
    nvml_.reset();
    attempted_ = tempsTried_ = blackwell_ = false;
    Q_EMIT closed();
}
