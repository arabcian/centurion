// Stand-in for libnvidia-ml.so.1 in resourcereactive_test: nvmlInit_v2 fails while
// CENTURION_FAKE_NVML_FAIL is set, and the device reports 42 % load, half its VRAM and 61 °C.
#include <cstdlib>
#include <cstring>

extern "C" {
int nvmlInit_v2() { return std::getenv("CENTURION_FAKE_NVML_FAIL") ? 1 : 0; }
int nvmlShutdown() { return 0; }
int nvmlDeviceGetHandleByPciBusId_v2(const char *, void **device) { static int gpu; *device = &gpu; return 0; }
int nvmlDeviceGetUtilizationRates(void *, unsigned *rates) { rates[0] = 42; rates[1] = 0; return 0; }
int nvmlDeviceGetMemoryInfo(void *, unsigned long long *memory) { memory[0] = 8; memory[1] = 4; memory[2] = 4; return 0; }
int nvmlDeviceGetTemperature(void *, unsigned, unsigned *celsius) { *celsius = 61; return 0; }
}
