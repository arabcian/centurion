#include "../src/curvefit.h"
#include <cstdio>

using namespace curvefit;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

int main() {
    // No room to spare: the closest rows, also when the page has to scroll.
    CHECK(pitch({500, 600, 8, true}) == BASE);
    CHECK(pitch({600, 600, 8, true}) == BASE);
    CHECK(pitch({600, 600, 0, true}) == BASE);
    // Half of the first spare height, then 30 %, never past the limit.
    CHECK(pitch({760, 600, 8, true}) == BASE + 10);
    CHECK(pitch({920, 600, 8, true}) == BASE + KNEE);
    CHECK(pitch({1000, 600, 8, true}) == BASE + KNEE + 3);
    CHECK(pitch({5000, 600, 8, true}) == CAP);
    // A closed log leaves the rows everything, up to the same limit.
    CHECK(pitch({760, 600, 8, false}) == BASE + 20);
    CHECK(pitch({1000, 600, 8, false}) == CAP);
    // Rows never move together while the window grows, and the log never loses height.
    for (int rows : {8, 16}) {
        int last = 0, rest = 0;
        for (int view = 400; view < 3000; ++view) {
            const int now = pitch({view, 600, rows, true}), log = view - 600 - rows * (now - BASE);
            CHECK(now >= last && now <= CAP);
            if (view > 600) CHECK(log >= rest - rows);
            last = now;
            rest = log;
        }
    }
    CHECK(growth(BASE) == 0.0 && growth(CAP) == 1.0 && growth(CAP + 9) == 1.0 && growth(0) == 0.0);
    CHECK(tile(68, 700, 1) == 68 && tile(68, 900, 1) == 79 && tile(68, 1049, 1) == 95);
    CHECK(tile(68, 1340, 1) == 112 && tile(68, 4000, 1) == 112);
    CHECK(tile(68, 1500, 2) == 68);
    if (!failed) std::puts("curvefit: ok");
    return failed ? 1 : 0;
}
