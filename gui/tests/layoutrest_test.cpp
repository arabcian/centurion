// Parts that place their children themselves must come to rest: an arrangement that asks for the next one keeps a
// processor core busy while the window is only open.
#include <QApplication>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include "../src/livetiles.h"
#include "../src/shell.h"
#include "../src/theme.h"

QIcon appIcon(int) { return {}; }

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
struct Counter final : QObject {
    int requests = 0;
    bool eventFilter(QObject *, QEvent *e) override {
        requests += e->type() == QEvent::LayoutRequest;
        return false;
    }
};
void run(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
}
/// Layout requests of the whole program in a quarter of a second, once it has had time to settle.
int unrest() {
    run(150);
    Counter counter;
    qApp->installEventFilter(&counter);
    run(250);
    qApp->removeEventFilter(&counter);
    return counter.requests;
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    CHECK(theme::saveTheme(QStringLiteral("pastel-dusty-coral")));
    theme::load();
    CHECK(theme::experimentalEnabled());
    theme::apply(app);

    shell::TopBar bar;
    auto *chip = new QPushButton(QStringLiteral("Firmware controlled"));
    chip->setProperty("fullText", chip->text());
    bar.addState(chip);
    QList<QPushButton *> keys;
    for (const char *name : {"Home", "Health", "CPU", "GPU", "Firmware", "Optimize", "Scenes", "Lighting"}) {
        auto *key = new QPushButton(QString::fromLatin1(name));
        key->setObjectName(QStringLiteral("expNavButton"));
        key->setCheckable(true);
        key->setProperty("navLabel", key->text());
        keys << key;
    }
    keys.first()->setChecked(true);
    bar.setModel(QStringLiteral("Legion Pro 7 16AFR10H"));
    bar.setNavigation(keys);
    bar.show();
    for (const int width : {1844, 1500, 1200, 900, 760, 1844}) {
        bar.resize(width, shell::TopBar::HEIGHT);
        CHECK(unrest() == 0);
    }
    // A longer state still gets its room.
    const int before = chip->width();
    chip->setProperty("fullText", QStringLiteral("Firmware controlled, partly applied"));
    chip->setText(chip->property("fullText").toString());
    CHECK(unrest() == 0);
    CHECK(chip->width() > before && chip->width() >= chip->sizeHint().width());

    QWidget page;
    auto *row = new QHBoxLayout(&page);
    auto *value = new QLabel(QStringLiteral("71 °C"));
    auto *card = new livetiles::SensorCard(QStringLiteral("Processor"), "cpu", livetiles::Sparkline::Series::Cpu, value);
    row->addWidget(card);
    QList<QLabel *> readings;
    for (int i = 0; i < 4; ++i) {
        auto *reading = new QLabel(QStringLiteral("%1 W").arg(20 + i)), *detail = new QLabel;
        card->addRow(new QLabel(QStringLiteral("CCD%1").arg(i)), reading, detail);
        card->setDetail(detail, QStringLiteral("5.4 GHz · balance_performance"));
        readings << reading;
    }
    page.show();
    for (const QSize size : {QSize(900, 420), QSize(420, 420), QSize(900, 420)}) {
        page.resize(size);
        CHECK(unrest() == 0);
    }
    readings.last()->hide();
    CHECK(unrest() == 0);
    std::puts("layout rest: ok");
    return 0;
}
