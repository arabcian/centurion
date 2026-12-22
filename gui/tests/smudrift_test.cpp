#include "../src/smudrift.h"
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main() {
    const QJsonObject targets{{"ppt", 140}, {"tdc", 120}, {"tctl", 90}, {"shaper", QJsonObject{}}};
    const auto limit = [](const char *name, double v) { return QJsonObject{{"name", name}, {"limit", v}}; };
    const QJsonArray applied{limit("PPT", 140.0), limit("TDC", 119.6), limit("EDC", 200), limit("THM", 95)};
    // The reference holds what reads back as written; EDC is not the profile's, and Tctl was not taken by the firmware.
    const auto ref = smudrift::limits("performance", targets, applied, true);
    CHECK(ref == (QHash<QString, QString>{{"smu:PPT:performance", "140"}, {"smu:TDC:performance", "120"}}));
    const auto same = smudrift::limits("performance", targets, applied, false);
    for (auto it = ref.begin(); it != ref.end(); ++it) CHECK(same.value(it.key()) == it.value());
    // Something else lowered PPT.
    const auto now = smudrift::limits("performance", targets, {limit("PPT", 100), limit("TDC", 120)}, false);
    CHECK(now.value("smu:PPT:performance") == "100" && now.value("smu:TDC:performance") == "120");
    // Another power mode has its own limits: nothing to compare with the reference.
    const auto quiet = smudrift::limits("low-power", targets, {limit("PPT", 60)}, false);
    CHECK(quiet.size() == 1 && !ref.contains(quiet.begin().key()));
    if (!failures) std::printf("smudrift_test: all checks passed\n");
    return failures ? 1 : 0;
}
