#pragma once
// Recommended general-purpose sysctl values for the Configuration files page: responsiveness and network latency.
// Only the choice is made here, from values the caller read; nothing is written. Values follow the kernel's own
// sysctl documentation, CachyOS-Settings, the Arch wiki and what autotune.rs picks for the same keys.
#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace sysctltips {

enum class Swap { None, Zram, Zswap, Disk };
enum class Better { Exact, Higher, Lower };  // Higher: a larger live value is already fine and must not be lowered

struct Tip {
    QString key, value;
    const char *why;             // ConfigPage translation source
    bool ticked = false;         // proposed by default
    bool alreadyBetter = false;  // the live value goes further: not offered
    QString now;
};

/// A key as it can stand in a file ("-net/ipv4/x") in the dotted form.
inline QString normalKey(QString k) {
    k = k.trimmed();
    if (k.startsWith(QLatin1Char('-'))) k.remove(0, 1);
    // sysctl.d(5): the first separator decides which form is used.
    const int slash = k.indexOf(QLatin1Char('/')), dot = k.indexOf(QLatin1Char('.'));
    if (slash >= 0 && (dot < 0 || slash < dot)) k.replace(QLatin1Char('/'), QLatin1Char('.'));
    return k.trimmed();
}

/// `now` returns the live value, empty when this kernel has no such key. `inFile`: normalKey of the file's keys;
/// a key the user already set there is offered but not ticked.
inline QList<Tip> tips(const std::function<QString(const QString &)> &now, const QStringList &inFile, Swap swap, bool bbr) {
    QList<Tip> out;
    const auto add = [&](const char *key, const char *value, Better better, bool ticked, const char *why) {
        const QString k = QLatin1String(key), v = QLatin1String(value), live = now(k);
        if (live.isEmpty()) return;
        const qint64 l = live.toLongLong(), r = v.toLongLong();
        const bool further = (better == Better::Higher && l > r) || (better == Better::Lower && l < r);
        out.append({k, v, why, ticked && !further && live != v && !inFile.contains(k), further, live});
    };
    if (swap == Swap::Zram) {
        add("vm.swappiness", "150", Better::Higher, true, QT_TRANSLATE_NOOP("ConfigPage", "Swap is compressed RAM (zram): moving idle memory there is cheaper than dropping file cache."));
        add("vm.page-cluster", "0", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "No swap read-ahead: RAM has no seek time, so a page returns with the least delay."));
    } else if (swap == Swap::Zswap) {
        add("vm.swappiness", "100", Better::Higher, true, QT_TRANSLATE_NOOP("ConfigPage", "zswap keeps swapped pages compressed in RAM: idle memory and file cache are weighed equally."));
        add("vm.page-cluster", "1", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "Shorter swap read-ahead (2 pages instead of 8): lower delay for the first page."));
    }
    add("vm.vfs_cache_pressure", "50", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "Keeps directory and file metadata cached longer: file dialogs and game libraries reopen faster."));
    // Setting a ratio zeroes its *_bytes twin: left alone where the byte form is in use (the ratio then reads 0).
    const auto bytesForm = [&](const char *bytes, const char *ratio) {
        return inFile.contains(QLatin1String(bytes)) || now(QLatin1String(ratio)) == QLatin1String("0");
    };
    if (!bytesForm("vm.dirty_bytes", "vm.dirty_ratio") && !bytesForm("vm.dirty_background_bytes", "vm.dirty_background_ratio")) {
        add("vm.dirty_background_ratio", "3", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "Starts writing to disk earlier, in small steady pieces instead of one large flush."));
        add("vm.dirty_ratio", "10", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "Halves the unwritten data that can pile up: shorter stalls during large copies and downloads."));
    }
    add("vm.max_map_count", "1048576", Better::Higher, true, QT_TRANSLATE_NOOP("ConfigPage", "Some Proton games need more memory mappings than the kernel's 65530 and crash without them."));
    if (bbr) {
        // cake is a deliberate choice against bufferbloat, and BBR paces without fq too.
        if (now(QStringLiteral("net.core.default_qdisc")) != QLatin1String("cake"))
            add("net.core.default_qdisc", "fq", Better::Exact, true, QT_TRANSLATE_NOOP("ConfigPage", "Fair queueing with pacing, made for BBR. Used by interfaces brought up from then on."));
        add("net.ipv4.tcp_congestion_control", "bbr", Better::Exact, true, QT_TRANSLATE_NOOP("ConfigPage", "Paces by measured bandwidth instead of waiting for loss: steadier latency on Wi-Fi and long routes. New connections only."));
    }
    add("net.ipv4.tcp_notsent_lowat", "131072", Better::Lower, true, QT_TRANSLATE_NOOP("ConfigPage", "Limits unsent data waiting in a connection, so small urgent messages are not stuck behind it."));
    add("net.ipv4.tcp_slow_start_after_idle", "0", Better::Exact, true, QT_TRANSLATE_NOOP("ConfigPage", "A connection keeps its speed after a pause instead of ramping up again."));
    add("net.ipv4.tcp_mtu_probing", "1", Better::Higher, true, QT_TRANSLATE_NOOP("ConfigPage", "Rescues connections that hang on routes dropping large packets (VPN, mobile). Idle until needed."));
    add("net.core.netdev_max_backlog", "4096", Better::Higher, true, QT_TRANSLATE_NOOP("ConfigPage", "Longer receive queue: bursts on fast links are not dropped."));
    // Real trade-offs: listed, never ticked.
    add("vm.compaction_proactiveness", "0", Better::Exact, false, QT_TRANSLATE_NOOP("ConfigPage", "Optional: no background memory compaction, less jitter. Costs: huge pages become harder to get, and a request for one can stall."));
    add("kernel.split_lock_mitigate", "0", Better::Exact, false, QT_TRANSLATE_NOOP("ConfigPage", "Optional: helps the few Windows games that use split locks. Costs: such a program can slow down the whole system."));
    add("kernel.nmi_watchdog", "0", Better::Exact, false, QT_TRANSLATE_NOOP("ConfigPage", "Optional: fewer interrupts, slightly less power. Costs: a hard CPU lockup is no longer logged; keep it on while testing an undervolt."));
    return out;
}

}  // namespace sysctltips
