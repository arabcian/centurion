// Extra acceptance checks for A15-14 not covered verbatim by advanceddiagnostics_test.
#include "../../../gui/src/evidencereports.h"
#include <QCoreApplication>
#include <QDebug>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QDir>
using Level = diag::Level;
namespace er = evidencereports;
static int fails = 0;
#define CHECK(e) do { bool ok_ = (e); qInfo().noquote() << (ok_ ? "PASS" : "FAIL") << #e; if (!ok_) ++fails; } while (0)
static QString lv(Level l) { return QString::number(int(l)); }
static QJsonObject full(QJsonArray mounts) {
    return QJsonObject{{"ok", true}, {"boot_id", "b1"}, {"fs_log_complete", true}, {"fs_events", QJsonArray{}},
                       {"fs_mounts_complete", true}, {"fs_mounts", mounts}};
}
static QJsonObject mountOf(const er::FsVolume &v) {
    return QJsonObject{{"source", v.source}, {"fstype", v.fstype}, {"mount", v.mounts.value(0)}, {"options", v.options}};
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    // 1) Complete and genuinely empty inventory -> Info.
    auto empty = er::fsGuard(full({}), {}, {});
    qInfo() << "empty verdict" << lv(empty.verdict());
    CHECK(empty.verdict() == Level::Info);
    // 2) Clean unit with full sources -> OK; verified error -> Attention; fullness -> Review.
    er::FsVolume ext{"/dev/sda1", "ext4", "rw,relatime", "sda1", {"/home"}, {{"errors_count", "0"}}, 1000, 900};
    CHECK(er::fsGuard(full({mountOf(ext)}), {ext}, {}).verdict() == Level::Ok);
    auto bad = ext; bad.sys["errors_count"] = "2";
    CHECK(er::fsGuard(full({mountOf(bad)}), {bad}, {}).verdict() == Level::Attention);
    auto fullDisk = ext; fullDisk.avail = 20;
    CHECK(er::fsGuard(full({mountOf(fullDisk)}), {fullDisk}, {}).verdict() == Level::Review);
    // 3) Clean + unreadable together -> Unknown, no OK row.
    er::FsVolume unreadable{"/dev/sdb1", "ext4", "rw", "sdb1", {"/data"}, {}, 1000, 900};
    auto mix = er::fsGuard(full({mountOf(ext), mountOf(unreadable)}), {ext, unreadable}, {});
    CHECK(mix.verdict() == Level::Unknown && mix.count(Level::Ok) == 0);
    // 4) Missing mount list, EPERM, timeout (empty reply).
    auto noList = full({mountOf(ext)}); noList.remove("fs_mounts_complete");
    CHECK(er::fsGuard(noList, {ext}, {}).verdict() == Level::Unknown);
    auto noArr = full({}); noArr.remove("fs_mounts");
    CHECK(er::fsGuard(noArr, {}, {}).verdict() == Level::Unknown);
    CHECK(er::fsGuard(QJsonObject{{"ok", false}, {"needs_root", true}, {"error", "EPERM"}}, {}, {}).verdict() == Level::Unknown);
    CHECK(er::fsGuard(QJsonObject{}, {}, {}).verdict() == Level::Unknown);
    // 5) Partial btrfs counters (stats_complete 0) and missing F2FS flag.
    er::FsVolume btr{"/dev/nvme0n1p2", "btrfs", "rw", "nvme0n1p2", {"/"}, {{"devices", "1"}, {"missing", "0"}, {"write_errs", "0"}, {"read_errs", "0"}, {"stats_complete", "0"}}, 1000, 900};
    CHECK(er::fsGuard(full({mountOf(btr)}), {btr}, {}).verdict() == Level::Unknown);
    btr.sys["stats_complete"] = "1"; btr.sys["flush_errs"] = "0"; btr.sys["corruption_errs"] = "0"; btr.sys["generation_errs"] = "0";
    CHECK(er::fsGuard(full({mountOf(btr)}), {btr}, {}).verdict() == Level::Ok);
    er::FsVolume f2{"/dev/nvme0n1p3", "f2fs", "rw", "nvme0n1p3", {"/x"}, {{"cp_status", "0x1"}}, 1000, 900};
    CHECK(er::fsGuard(full({mountOf(f2)}), {f2}, {}).verdict() == Level::Unknown);
    // 6) Re-mounted path's parent: a mount record that names a directory that is not itself a mount point.
    //    fsVolumes reads the real QStorageInfo; its rootPath differs, so free space must stay unknown.
    QTemporaryDir tmp;
    const QString sub = tmp.path() + "/not-a-mountpoint";
    QDir().mkpath(sub);
    auto scanSub = full({QJsonObject{{"source", "/dev/fake9"}, {"fstype", "ext4"}, {"mount", sub}, {"options", "rw"}}});
    auto vols = er::fsVolumes(scanSub);
    qInfo() << "subdir volumes" << vols.size() << (vols.isEmpty() ? -2 : vols.first().total) << (vols.isEmpty() ? -2 : vols.first().avail);
    CHECK(vols.size() == 1 && vols.first().total < 0);
    for (auto &v : vols) v.sys["errors_count"] = "0";  // even with a clean error counter
    CHECK(er::fsGuard(scanSub, vols, {}).verdict() != Level::Ok);
    // control: the real root mount point does yield free space
    auto scanRoot = full({QJsonObject{{"source", "/dev/fake8"}, {"fstype", "ext4"}, {"mount", "/"}, {"options", "rw"}}});
    auto rv = er::fsVolumes(scanRoot);
    qInfo() << "root volume total" << (rv.isEmpty() ? -2 : rv.first().total);
    qInfo() << (fails ? "SOME FAILED" : "ALL PASSED") << fails;
    return fails ? 1 : 0;
}
