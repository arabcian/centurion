// CPPC ranks of an X3D processor in cache mode, seen as in frequency mode.
#include "../src/cppcranks.h"
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using namespace cppcranks;

int main() {
    CHECK(!complete({}) && !complete({1, std::nullopt}) && complete({1, 2}));

    // The same order, also with ranks clipped to one value; two cores the other way round are another firmware state.
    CHECK(sameOrder({3, 2, 1}, {30, 20, 10}) && sameOrder({3, 3, 1}, {30, 20, 10}) && sameOrder({3, 2, 1}, {20, 20, 10}));
    CHECK(!sameOrder({3, 2, 1}, {20, 30, 10}) && !sameOrder({3, 2}, {30, 20, 10}));
    CHECK(sameOrder({3, std::nullopt, 1}, {30, 99, 10}));

    // The record counts while it has the live order, whatever the other CCD says.
    auto v = inFrequencyMode({200, 190, 180}, {150, 140, 130}, {});
    CHECK(v.source == View::Recorded && v.shown == Ranks({150, 140, 130}) && v.tied.isEmpty());

    // A stale or partial one does not: the k-th best core takes the other CCD's k-th best value.
    for (const Ranks &record : {Ranks{140, 150, 130}, Ranks{150, std::nullopt, 130}, Ranks{}}) {
        v = inFrequencyMode({200, 180, 190}, record, {100, 120, 110});
        CHECK(v.source == View::Exchanged && v.shown == Ranks({120, 100, 110}) && v.tied.isEmpty());
    }
    // Cores with one rank get one value and are marked.
    v = inFrequencyMode({200, 200, 190, 180}, {}, {101, 102, 103, 104});
    CHECK(v.shown == Ranks({104, 104, 102, 101}) && v.tied == QSet<int>({0, 1}));

    // Nothing to map from: the other CCD is parked or has another size, or a core is not readable.
    CHECK(inFrequencyMode({200, 190}, {}, {}).source == View::Live);
    CHECK(inFrequencyMode({200, 190}, {}, {100, 110, 120}).source == View::Live);
    CHECK(inFrequencyMode({200, 190}, {}, {100, std::nullopt}).source == View::Live);
    v = inFrequencyMode({200, std::nullopt}, {}, {100, 110});
    CHECK(v.source == View::Live && v.shown == Ranks({200, std::nullopt}));
    return 0;
}
