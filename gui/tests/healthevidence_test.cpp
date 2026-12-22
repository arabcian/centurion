// Health → This boot: the report filter applies at once, its setting is written once typing pauses.
// The report view and the health-reader fetch are stubs: only the page's own logic is under test.
#include "../src/advancedhealth.h"
#include "../src/diagreportview.h"
#include "../src/healthevidence.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <sys/stat.h>

static QString lastFilter;
DiagReportView::DiagReportView(QWidget *parent) : QWidget(parent) {}
void DiagReportView::setReport(const diag::Report &) {}
void DiagReportView::setMessage(const QString &) {}
void DiagReportView::setCompact(bool) {}
void DiagReportView::setFilterText(const QString &text) { lastFilter = text; }
diag::Report investigations::reportFor(const QString &, const QHash<QString, QJsonObject> &) { return {}; }
void investigations::fetch(QObject *, const QStringList &, std::function<void(QHash<QString, QJsonObject>, QStringList)>) {}

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void waitMs(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}
static QComboBox *focusOf(QWidget &page) {
    for (auto *c : page.findChildren<QComboBox *>()) if (c->isEditable()) return c;
    return nullptr;
}
static bool warned(QWidget &page) {
    for (auto *l : page.findChildren<QLabel *>()) if (l->text().contains(QLatin1String("could not be saved"))) return true;
    return false;
}

int main(int argc, char **argv) {
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
    QApplication app(argc, argv);
    const QString ini = config.filePath(QStringLiteral("centurion/gui.ini"));
    const auto stored = [&] { return QSettings(ini, QSettings::IniFormat).value(QStringLiteral("health/evidenceFocus")).toString(); };
    const auto written = [&] {  // every QSettings write changes it
        struct stat st {};
        ::stat(QFile::encodeName(ini).constData(), &st);
        return std::pair(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    };
    {
        HealthEvidencePage page;
        auto *focus = focusOf(page);
        // Fast typing: the filter follows each key, the file is written once, after the pause.
        for (const char *t : {"C", "CP", "CPU", "CPU ", "CPU 5"}) {
            focus->setEditText(QLatin1String(t));
            CHECK(lastFilter == QLatin1String(t).trimmed());
        }
        CHECK(!QFile::exists(ini));
        waitMs(600);
        CHECK(stored() == QLatin1String("CPU 5"));
        // The same trimmed value again: no write, not even on close.
        const auto before = written();
        focus->setEditText(QStringLiteral("CPU 5 "));
        waitMs(600);
        CHECK(written() == before);
    }
    const auto before = written();
    {
        // Opening applies the stored filter without writing it back.
        lastFilter.clear();
        HealthEvidencePage page;
        CHECK(focusOf(page)->currentText() == QLatin1String("CPU 5") && lastFilter == QLatin1String("CPU 5"));
        waitMs(600);
        CHECK(written() == before);
        // Closing before the pause ends keeps the last value; an empty filter is one too.
        focusOf(page)->setEditText(QString());
        CHECK(lastFilter.isEmpty());
    }
    CHECK(written() != before && stored().isEmpty());

    // A file in place of the configuration directory blocks writes even as root.
    const QString dir = config.filePath(QStringLiteral("centurion"));
    CHECK(QDir(dir).removeRecursively());
    QFile blocker(dir);
    CHECK(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    {
        HealthEvidencePage page;
        focusOf(page)->setEditText(QStringLiteral("Xid 79"));
        waitMs(600);
        CHECK(warned(page) && lastFilter == QLatin1String("Xid 79"));
        CHECK(blocker.remove());
        // Closing the page retries.
    }
    CHECK(stored() == QLatin1String("Xid 79"));

    if (!failures) std::puts("healthevidence: ok");
    return failures ? 1 : 0;
}
