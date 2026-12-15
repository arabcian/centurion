#include "../src/vflive.h"
#include <climits>

int main() {
    using vflive::candidates;
    using V = std::vector<int>;
    constexpr int curve[]{210, 1905, 1935, 2775, 2775, 2760, 2775};
    if (!candidates({}, 210).empty() || !candidates(curve, 0).empty()) return 1;
    if (!candidates(curve, 209).empty() || !candidates(curve, 2776).empty()
        || !candidates(curve, UINT_MAX).empty()) return 2;
    if (candidates(curve, 1927) != V{2} || candidates(curve, 210) != V{0}) return 3;
    if (candidates(curve, 1920) != V{1, 2}) return 4;
    if (candidates(curve, 2775) != V{3, 4, 6}) return 5;
    if (candidates(curve, 2760) != V{5}) return 6;
    constexpr int bad[]{0, 1500};
    if (!candidates(bad, 1500).empty()) return 7;
    return 0;
}
