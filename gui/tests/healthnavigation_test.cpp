// The Health Center's rail, tool directory and start-up alert, and the System Information page.
// Part of centurion-hometab-test (--health-nav, --system-info).
#include "../src/diagreportview.h"
#include "../src/dgpupage.h"
#include "../src/healthtab.h"
#include "../src/systeminfopage.h"
#include "../src/theme.h"
#include "../src/userhelper.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <utility>

// The Overview's readers, replaced for the tests (hometab_test.cpp).
extern std::function<std::optional<QJsonObject>()> testHistoryReader;
extern std::function<bool()> testOverviewGpu;
extern std::function<DgpuPage::Report()> testDgpuSweep;
extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

struct HealthTabTest {
    static QTreeWidgetItem *group(const HealthTab &tab, const QString &id) {
        for (int i = 0; i < tab.navigation_->topLevelItemCount(); ++i)
            if (auto *g = tab.navigation_->topLevelItem(i); g->data(0, Qt::UserRole + 4).toString() == id) return g;
        std::fprintf(stderr, "no group %s\n", qPrintable(id));
        std::exit(1);
    }

    static void search(HealthTab &tab) {
        // A group the user folds stays folded, also after a search has shown what is in it.
        CHECK(!group(tab, "advanced")->isExpanded() && group(tab, "hardware")->isExpanded());
        tab.toggleGroup(group(tab, "hardware"));
        tab.toggleGroup(group(tab, "advanced"));
        tab.navSearch_->setText("fan");
        CHECK(group(tab, "hardware")->isExpanded());
        tab.navSearch_->clear();
        CHECK(!group(tab, "hardware")->isExpanded() && group(tab, "advanced")->isExpanded());

        // Enter opens what fits best, not what stands first; words nobody uses say so.
        tab.navSearch_->setText("cooling");
        CHECK(tab.noMatch_->isHidden());
        tab.openBestMatch();
        CHECK(tab.history_.last() == "page:cooling" && tab.navSearch_->text().isEmpty());
        tab.navSearch_->setText("bios");
        CHECK(tab.firstMatch() && tab.firstMatch()->data(0, Qt::UserRole).toString() == "sysinfo");
        tab.navSearch_->setText("qqqq");
        CHECK(!tab.firstMatch() && !tab.noMatch_->isHidden());
        const auto before = tab.history_;
        tab.openBestMatch();
        CHECK(tab.history_ == before);
        tab.navSearch_->clear();
        CHECK(tab.noMatch_->isHidden());
    }

    static void tools(HealthTab &tab) {
        // Every tool of the closed categories is one click away.
        CHECK(tab.openNavigationTarget("page:tools"));
        QApplication::processEvents();
        tab.rebuildToolCatalog();
        const auto chips = tab.toolCatalog_->findChildren<QPushButton *>("healthToolChip");
        QSet<QString> keys;
        for (const auto *chip : chips) keys.insert(chip->property("toolKey").toString());
        CHECK(keys.size() == tab.tools_.size() && chips.size() == tab.tools_.size());
    }

    static void alerts(HealthTab &tab) {
        // The start-up announces only errors that were not reviewed, and the rail counts only those.
        QStringList texts;
        QObject::connect(&tab, &HealthTab::alert, &tab, [&](const QString &, const QString &, const QString &, const QString &text) { texts << text; });
        const auto reply = [&](std::initializer_list<int> sequence) {
            QJsonArray events;
            for (int seq : sequence)
                events.append(QJsonObject{{"seq", seq}, {"ts_us", seq * 1000}, {"level", "error"}, {"kind", "pcie"},
                                          {"title", QString("fault %1").arg(seq)}, {"text", QString("text %1").arg(seq)}});
            tab.onReply({{"ok", true}, {"boot_id", "01234567-89ab-cdef-0123-456789abcdef"}, {"last_seq", *(sequence.end() - 1)}, {"events", events}}, false);
        };
        tab.savedBoot_.clear();
        tab.seenMs_ = QDateTime::currentMSecsSinceEpoch();  // everything until now was marked reviewed
        reply({1, 2});
        CHECK(!tab.first_ && texts.isEmpty() && tab.unreviewed_ == 0);
        CHECK(tab.monitorItem_->text(0) == tab.targetLabel("page:monitor"));
        tab.seenMs_ = 0;
        reply({3});
        CHECK(texts == QStringList{"fault 3"} && tab.monitorItem_->text(0).endsWith("(1)"));
        CHECK(!tab.targetLabel("page:monitor").contains('('));  // the count is not part of the name
    }

