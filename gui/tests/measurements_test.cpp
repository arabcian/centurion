#include "../src/measurements.h"

#include <QCoreApplication>
#include <QJsonDocument>

#include <cmath>
#include <cstdio>

using namespace measurements;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)
static bool near(double a, double b, double by = 0.01) { return std::abs(a - b) <= by; }

static void drives() {
    const auto before = parseDiskstats(" 259 0 nvme0n1 1000 0 200000 100 500 0 100000 200 0 300 300 0 0 0 0\n   7 0 loop0 1 0 2 0 0 0 0 0 0 0 0\n");
    const auto after = parseDiskstats(" 259 0 nvme0n1 2000 0 2200000 200 600 0 300000 5200 2 1300 5400 0 0 0 0\n   7 0 loop0 1 0 2 0 0 0 0 0 0 0 0\n");
    CHECK(before.size() == 2 && after.first().waiting == 2);
    StorageReading a{before, {}, {}}, b{after, {}, 0.0};
    a.drives[1].apart = b.drives[1].apart = true;
    const Counts was{{"PID 5/9 kworker/u8:1", 0}, {"PID 6/9 firefox", 100}, {"PID 8/9 firefox", 0}, {"PID 7/9 gone", 5}};
    const Counts is{{"PID 5/9 kworker/u8:1", 4000}, {"PID 6/9 firefox", 5100}, {"PID 8/9 firefox", 5000}, {"PID 9/9 new", 7}};
    const auto s = storage(b, a, is, was, 2);
    CHECK(s.drives.size() == 1 && s.apart.size() == 1 && s.busiest == 0);
    CHECK(near(s.read, 2000000.0 * 512 / 1e6 / 2) && near(s.write, 200000.0 * 512 / 1e6 / 2));
    CHECK(near(*s.drives[0].readWait, 0.1) && near(*s.drives[0].writeWait, 50) && near(s.drives[0].busy, 50));
    CHECK(s.waiting == 2 && near(*s.wait, 5100.0 / 1100));
    CHECK(s.writers.size() == 2 && s.writers[0].name == "firefox" && near(s.writers[0].value, 5000) && near(s.writers[1].value, 2000));
    CHECK(judge(s).level == Level::Good);  // 50 ms is the limit, not past it
    auto slow = s;
    slow.drives[0].writeWait = 51;
    CHECK(judge(slow).level == Level::Watch);
    slow.drives[0].drive.spinning = true;
    CHECK(judge(slow).level == Level::Good);
    slow.held = 30;
    CHECK(judge(slow).level == Level::Problem);
    auto blind = s;
    blind.held.reset();
    CHECK(judge(blind).text.contains("CONFIG_PSI"));
    Volume v;
    v.device = "nvme0n1p4"; v.mount = "/home"; v.size = quint64(1000) * (2 << 20); v.free = 49; v.partly = 100;
    CHECK(near(v.percent(49), 4.9));
    auto full = s;
    full.volumes = {v};
    CHECK(judge(full).level == Level::Watch && judge(full).strong.contains("/home"));
    v.free = 50;
    full.volumes = {v};
    CHECK(judge(full).level == Level::Good);
    // Counters that went back (a drive that was plugged in again) give no speed.
    CHECK(near(storage(a, b, was, is, 2).read, 0));
    CHECK(judge(storage(b, {}, is, {}, 0)).level == Level::Unknown);
    CHECK(judge(Storage()).level == Level::Unknown);
    const auto mounts = parseMounts("25 1 259:3 / / rw - f2fs /dev/x rw\n26 25 259:3 /a /var/lib/thing rw - f2fs /dev/x rw\n27 25 259:4 / /my\\040disk rw - ext4 /dev/y rw\n");
    CHECK(mounts.value("259:3") == "/" && mounts.value("259:4") == "/my disk");
    CHECK(!pressure("") && near(*pressure("some avg10=12.50 avg60=1.00 avg300=0.00 total=1\nfull avg10=9.00"), 12.5));
    QList<Row> many;
    for (int i = 10; i > 0; --i) many << Row{QString::number(i), double(i), {}};
    const auto few = shorten(many, 5, [](double x) { return QString::number(x); });
    CHECK(few.size() == 5 && near(few.last().value, 21) && few.last().text == "21" && few.last().name.contains('6'));
}

