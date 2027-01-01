// The AMD GPU page on made-up sysfs trees (tests/fixtures/amdgpu plus a Polaris table): what the form shows, what a request
// holds, and how the page folds. Root helpers are the privileged:: stand-ins below: nothing is written anywhere.
#include "../src/amdgputab.h"
#include "../src/foldgrid.h"
#include "../src/privileged.h"
#include "../src/theme.h"
#include "../src/unlock.h"
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); std::exit(EXIT_FAILURE); } } while (0)

namespace {
QJsonObject request;
privileged::Callback pendingReply;
void reply(privileged::Result r) { CHECK(pendingReply); std::exchange(pendingReply, {})(r); }
}
namespace privileged {
QString helperPath(const QString &) { return QStringLiteral("/nonexistent-centurion-test/helper"); }
QString Result::message() const { return reached ? json.value("error").toString() : error; }
QString pkexecPath() { return {}; }
bool resourceActive(const QString &) { return false; }
bool coSearchActive() { return false; }
void dropKeptPassword() {}
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) { request = payload; pendingReply = std::move(cb); }
void run(const QString &, const QByteArray &payload, QObject *context, Callback cb, int timeout) {
    run(QString(), QJsonDocument::fromJson(payload).object(), context, std::move(cb), timeout);
}
void runUntilExit(const QString &h, const QJsonObject &payload, QObject *ctx, Callback cb, int timeout,
                  std::function<void()>, std::uint64_t) { run(h, payload, ctx, std::move(cb), timeout); }
}  // namespace privileged

namespace {
void put(const QString &path, const QByteArray &text) {
    QFile f(path);
    CHECK(QDir().mkpath(QFileInfo(path).path()) && f.open(QIODevice::WriteOnly) && f.write(text) == text.size());
}
QByteArray fixture(const char *gpu, const char *file) {
    const QDir dir(QStringLiteral(AMDGPU_FIXTURES "/%1").arg(QLatin1String(gpu)));
    return amdgpu::readFile(dir.filePath(dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).value(0) + "/device/" + QLatin1String(file)));
}
QByteArray polaris() {
    QByteArray t = "OD_SCLK:\n";
    for (int i = 0; i < 8; ++i) t += QByteArray::number(i) + ": " + QByteArray::number(300 + 150 * i) + "MHz " + QByteArray::number(750 + 50 * i) + "mV\n";
    return t + "OD_MCLK:\n0: 300MHz 750mV\n1: 1750MHz 975mV\nOD_RANGE:\nSCLK: 300MHz 2000MHz\nMCLK: 300MHz 2250MHz\nVDDC: 750mV 1200mV\n";
}

/// One awake card with a power limit.
struct Tree {
    QTemporaryDir dir;
    QString dev = dir.path() + "/card1/device/", hwmon = dev + "hwmon/hwmon3/";
    Tree(const QByteArray &od, const QByteArray &profiles) {
        put(dev + "vendor", "0x1002\n");
        put(dev + "device", "0x73df\n");
        CHECK(QFile::link("/nowhere/amdgpu", dev + "driver"));
        put(dev + "power/runtime_status", "active\n");
        put(dev + "power_dpm_force_performance_level", "auto\n");
        put(dev + "pp_od_clk_voltage", od);
        put(dev + "pp_power_profile_mode", profiles);
        put(hwmon + "name", "amdgpu\n");
        cap(150);
        put(hwmon + "power1_cap_min", "50000000\n");
        put(hwmon + "power1_cap_max", "200000000\n");
        put(hwmon + "power1_cap_default", "150000000\n");
        qputenv("CENTURION_AMDGPU_DRM", dir.path().toUtf8());
    }
    void cap(int w) { put(hwmon + "power1_cap", QByteArray::number(w) + "000000\n"); }
};

const QByteArray RDNA3 = "OD_SCLK:\n0: 500Mhz\n1: 2660Mhz\nOD_MCLK:\n0: 97Mhz\n1: 1300MHz\nOD_VDDGFX_OFFSET:\n%mV\n"
                         "OD_RANGE:\nSCLK: 500Mhz 5000Mhz\nMCLK: 97Mhz 1500Mhz\nVDDGFX_OFFSET: -450mv 0mv\n";
QByteArray rdna3(int mv) { return QByteArray(RDNA3).replace("%", QByteArray::number(mv)); }

