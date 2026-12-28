// The Device card's columns (experimentalui::ColumnBox): they end on one line, whatever the machine offers.
// An argument names a PNG to write, for a look at the result.
#include "../src/experimentalui.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QTemporaryDir>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s (line %d)\n", #x, __LINE__); return 1; } } while (false)

static int bottom(const QGridLayout *grid, const QWidget *window) {
    int y = 0;
    for (int i = 0; i < grid->count(); ++i)
        if (QWidget *w = grid->itemAt(i)->widget()) y = std::max(y, w->mapTo(window, QPoint(0, w->height())).y());
    return y;
}
static QWidget *level(const QString &text) {
    auto *cell = new QWidget;
    auto *h = new QHBoxLayout(cell);
    h->setContentsMargins(0, 0, 0, 0);
    auto *box = new QComboBox;
    box->addItem(QStringLiteral("Normal"));
    h->addWidget(new QLabel(text));
    h->addWidget(box, 1);
    return cell;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    CHECK(theme::saveTheme(QStringLiteral("dracula")));
    theme::load();
    CHECK(theme::experimentalEnabled() && QString::fromLatin1(theme::heading()) == QString::fromLatin1(theme::FG));
    theme::apply(app);

    QWidget window;
    auto *outer = new QVBoxLayout(&window);
    auto *box = new experimentalui::ColumnBox;
    outer->addWidget(box);
    QGridLayout *fans = box->addColumn(QStringLiteral("Fans"), "fan"), *power = box->addColumn(QStringLiteral("Battery and graphics"), "battery");
    auto *board = box->addSwitches(QStringLiteral("Switches"), "switch");
    for (int i = 0; i < 4; ++i) {
        fans->addWidget(new QLabel(QStringLiteral("Fan %1").arg(i + 1)), i, 0);
        fans->addWidget(new QPushButton(QStringLiteral("Set")), i, 1);
    }
    for (int i = 0; i < 3; ++i) {
        power->addWidget(new QLabel(QStringLiteral("Battery charge")), i, 0);
        power->addWidget(new QComboBox, i, 1);
    }
    board->add(new QLabel(QStringLiteral("Camera privacy switch")), true);
    window.resize(1770, 240);
    window.show();
    app.processEvents();
    // The firmware's switches arrive after the page is shown.
    QList<QCheckBox *> switches{new QCheckBox(QStringLiteral("Notify on camera switch"))};
    board->add(switches.last());
    for (const char *t : {"Fn lock", "Camera", "USB charging when off", "Boot on AC", "Boot on USB-PD", "Custom in Fn+Q", "Flip to start",
                          "Super key lock", "Touchpad lock", "USB charging on battery", "Logo light (firmware)"}) {
        switches << new QCheckBox(QString::fromLatin1(t));
        board->add(switches.last());
    }
    board->add(level(QStringLiteral("Power sub-level")), true);
    board->add(level(QStringLiteral("White backlight level")), true);
    // Room for three across whatever font the machine has.
    const int wide = std::max(1770, 3 * (board->width(3) + 2 * theme::GAP_XL));
    window.resize(wide, 240);
    for (int i = 0; i < 5; ++i) app.processEvents();
    if (argc > 1) window.grab().save(QString::fromLocal8Bit(argv[1]));
    const auto sameLine = [&] {
        const int a = bottom(fans, &window), b = bottom(power, &window), c = bottom(board, &window);
        std::printf("bottoms %d %d %d\n", a, b, c);
        return std::max({a, b, c}) - std::min({a, b, c}) <= 4;  // the spare pixels of an uneven division
    };
    CHECK(switches[0]->y() == switches[2]->y());  // three across: the lowest board is still the tallest column
    CHECK(sameLine());

    // Layout settles: another pass changes nothing.
    const auto before = window.grab().toImage();
    box->fit(box->width());
    app.processEvents();
    CHECK(window.grab().toImage() == before);

    // Narrower: fewer across, still level, and nothing wider than its column.
    window.resize(1150, 300);
    for (int i = 0; i < 5; ++i) app.processEvents();
    for (const auto *s : std::as_const(switches)) CHECK(s->mapTo(&window, QPoint(s->width(), 0)).x() <= window.width());
    // Too narrow for three columns: one under the other, at the normal row distance.
    window.resize(window.minimumSizeHint().width(), 700);  // the widest column alone, whatever font the machine has
    for (int i = 0; i < 5; ++i) app.processEvents();
    CHECK(fans->verticalSpacing() == experimentalui::SwitchBoard::ROW_GAP && power->verticalSpacing() == fans->verticalSpacing());
    CHECK(bottom(fans, &window) < bottom(power, &window) && bottom(power, &window) < bottom(board, &window));
    // And back.
    window.resize(wide, 240);
    for (int i = 0; i < 5; ++i) app.processEvents();
    CHECK(sameLine());

    CHECK(theme::saveTheme(QStringLiteral("catppuccin-latte")));
    theme::load();
    CHECK(QString::fromLatin1(theme::heading()) == QString::fromLatin1(theme::FG));
    std::puts("columnbox: OK");
}