static Topology machine() {
    Topology t;
    t.amd = true;
    for (int cpu = 0; cpu < 8; ++cpu) {
        t.threads[cpu] = QStringLiteral("%1,%2").arg(cpu % 4).arg(cpu % 4 + 4);
        t.cache[cpu] = cpu % 4 < 2 ? "0-1,4-5" : "2-3,6-7";
    }
    return t;
}

static void processor() {
    const auto t = machine();
    const auto c = cores(t);
    CHECK(c.size() == 4 && c[0].group == "CCD0" && c[3].group == "CCD1" && c[3].cpus == (QList<int>{3, 7}) && c[3].number == 3);
    auto one = t;
    for (auto &x : one.cache) x = "0-7";
    CHECK(cores(one)[0].group.isEmpty());
    Counts was, is;
    for (int cpu = 0; cpu < 8; ++cpu) {
        const QString id = QStringLiteral("CPU%1").arg(cpu);
        was[id + " total ticks"] = was[id + " idle ticks"] = 0;
        is[id + " total ticks"] = 100;
        is[id + " idle ticks"] = cpu == 6 ? 5 : 90;
        was["IRQ 45 0000:01:00.0 nvidia edge nvidia / CPU" + QString::number(cpu)] = 0;
        is["IRQ 45 0000:01:00.0 nvidia edge nvidia / CPU" + QString::number(cpu)] = cpu == 0 ? 60000 : 0;
    }
    was["IRQ 45 0000:01:00.0 nvidia edge nvidia / L3 CPUs 0-1,4-5"] = 0;
    is["IRQ 45 0000:01:00.0 nvidia edge nvidia / L3 CPUs 0-1,4-5"] = 60000;
    const QString key = "IRQ 45 0000:01:00.0 nvidia edge nvidia";
    SchedulerReading r{{{key, {cpuList("0-7"), {0}, cpuList("0-7"), false}}}, {{key, "RTX 5080"}}, t, false};
    const auto s = scheduling(r, is, was, 5);
    CHECK(near(s.load, 100 * (7 * 0.1 + 0.95) / 8) && s.busiest == 2 && near(*s.cores[2].value, 95));
    CHECK(near(s.perSecond, 12000) && near(s.oneCore, 100) && s.oneCpu == 0);
    CHECK(s.interrupts.size() == 1 && s.interrupts[0].name == "RTX 5080 (nvidia)");
    CHECK(s.placements.size() == 1 && s.placements[0].group == "CCD0" && near(s.placements[0].share, 100) && s.placements[0].better == (QList<int>{0, 1}));
    CHECK(judge(s).level == Level::Watch && judge(s).strong.contains('2'));
    auto calm = s;
    calm.cores[2].value = 40;
    CHECK(judge(calm).level == Level::Watch);  // all interrupts on one CPU
    calm.perSecond = 4999;
    CHECK(judge(calm).level == Level::Good);
    calm.load = 95;
    CHECK(judge(calm).level == Level::Good && !judge(calm).strong.contains("well"));
    CHECK(suggestion({{}, {0}, cpuList("0-7"), false}, "0-1,4-5", 1000, loads(is, was), t.threads).isEmpty());
    CHECK(suggestion({cpuList("0-7"), {0}, cpuList("0-7"), false}, "0-1,4-5", 31, loads(is, was), t.threads).isEmpty());
    CHECK(suggestion({cpuList("0-7"), {0, 1}, cpuList("0-7"), false}, "0-1,4-5", 1000, loads(is, was), t.threads).isEmpty());
    CHECK(schedulerName("enabled", "lavd_1.0", "", true) == "lavd_1.0" && schedulerName("disabled", "", "CONFIG_SCHED_BMQ=y\n", true) == "BMQ" && schedulerName("", "", "", false).isEmpty());
}

