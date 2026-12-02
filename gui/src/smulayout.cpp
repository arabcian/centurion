#include "smulayout.h"

#include <algorithm>
#include <limits>

namespace smulayout {
QList<QList<int>> rows(const QList<Card> &cards, int width, int gap, int height) {
    const int n = int(cards.size());
    QList<QList<int>> best;
    double bestCost = std::numeric_limits<double>::infinity();
    // One table row across the page: the unit for the symmetry penalties.
    const double strip = 24.0 * width;
    // Bit i - 1 of `breaks` starts a new row at card i.
    const unsigned splits = n >= 1 && n <= 12 ? 1u << (n - 1) : 0;
    for (unsigned breaks = 0; breaks < splits; ++breaks) {
        QList<QList<int>> plan{{0}};
        for (int i = 1; i < n; ++i) {
            if (breaks & (1u << (i - 1))) plan.append(QList<int>{});
            plan.last().append(i);
        }
        bool fits = true, descending = true;
        int total = -gap, fewest = n, most = 0, previous = n;
        double waste = 0;
        for (const auto &row : plan) {
            const int count = int(row.size());
            const int cell = (width - (count - 1) * gap) / count;
            int tallest = 0;
            for (int i : row) {
                fits = fits && cards[i].minWidth <= cell;
                tallest = std::max(tallest, cards[i].height);
            }
            for (int i : row) waste += double(tallest - cards[i].height) * cell;
            total += tallest + gap;
            fewest = std::min(fewest, count);
            most = std::max(most, count);
            descending = descending && count <= previous;
            previous = count;
        }
        if (!fits) continue;
        // Uneven rows cost by their ratio: 3 + 2 is mild, 4 + 1 is not.
        const double cost = waste + (0.5 * total + 4.0 * std::max(0, total - height)) * width
                            + 200.0 * width * (double(most) / fewest - 1) + (descending ? 0 : strip);
        if (cost < bestCost) {
            bestCost = cost;
            best = plan;
        }
    }
    if (best.isEmpty())
        for (int i = 0; i < n; ++i) best.append(QList<int>{i});
    return best;
}

int tileColumns(int count, int minWidth, int width, int gap) {
    for (int columns = count; columns > 1; --columns)
        if (count % columns == 0 && columns * minWidth + (columns - 1) * gap <= width) return columns;
    return 1;
}
}
