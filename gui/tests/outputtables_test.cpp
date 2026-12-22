// outputtables: command output as tables — nothing dropped, hidden values stay hidden, everything can be copied.
#include "../src/outputtables.h"
#include "../src/theme.h"
#include <QApplication>
#include <QClipboard>
#include <QPlainTextEdit>
#include <QShortcut>
#include <QTabWidget>
#include <QTreeWidget>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)
using namespace outputtables;

static const Row *named(const Table &t, const QString &name) {
    for (const Row &r : t.rows) if (r.cells.value(0) == name) return &r;
    return nullptr;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    // Aligned columns, with an empty cell and a right-aligned number.
    const auto disks = parse(QStringLiteral("$ lsblk -o NAME,SIZE,FSTYPE,MOUNTPOINT\n"
                                            "NAME          SIZE FSTYPE MOUNTPOINT\n"
                                            "nvme0n1       1,8T        \n"
                                            "├─nvme0n1p1   512M vfat   /boot\n"
                                            "└─nvme0n1p2   1,8T f2fs   /\n"));
    CHECK(disks.size() == 1 && disks[0].headers == (QStringList{"NAME", "SIZE", "FSTYPE", "MOUNTPOINT"}));
    CHECK(disks[0].rows.size() == 3 && disks[0].rows[0].cells == (QStringList{"nvme0n1", "1,8T", "", ""}));
    CHECK(disks[0].rows[1].cells == (QStringList{"├─nvme0n1p1", "512M", "vfat", "/boot"}));
    const auto df = parse(QStringLiteral("$ df -hT\nFilesystem     Type  Size  Used Avail Use% Mounted on\n"
                                         "/dev/nvme0n1p2 f2fs  1.9T  800G  1.1T  43% /\ntmpfs          tmpfs  32G     0   32G   0% /dev/shm\n"));
    CHECK(df[0].headers.last() == "Mounted on" && df[0].headers.size() == 7);
    CHECK(df[0].rows[1].cells == (QStringList{"tmpfs", "tmpfs", "32G", "0", "32G", "0%", "/dev/shm"}));

    // Named values become a tree; a chip name heads its readings.
    const auto sensors = parse(QStringLiteral("$ sensors\nk10temp-pci-00c3\nAdapter: PCI adapter\nTctl:         +65.2°C  \nTccd1:        +53.0°C  \n\n"
                                              "nvme-pci-0400\nAdapter: PCI adapter\nComposite:    +42.9°C  (low  = -273.1°C, high = +81.8°C)\n"));
    CHECK(sensors.size() == 1 && sensors[0].headers.size() == 2);
    const Row *tctl = named(sensors[0], "Tctl");
    CHECK(tctl && tctl->cells[1] == QStringLiteral("+65.2°C") && sensors[0].rows[tctl->parent].cells[0] == "k10temp-pci-00c3");
    CHECK(named(sensors[0], "nvme-pci-0400")->parent == -1 && named(sensors[0], "nvme-pci-0400")->heading);

    // dmidecode: the structure's name with its handle, its fields below it.
    const auto dmi = parse(QStringLiteral("$ dmidecode\nHandle 0x0011, DMI type 17, 92 bytes\nMemory Device\n\tSize: 32 GB\n\tFlags:\n\t\tFPU\n\t\tVME\n"));
    const Row *size = named(dmi[0], "Size");
    CHECK(size && size->cells[1] == "32 GB" && dmi[0].rows[size->parent].cells[0] == "Memory Device");
    CHECK(dmi[0].rows[named(dmi[0], "FPU")->parent].cells[0] == "Flags");
    // lspci -nnk: the slot names the device.
    const auto pci = parse(QStringLiteral("$ lspci -nnk\n01:00.0 VGA compatible controller [0300]: NVIDIA Corporation Device [10de:2c59]\n\tKernel driver in use: nvidia\n"));
    CHECK(pci[0].rows[0].cells[0] == "01:00.0" && named(pci[0], "Kernel driver in use")->parent == 0);

    // Files read one after the other share a table.
    const auto files = parse(QStringLiteral("$ cat /sys/class/power_supply/BAT0/uevent\nPOWER_SUPPLY_NAME=BAT0\nPOWER_SUPPLY_CAPACITY=78\n\n"
                                            "$ cat /sys/class/power_supply/ACAD/uevent\nPOWER_SUPPLY_ONLINE=1\n"));
    CHECK(files.size() == 1 && files[0].title == "/sys/class/power_supply" && named(files[0], "POWER_SUPPLY_CAPACITY")->cells[1] == "78");
    const auto cmdline = parse(QStringLiteral("$ cat /proc/cmdline\nroot=/dev/nvme0n1p2 quiet amd_pstate=active\n"));
    CHECK(cmdline[0].rows.size() == 3 && named(cmdline[0], "amd_pstate")->cells[1] == "active");

    // No line is lost, whatever the text looks like.
    const QString odd = QStringLiteral("$ thing\nfirst line without a value\n  second one\nkey: value\n### ???\n=== part ===\nlast");
    int shown = 0;
    for (const Table &t : parse(odd)) shown += int(t.rows.size());
    CHECK(shown == 6);
    CHECK(parse(QStringLiteral("$ missing\n(not installed)\n"))[0].rows[0].cells == QStringList{"(not installed)"});
    CHECK(parse(QString()).isEmpty());

    const Table ping = pingTable(QStringLiteral("PING one.one (1.1.1.1) 56(84) bytes of data.\n64 bytes from one.one (1.1.1.1): icmp_seq=1 ttl=57 time=12.3 ms\n\n"
                                                "4 packets transmitted, 4 received, 0% packet loss, time 3004ms\n"));
    CHECK(ping.rows.size() == 3 && ping.rows[1].cells == (QStringList{"1", "one.one (1.1.1.1)", "12.3 ms", "57"}));
    const Table route = routeTable(QStringLiteral("traceroute to 1.1.1.1\n 1  gw (192.168.1.1)  0.4 ms  0.3 ms\n 2  * * *\n"));
    CHECK(route.rows.size() == 3 && route.rows[1].cells == (QStringList{"1", "gw (192.168.1.1)", "0.4 ms 0.3 ms"}) && route.rows[2].cells[0] == "2");

    // The widget: hidden serials, copying, finding.
    CHECK(theme::experimentalEnabled());
    View view;
    int clicked = -1;
    QObject::connect(&view, &View::hiddenClicked, &view, [&](int i) { clicked = i; });
    view.setText(QStringLiteral("$ smartctl\nModel Number: X1\nSerial Number: ") + hiddenMark(3, QStringLiteral("••••")) + QStringLiteral("\n\n$ free\n      total  used\nMem:     64    12\n"));
    view.resize(600, 300);
    view.show();
    app.processEvents();
    auto *tabs = view.findChild<QTabWidget *>();
    CHECK(tabs->count() == 3);  // two commands and the raw text
    CHECK(view.copyText() == QStringLiteral("Field\tValue\nModel Number\tX1\nSerial Number\t••••") || view.copyText().contains(QStringLiteral("Serial Number\t••••")));
    auto *tree = qobject_cast<QTreeWidget *>(tabs->widget(0));
    CHECK(tree && tree->topLevelItemCount() == 2);
    Q_EMIT tree->itemClicked(tree->topLevelItem(1), 1);
    app.processEvents();
    CHECK(clicked == 3);
    tree->clearSelection();
    tree->topLevelItem(0)->setSelected(true);
    Q_EMIT tree->findChild<QShortcut *>()->activated();
    CHECK(QApplication::clipboard()->text() == QStringLiteral("Model Number\tX1"));
    View::Hit hit = view.find(QStringLiteral("mem"), true);
    CHECK(hit.count == 1 && hit.at == 1 && tabs->currentIndex() == 1);
    CHECK(view.find(QStringLiteral("no such text"), true).count == 0);
    tabs->setCurrentIndex(2);
    const QString raw = view.copyText();
    CHECK(raw.contains(QStringLiteral("$ smartctl")) && raw.contains(QStringLiteral("Serial Number: ••••")));
    hit = view.find(QStringLiteral("number"), true);
    CHECK(hit.at == 1 && hit.count == 2 && view.find(QStringLiteral("number"), false).at == 2 && view.find(QStringLiteral("number"), false).at == 1);
    return EXIT_SUCCESS;
}