static void waiting() {
    Counts was, is;
    for (int cpu = 0; cpu < 8; ++cpu) {
        const QString id = QStringLiteral("cpu%1").arg(cpu);
        was[id + " runnable wait (ns)"] = was[id + " timeslices"] = 0;
        is[id + " runnable wait (ns)"] = cpu == 7 ? 4'000'000 : 200'000;
        is[id + " timeslices"] = 20;
    }
    was["Leader 9/77 kwin wayland runnable wait (ns)"] = 0;
    is["Leader 9/77 kwin wayland runnable wait (ns)"] = 3'000'000;
    was["Wake source PNP0C0D:00 (/sys/devices/x)"] = 1;
    is["Wake source PNP0C0D:00 (/sys/devices/x)"] = 3;
    was["TIMER: CPU0"] = 0; is["TIMER: CPU0"] = 500;
    was["Local timer CPU0"] = 0; is["Local timer CPU0"] = 1000;
    const auto l = latency(is, was, machine(), 1.0, true, 5);
    CHECK(near(*l.mean, (4000.0 + 7 * 200) / 160) && l.slowest == 3 && near(*l.cores[3].value, 200));
    CHECK(l.programs.size() == 1 && l.programs[0].name == "kwin wayland" && near(l.programs[0].value, 3));
    CHECK(l.wakes == 2 && l.wakers[0].name == "Lid switch" && near(*l.ticks, 200) && near(l.softirqs[0].value, 100));
    CHECK(judge(l).level == Level::Good);
    auto worse = l;
    worse.cores[3].value = 1000;
    CHECK(judge(worse).level == Level::Watch);
    worse.cores[3].value = 5000;
    CHECK(judge(worse).level == Level::Problem);
    worse = l;
    worse.held = 30;
    CHECK(judge(worse).level == Level::Problem);
    auto blind = latency({}, {}, machine(), {}, false, 5);
    CHECK(judge(blind).level == Level::Unknown && judge(blind).text.contains("sched_schedstats"));
    CHECK(judge(latency({}, {}, machine(), 40, true, 5)).level == Level::Problem);
    CHECK(wakerName("0000:00:14.0 (/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2:1.0)").contains("1-2"));
}

static void kernel() {
    const QJsonObject before{{"module/nvidia", true}, {"module/f2fs", true}, {"module/zenpower", false}, {"k10temp//sys/devices/pci0/temp1_input", true}};
    const QJsonObject now{{"module/f2fs", true}, {"module/nvidia", false}, {"module/zenpower", true}};
    const auto c = changes("6.2", now, {{"kernel", "6.1"}, {"capabilities", before}}, {});
    CHECK(c.saved && c.missing.size() == 2 && c.added.size() == 1 && c.same == 1);
    CHECK(c.missing[0].name == "Sensor: k10temp, temp1" && c.missing[1].name == "Module: nvidia");
    CHECK(judge(c).level == Level::Watch);
    CHECK(!changes("6.2", now, {}, {}).saved && judge(changes("6.2", now, {}, {})).level == Level::Unknown);
    CHECK(featureName("lenovo-wmi-other/ppt_pl1_spl") == "Firmware setting: ppt_pl1_spl");
}