    // Without a saved day nothing is kept free for the chart of the days.
    static void quietDays(HealthTab &tab) {
        CHECK(tab.openNavigationTarget("page:monitor"));
        QApplication::processEvents();
        CHECK(!reinterpret_cast<QWidget *>(tab.days_)->isVisible());
    }

    // A report without "Run again": as many keys on one side of the bar as on the other, in one line and in two.
    static void reportBar() {
        DiagReportView report;
        for (const int width : {900, 1200, 1900}) {
            report.resize(width, 700);
            report.show();
            for (int i = 0; i < 6; ++i) QApplication::processEvents();
            QMap<int, QList<int>> rows;
            for (const auto *key : report.findChildren<QPushButton *>())
                if (key->isVisible()) rows[key->mapTo(&report, key->rect().center()).y()] << key->mapTo(&report, key->rect().center()).x();
            for (const auto &row : std::as_const(rows)) {
                const auto left = std::count_if(row.cbegin(), row.cend(), [&](int x) { return x < width / 2; });
                CHECK(row.size() % 2 == 0 && left == row.size() / 2);
            }
            CHECK(!rows.isEmpty());
            if (const QString shot = qEnvironmentVariable("CENTURION_TEST_SHOT"); !shot.isEmpty()) report.grab().save(shot.arg(width));
        }
    }

    // A page stands where it stays from its first frame on: its head used to take two heights, and everything under it jumped.
    static void steadyPages() {
        HealthTab tab;
        tab.resize(1500, 800);
        tab.show();
        for (int i = 0; i < 10; ++i) QApplication::processEvents();
        struct Moves : QObject {
            int count = 0;
            bool eventFilter(QObject *, QEvent *e) override { count += e->type() == QEvent::Move || e->type() == QEvent::Resize; return false; }
        } moves;
        tab.pages_->installEventFilter(&moves);
        int looked = 0;
        for (const auto &entry : tab.navigationEntries()) {
            if (!entry.target.startsWith("page:") || !tab.openNavigationTarget(entry.target)) continue;
            moves.count = 0;
            for (int i = 0; i < 10; ++i) QApplication::processEvents();
            if (moves.count) std::fprintf(stderr, "%s moved %d times\n", qPrintable(entry.target), moves.count);
            CHECK(moves.count == 0);
            ++looked;
        }
        CHECK(looked > 10);
    }

    static void run() {
        testHistoryReader = [] { return std::optional<QJsonObject>{}; };
        testOverviewGpu = [] { return false; };
        testDgpuSweep = [] { return DgpuPage::Report{}; };
        testOverviewHelper = [](QJsonObject, userhelper::Callback) {};
        QTemporaryDir root;
        qputenv("XDG_CONFIG_HOME", root.path().toUtf8());
        qputenv("XDG_STATE_HOME", root.filePath("state").toUtf8());
        {
            HealthTab tab;
            tab.resize(1500, 800);
            tab.show();
            QApplication::processEvents();
            search(tab);
            tools(tab);
            quietDays(tab);
            alerts(tab);
        }
        reportBar();
        {
            HealthTab again;
            CHECK(!group(again, "hardware")->isExpanded() && group(again, "advanced")->isExpanded());
        }
        theme::load();  // the look the app starts in
        theme::apply(*qApp);
        steadyPages();
    }
};

void healthNavigationTest() { HealthTabTest::run(); }

