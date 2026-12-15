#pragma once
#include <QByteArray>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>

// Short, explicitly requested diagnostic in a disposable child process.
// No CUDA headers, runtime linkage, context or JIT work in the desktop process.
namespace vfprobe {
template<class T> T symbol(void *lib, const char *name) {
    return reinterpret_cast<T>(dlsym(lib, name));
}
inline int run(QByteArray id) {
    if (!id.startsWith("GPU-") || id.size() != 40) return 2;
    void *nv = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    void *cu = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!cu || !nv) return 2;
    auto init = symbol<int(*)()>(nv, "nvmlInit_v2");
    auto lookup = symbol<int(*)(const char*,void**)>(nv, "nvmlDeviceGetHandleByUUID");
    auto clock = symbol<int(*)(void*,unsigned,unsigned*)>(nv, "nvmlDeviceGetClockInfo");
    auto start = symbol<int(*)(unsigned)>(cu, "cuInit");
    auto count = symbol<int(*)(int*)>(cu, "cuDeviceGetCount");
    auto device = symbol<int(*)(int*,int)>(cu, "cuDeviceGet");
    struct Uuid { char bytes[16]; };
    auto uuid = symbol<int(*)(Uuid*,int)>(cu, "cuDeviceGetUuid");
    auto retain = symbol<int(*)(void**,int)>(cu, "cuDevicePrimaryCtxRetain");
    auto current = symbol<int(*)(void*)>(cu, "cuCtxSetCurrent");
    auto load = symbol<int(*)(void**,const void*)>(cu, "cuModuleLoadData");
    auto function = symbol<int(*)(void**,void*,const char*)>(cu, "cuModuleGetFunction");
    using Address = unsigned long long;
    auto alloc = symbol<int(*)(Address*,size_t)>(cu, "cuMemAlloc_v2");
    auto copy = symbol<int(*)(void*,Address,size_t)>(cu, "cuMemcpyDtoH_v2");
    auto launch = symbol<int(*)(void*,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,
                                unsigned,void*,void**,void**)>(cu, "cuLaunchKernel");
    if (!init || !lookup || !clock || !start || !count || !device || !uuid || !retain ||
        !current || !load || !function || !alloc || !copy || !launch) return 2;
    void *gpu = nullptr, *ctx = nullptr, *module = nullptr, *kernel = nullptr;
    int n = 0, dev = -1;
    if (init() || lookup(id.constData(), &gpu) || start(0) || count(&n)) return 2;
    const auto expected = id.mid(4).replace("-", "").toLower();
    for (int i = 0; i < n; ++i) {
        Uuid value{};
        int candidate;
        if (!device(&candidate,i) && !uuid(&value,candidate) &&
            QByteArray(value.bytes,16).toHex() == expected) { dev = candidate; break; }
    }
    // One thread samples elapsed SM cycles and global timer nanoseconds.
    static constexpr char code[] = R"ptx(
.version 6.0
.target sm_50
.address_size 64
.visible .entry measure(.param .u64 output) {
    .reg .u64 %r<7>;
    .reg .pred %p;
    ld.param.u64 %r0, [output];
    mov.u64 %r1, %globaltimer;
    mov.u64 %r2, %clock64;
again:
    mov.u64 %r3, %globaltimer;
    sub.u64 %r4, %r3, %r1;
    setp.lt.u64 %p, %r4, 5000000;
    @%p bra again;
    mov.u64 %r5, %clock64;
    sub.u64 %r6, %r5, %r2;
    st.global.u64 [%r0], %r6;
    st.global.u64 [%r0+8], %r4;
    ret;
}
)ptx";
    Address out = 0, sample[2]{};
    void *args[] = {&out};
    if (dev < 0 || retain(&ctx,dev) || current(ctx) || load(&module,code) ||
        function(&kernel,module,"measure") || alloc(&out,sizeof sample)) return 2;
    int valid = 0;
    for (int i = 0; i < 10; ++i) {
        unsigned before = 0, after = 0;
        if (clock(gpu,1,&before) || launch(kernel,1,1,1,1,1,1,0,nullptr,args,nullptr) ||
            copy(sample,out,sizeof sample) || clock(gpu,1,&after)) return 2;
        if (i < 2 || !before || before != after || sample[1] < 5000000 || sample[1] > 6000000) continue;
        const double effective = 1000.0 * sample[0] / sample[1];
        if (effective <= 0 || effective > 10000) continue;
        std::printf("%u %.2f\n", before, effective);
        ++valid;
    }
    return valid >= 4 ? 0 : 3;
}
}
