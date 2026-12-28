// The counts behind the Wi-Fi Channel View, and the window with each kind of result. Plain asserts, offscreen.
#include "../src/wifichannelview.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <cstdio>

using namespace wifichannels;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static Net net(const char *name, int id, int freq, int channel, double signal, double centre = 0, double width = 0) {
    Net n;
    n.ssid = QLatin1String(name);
    n.bssid = QStringLiteral("02:00:00:00:00:%1").arg(id, 2, 16, QLatin1Char('0'));
    n.freq = freq;
    n.channel = channel;
    n.signal = signal;
    n.age = {1000, true};
    if (width > 0) {
        const auto r = wifiage::channelRange(freq, centre, width, true);
        CHECK(r);
        if (r) n.range = wifiage::Ranges{*r, std::nullopt};
    }
    return n;
}

static void counts() {
    Net own = net("Home", 1, 2437, 6, -50, 2437, 20);
    own.associated = true;
    // Channel 4 reaches into 1 and into 6; channel 11 is free of both.
    const QList<Net> nets{own, net("a", 2, 2412, 1, -60, 2412, 20), net("b", 3, 2427, 4, -70), net("c", 4, 2437, 6, -80, 2437, 20)};
    Summary s = summary(nets, 0);
    CHECK(s.networks == 4 && s.shared == 2);
    CHECK(s.least == 0 && s.emptiest.size() == 1 && s.emptiest.first().first == 11 && !s.best);
    CHECK(WifiChannelChart::sentence(s, 0).contains(QStringLiteral("channel 11 (0)")));
    // A row that comes twice is one network.
    CHECK(summary(nets + nets, 0).networks == 4);
    CHECK(countOn(nets, 2402, 2422) == 2 && countOn(nets, 2427, 2447) == 3);
    // Alone on its channels: nothing to improve.
    s = summary({own, net("a", 2, 2412, 1, -60, 2412, 20)}, 0);
    CHECK(s.shared == 0 && s.best);
    // Another band: the own network says nothing about it.
    s = summary({own, net("d", 5, 5180, 36, -60, 5210, 80), net("e", 6, 5260, 52, -60, 5290, 80)}, 1);
    CHECK(s.networks == 2 && !s.shared && !s.best && s.least == 0 && s.emptiest.size() == 4);
    CHECK(WifiChannelChart::sentence(s, 1).contains(QStringLiteral("100–112, 116–128 and 2 more places")));
    CHECK(summary({}, 2).networks == 0);
    // A switched off part of a wide channel is not taken.
    Net holed = net("f", 7, 5180, 36, -60, 5210, 80);
    holed.range->first.disabled = 0b0100;  // 5210–5230
    CHECK(touches(holed, 5170, 5190) && !touches(holed, 5210, 5230) && spans(holed).size() == 2);
    // Every channel and place lies inside its band.
    for (int band = 0; band < BANDS; ++band) {
        for (const Channel &c : channels(band)) CHECK(wifiage::band(c.centre) == band);
        for (const Place &p : places(band)) CHECK(wifiage::band(p.low) == band && wifiage::band(p.high) == band);
    }
    CHECK(crowd(0) == Crowd::None && crowd(2) == Crowd::Few && crowd(3) == Crowd::Some && crowd(5) == Crowd::Many);

    // Overlaps in the table: only rows with a known width and an address of their own.
    const auto o = overlap(nets, 0);
    CHECK(o && o->shared == 1 && o->known == 2 && o->unknown == 1);
    CHECK(!overlap(nets, 2) && !overlap(nets + nets, 0));
}

static void window() {
    WifiChannelView view;
    view.show();
    auto *table = view.findChild<QTreeWidget *>();
    const auto says = [&](const QString &text) {
        for (auto *l : view.findChildren<QLabel *>()) if (l->isVisible() && l->text().contains(text)) return true;
        return false;
    };
    const auto key = [&](const QString &text) {
        for (auto *b : view.findChildren<QPushButton *>()) if (b->text() == text) return b;
        return static_cast<QPushButton *>(nullptr);
    };
    CHECK(says(QStringLiteral("Reading the scan results")) && !table->isVisible() && !key(QStringLiteral("Rescan"))->isEnabled());
    Scan scan;
    scan.state = Scan::NoTool;
    scan.error = QStringLiteral("emerge iw");
    view.setScan(scan);
    CHECK(says(QStringLiteral("emerge iw")));
    scan = {};
    scan.state = Scan::Ready;
    scan.canRescan = true;
    view.setScan(scan);
    CHECK(says(QStringLiteral("Press Rescan")) && key(QStringLiteral("Rescan"))->isEnabled());

    Net own = net("Home", 1, 5180, 36, -50, 5210, 80);
    own.associated = true;
    Net old = net("", 2, 2412, 1, -40);
    old.age = {90000, true};
    scan.nets = {own, old, net("c", 3, 5955, 1, -70, 5985, 80)};
    scan.total = 80;
    view.setScan(scan);
    QApplication::processEvents();
    CHECK(table->isVisible() && table->topLevelItemCount() == 3 && says(QStringLiteral("3 of 80")));
    CHECK(table->topLevelItem(0)->text(0) == QStringLiteral("(hidden network)"));  // the strongest first
    CHECK(table->isColumnHidden(8));
    const auto checks = view.findChildren<QCheckBox *>();
    CHECK(checks.size() == 2);
    checks.at(1)->click();
    CHECK(!table->isColumnHidden(8) && !table->isColumnHidden(11));
    checks.at(0)->click();
    CHECK(table->topLevelItemCount() == 2);
    checks.at(0)->click();
    auto *bands = view.findChild<QComboBox *>();
    bands->setCurrentIndex(3);
    CHECK(table->topLevelItemCount() == 1 && table->topLevelItem(0)->text(0) == QStringLiteral("c"));
    bands->setCurrentIndex(0);
    // The chosen row survives the next results.
    table->setCurrentItem(table->topLevelItem(1));
    const QString chosen = table->currentItem()->text(7);
    view.setScan(scan);
    CHECK(table->selectedItems().size() == 1 && table->selectedItems().first()->text(7) == chosen);
    scan.scanning = true;
    view.setScan(scan);
    CHECK(key(QStringLiteral("Scanning…")) && !key(QStringLiteral("Scanning…"))->isEnabled() && table->topLevelItemCount() == 3);
    view.grab();
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    counts();
    window();
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