privileged::Result answer(QJsonObject o) { return {true, std::move(o), {}}; }
const privileged::Result KEPT = answer({{"ok", true}}), CANCELLED{false, {}, QStringLiteral("dismissed")};
privileged::Result started() {
    return answer({{"ok", true}, {"trial", "t1"}, {"deadline_ms", qint64(1) << 50}, {"applied", QJsonArray{"x"}}});
}
privileged::Result reverted(bool complete) {
    return answer({{"ok", complete}, {"recovery_pending", !complete},
                   {"restored", QJsonArray{QJsonObject{{"field", "power limit"}, {"state", complete ? "previous" : "failed"}}}}});
}
void saveProfile(const char *name, const AmdGpuTab &tab, const QJsonObject &settings) {
    put(QDir::homePath() + "/centurion/amdgpu/" + name + ".json", QJsonDocument(QJsonObject{{"pci_id", tab.card()->pciId},
        {"pci_slot", QFileInfo(tab.card()->devicePath).fileName()}, {"settings", settings}}).toJson());
}

void parsers() {
    const auto od = amdgpu::parseOd(fixture("rx6800m", "pp_od_clk_voltage"));
    CHECK(od.kind == amdgpu::Od::VoltageOnly && od.voltageOffset == -82);
    CHECK(amdgpu::parseOd(fixture("rx7700s", "pp_od_clk_voltage")).kind == amdgpu::Od::None);
    const struct { const char *gpu; int count, active; } expected[] = {{"rx6600xt", 7, 0}, {"rx6800m", 7, 0}, {"rx7700s", 8, 0}, {"rx7800xt", 8, 5}, {"rx9070", 8, 1}};
    for (const auto &e : expected) {  // the numbers of lact_fixture_snapshots in amdgpu.rs
        const auto list = amdgpu::parseProfiles(fixture(e.gpu, "pp_power_profile_mode"));
        CHECK(list.size() == e.count && list[1].name == "3D_FULL_SCREEN" && list[6].name == "CUSTOM");
        for (const auto &p : list) CHECK(p.active == (p.index == e.active));
    }
}

void integrated() {
    Tree t(rdna3(0), {});
    put(t.dev + "mem_info_vram_total", QByteArray::number(qint64(2) << 30));
    QFile::remove(t.hwmon + "power1_cap");
    CHECK(!amdgpu::cards().at(0).integrated);  // an old 2 GiB card without a power limit
    put(t.dev + "mem_info_vram_total", QByteArray::number(qint64(16) << 30));
    put(t.hwmon + "in1_label", "vddnb\n");
    t.cap(15);
    CHECK(amdgpu::cards().at(0).integrated);  // much memory set aside, and a power limit (Van Gogh)
}

void voltageOnly() {
    Tree t(fixture("rx6800m", "pp_od_clk_voltage"), fixture("rx6800m", "pp_power_profile_mode"));
    AmdGpuTab tab;
    CHECK(tab.voltOffset_ && tab.voltOffset_->value() == -82 && !tab.uvBtn_->isHidden() && tab.banner_->isHidden());
    tab.undervoltStep();
    CHECK(request["settings"].toObject() == (QJsonObject{{"voltage_offset", -92}}));
    reply(CANCELLED);
}

void profilesAndSteps() {
    Tree t(rdna3(0), fixture("rx7800xt", "pp_power_profile_mode").replace("COMPUTE*", "COMPUTE ").replace("BOOTUP_DEFAULT ", "BOOTUP_DEFAULT*"));
    AmdGpuTab tab;
    const auto pick = [&](const char *name) { tab.reloadProfiles(); tab.profileCombo_->setCurrentIndex(tab.profileCombo_->findData(name)); };

    // A field the second profile does not have comes from the card, not from the first profile.
    saveProfile("First", tab, {{"voltage_offset", -90}});
    saveProfile("Second", tab, {{"power_cap_w", 100}});
    pick("First");
    tab.loadProfile();
    CHECK(tab.voltOffset_->value() == -90);
    pick("Second");
    tab.loadProfile();
    CHECK(tab.voltOffset_->value() == 0 && tab.cap_->value() == 100);

    // A step holds the running clocks and the new offset. The form's other changes wait until the trial is over.
    tab.sclkMax_->setValue(2400);
    tab.voltOffset_->setValue(-55);
    tab.undervoltStep();
    CHECK(request["op"] == "apply");
    CHECK(request["settings"].toObject() == (QJsonObject{{"sclk_min", 500}, {"sclk_max", 2660}, {"mclk_min", 97}, {"mclk_max", 1300}, {"voltage_offset", -10}}));
    put(t.dev + "pp_od_clk_voltage", rdna3(-10));
    reply(started());
    CHECK(tab.operationActive() && tab.sclkMax_->value() == 2660 && tab.voltOffset_->value() == -10 && tab.cap_->value() == 150);
    for (QWidget *w : std::initializer_list<QWidget *>{tab.loadBtn_, tab.saveBtn_, tab.deleteBtn_, tab.profileCombo_, tab.applyBtn_, tab.resetBtn_}) CHECK(!w->isEnabled());
    CHECK(tab.uvBtn_->isEnabled() && tab.keep_->isEnabled());
    tab.undervoltStep();  // keeps, then tries the next one
    CHECK(request["op"] == "keep");
    reply(KEPT);
    CHECK(request["op"] == "apply" && request["settings"].toObject()["voltage_offset"] == -20);
    reply(started());
    tab.endTrial(false);
    CHECK(request["op"] == "revert");
    reply(reverted(true));
    CHECK(!tab.operationActive() && tab.loadBtn_->isEnabled() && tab.saveBtn_->isEnabled());
    CHECK(tab.sclkMax_->value() == 2400 && tab.cap_->value() == 100 && tab.voltOffset_->value() == -10);
}

