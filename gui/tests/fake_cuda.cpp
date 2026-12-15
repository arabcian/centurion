// Stand-in for libcuda.so.1 in the GPU Curve probe test. No kernel runs: each launch
// "measures" the next sample from the environment.
//   CENTURION_FAKE_CUDA_UUIDS   device UUIDs in CUDA order, 32 hex digits, comma-separated
//                               (default: the fake NVML GPU)
//   CENTURION_FAKE_CUDA_SAMPLES "cycles:nanoseconds" per launch, comma-separated, used in turn
//                               (default 11000000:5500000, 2000 MHz)
//   CENTURION_FAKE_CUDA_JIT_FAIL cuModuleLoadData fails, as a driver without PTX JIT would
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
using Address = unsigned long long;
const char *env(const char *name, const char *fallback) {
    const char *value = std::getenv(name);
    return value && *value ? value : fallback;
}
std::vector<std::string> list(const char *name, const char *fallback) {
    std::vector<std::string> out;
    std::string value = env(name, fallback);
    for (std::size_t at = 0;;) {
        const auto comma = value.find(',', at);
        out.push_back(value.substr(at, comma - at));
        if (comma == std::string::npos) return out;
        at = comma + 1;
    }
}
unsigned long long sample[2];
unsigned launches;
int ctx, module, kernel;
}

extern "C" {
int cuInit(unsigned) { return 0; }
int cuDeviceGetCount(int *count) {
    *count = int(list("CENTURION_FAKE_CUDA_UUIDS", "11111111222233334444555555555555").size());
    return 0;
}
int cuDeviceGet(int *device, int ordinal) { *device = ordinal; return 0; }
int cuDeviceGetUuid(char *bytes, int device) {
    const auto ids = list("CENTURION_FAKE_CUDA_UUIDS", "11111111222233334444555555555555");
    if (device < 0 || device >= int(ids.size()) || ids[std::size_t(device)].size() != 32) return 101;
    for (int i = 0; i < 16; ++i)
        bytes[i] = char(std::stoi(ids[std::size_t(device)].substr(std::size_t(i) * 2, 2), nullptr, 16));
    return 0;
}
int cuDevicePrimaryCtxRetain(void **context, int) { *context = &ctx; return 0; }
int cuCtxSetCurrent(void *) { return 0; }
int cuModuleLoadData(void **out, const void *image) {
    if (std::getenv("CENTURION_FAKE_CUDA_JIT_FAIL") || !std::strstr(static_cast<const char *>(image), "%globaltimer"))
        return 218;  // CUDA_ERROR_INVALID_PTX
    *out = &module;
    return 0;
}
int cuModuleGetFunction(void **out, void *, const char *name) {
    if (std::strcmp(name, "measure") != 0) return 500;
    *out = &kernel;
    return 0;
}
int cuMemAlloc_v2(Address *address, std::size_t size) {
    if (size != sizeof sample) return 1;
    *address = reinterpret_cast<Address>(&sample);
    return 0;
}
int cuMemcpyDtoH_v2(void *out, Address from, std::size_t size) {
    if (from != reinterpret_cast<Address>(&sample) || size != sizeof sample) return 1;
    std::memcpy(out, sample, size);
    return 0;
}
int cuLaunchKernel(void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned,
                   unsigned, void *, void **params, void **) {
    if (*static_cast<Address *>(params[0]) != reinterpret_cast<Address>(&sample)) return 1;
    const auto samples = list("CENTURION_FAKE_CUDA_SAMPLES", "11000000:5500000");
    const auto &next = samples[launches++ % samples.size()];
    sample[0] = std::stoull(next);
    sample[1] = std::stoull(next.substr(next.find(':') + 1));
    return 0;
}
}
