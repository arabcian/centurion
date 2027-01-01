#include "../src/tuningviewstate.h"
#include <iostream>
int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char *name) { if (!ok) { std::cerr << name << '\n'; ++failures; } };
    check(tuningview::valueText(QJsonValue(qint64(8589934592LL))) == "8589934592", "64-bit value");
    check(tuningview::valueText(QJsonValue()) .isEmpty(), "missing value");
    check(tuningview::valueText(QJsonValue(QStringLiteral("performance"))) == "performance", "string");
    return failures ? 1 : 0;
}
