// Unit test for the kernel-event explanations (eventinfo.cpp) and the distribution defaults (distroprofile.cpp).
#include "../src/distroprofile.h"
#include "../src/eventinfo.h"

#include <QCoreApplication>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool anyContains(const QStringList &l, const char *s) {
    for (const QString &x : l) if (x.contains(QLatin1String(s))) return true;
    return false;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    using namespace eventinfo;

    // Xid: the program and GPU address come from the record itself.
    const QJsonObject x = classifyLine(QStringLiteral("NVRM: Xid (PCI:0000:01:00): 13, pid=4242, name=game.exe, Graphics Exception"));
    CHECK(x.value(QStringLiteral("kind")).toString() == QLatin1String("xid") && x.value(QStringLiteral("code")).toInt() == 13);
    Info i = explain(x);
    CHECK(anyContains(i.facts, "game.exe") && anyContains(i.facts, "4242") && anyContains(i.facts, "0000:01:00"));
    CHECK(!i.steps.isEmpty() && !i.causes.isEmpty() && !i.meaning.isEmpty());
    const auto xidFacts = i.facts;
    // Xid 79 is a bus problem, Xid 154 a consequence.
    CHECK(explain(QJsonObject{{"kind", "xid"}, {"code", 79}}).meaning.contains(QLatin1String("PCIe")));
    CHECK(explain(QJsonObject{{"kind", "xid"}, {"code", 154}}).meaning.contains(QLatin1String("consequence")));
    // A machine check whose IPID names the memory controller is about RAM, not the curve.
    const Info umc = explain(QJsonObject{{"kind", "mce"}, {"level", "warn"}, {"source", "umc"}, {"text", "CPU 0: Machine Check: 0 Bank 17: 1"}});
    CHECK(anyContains(umc.facts, "UMC") && anyContains(umc.facts, "not a core error") && !anyContains(umc.causes, "Curve Optimizer"));
    CHECK(!anyContains(explain(QJsonObject{{"kind", "mce"}, {"text", "CPU 0: Machine Check: 0 Bank 5: 1"}}).facts, "not a core error"));
    // Xid 71 (CE4) is a copy-engine error, not an unknown code.
    CHECK(explain(QJsonObject{{"kind", "xid"}, {"code", 71}}).meaning.contains(QLatin1String("copy engines")));

    // OOM: the victim and its size.
    i = explain(classifyLine(QStringLiteral("Out of memory: Killed process 1234 (firefox) total-vm:9000000kB, anon-rss:4194304kB, file-rss:0kB")));
    CHECK(anyContains(i.facts, "firefox") && anyContains(i.facts, "4096 MiB"));

    // Kernel warning: module, source location, function.
    const QJsonObject w = classifyLine(QStringLiteral("WARNING: CPU: 3 PID: 77 at drivers/gpu/drm/amd/display/dc/core/dc.c:1234 dc_commit+0x1a/0x30 [amdgpu]"));
    CHECK(w.value(QStringLiteral("title")).toString() == QLatin1String("Kernel warning in amdgpu"));
    i = explain(w);
    CHECK(anyContains(i.facts, "amdgpu") && anyContains(i.facts, "dc.c:1234") && anyContains(i.facts, "dc_commit"));

    // Storage and PCIe: the device.
    CHECK(anyContains(explain(classifyLine(QStringLiteral("nvme nvme1: I/O 12 QID 3 timeout, aborting"))).facts, "nvme1"));

    // F2FS: the same lines health.rs classifies as f2fs/critical, and the same routine lines it ignores.
    for (const char *line : {"F2FS-fs (nvme0n1p3): checkpoint failed, I/O error", "F2FS-fs (dm-0): invalid blkaddr: 1234, type: 0",
                             "F2FS-fs (nvme0n1p3): corruption detected in node"}) {
        const QJsonObject f = classifyLine(QString::fromLatin1(line));
        CHECK(f.value(QStringLiteral("kind")).toString() == QStringLiteral("f2fs"));
        CHECK(f.value(QStringLiteral("level")).toString() == QStringLiteral("critical"));
    }
    for (const char *line : {"F2FS-fs (nvme0n1p3): mounted with checkpoint version = 4", "F2FS-fs (nvme0n1p3): background GC started",
                             "F2FS-fs (nvme0n1p3): error_policy=remount-ro"})
        CHECK(classifyLine(QString::fromLatin1(line)).isEmpty());
    // The device that erred is the one after "from", not the root port that reported it.
    CHECK(anyContains(explain(classifyLine(QStringLiteral("pcieport 0000:00:1c.0: AER: Corrected error message received from 0000:02:00.0"))).facts, "0000:02:00.0"));
    CHECK(anyContains(explain(classifyLine(QStringLiteral("pcieport 0000:00:1c.0: AER: Corrected error received: 0000:00:1c.0"))).facts, "0000:00:1c.0"));
    // Not errors: harmless lines that only mention the words, and AER detail lines.
    CHECK(classifyLine(QStringLiteral("BTRFS info (device sda2): scrub: finished on devid 1 with status: 0 errors")).isEmpty());
    CHECK(classifyLine(QStringLiteral("nvme 0000:02:00.0: AER:   device [144d:a80a] error status/mask=00000001/0000e000")).isEmpty());
    CHECK(classifyLine(QStringLiteral("iwlwifi 0000:00:14.3: loaded firmware version 89.0")).isEmpty());
    CHECK(classifyLine(QStringLiteral("systemd[1]: Started Out of memory killer daemon")).isEmpty());
    CHECK(anyContains(explain(classifyLine(QStringLiteral("BTRFS error (device nvme0n1p3): bdev /dev/nvme0n1p3 errs: wr 0, rd 0, flush 0, corrupt 1"))).steps, "scrub"));
    CHECK(anyContains(explain(classifyLine(QStringLiteral("EXT4-fs error (device sda2): ext4_find_entry:1455: inode #2"))).facts, "sda2"));
    CHECK(anyContains(explain(classifyLine(QStringLiteral("watchdog: BUG: soft lockup - CPU#5 stuck for 22s! [kworker/5:1:123]"))).facts, "kworker/5"));

    // Reused matchers must not retain captures from earlier inputs.
    for (int n = 0; n < 3; ++n) {
        const auto ext = fsOfMessage(QStringLiteral("ext3-FS error (device sdb2): failed"));
        CHECK(ext.fstype == "ext3" && ext.dev == "sdb2");
        const auto btrfs = fsOfMessage(QStringLiteral("BTRFS error (device nvme1n1p2): failed"));
        CHECK(btrfs.fstype == "btrfs" && btrfs.dev == "nvme1n1p2");
        const auto bare = fsOfMessage(QStringLiteral("BTRFS critical: no device listed"));
        CHECK(bare.fstype == "btrfs" && bare.dev.isEmpty());
        CHECK(fsOfMessage(QStringLiteral("unrelated")).fstype.isEmpty());
        CHECK(classifyLine(QString(32768, QLatin1Char('x'))).isEmpty());
        CHECK(classifyLine(x.value(QStringLiteral("text")).toString()) == x);
        CHECK(explain(x).facts == xidFacts);
    }

    // Ordinary lines are not events; unknown kinds still get a generic answer.
    CHECK(classifyLine(QStringLiteral("usb 1-2: new high-speed USB device number 3")).isEmpty());
    CHECK(!explain(QJsonObject{{"kind", "something"}}).steps.isEmpty());
    CHECK(html(x, QStringLiteral("t")).contains(QLatin1String("<ol")));

    // Distribution families and their defaults.
    using namespace distroprofile;
    CHECK(familyOf(QStringLiteral("ID=cachyos\nID_LIKE=arch\n")) == QLatin1String("arch"));
    CHECK(familyOf(QStringLiteral("ID=linuxmint\nID_LIKE=\"ubuntu debian\"\n")) == QLatin1String("debian"));
    CHECK(familyOf(QStringLiteral("ID=\"almalinux\"\nID_LIKE=\"rhel centos fedora\"\n")) == QLatin1String("fedora"));
    CHECK(familyOf(QStringLiteral("ID=\"opensuse-leap\"\n")) == QLatin1String("opensuse"));
    CHECK(familyOf(QStringLiteral("ID=gentoo\n")) == QLatin1String("gentoo"));
    CHECK(familyOf(QStringLiteral("ID=nixos\n")) == QLatin1String("nixos"));  // its own family: /etc/nixos in the system profile
    CHECK(familyOf(QStringLiteral("ID=somethingelse\n")).isEmpty());
    CHECK(familyOf(QStringLiteral("ID=arch\n  ID='Gentoo' # last assignment\r\n")) == QLatin1String("gentoo"));
    CHECK(familyOf(QStringLiteral("ID=arch\nID=\"debian\n")) == QLatin1String("arch"));
    CHECK(familyOf(QStringLiteral("ID=arch\nID=\nID_LIKE=\"ubuntu\tdebian\"\n")) == QLatin1String("debian"));
    CHECK(familyOf(QStringLiteral("ID=\"ar\"\"ch\"\n")).isEmpty());
    const auto pretty = [](const QString &s) { return osReleaseField(s, QStringLiteral("PRETTY_NAME")); };
    CHECK(pretty(QStringLiteral(R"(PRETTY_NAME="Linus' \"Quoted\" Linux \$HOME \`tag\` C:\\Temp \q")"))
          == QStringLiteral(R"(Linus' "Quoted" Linux $HOME `tag` C:\Temp \q)"));
    CHECK(pretty(QStringLiteral(R"(PRETTY_NAME='A "quoted" path C:\Temp $HOME')"))
          == QStringLiteral(R"(A "quoted" path C:\Temp $HOME)"));
    CHECK(pretty(QStringLiteral(R"(PRETTY_NAME=A\ B\'\")")) == QStringLiteral("A B'\""));
    CHECK(pretty(QStringLiteral("PRETTY_NAME=Linux\\ \r\n")) == QStringLiteral("Linux "));
    // A CR without an LF at the end of the file is data (escaped here), as in distro.rs.
    CHECK(familyOf(QStringLiteral("ID=Arch\\\r")) == QLatin1String("arch"));
    CHECK(pretty(QStringLiteral("PRETTY_NAME=Linux\\\r")) == QStringLiteral("Linux\r"));
    CHECK(pretty(QStringLiteral("PRETTY_NAME=Linux\\\r\n")).isEmpty());
    CHECK(pretty(QStringLiteral("PRETTY_NAME=\"first\"\nPRETTY_NAME=\"second\" # note\nPRETTY_NAME=\"invalid\"junk\n"))
          == QStringLiteral("second"));
    CHECK(pretty(QStringLiteral("PRETTY_NAME=\"first\"\nPRETTY_NAME=\"\"\n")).isEmpty());
    for (const QString &f : families()) {
        const QStringList ex = imageExcludes(f);
        CHECK(ex.contains(QStringLiteral("/proc/*")) && ex.contains(QStringLiteral("/sys/*")) && ex.contains(QStringLiteral("/dev/*")));
        CHECK(!excludeSummary(f).isEmpty() && !familyLabel(f).isEmpty() && !restoreHint(f).isEmpty());
    }
    CHECK(imageExcludes(QStringLiteral("arch")).contains(QStringLiteral("/var/lib/pacman/sync/*")));
    CHECK(imageExcludes(QStringLiteral("debian")).contains(QStringLiteral("/var/lib/apt/lists/*")));
    CHECK(!imageExcludes(QStringLiteral("debian")).contains(QStringLiteral("/usr/portage/distfiles/*")));
    CHECK(imageExcludes(QStringLiteral("gentoo")).contains(QStringLiteral("/usr/portage/distfiles/*")));
    CHECK(restoreHint(QStringLiteral("gentoo")).startsWith(QLatin1String("/mnt/gentoo")));
    // The Defaults menu replaces default lines only; the user's own stay.
    CHECK(isDefaultLine(QStringLiteral("/var/lib/pacman/sync/*")) && isDefaultLine(QStringLiteral("/usr/portage/distfiles/*")));
    CHECK(!isDefaultLine(QStringLiteral("/data/*")) && !isDefaultLine(QStringLiteral("/home/*/.cache/*")));
    CHECK(lines(QStringLiteral(" /a \r\n\n  \n/b")) == QStringList({QStringLiteral("/a"), QStringLiteral("/b")}));
    CHECK(lines(legacyDefaults()).size() == 11);
    CHECK(unescapeOctal(QStringLiteral("/swap\\040file\\011x")) == QStringLiteral("/swap file\tx"));
    CHECK(unescapeOctal(QStringLiteral("/a\\9")) == QStringLiteral("/a\\9"));
    for (const Optional &o : optionalExcludes()) {
        CHECK(o.pattern.startsWith(QLatin1Char('/')) && !o.label.isEmpty() && !o.about.isEmpty());
        CHECK(!o.pattern.endsWith(QLatin1String("/steamapps/*")));   // compatdata (Proton saves) must stay
    }

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("eventinfo: all checks passed");
    return failures ? 1 : 0;
}