static void usbLog() {
    CHECK(!usbEvent("", "", "eth0: link up"));
    CHECK(usbEvent("", "", "usb 1-2: USB disconnect, device number 5")->kind == UsbKind::Disconnect);
    CHECK(usbEvent("", "", "usb 1-2.4: reset high-speed USB device number 5 using xhci_hcd")->port == "1-2.4");
    CHECK(usbEvent("", "", "usb 1-2: device descriptor read/64, error -71")->descriptor);
    CHECK(usbEvent("", "", "usb 1-2: new high-speed USB device number 6 using xhci_hcd")->kind == UsbKind::New);
    const auto now = QDateTime::fromString("2026-12-24T12:00:00", Qt::ISODate);
    UsbReading r;
    r.devices = {{"1-2", "Mouse", "046d:c539", "active", "on", 3, false}, {"usb1", "", "1d6b:2", "active", "auto", 0, true}};
    const auto add = [&r](const char *at, const char *text) { r.events << *usbEvent(at, "b", text); };
    add("2026-12-22T10:00:00", "usb 1-2: USB disconnect, device number 1");
    add("2026-12-24T10:00:00", "usb 1-2: USB disconnect, device number 2");
    add("2026-12-24T10:00:01", "usb 1-2: new high-speed USB device number 3 using xhci_hcd");
    add("2026-12-24T10:10:00", "usb 1-2: reset high-speed USB device number 3 using xhci_hcd");
    auto u = usb(r, now);
    CHECK(u.devices.size() == 1 && u.hubs.size() == 1 && u.problems == 3 && u.worst == 2 && judge(u).level == Level::Good);
    add("2026-12-24T11:00:00", "usb 1-2: USB disconnect, device number 3");
    u = usb(r, now);
    CHECK(u.worst == 3 && judge(u).level == Level::Watch && judge(u).strong.contains("Mouse"));
    add("2026-12-24T11:01:00", "usb 1-2: device descriptor read/64, error -71");
    CHECK(judge(usb(r, now)).level == Level::Problem);
    const auto trace = QJsonDocument::fromJson(R"({"report":{"usb":[{"seconds":1.5,"device":"1-2","event":"suspend_request","value":"auto"},
        {"seconds":1.6,"device":"1-2","event":"status","value":"RPM_SUSPENDED"},{"seconds":4,"device":"1-2","event":"status","value":"RPM_ACTIVE"}],
        "waits":[{"label":"a","max_us":5,"count":1},{"label":"b","max_us":50,"count":1}],"writes":[{"task":"x","device":"8:0","count":10},{"task":"x","device":"8:0","count":5}]}})").object();
    const auto l = lanes(trace);
    CHECK(l.size() == 1 && l[0].steps.size() == 2 && !l[0].steps[0].second && l[0].steps[1].second);
    CHECK(traced(trace, "waits")[0].name == "b" && traced(trace, "writes").size() == 1 && near(traced(trace, "writes")[0].value, 15));
}

static void wireless() {
    const auto found = parseWireless("Inter-| sta-|   Quality        |   Discarded packets\n face | tus | link level noise |  nwid  crypt\nwlan0: 0000   54.  -56.  -256        0      0      0      0     25        0\n");
    CHECK(found.size() == 1 && found[0].interface == "wlan0" && found[0].signal == -56 && found[0].connected);
    Link l;
    readLink(l, "Connected to aa:bb (on wlan0)\n\tSSID: Ev: 5G\n\tfreq: 5180.0\n\tRX: 1 bytes\n\tsignal: -61 dBm\n\trx bitrate: 2401.9 MBit/s 160MHz HE-MCS 11\n\ttx bitrate: 1200.9 MBit/s 80MHz");
    CHECK(l.connected && l.network == "Ev: 5G" && l.frequency == 5180 && l.signal == -61 && near(*l.receive, 2401.9) && near(*l.send, 1200.9) && l.width == 160);
    CHECK(channel(5180) == 36 && channel(2437) == 6 && channel(5955) == 1 && band(5180) == "5 GHz" && band(6000) == "6 GHz");
    Link before = l;
    readStation(before, "Station aa:bb (on wlan0)\n\ttx packets:\t1000\n\ttx retries:\t100\n\ttx failed:\t1");
    readStation(l, "Station aa:bb (on wlan0)\n\ttx packets:\t1100\n\ttx retries:\t125\n\ttx failed:\t3");
    compare(l, before);
    CHECK(near(*l.retried, 25) && *l.lost == 2);
    CHECK(judge(Wifi{{l}, {}, {}}).level == Level::Watch);
    l.retried = 1;
    CHECK(judge(Wifi{{l}, {}, {}}).level == Level::Good);
    l.signal = -71;
    CHECK(judge(Wifi{{l}, {}, {}}).level == Level::Watch);
    l.signal = -81;
    CHECK(judge(Wifi{{l}, {}, {}}).level == Level::Problem);
    readLink(l, "Not connected.");
    CHECK(judge(Wifi{{l}, {}, {}}).level == Level::Unknown && judge(Wifi()).level == Level::Unknown);
    CHECK(near(signalShare(-50), 1) && near(signalShare(-90), 0) && near(signalShare(-70), 0.5));
    const auto p = parsePing("wlan0", "192.168.1.1", "64 bytes from 192.168.1.1: icmp_seq=1 ttl=64 time=3.21 ms\n64 bytes from 192.168.1.1: icmp_seq=3 ttl=64 time=2 ms\n\n"
                             "5 packets transmitted, 2 received, 60% packet loss, time 4005ms\nrtt min/avg/max/mdev = 2.000/2.605/3.210/0.605 ms");
    CHECK(p && p->replies.size() == 5 && p->replies[0] && !p->replies[1] && near(p->loss(), 60) && near(*p->mean, 2.605));
    CHECK(!parsePing("", "", "ping: unknown host"));
}

