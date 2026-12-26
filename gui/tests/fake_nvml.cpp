// Stand-in for libnvidia-ml.so.1 in resourcereactive_test: nvmlInit_v2 fails while
// CENTURION_FAKE_NVML_FAIL is set, and the device reports 42 % load, half its VRAM and 61 °C.
// The GPU Curve tests also read a UUID, clocks, P-state and utilisation from it:
//   CENTURION_FAKE_NVML_UUID   device UUID (default GPU-11111111-2222-3333-4444-555555555555)
//   CENTURION_FAKE_NVML_CLOCK  graphics clock in MHz (default 2265)
//   CENTURION_FAKE_NVML_SM     SM clocks returned in turn, comma-separated (default 2000)
//   CENTURION_FAKE_NVML_UTIL   "gpu,memory" percent (default 42,0)
//   CENTURION_FAKE_NVML_PSTATE performance state (default 0; 32 = unknown)
//   CENTURION_FAKE_NVML_LOST   every device query fails (driver lost)
// Built a second time with CENTURION_FAKE_NVML_MINIMAL: no utilisation or P-state symbols.
#include <cstdlib>
#include <cstring>
#include <string>
#include <chrono>
#include <thread>

namespace {
const char *env(const char *name, const char *fallback) {
    const char *value = std::getenv(name);
    return value && *value ? value : fallback;
}
bool lost() { return std::getenv("CENTURION_FAKE_NVML_LOST") != nullptr; }
const char *uuid() { return env("CENTURION_FAKE_NVML_UUID", "GPU-11111111-2222-3333-4444-555555555555"); }
int gpu;
}

extern "C" {
int nvmlInit_v2() {
    if (const auto *delay = std::getenv("CENTURION_FAKE_NVML_INIT_DELAY_MS"))
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(delay)));
    return std::getenv("CENTURION_FAKE_NVML_FAIL") ? 1 : 0;
}
int nvmlShutdown() { return 0; }
int nvmlDeviceGetHandleByPciBusId_v2(const char *, void **device) { *device = &gpu; return 0; }
int nvmlDeviceGetHandleByIndex_v2(unsigned index, void **device) {
    if (index) return 2;
    *device = &gpu;
    return 0;
}
int nvmlDeviceGetHandleByUUID(const char *id, void **device) {
    if (std::strcmp(id, uuid()) != 0) return 6;
    *device = &gpu;
    return 0;
}
int nvmlDeviceGetUUID(void *, char *out, unsigned size) {
    if (lost()) return 15;
    if (std::strlen(uuid()) + 1 > size) return 7;
    std::strcpy(out, uuid());
    return 0;
}
// {current, mode, supported}: Adaptive now, Adaptive / Prefer max / Auto offered.
int nvmlDeviceGetPowerMizerMode_v1(void *, unsigned *modes) { if (lost()) return 15; modes[0] = modes[1] = 0; modes[2] = 0b111; return 0; }
int nvmlDeviceGetMemoryInfo(void *, unsigned long long *memory) { memory[0] = 8; memory[1] = 4; memory[2] = 4; return 0; }
int nvmlDeviceGetTemperature(void *, unsigned, unsigned *celsius) { if (lost()) return 15; *celsius = 61; return 0; }
int nvmlDeviceGetPowerUsage(void *, unsigned *milliwatts) { if (lost()) return 15; *milliwatts = 80500; return 0; }
int nvmlDeviceGetClockInfo(void *, unsigned type, unsigned *mhz) {
    if (lost()) return 15;
    if (type != 1) { *mhz = unsigned(std::atoi(env("CENTURION_FAKE_NVML_CLOCK", "2265"))); return 0; }
    static unsigned call;
    const std::string list = env("CENTURION_FAKE_NVML_SM", "2000");
    unsigned count = 1;
    for (char c : list) count += c == ',';
    std::size_t at = 0;
    for (unsigned skip = call++ % count; skip; --skip) at = list.find(',', at) + 1;
    *mhz = unsigned(std::atoi(list.c_str() + at));
    return 0;
}
#ifndef CENTURION_FAKE_NVML_MINIMAL
int nvmlDeviceGetUtilizationRates(void *, unsigned *rates) {
    if (lost()) return 15;
    const char *value = env("CENTURION_FAKE_NVML_UTIL", "42,0");
    rates[0] = unsigned(std::atoi(value));
    const char *comma = std::strchr(value, ',');
    rates[1] = comma ? unsigned(std::atoi(comma + 1)) : 0;
    return 0;
}
int nvmlDeviceGetPerformanceState(void *, unsigned *state) {
    if (lost()) return 15;
    *state = unsigned(std::atoi(env("CENTURION_FAKE_NVML_PSTATE", "0")));
    return 0;
}
#endif
}
