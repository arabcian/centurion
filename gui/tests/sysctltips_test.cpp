#include "../src/sysctltips.h"

#include <QHash>
#include <cstdio>

using namespace sysctltips;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

int main() {
    // Stock kernel values.
    QHash<QString, QString> live{{"vm.swappiness", "60"}, {"vm.page-cluster", "3"}, {"vm.vfs_cache_pressure", "100"},
        {"vm.dirty_background_ratio", "10"}, {"vm.dirty_ratio", "20"}, {"vm.max_map_count", "65530"},
        {"net.core.default_qdisc", "fq_codel"}, {"net.ipv4.tcp_congestion_control", "cubic"},
        {"net.ipv4.tcp_notsent_lowat", "4294967295"}, {"net.ipv4.tcp_slow_start_after_idle", "1"},
        {"net.ipv4.tcp_mtu_probing", "0"}, {"net.core.netdev_max_backlog", "1000"},
        {"vm.compaction_proactiveness", "20"}, {"kernel.split_lock_mitigate", "1"}, {"kernel.nmi_watchdog", "1"}};
    const auto now = [&](const QString &k) { return live.value(k); };
    const auto find = [&](const QString &k, const QStringList &file = {}, Swap s = Swap::Zram, bool bbr = true) {
        for (const Tip &t : tips(now, file, s, bbr)) if (t.key == k) return t;
        return Tip{};
    };
    const auto has = [&](const QString &k, const QStringList &file = {}, Swap s = Swap::Zram, bool bbr = true) { return !find(k, file, s, bbr).key.isEmpty(); };

    CHECK(tips(now, {}, Swap::Zram, true).size() == live.size());
    for (const Tip &t : tips(now, {}, Swap::Zram, true))
        CHECK(t.ticked != QString::fromLatin1(t.why).startsWith("Optional:"));
    // Swap kind decides the swap rows.
    CHECK(find("vm.swappiness").value == "150" && find("vm.swappiness", {}, Swap::Zswap).value == "100");
    CHECK(!has("vm.swappiness", {}, Swap::Disk) && !has("vm.page-cluster", {}, Swap::None));
    // BBR missing from the kernel: neither half of the pair.
    CHECK(!has("net.ipv4.tcp_congestion_control", {}, Swap::Zram, false) && !has("net.core.default_qdisc", {}, Swap::Zram, false));
    // Keys the user set in the file are not ticked; the byte form in the file hides both ratios.
    CHECK(has("vm.vfs_cache_pressure", {"vm.vfs_cache_pressure"}) && !find("vm.vfs_cache_pressure", {"vm.vfs_cache_pressure"}).ticked);
    CHECK(!has("vm.dirty_ratio", {"vm.dirty_bytes"}) && !has("vm.dirty_background_ratio", {"vm.dirty_bytes"}));
    // Live values: further than the recommendation, equal, byte form, cake, missing key.
    live["vm.max_map_count"] = "2147483642";
    CHECK(find("vm.max_map_count").alreadyBetter && !find("vm.max_map_count").ticked);
    live["vm.dirty_ratio"] = "10";
    CHECK(!find("vm.dirty_ratio").ticked && !find("vm.dirty_ratio").alreadyBetter);
    live["vm.dirty_ratio"] = "0";
    CHECK(!has("vm.dirty_ratio") && !has("vm.dirty_background_ratio"));
    live["net.core.default_qdisc"] = "cake";
    CHECK(!has("net.core.default_qdisc") && has("net.ipv4.tcp_congestion_control"));
    live.remove("kernel.split_lock_mitigate");
    CHECK(!has("kernel.split_lock_mitigate"));

    CHECK(normalKey(" -net/ipv4/tcp_mtu_probing ") == "net.ipv4.tcp_mtu_probing" && normalKey("vm.page-cluster") == "vm.page-cluster");
    return failed ? 1 : 0;
}