static void sound() {
    const QString top =
        "S   ID  QUANT   RATE    WAIT    BUSY   W/Q   B/Q  ERR FORMAT           NAME \n"
        "S   30      0      0    ---     ---   ---   ---     0                  Dummy-Driver\n"
        "S   ID  QUANT   RATE    WAIT    BUSY   W/Q   B/Q  ERR FORMAT           NAME \n"
        "S   30      0      0    ---     ---   ---   ---     0                  Dummy-Driver\n"
        "R   45    256  48000  12.3us  45.0us  0.00  0.12    3    S32LE 2 48000 alsa_output.pci-0000_00_1f.3.analog-stereo\n"
        "R   80    512  48000  30.0us   1.2ms  0.01  0.22 1.2k    F32LE 2 48000  + Firefox Web = 2\n"
        "R   81      0      0   +++     20.0us  +++  0.01    0                   = Spotify\n"
        "I   90      0      0    ---     ---   ---   ---     0     IEC958 AC3 48000 hdmi-output\n";
    const auto n = parseTop(top);
    CHECK(n.size() == 5);
    CHECK(n[0].state == 'S' && n[0].name == "Dummy-Driver" && !n[0].busy);
    CHECK(n[1].quantum == 256 && near(*n[1].busy, 12) && n[1].errors == 3 && n[1].name.startsWith("alsa_output") && !n[1].follows && n[1].format == "S32LE 2 48000");
    CHECK(n[2].follows && n[2].name == "Firefox Web = 2" && n[2].errors == 1200 && near(*n[2].period(), 512000.0 / 48000));
    CHECK(n[3].name == "Spotify" && n[3].follows && !n[3].period());
    auto old = n;
    old[1].errors = 2;
    const auto a = audio(n, old, 5);
    CHECK(a.compared && a.fresh == 1 && a.running.size() == 3 && a.resting.size() == 2 && near(*a.load, 35) && near(*a.period, 256000.0 / 48000) && a.busiest == 1);
    CHECK(judge(a).level == Level::Problem);  // one in five seconds is twelve a minute
    CHECK(judge(audio(n, old, 60)).level == Level::Watch);
    CHECK(judge(audio(n, n, 5)).level == Level::Good && judge(audio(n, {}, 0)).level == Level::Unknown && judge(Audio()).level == Level::Unknown);
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    drives();
    processor();
    waiting();
    kernel();
    usbLog();
    wireless();
    sound();
    CHECK(near(SsdWrites{"", 10, 13}.ratio(), 1.3));
    if (!failures) std::puts("measurements: ok");
    return failures ? 1 : 0;
}
