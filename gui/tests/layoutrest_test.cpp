// Parts that place their children themselves must come to rest: an arrangement that asks for the next one keeps a
// processor core busy while the window is only open.
#include <QApplication>
#include <QCheckBox>
#include <QScrollBar>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QStyle>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include "../src/experimentalui.h"
#include "../src/healthboard.h"
#include "../src/homeparts.h"
#include "../src/livetiles.h"
#include "../src/pageparts.h"
#include "../src/shell.h"
#include "../src/theme.h"
#include "../src/wraprow.h"

QIcon appIcon() { return {}; }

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
    // After a short window grows, the scrollbar itself must not keep a row folded.
    {
        auto *page = new QWidget;
        auto *box = new QVBoxLayout(page);
        box->setContentsMargins(0, 0, 0, 0);
        auto *row = new pageparts::WrapRow;
        for (int i = 0; i < 2; ++i) {
            auto *key = new QWidget;
            key->setFixedSize(200, 150);
            row->addWidget(key);
        }
        box->addLayout(row);
        pageparts::LowPage view(page);
        const int width = 400 + row->spacing();
        view.resize(width, 125);
        view.show();
        CHECK(unrest() == 0);
        CHECK(view.verticalScrollBar()->maximum() > 0);
        view.resize(width, 210);
        CHECK(unrest() == 0);
        CHECK(view.verticalScrollBar()->maximum() == 0);
        CHECK(page->size() == view.viewport()->size());
    }

    // Explicit minima can exceed the hints. Cross both breakpoints in both directions.
    for (bool flanks : {true, false}) {
        auto *a = new QWidget, *b = new QWidget, *c = new QWidget;
        for (auto *w : {a, b, c}) w->setMinimumSize(200, 40);
        QWidget *panel = flanks ? static_cast<QWidget *>(new pageparts::Flanks(a, b, c, 100, 100))
                                : new pageparts::Triptych(a, b, c);
        panel->show();
        const int three = 600 + 2 * theme::GAP_M, two = 400 + theme::GAP_M;
        for (int width : {three, three - 1, two, two - 1, two, three}) {
            panel->resize(width, 300);
            CHECK(unrest() == 0);
            CHECK((a->y() == b->y()) == (width >= three));
            CHECK((a->y() == c->y()) == (width >= two));
            for (auto *w : {a, b, c}) CHECK(panel->rect().contains(w->geometry()));
        }
        delete panel;
    }


    shell::TopBar bar;
    auto *chip = new QPushButton(QStringLiteral("Firmware controlled"));
    chip->setProperty("fullText", chip->text());
    bar.addState(chip);
    QList<QPushButton *> keys;
    for (const char *name : {"Home", "Health", "CPU", "GPU", "Firmware", "Optimize", "Scenes", "Lighting"}) {
        auto *key = new shell::NavigationButton(QString::fromLatin1(name));
        key->setObjectName(QStringLiteral("expNavButton"));
        key->setIcon(bar.style()->standardIcon(QStyle::SP_ComputerIcon));
        key->setIconSize(QSize(20, 20));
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

    // The mark of the current page slides to the chosen one; choices in quick succession end under the last.
    bar.setNamesWanted(false);
    const auto *mark = bar.findChild<QFrame *>(QStringLiteral("expNavPill"));
    CHECK(mark && mark->geometry() == keys.first()->geometry());
    const auto choose = [&](int page) {
        for (int i = 0; i < keys.size(); ++i) keys[i]->setChecked(i == page);
        bar.refit();
    };
    choose(6);
    bar.refit();
    CHECK(mark->geometry() == keys.first()->geometry());
    run(80);
    const QRect midway = mark->geometry();
    CHECK(midway.x() > keys.first()->x() && midway.x() < keys[6]->x());
    bar.refit();
    CHECK(mark->geometry() == midway);
    for (const int page : {3, 7, 1, 4}) {
        run(40);
        const int stood = mark->x();
        choose(page);
        CHECK(mark->x() == stood);  // from where it was, without a jump
    }
    run(400);
    CHECK(mark->geometry() == keys[4]->geometry());
    CHECK(unrest() == 0);
    choose(2);
    bar.resize(1500, shell::TopBar::HEIGHT);  // a new size puts it in its place at once
    CHECK(mark->geometry() == keys[2]->geometry());
    CHECK(unrest() == 0);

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
    // The keys alone, side by side: how wide that is depends on the font. A page narrower than that has to fold them.
    int keysWide = -keysRow->spacing();
    for (const QPushButton *b : std::as_const(tools)) keysWide += b->sizeHint().width() + keysRow->spacing();
    CHECK(keysWide > 420 && keysWide < 1000);
    for (const QSize size : {QSize(1400, 300), QSize(420, 300), QSize(420, 90), QSize(keysWide - 10, 300), QSize(1400, 300)}) {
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

    // Live values never move the page: at no width may another reading change the number of rows.
    pageparts::ReadingTiles readingTiles;
    QLabel *load = nullptr;
    for (int i = 0; i < 8; ++i) load = readingTiles.add(QStringLiteral("Load"), new dials::GlyphTile(QStringLiteral("load"), 36));
    const auto share = [](const char *gpu, const char *memory) {
        return pageparts::figure(QStringLiteral("%1% · memory\u00a0%2%").arg(QLatin1String(gpu), QLatin1String(memory)));
    };
    load->setText(share("0", "11"));
    readingTiles.reserve(load, share("100", "100"));
    readingTiles.resize(2400, 80);
    readingTiles.show();
    run(20);
    bool one = false, two = false;
    for (int width = 2400; width >= 1200; width -= 3) {
        readingTiles.resize(width, 80);
        load->setText(share("0", "11"));
        run(1);
        const int rows = readingTiles.tileRows();
        (rows == 1 ? one : two) = true;
        for (const auto &text : {share("0", "26"), share("100", "100"), share("0", "11")}) {
            load->setText(text);
            run(1);
            CHECK(readingTiles.tileRows() == rows);
        }
    }
    CHECK(one && two);
    // A text longer than expected may fold the tiles once; they do not unfold and fold again with every reading.
    readingTiles.resize(2400, 80);
    run(20);
    CHECK(readingTiles.tileRows() == 1);
    load->setText(QString(60, QLatin1Char('8')));
    run(20);
    const int folded = readingTiles.tileRows();
    CHECK(folded > 1);
    load->setText(share("0", "11"));
    run(20);
    CHECK(readingTiles.tileRows() == folded);

    // A note above the bar of a page grows with its text.
    QWidget footed;
    auto *lines = new QVBoxLayout(&footed);
    auto *remark = new QLabel(QStringLiteral("One line"));
    remark->setWordWrap(true);
    lines->addWidget(new QWidget, 1);
    lines->addWidget(remark);
    pageparts::finish(lines, new pageparts::ActionBar(nullptr, new QPushButton(QStringLiteral("Refresh")), nullptr));
    footed.resize(500, 400);
    footed.show();
    CHECK(unrest() == 0);
    remark->setText(QStringLiteral("One line\nand a second\nand a third"));
    CHECK(unrest() == 0);
    CHECK(remark->height() >= remark->heightForWidth(remark->width()));

    // The dial turned past its top end stays there: through the open foot it must not land on the lowest offset.
    auto *offset = new QLineEdit;
    pageparts::FieldDial dial(offset, -50, 30);
    dial.resize(200, 196);
    dial.show();
    run(20);
    const auto hand = [&](QEvent::Type type, double degrees) {  // from the low end, clockwise
        const double size = std::min({double(dial.width()), dial.height() * 1.08, 250.0}), a = (135 + degrees) * M_PI / 180;
        const QPointF at(dial.width() / 2.0 + std::cos(a) * size * 0.45, dial.height() / 2.0 + size * 0.03 + std::sin(a) * size * 0.45);
        QMouseEvent e(type, at, dial.mapToGlobal(at), Qt::LeftButton, type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&dial, &e);
        return offset->text().toInt();
    };
    CHECK(hand(QEvent::MouseButtonPress, 135) == -10);
    CHECK(hand(QEvent::MouseMove, 260) > 20);
    for (const double past : {290., 330., 358., 380.}) CHECK(hand(QEvent::MouseMove, past) == 30);
    CHECK(hand(QEvent::MouseMove, 300) == 30 && hand(QEvent::MouseMove, 135) == -10);
    for (const double past : {20., -10., -60., -90.}) hand(QEvent::MouseMove, past);
    CHECK(offset->text().toInt() == -50);
    hand(QEvent::MouseButtonRelease, -90);
    CHECK(hand(QEvent::MouseButtonPress, 340) == -50 && hand(QEvent::MouseButtonRelease, 340) == -50);
    CHECK(hand(QEvent::MouseButtonPress, 290) == 30);
    std::puts("layout rest: ok");
    return 0;
}
