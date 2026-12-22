// No Centurion hardware objects or helpers: exercise only the optional log and event observer.
#include "../src/perfprobe.h"
#include <QFile>
#include <QFileInfo>
#include <QHideEvent>
#include <QPaintEvent>
#include <QShowEvent>
#include <QTemporaryDir>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (false)

class FixtureWidget : public QWidget {
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Show || e->type() == QEvent::Hide || e->type() == QEvent::Paint)
            return true; // synthetic event; no real painting or showing a window
        return QWidget::event(e);
    }
};

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const QByteArray mode(argv[1]);
    const bool enabled = mode == "enabled";
    QTemporaryDir dir;
    if (!dir.isValid()) return 2;
    const auto path = dir.filePath("perf.tsv");
    qputenv("CENTURION_PERF_HEALTH", mode == "disabled" ? "0" : "1");
    if (mode == "no-log") qunsetenv("CENTURION_PERF_LOG");
    else qputenv("CENTURION_PERF_LOG", QFile::encodeName(path));
    QApplication app(argc, argv);

    CHECK(perfprobe::healthEnabled() == enabled);
    CHECK(perfprobe::healthDelta(10, 15) == 5);
    CHECK(perfprobe::healthDelta(-1, 15) == -1);
    CHECK(perfprobe::healthDelta(10, 5) == -1);
    {
        perfprobe::HealthSpan scope("fixture_span");
        scope.finish();
        scope.finish(); // repeated completion and destructor must not duplicate rows
    }
    { perfprobe::HealthSpan scope("fixture_raii"); }
    perfprobe::healthRecord("fixture_missing", 0, {}, {});

    FixtureWidget w;
    const auto before = w.children().size();
    perfprobe::watchHealth(&w);
    CHECK(w.children().size() == before + (enabled ? 1 : 0));
    QShowEvent show;
    QHideEvent hide;
    QPaintEvent paint(QRect(0, 0, 1, 1));
    for (auto *e : {static_cast<QEvent *>(&show), static_cast<QEvent *>(&paint), static_cast<QEvent *>(&paint),
                    static_cast<QEvent *>(&hide), static_cast<QEvent *>(&show), static_cast<QEvent *>(&hide),
                    static_cast<QEvent *>(&paint), static_cast<QEvent *>(&show), static_cast<QEvent *>(&paint)})
        QCoreApplication::sendEvent(&w, e);
    CHECK(!w.isVisible());
    if (!enabled) {
        CHECK(!QFileInfo::exists(path));
        return failures != 0;
    }

    QFile log(path);
    if (!log.open(QIODevice::ReadOnly)) return 2;
    int spans = 0, events = 0, explicitSpans = 0, raiiSpans = 0, missingSpans = 0;
    QList<unsigned> paintedVisits;
    for (const auto &line : log.readAll().split('\n')) {
        if (line.isEmpty()) continue;
        const auto fields = line.split('\t');
        if (fields[0] == "health_span") {
            ++spans;
            CHECK(fields.size() == 11);
            if (fields.size() != 11) continue;
            if (fields[1] == "fixture_span") ++explicitSpans;
            else if (fields[1] == "fixture_raii") ++raiiSpans;
            else if (fields[1] == "fixture_missing") {
                ++missingSpans;
                for (int i = 3; i < fields.size(); ++i) CHECK(fields[i] == "-1");
            } else if (fields[1] == "health_show_to_parent_paint") {
                paintedVisits << fields[2].toUInt();
            } else CHECK(false);
            for (int i = 3; i < fields.size(); ++i) {
                bool ok = false;
                const auto n = fields[i].toLongLong(&ok);
                CHECK(ok && n >= -1);
            }
        } else if (fields[0] == "health_event") {
            ++events;
            CHECK(fields.size() == 5);
        } else CHECK(false);
    }
    CHECK(explicitSpans == 1 && raiiSpans == 1 && missingSpans == 1);
    CHECK(spans == 5 && events == 7);
    CHECK((paintedVisits == QList<unsigned>{1, 3}));
    return failures != 0;
}
