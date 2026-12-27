#include "../src/curvefit.h"
#include <cstdio>

using namespace curvefit;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

int main() {
    constexpr int MOST = CAP - BASE;
    // No room to spare: the closest rows, also when the page has to scroll.
    CHECK(opened({500, 600, 8, true, 39}) == 0);
    CHECK(opened({600, 600, 8, true, 39}) == 0);
    CHECK(opened({900, 600, 0, true, 39}) == 0);
    // Half of the first spare height, then 30 %, never past the limit.
    CHECK(opened({760, 600, 8, true, 0}) == 80);
    CHECK(opened({920, 600, 8, true, 0}) == 8 * KNEE);
    CHECK(opened({1000, 600, 8, true, 0}) == 8 * KNEE + 24);
    CHECK(opened({5000, 600, 8, true, 0}) == 8 * MOST);
    // The log is shorter by the trim, but never than its least height.
    CHECK(opened({1000, 600, 8, true, 39}) == 8 * KNEE + 24 + 39);
    CHECK(opened({620, 600, 8, true, 39}) == 20);
    // A closed log leaves the rows everything, up to the same limit.
    CHECK(opened({760, 600, 8, false, 39}) == 160);
    CHECK(opened({1000, 600, 8, false, 39}) == 8 * MOST);
    // Pixel by pixel: while the window grows neither the rows nor the log jump or turn back.
    for (int rows : {8, 16}) {
        int last = 0, rest = 0;
        for (int view = 600; view < 3000; ++view) {
            const int now = opened({view, 600, rows, true, 39}), log = view - 600 - now;
            CHECK(now >= last && now <= last + 1 && now <= rows * MOST);
            CHECK(log >= rest);
            last = now;
            rest = log;
        }
    }
    // The rows' parts add up and differ by a pixel at most.
    for (int all = 0; all <= 8 * MOST; ++all) {
        int sum = 0;
        for (int i = 0; i < 8; ++i) {
            const int own = part(all, 8, i);
            CHECK(own >= all / 8 && own <= all / 8 + 1);
            sum += own;
        }
        CHECK(sum == all);
    }
    CHECK(growth(0, 8) == 0.0 && growth(8 * (FULL - BASE), 8) == 1.0 && growth(8 * MOST, 8) == 1.0 && growth(9, 0) == 0.0);
    CHECK(tile(68, 700, 1) == 68 && tile(68, 900, 1) == 79 && tile(68, 1049, 1) == 95);
    CHECK(tile(68, 1340, 1) == 112 && tile(68, 4000, 1) == 112);
    CHECK(tile(68, 1500, 2) == 68);
    if (!failed) std::puts("curvefit: ok");
    return failed ? 1 : 0;
}
