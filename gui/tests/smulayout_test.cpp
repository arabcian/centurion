#include "../src/smulayout.h"

#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s\n", #x); return 1; } } while (false)

using smulayout::Card;
using Rows = QList<QList<int>>;

int main() {
    // The five SMU cards: limits, power, rails, voltages, clocks.
    const QList<Card> smu{{260, 236}, {220, 192}, {300, 170}, {220, 214}, {250, 170}};
    CHECK(smulayout::rows(smu, 1745, 8, 600) == (Rows{{0, 1, 2, 3, 4}}));
    // Too narrow for five: the larger row comes first, and an overflowing
    // page still never takes the lopsided 4 + 1.
    CHECK(smulayout::rows(smu, 1000, 8, 2000) == (Rows{{0, 1, 2}, {3, 4}}));
    CHECK(smulayout::rows(smu, 1500, 8, 300) == (Rows{{0, 1, 2}, {3, 4}}));
    CHECK(smulayout::rows(smu, 640, 8, 700) == (Rows{{0, 1}, {2, 3}, {4}}));
    // Every card fits only alone.
    CHECK(smulayout::rows(smu, 280, 8, 2000) == (Rows{{0}, {1}, {2}, {3}, {4}}));
    // Narrower than a card: one per row, never dropped.
    CHECK(smulayout::rows(smu, 100, 8, 2000).size() == 5);

    // Six equal cards with room for four: 3 + 3 beats 4 + 2.
    const QList<Card> six(6, Card{200, 150});
    CHECK(smulayout::rows(six, 850, 8, 2000) == (Rows{{0, 1, 2}, {3, 4, 5}}));
    // Similar heights share a row when the page is tall enough.
    const QList<Card> mixed{{200, 300}, {200, 300}, {200, 100}, {200, 100}};
    CHECK(smulayout::rows(mixed, 420, 8, 2000) == (Rows{{0, 1}, {2, 3}}));
    CHECK(smulayout::rows({}, 800, 8, 600).isEmpty());

    // The CCD pair: side by side when both fit, otherwise stacked.
    const QList<Card> pair(2, Card{640, 240});
    CHECK(smulayout::rows(pair, 1300, 8, 600) == (Rows{{0, 1}}));
    CHECK(smulayout::rows(pair, 1200, 8, 600) == (Rows{{0}, {1}}));

    CHECK(smulayout::tileColumns(6, 120, 1745, 8) == 6);
    CHECK(smulayout::tileColumns(6, 120, 600, 8) == 3);
    CHECK(smulayout::tileColumns(6, 120, 300, 8) == 2);
    CHECK(smulayout::tileColumns(6, 120, 100, 8) == 1);
    std::puts("smulayout: ok");
    return 0;
}
