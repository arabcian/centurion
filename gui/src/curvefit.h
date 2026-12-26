#pragma once
// How the Experimental Curve Optimizer page shares a tall window: the slot rows open up to a limit, the reading tiles
// grow a little, the activity log takes the rest, less a few lines. Plain arithmetic, tests/curvefit_test.cpp.
#include <algorithm>

namespace curvefit {
constexpr int BASE = 38;  ///< the closest two slot rows stand
constexpr int FULL = 72;  ///< here what stands in a row has its largest size
constexpr int CAP = 80;   ///< the widest
constexpr int KNEE = 20;  ///< so much a row gets from the first half of the spare height, less of what follows

struct Room {
    int view;  ///< the height there is
    int need;  ///< what the page takes with its rows at BASE and the log at its least
    int rows;  ///< slot rows under each other
    bool log;  ///< the log is open and takes its share
    int trim;  ///< so much of that share goes to the rows after all
};

/// What the rows get together above BASE. It follows the window pixel by pixel, so nothing jumps while it is dragged.
inline int opened(const Room &r) {
    if (r.rows <= 0) return 0;
    const int spare = std::max(0, r.view - r.need);
    const double knee = 2.0 * KNEE * r.rows;
    const double get = !r.log ? spare : spare <= knee ? spare * 0.5 : KNEE * r.rows + (spare - knee) * 0.3;
    return std::min((CAP - BASE) * r.rows, int(std::min<double>(spare, r.log ? get + r.trim : get)));
}

/// Row `i`'s part of that: the parts differ by a pixel at most.
inline int part(int opened, int rows, int i) { return opened * (i + 1) / rows - opened * i / rows; }

/// 0 at BASE, 1 at FULL: what stands in a row grows by it.
inline double growth(int opened, int rows) { return rows > 0 ? std::clamp(double(opened) / rows / (FULL - BASE), 0.0, 1.0) : 0.0; }

/// The height of a reading tile. In more than one row the tiles keep their least height.
inline int tile(int floor, int pageHeight, int tileRows) {
    return tileRows > 1 ? floor : floor + int(std::clamp((pageHeight - 800) * 0.11, 0.0, 44.0));
}
}
