// The scene and power mode pictures: every stored value and mode has its own, and accents map to the nearest tone.
#include "../src/sceneicons.h"

#include <QGuiApplication>
#include <QSet>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QByteArray bytes(const QImage &i) { return QByteArray(reinterpret_cast<const char *>(i.constBits()), i.sizeInBytes()); }

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    using namespace sceneicons;
    // Scene files written before the pictures keep their icon.
    for (const char *old : {"◆", "★", "☾", "☀", "⚡", "♫", "❄", "🎮", "💻", "🔋", "🎬", "🎧"}) CHECK(icons().contains(QString::fromUtf8(old)));
    QSet<QByteArray> seen;
    for (const QString &i : icons()) seen << bytes(scene(i, tones().first(), 64));
    CHECK(seen.size() == icons().size());
    seen.clear();
    for (const char *p : {"low-power", "cool", "quiet", "balanced", "balanced-performance", "performance", "max-power", "custom"})
        seen << bytes(power(QString::fromLatin1(p), 64));
    CHECK(seen.size() == 8);
    seen.clear();
    for (int b : {0, 1, 2, 4, 8, 16, 24, 32}) seen << bytes(scene({}, {}, 64, b));
    CHECK(seen.size() == 8);

    for (const QString &t : tones()) CHECK(tone(t) == t);
    const auto maps = [](const char *from, int to) { return tone(QString::fromLatin1(from)) == tones().at(to); };
    CHECK(maps("#ff0000", 0) && maps("#ff8019", 1) && maps("#ffd700", 2) && maps("#00ff00", 3));
    CHECK(maps("#69c7db", 4) && maps("#00aaff", 5) && maps("#5500ff", 6) && maps("#ffffff", 7));
    CHECK(maps("", 4) && maps("not a colour", 4) && maps("#000000", 7));
    CHECK(bytes(scene(QStringLiteral("?"), {}, 64)) == bytes(scene({}, {}, 64)));  // unknown: the default picture
    if (!failures) std::puts("sceneicons: all checks passed");
    return failures ? 1 : 0;
}
