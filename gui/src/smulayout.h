#pragma once

#include <QList>

// Card placement for the SMU Telemetry page. Every row spans the full width
// with equal-width cards, so each row is mirror-symmetric. Among the row
// splits that fit, the planner prefers rows with equal card counts, then
// the least empty card area, without overflowing the given height.
namespace smulayout {
struct Card {
    int minWidth = 0;
    int height = 0;
};

// Rows of card indices in their original order. Cards that are wider than
// `width` still get a row each.
QList<QList<int>> rows(const QList<Card> &cards, int width, int gap, int height);

// Columns for `count` equal tiles: the largest divisor of `count` whose
// tiles are at least `minWidth` wide, so every tile row is full.
int tileColumns(int count, int minWidth, int width, int gap);
}
