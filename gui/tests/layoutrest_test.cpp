// Parts that place their children themselves must come to rest: an arrangement that asks for the next one keeps a
// processor core busy while the window is only open.
#include <QApplication>
#include <QCheckBox>
#include <QScrollBar>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include "../src/experimentalui.h"
#include "../src/healthboard.h"
#include "../src/homeparts.h"
#include "../src/livetiles.h"
#include "../src/shell.h"
#include "../src/theme.h"
#include "../src/wraprow.h"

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

    // A row of keys breaks into lines instead of cutting a word, and a low page scrolls instead of piling up its parts.
    auto *body = new QWidget;
    auto *column = new QVBoxLayout(body);
    auto *keysRow = pageparts::wrapRow();
    auto *note = new QLabel(QStringLiteral("Report displayed a while ago: a snapshot, not live data, kept for as long as the window is open"));
    note->setWordWrap(true);
    keysRow->addWidget(note, 1);
    QList<QPushButton *> tools;
    for (const char *name : {"Export preview", "Pin Snapshot", "Compare Snapshot", "Cross-Boot History", "Copy report", "Save report"}) {
        tools << new QPushButton(QString::fromLatin1(name));
        keysRow->addWidget(tools.last());
    }
    column->addLayout(keysRow);
    auto *under = new QLabel(QStringLiteral("Findings"));
    column->addWidget(under);
    pageparts::LowPage low(body);
    low.show();
    for (const QSize size : {QSize(1400, 300), QSize(420, 300), QSize(420, 90), QSize(700, 300), QSize(1400, 300)}) {
        low.resize(size);
        CHECK(unrest() == 0);
        QRect all;
        for (QPushButton *b : std::as_const(tools)) {
            CHECK(b->width() >= b->sizeHint().width() && b->height() >= b->sizeHint().height());
            CHECK(body->rect().contains(b->geometry()));
            for (QPushButton *other : std::as_const(tools)) CHECK(other == b || !other->geometry().intersects(b->geometry()));
            all |= b->geometry();
        }
        CHECK(!all.intersects(under->geometry()));
        CHECK((all.height() < 2 * tools.first()->height()) == (size.width() == 1400));
    }
    // Health: rows of one height while the page has the room, else each as high as its own cards.
    healthboard::Board board(new QFrame);
    QList<QFrame *> areas;
    for (int i = 0; i < 8; ++i) {
        areas << new QFrame;
        auto *body = new QWidget;
        body->setMinimumHeight(i < 4 ? 380 : 250);
        auto *card = new QVBoxLayout(areas.last());
        card->setContentsMargins(0, 0, 0, 0);
        card->addWidget(body);
    }
    board.resize(1316, 712);
    board.show();
    board.arrange(areas, true, 900);
    CHECK(board.grid()->rowMinimumHeight(0) == board.grid()->rowMinimumHeight(1) && board.minimumHeight() > 712);
    board.arrange(areas, true, 712);
    CHECK(board.minimumHeight() <= 712 && board.grid()->rowMinimumHeight(0) >= 380 && board.grid()->rowMinimumHeight(1) >= 250);
    CHECK(unrest() == 0);

    // Overview: the cards give up some height before the page scrolls.
    QScrollArea dashboard;
    auto *workspace = new homeparts::Workspace;
    auto *stack = new QVBoxLayout(workspace);
    auto *card1 = new QFrame;
    auto *inside = new QVBoxLayout(card1);
    auto *wrapped = new QLabel(QStringLiteral("One line where there is room for it"));
    wrapped->setWordWrap(true);
    inside->addWidget(wrapped);
    inside->addWidget(new homeparts::PowerMedal);
    stack->addWidget(card1);
    dashboard.setWidgetResizable(true);
    dashboard.setWidget(workspace);
    dashboard.show();
    const int ease = workspace->layout()->totalHeightForWidth(600);
    for (const int height : {ease + 60, ease - 20}) {
        dashboard.resize(620, height);
        CHECK(unrest() == 0);
        CHECK(dashboard.verticalScrollBar()->maximum() == 0);
    }
    dashboard.resize(620, 90);
    CHECK(unrest() == 0);
    CHECK(dashboard.verticalScrollBar()->maximum() > 0);

    // Eleven switches stand three across on a card of their own, whatever the pair of lists under them would like.
    experimentalui::ColumnBox columns(theme::GAP_M, true);
    auto *switches = columns.addSwitches(QStringLiteral("Switches"), "switch");
    QList<QCheckBox *> boxes;
    for (int i = 0; i < 11; ++i) { boxes << new QCheckBox(QStringLiteral("Switch %1").arg(i)); switches->add(boxes.last()); }
    for (int i = 0; i < 2; ++i) { auto *list = new QLabel(QStringLiteral("List")); list->setMinimumWidth(320); switches->add(list, true); }
    columns.resize(560, 400);
    columns.show();
    CHECK(unrest() == 0);
    CHECK(boxes[2]->y() == boxes[0]->y() && boxes[3]->y() > boxes[0]->y());
    std::puts("layout rest: ok");
    return 0;
}
