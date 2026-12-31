#include "../src/throttlestop.h"
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static QString text(const QString &ini, int profile) {
    QStringList out;
    for (const auto &o : throttlestop::parse(ini, profile)) out << QStringLiteral("%1 %2").arg(o.plane).arg(o.mv, 0, 'f', 1);
    return out.join(", ");
}

int main() {
    // The planes in ThrottleStop's order (gpu before cache), 11 signed bits of 1/1.024 mV.
    CHECK(text("[ThrottleStop]\nFIVRVoltage00=0xF8000000\nFIVRVoltage10=0xFF800000\nFIVRVoltage20=0xFC000000\n"
               "FIVRVoltage30=0xF9A00000\nFIVRVoltage40=0x00800000\n", 0) == "core -62.5, gpu -3.9, cache -31.3, uncore -49.8, analogio 3.9");
    // Only the chosen profile, only the section, without regard to case, spaces or the 0x.
    CHECK(text("[Other]\nFIVRVoltage01=0xF8000000\n[throttlestop]\r\n fivrvoltage01 = F8000000 \r\nFIVRVoltage02=0xFC000000\n[Next]\nFIVRVoltage21=0xFC000000\n", 1) == "core -62.5");
    // Zero, no number, an unknown plane and a line without a value are no offset.
    CHECK(text("[ThrottleStop]\nFIVRVoltage00=0x00000000\nFIVRVoltage10=zzz\nFIVRVoltage50=0xF8000000\nFIVRVoltage20\n", 0).isEmpty());
    // Repeated: both, so that the last one wins.
    CHECK(text("[ThrottleStop]\nFIVRVoltage00=0xF8000000\nFIVRVoltage00=0xFC000000\n", 0) == "core -62.5, core -31.3");
    return 0;
}