void recovery() {
    Tree t(rdna3(-10), {});
    AmdGpuTab tab;
    tab.cap_->setValue(100);
    tab.apply(tab.collect());
    auto failed = reverted(false);
    failed.json["error"] = "write failed";
    failed.json["trial"] = "t9";
    reply(failed);
    const auto onlyWaysOut = [&] {
        CHECK(!tab.trialBar_->isHidden() && tab.trialBar_->isEnabled() && tab.operationActive() && tab.resetBtn_->isEnabled());
        for (QWidget *w : {tab.keep_, tab.keepResume_, tab.uvBtn_, tab.applyBtn_, tab.loadBtn_, tab.saveBtn_}) CHECK(!w->isEnabled());
    };
    onlyWaysOut();
    tab.endTrial(true);
    tab.undervoltStep();
    CHECK(!pendingReply);
    // A dismissed password prompt and a second incomplete rollback both leave the way back open.
    for (const auto &r : {CANCELLED, reverted(false)}) {
        tab.endTrial(false);
        CHECK(request["op"] == "revert" && request["trial"] == "t9");
        reply(r);
        onlyWaysOut();
    }
    tab.endTrial(false);
    reply(reverted(true));
    CHECK(!tab.operationActive() && tab.trialBar_->isHidden() && tab.uvBtn_->isEnabled() && tab.keep_->isEnabled());
    // Reset is the other way out.
    tab.apply(tab.collect());
    reply(failed);
    onlyWaysOut();
    tab.resetCard();
    CHECK(request["op"] == "reset");
    reply(KEPT);
    CHECK(!tab.operationActive() && tab.trialBar_->isHidden());
}

void powerProfiles() {
    Tree t(rdna3(0), "  0 BOOTUP_DEFAULT :\n  1 3D_FULL_SCREEN :\n  6 CUSTOM*:\n");
    AmdGpuTab tab;
    CHECK(tab.profile_->currentText() == AmdGpuTab::tr("custom (read-only)") && !tab.collect().contains("profile"));
    tab.profile_->setCurrentIndex(0);
    CHECK(tab.collect()["profile"] == 0);
    // No profile marked: none is chosen for the user.
    put(t.dev + "pp_power_profile_mode", "  0 BOOTUP_DEFAULT :\n  1 3D_FULL_SCREEN :\n");
    tab.selectCard(0);
    CHECK(!tab.collect().contains("profile"));
    // The form says Manual where the helper applies Manual.
    tab.applyPreset(3);
    CHECK(tab.collect()["profile"] == 1 && tab.collect()["perf_level"] == "manual" && !tab.perf_->isEnabled());
    tab.applyPreset(1);
    CHECK(tab.collect()["profile"] == 0 && tab.collect()["perf_level"] == "auto" && tab.perf_->isEnabled());
}

void stock() {
    Tree t(rdna3(-82), {});
    put(t.dev + "device", "0x0001\n");  // a card not seen by the other tests
    t.cap(90);
    AmdGpuTab tab;
    tab.applyPreset(1);  // tuned before the first look: the driver's own defaults count
    CHECK(tab.voltOffset_->value() == 0 && tab.cap_->value() == 150 && tab.sclkMax_->value() == 2660);
    CHECK(tab.status_->text().contains(AmdGpuTab::tr("Reset to stock")));
    tab.resetCard();
    put(t.dev + "pp_od_clk_voltage", rdna3(0).replace("2660", "2500"));
    t.cap(150);
    reply(KEPT);
    tab.sclkMax_->setValue(2000);
    tab.applyPreset(1);
    CHECK(tab.sclkMax_->value() == 2500 && !tab.status_->text().contains(AmdGpuTab::tr("Reset to stock")));
}

void changedOutside() {
    Tree t(rdna3(0), {});
    AmdGpuTab tab;
    tab.show();
    tab.cap_->setValue(120);
    tab.hide();
    put(t.dev + "pp_od_clk_voltage", rdna3(-50));
    put(t.dev + "power/runtime_status", "suspended\n");
    tab.show();
    CHECK(tab.voltOffset_->value() == 0);  // asleep: not read
    tab.hide();
    put(t.dev + "power/runtime_status", "active\n");
    tab.show();
    CHECK(tab.voltOffset_->value() == -50 && tab.cap_->value() == 120);
}