static void collectTest() {
    using namespace systeminfo;
    const auto mounts = localMounts(
        "22 1 259:2 / / rw shared:1 - btrfs /dev/nvme0n1p2 rw\n"
        "23 22 259:2 /@home /home rw - btrfs /dev/nvme0n1p2 rw\n"
        "24 22 0:44 / /mnt/nas rw - nfs4 server:/share rw\n"
        "25 22 0:45 / /run/user/1000/doc rw - fuse.portal portal rw\n"
        "26 22 7:1 / /snap/core ro - squashfs /dev/loop1 ro\n"
        "27 22 8:1 / /mnt/My\\040Disk rw - ext4 /dev/sda1 rw\n"
        "broken line\n");
    CHECK((mounts == QList<Mount>{{"/dev/nvme0n1p2", "/", "btrfs"}, {"/dev/sda1", "/mnt/My Disk", "ext4"}}));

    QTemporaryDir dir;
    const auto put = [&](const QString &path, const QByteArray &data) {
        const QString full = dir.path() + path;
        QDir().mkpath(QFileInfo(full).absolutePath());
        QFile f(full);
        CHECK(f.open(QIODevice::WriteOnly) && f.write(data) == data.size());
    };
    put("/etc/os-release", "NAME=Fixture\nPRETTY_NAME=\"Fixture Linux 1\"\n");
    put("/proc/uptime", "7800.12 100.0\n");
    put("/proc/meminfo", "MemTotal: 32768000 kB\nMemAvailable: 16384000 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n");
    put("/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c", QByteArray("\x06\0\0\0\x01", 5));
    const auto gpu = [&](const QString &address, const QByteArray &vendor, const QByteArray &state) {
        const QString path = "/sys/bus/pci/devices/" + address + '/';
        put(path + "class", "0x030000\n");
        put(path + "vendor", vendor);
        put(path + "device", "0xffff\n");
        put(path + "power/runtime_status", state);
    };
    gpu("0000:01:00.0", "0x10de\n", "suspended\n");
    gpu("0000:05:00.0", "0x1002\n", "active\n");
    put("/sys/module/nvidia/version", "595.71\n");
    put("/sys/block/nvme0n1/size", "3907029168\n");
    put("/sys/block/nvme0n1/device/model", "Fixture  SSD   \n");
    put("/sys/block/loop0/size", "2048\n");
    put("/sys/block/sdz/size", "0\n");  // an empty card reader
    const QString stick = dir.path() + "/run/media/ayse/BACKUP";
    put("/run/media/ayse/BACKUP/file", "x");
    put("/proc/self/mountinfo", ("30 22 8:2 / " + stick + " rw - ext4 /dev/sdb1 rw\n").toUtf8());
    const auto sections = collect(dir.path());
    const auto value = [&](const QString &section, const QString &label) {
        for (const auto &s : sections)
            for (const auto &row : s.rows) if (s.key == section && row.label == label) return row.value;
        return QString();
    };
    CHECK(value("system", "Distribution") == "Fixture Linux 1" && value("system", "Running for") == "2 h 10 min");
    CHECK(value("computer", "Start mode") == "UEFI" && value("computer", "Secure Boot") == "On");
    CHECK(value("memory", "In use").contains("50%") && value("memory", "Swap") == "None");
    CHECK(value("graphics", "Discrete").endsWith("asleep") && value("graphics", "Integrated").endsWith("awake"));
    CHECK(value("graphics", "NVIDIA driver") == "595.71");
    CHECK(value("drives", "nvme0n1").startsWith("Fixture SSD") && value("drives", "loop0").isEmpty() && value("drives", "sdz").isEmpty());
    // The page names the mount; the copied text does not carry the user's name or the disk's label.
    CHECK(!value("drives", stick).isEmpty());
    const QString copied = toText(sections);
    CHECK(copied.contains("/…: ") && !copied.contains("ayse") && !copied.contains("BACKUP"));
}

void systemInfoTest() {
    using namespace systeminfo;
    collectTest();
    const QList<Section> shown{{"network", "Network", {{"Wi-Fi (wlan0)", "Fixture radio"}, {"Address", "192.0.2.7", true}}},
                               {"battery", "Battery", {{"Health", "96%"}}}};
    const QString text = toText(shown);
    CHECK(text.contains("Fixture radio") && text.contains("Health: 96%") && !text.contains("192.0.2.7"));

    SystemInfoPage page([](const QString &target) { return target == "page:battery" ? QStringLiteral("Battery Use") : QString(); });
    page.present(shown);
    const auto card = [&](const QString &key) {
        for (auto *frame : page.findChildren<QFrame *>("healthCard")) if (frame->property("section") == key) return frame;
        return static_cast<QFrame *>(nullptr);
    };
    auto *network = card("network"), *battery = card("battery");
    CHECK(network && battery);
    // Only a section whose page this system has offers its details.
    const auto more = page.findChildren<QPushButton *>("systemInfoMore");
    CHECK(more.size() == 1 && battery->isAncestorOf(more.first()));
    QStringList opened;
    QObject::connect(&page, &SystemInfoPage::openTarget, &page, [&](const QString &target) { opened << target; });
    more.first()->click();
    CHECK(opened == QStringList{"page:battery"});
    auto *filter = page.findChild<QLineEdit *>("systemInfoFilter");
    filter->setText("radio");
    CHECK(!network->isHidden() && battery->isHidden());
    // New values of the same facts keep their cards, and the filter.
    auto newer = shown;
    newer[0].rows[0].value = "Other radio";
    page.present(newer);
    CHECK(card("network") == network && battery->isHidden());
    filter->clear();
    CHECK(!network->isHidden() && !battery->isHidden());
}
