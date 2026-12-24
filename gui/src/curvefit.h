#pragma once
// How the Experimental Curve Optimizer page shares a tall window: the slot rows open up to a limit, the reading tiles
// grow a little, the activity log takes the rest. Plain arithmetic, tests/curvefit_test.cpp.
#include <algorithm>

namespace curvefit {
constexpr int BASE = 38;  ///< the closest two slot rows stand
constexpr int CAP = 72;   ///< the widest
constexpr int KNEE = 20;  ///< so much a row gets from the first half of the spare height, less of what follows

struct Room {
    int view;  ///< the height there is
    int need;  ///< what the page takes with its rows at BASE and the log at its least
    int rows;  ///< slot rows under each other
    bool log;  ///< the log is open and takes its share
};

/// From one slot row to the next.
inline int pitch(const Room &r) {
    if (r.rows <= 0) return BASE;
    const int spare = std::max(0, r.view - r.need);
    const double knee = 2.0 * KNEE * r.rows;
    const double get = !r.log ? spare : spare <= knee ? spare * 0.5 : KNEE * r.rows + (spare - knee) * 0.3;
    return BASE + std::min(CAP - BASE, int(get / r.rows));
}

/// 0 at BASE, 1 at CAP: what stands in a row grows by it.
inline double growth(int pitch) { return std::clamp(double(pitch - BASE) / (CAP - BASE), 0.0, 1.0); }

/// The height of a reading tile. In more than one row the tiles keep their least height.
inline int tile(int floor, int pageHeight, int tileRows) {
    return tileRows > 1 ? floor : floor + int(std::clamp((pageHeight - 800) * 0.11, 0.0, 44.0));
}
}