/// The width a card needs for its point tables in one row. It follows the font and the style: a spin box of Qt 6.11 is
/// a third wider than one of Qt 6.4.
int unfoldedWidth(const QGroupBox *card) {
    int more = 0;
    for (const auto *w : card->findChildren<QWidget *>())
        if (const auto *t = dynamic_cast<const pageparts::FoldGrid *>(w->layout())) more = std::max(more, t->unfolded() - t->minimumSize().width());
    return card->minimumSizeHint().width() + more;
}

void layout(const QByteArray &od, bool states) {
    Tree t(od, fixture("rx7800xt", "pp_power_profile_mode"));
    put(t.dev + "gpu_od/fan_ctrl/fan_curve", fixture("rx9070", "gpu_od/fan_ctrl/fan_curve"));
    put(t.dev + "gpu_od/fan_ctrl/fan_minimum_pwm", "FAN_MINIMUM_PWM:\n35\nOD_RANGE:\nMINIMUM_PWM: 35 100\n");
    AmdGpuTab tab;
    tab.show();
    auto *scroll = tab.findChild<QScrollArea *>();
    CHECK(tab.minimumSizeHint().width() <= 560);
    for (int width = 560; width <= 1900; width += 20) {
        tab.resize(width, 800);
        QApplication::processEvents();
        CHECK(tab.width() == width && scroll->horizontalScrollBar()->maximum() == 0);
        for (auto *l : tab.form_->findChildren<QLabel *>()) CHECK(l->isHidden() || l->height() >= l->heightForWidth(l->width()));  // nothing cut
        for (auto *s : tab.form_->findChildren<QSpinBox *>()) {
            const QWidget *cell = s->parentWidget();
            CHECK(s->geometry().bottom() < cell->height() && cell->height() >= cell->minimumSizeHint().height());
            const QWidget *table = cell->parentWidget();
            CHECK(qobject_cast<const QGroupBox *>(cell) || cell->geometry().bottom() < table->height());
        }
        if (!theme::experimentalEnabled()) continue;
        const auto cards = tab.form_->findChildren<QGroupBox *>();
        CHECK(cards.size() == 4);
        const int whole = tab.form_->width();
        int needed = 0;
        for (const auto *c : cards) needed = std::max(needed, unfoldedWidth(c));
        CHECK(width < 1900 || needed <= (states ? whole : (whole - 7) / 2));  // the widest window holds every table in one row
        for (auto *a : cards) {
            CHECK(a->width() >= a->minimumSizeHint().width());
            const bool half = a->width() < whole;
            for (auto *b : cards) if (a != b && a->y() == b->y()) CHECK(half && a->size() == b->size() && a->width() == (whole - 7) / 2);
            if (needed <= (whole - 7) / 2) CHECK(half);
        }
        if (states) {  // eight states in one row, or four and four
            QSet<int> rows, columns;
            for (const auto &p : std::as_const(tab.sclkStates_)) {
                const QPoint at = p.first->mapTo(&tab, QPoint());
                rows << at.y();
                columns << at.x();
                CHECK(p.first->width() >= p.first->minimumSizeHint().width());
            }
            CHECK(rows.size() * columns.size() == 8);
            if (needed <= whole) CHECK(rows.size() == 1);
        }
    }
    // Other digits move nothing.
    QList<QRect> places;
    for (QLabel *l : std::as_const(tab.readings_)) places << l->geometry();
    amdgpu::Live high;
    high.sclk = 3000; high.mclk = 20000; high.busy = 100; high.vddgfxMv = 1150; high.powerW = 312.5; high.fanRpm = 3300; high.edgeC = 101; high.junctionC = 104;
    tab.showReadings(&high);
    QApplication::processEvents();
    for (int i = 0; i < places.size(); ++i) CHECK(tab.readings_[i]->geometry() == places[i]);
    if (const auto shots = qEnvironmentVariable("SHOTS"); !shots.isEmpty())
        for (int width : {700, 1000, 1300, 1600}) {
            tab.resize(width, 800);
            QApplication::processEvents();
            CHECK(tab.grab().save(QStringLiteral("%1/%2-%3-%4.png").arg(shots, theme::experimentalEnabled() ? "exp" : "classic", states ? "polaris" : "rdna3").arg(width)));
        }
}
}  // namespace

int main(int argc, char **argv) {
    QTemporaryDir home;
    CHECK(home.isValid());
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"})
        qputenv(name, home.path().toUtf8());
    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    unlock::Manager::instance().setUnlocked(true);
    parsers();
    integrated();
    voltageOnly();
    profilesAndSteps();
    recovery();
    powerProfiles();
    stock();
    changedOutside();
    layout(rdna3(-30), false);
    layout(polaris(), true);
    return EXIT_SUCCESS;
}
