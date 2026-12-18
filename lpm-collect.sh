#!/usr/bin/env bash
# lpm-collect — hardware and kernel interface discovery for Centurion.
# Writes lpm-<product>.tar.gz without changing kernel settings or loading modules.
set -u
export LC_ALL=C
umask 077

case ${1:-} in
    --monitor|--share)
        exec python3 "$(dirname -- "$0")/centurion-monitor.py" "$@"
        ;;
esac

OUTDIR=.
RAW_ACPI=0
GPU_ACTIVE=0
TUNING_ONLY=0
usage() {
    cat <<'EOF'
Usage: lpm-collect.sh [-o DIR] [--tuning-only] [--raw-acpi] [--gpu-active]
  lpm-collect.sh --monitor [--interval SECONDS]   Record hardware history until Ctrl-C
  lpm-collect.sh --share [-o DIR]                 Export shareable capabilities only
Collects kernel, firmware and D-Bus interface discovery data.
  -o DIR        Output directory (default: current directory)
  --tuning-only Collect only tuning settings, memory, I/O and network counters
  --raw-acpi    Include DSDT and SSDT AML for offline inspection (requires root)
  --gpu-active  Query NVIDIA directly, which can wake the GPU
Run as root for additional readable firmware data and already-exposed MSRs.
EOF
}
while (( $# )); do
    case $1 in
        -o) [[ -n ${2:-} ]] || { usage >&2; exit 2; }; OUTDIR=$2; shift ;;
        --tuning-only) TUNING_ONLY=1 ;;
        --raw-acpi) RAW_ACPI=1 ;;
        --gpu-active) GPU_ACTIVE=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

if (( TUNING_ONLY && (RAW_ACPI || GPU_ACTIVE) )); then
    echo "--tuning-only excludes --raw-acpi and --gpu-active" >&2
    exit 2
fi

rd() { timeout -k 1 2 head -c 4096 -- "$1" 2>/dev/null; }
have() { command -v "$1" >/dev/null 2>&1; }
hdr() { printf '\n===== %s\n' "$*"; }
# run CMD... : prints the command, then its output; notes a missing tool instead of failing
run() {
    hdr "$*"
    if have "$1"; then
        timeout -k 1 20 "$@" 2>&1 || printf '(exit %s)\n' "$?"
    else
        echo "($1 not installed)"
    fi
}
# tree DIR [maxdepth] : every readable regular file under DIR as "path: value"
tree() {
    [[ -d $1 ]] || { hdr "$1"; echo "(missing)"; return; }
    hdr "$1"
    find -H "$1" -maxdepth "${2:-3}" -type f -readable -print0 2>/dev/null | sort -z | while IFS= read -r -d '' f; do
        case ${f,,} in */uevent|*/modalias|*/power/*|*/subsystem/*|*/driver/*|*/firmware_node/*|*/config|*/rom|*/resource*|*/eeprom|*/edid|*/data|*/vpd|*/reset|*/remove|*/rescan|*/trace_pipe*|*/sched/debug|*/tables/*|*/dynamic/*|*password*|*serial*|*uuid*|*asset_tag*|*/subsysnqn|*/wwid|*/nguid|*/eui) continue ;; esac
        case $f in */current_value|*/default_value) interface_status "$f" || continue ;; esac
        v=$(rd "$f" | head -c 2000 | tr '\0' ' ')
        printf '%s: %s\n' "$f" "${v//$'\n'/ | }"
    done
}
# msr CPU REG... : reads MSRs with rdmsr (msr module, root)
msr() {
    local c=$1; shift
    have rdmsr || { echo "(rdmsr not installed: msr-tools)"; return; }
    [[ -r /dev/cpu/$c/msr ]] || { echo "(/dev/cpu/$c/msr unavailable; no module loaded by collector)"; return; }
    for r in "$@"; do printf 'cpu%s %s = %s\n' "$c" "$r" "$(timeout 2 rdmsr -p "$c" -0 "$r" 2>&1)"; done
}

# Preserve one record per line, including for multi-line enum values.
tsv() {
    local sep='' field
    for field in "$@"; do
        field=${field//\\/\\\\}
        field=${field//$'\t'/\\t}
        field=${field//$'\r'/\\r}
        field=${field//$'\n'/\\n}
        printf '%s%s' "$sep" "$field"
        sep=$'\t'
    done
    printf '\n'
}

link_name() {
    local target
    target=$(readlink -- "$1" 2>/dev/null) || return 0
    printf '%s' "${target##*/}"
}

# Keep method, reset, raw data and unknown endpoints as metadata only. Read
# known scalar attributes. Permissions describe the file, not whether writes work.
interface_status() {
    case ${1,,} in
        *password*|*passwd*|*secret*|*token*|*serial*|*uuid*|*_key|*_keys|*/subsysnqn|*/wwid|*/address|*/perm_address|*/uevent)
            return 1 ;;
    esac
    case $1 in
        /proc/sys/vm/stat_refresh|/proc/sys/vm/compact_memory|/proc/sys/vm/drop_caches)
            return 1 ;;
        /sys/block/*/queue/wbt_lat_usec|/sys/block/*/queue/max_sectors_kb|/sys/block/*/queue/max_hw_sectors_kb|\
        /sys/block/*/queue/iostats|/sys/block/*/queue/io_poll|/sys/block/*/queue/discard_max_bytes)
            return 0 ;;
        /proc/sys/vm/*|/proc/sys/kernel/sched_*|/proc/sys/net/core/*|/proc/sys/net/ipv4/tcp_*|\
        /proc/sys/kernel/numa_balancing|/proc/sys/kernel/split_lock_mitigate|\
        /proc/sys/kernel/watchdog|/proc/sys/kernel/nmi_watchdog|\
        /proc/sys/fs/aio-max-nr|/proc/sys/fs/inotify/*)
            return 0 ;;
        /sys/class/firmware-attributes/*/attributes/*/current_value|\
        /sys/class/firmware-attributes/*/attributes/*/default_value)
            # String attributes may contain system identifiers or free text.
            case $(rd "${1%/*}/type") in integer|enumeration) return 0 ;; *) return 1 ;; esac ;;
    esac
    case ${1##*/} in
        modalias|hid|uid|adr|path|status|notify_id|setable|instance_count|object_id|guid|\
        type|display_name|display_name_language_code|possible_values|min_value|max_value|scalar_increment|\
        requires_reboot|is_read_only|name|profile|choices|platform_profile|platform_profile_choices|\
        power_state|control|runtime_status|autosuspend_delay_ms|wakeup|\
        vendor|device|class|subsystem_vendor|subsystem_device|revision|current_link_speed|current_link_width|\
        max_link_speed|max_link_width|scaling_driver|scaling_available_governors|scaling_governor|\
        scaling_available_frequencies|cpuinfo_min_freq|cpuinfo_max_freq|scaling_min_freq|scaling_max_freq|\
        energy_performance_preference|energy_performance_available_preferences|affected_cpus|related_cpus|\
        min_perf_pct|max_perf_pct|no_turbo|boost|prefcore|dynamic_epp|\
        enabled|available|policy|state|mem_sleep|disk|pm_test|freeze|charge_types|charge_behaviour|\
        charge_control_*_threshold|input_current_limit|input_voltage_limit|input_power_limit|max_power_range_uw|\
        constraint_*_name|constraint_*_power_limit_uw|constraint_*_max_power_uw|constraint_*_time_window_us|\
        max_brightness|brightness|actual_brightness|cur_state|max_state|temp[0-9]*_label|fan[0-9]*_label|\
        trip_point_[0-9]*_type|trip_point_[0-9]*_temp|trip_point_[0-9]*_hyst|\
        pwm[0-9]*_enable|bogomips|hw_sector_size|logical_block_size|physical_block_size|scheduler|\
        rotational|nr_requests|read_ahead_kb|write_cache|nomerges|rq_affinity|discard_granularity|\
        lockdown|allow_writes) return 0 ;;
        *) return 1 ;;
    esac
}

interface_inventory() {
    local depth=$1 root=$2 read_values=${3:-1} mode owner group file status value
    [[ -e $root ]] || return 0
    while IFS= read -r -d '' mode && IFS= read -r -d '' owner &&
          IFS= read -r -d '' group && IFS= read -r -d '' file; do
        if (( IF_COUNT >= IF_LIMIT )); then
            IF_TRUNCATED=1
            break
        fi
        status=metadata-only
        value=
        if (( read_values && (8#$mode & 0444) != 0 )) && interface_status "$file"; then
            if value=$(rd "$file" | tr -d '\000'; exit "${PIPESTATUS[0]}"); then
                status=read
                if (( ${#value} >= 4096 )); then status=possibly-truncated; fi
            else
                status=unavailable
                value=
            fi
        fi
        tsv "$file" "$mode" "$owner" "$group" "$status" "$value"
        (( IF_COUNT+=1 ))
    done < <(find -H "$root" -xdev -maxdepth "$depth" -type f -printf '%m\0%u\0%g\0%p\0' 2>/dev/null)
}

describe_device() {
    local path=$1 resolved driver module subsystem alias firmware_node='' physical_node=''
    resolved=$(readlink -f -- "$path" 2>/dev/null) || return 0
    driver=$(link_name "$path/driver")
    module=$(link_name "$path/driver/module")
    subsystem=$(link_name "$path/subsystem")
    alias=$(rd "$path/modalias")
    if [[ -L $path/device ]]; then
        [[ -n $driver ]] || driver=$(link_name "$path/device/driver")
        [[ -n $module ]] || module=$(link_name "$path/device/driver/module")
        [[ -n $alias ]] || alias=$(rd "$path/device/modalias")
    fi
    if [[ -L $path/firmware_node ]]; then
        firmware_node=$(readlink -f -- "$path/firmware_node" 2>/dev/null)
    elif [[ -L $path/device/firmware_node ]]; then
        firmware_node=$(readlink -f -- "$path/device/firmware_node" 2>/dev/null)
    fi
    if [[ -L $path/physical_node ]]; then
        physical_node=$(readlink -f -- "$path/physical_node" 2>/dev/null)
    fi
    tsv "$path" "$resolved" "$subsystem" "$driver" "$module" "$alias" "$firmware_node" "$physical_node"
}

discover_interfaces() {
    local IF_COUNT=0 IF_LIMIT=12000 IF_TRUNCATED=0 path
    {
        tsv path mode owner group value_status value
        # Feature classes first, before the broader platform/WMI device scan.
        for path in /sys/class/{firmware-attributes,platform-profile,backlight,leds,hwmon,thermal,power_supply,powercap,typec}/* \
                    /sys/devices/system/cpu/cpufreq/policy* /sys/block/*/queue /sys/class/drm/card*-* \
                    /sys/module/{legion_laptop,lenovo_wmi_gamezone,lenovo_wmi_other,ideapad_laptop,thinkpad_acpi,msr,nvidia,amdgpu,amd_pmf}/parameters; do
            interface_inventory 4 "$path"
        done
        for path in /sys/class/drm/card[0-9]*; do
            [[ ${path##*/} =~ ^card[0-9]+$ ]] || continue
            interface_inventory 2 "$path/device"
        done
        # debugfs and configfs can expose action or live-register files.
        # Their names and permissions are enough to discover these bridges.
        for path in /sys/kernel/debug/{dri,amd_pmc,pinctrl,regmap} /sys/kernel/config; do
            interface_inventory 2 "$path" 0
        done
        for path in /sys/power /sys/kernel/security/lockdown /sys/kernel/ryzen_smu_drv \
                    /sys/firmware/acpi/platform_profile /sys/firmware/acpi/platform_profile_choices \
                    /sys/devices/system/cpu/{amd_pstate,intel_pstate,cpuidle} \
                    /proc/acpi/call /proc/sys/{vm,kernel,fs,net/core,net/ipv4} \
                    /sys/bus/{wmi,acpi,platform,hid}/devices/*; do
            interface_inventory 2 "$path"
            (( IF_TRUNCATED )) && break
        done
    } > "$D/interfaces.tsv"
    {
        tsv path resolved_path subsystem driver module modalias firmware_node physical_node
        for path in /sys/bus/{wmi,acpi,pnp,platform,pci,i2c,spi,hid,auxiliary}/devices/* \
                    /sys/class/{firmware-attributes,platform-profile,backlight,leds,hwmon,thermal,power_supply,typec,drm,hidraw}/*; do
            [[ -d $path ]] && describe_device "$path"
        done
    } > "$D/devices.tsv"
    {
        tsv path mode owner group
        for path in /proc/acpi/call /dev/cpu/*/msr /dev/hidraw* /dev/i2c-* /dev/port /dev/mem \
                    /dev/dri/card* /dev/dri/renderD* /dev/nvidia* /dev/rfkill; do
            [[ -e $path ]] || continue
            stat -Lc $'%n\t%a\t%U\t%G' -- "$path"
        done
    } > "$D/device-nodes.tsv"
    printf 'interface_records=%s\ninterface_limit=%s\ninterface_limit_reached=%s\n' \
        "$IF_COUNT" "$IF_LIMIT" "$IF_TRUNCATED" > "$D/collection.txt"
}

# Introspect known objects of running services without activating them or
# invoking their device-control methods. XML describes methods and properties.
dbus_interfaces() {
    local scope=$1 service object
    shift
    while (( $# )); do
        service=$1 object=$2
        shift 2
        run busctl "$scope" --no-pager --auto-start=no --allow-interactive-authorization=no --timeout=2 \
            call "$service" "$object" org.freedesktop.DBus.Introspectable Introspect
    done
}

# A separate, bounded allowlist: no full sysctl dump, network addresses, mount
# paths, swap filenames, drive serials or process command lines.
sample_fields() {
    local base=$1 attr value status
    shift
    for attr in "$@"; do
        if (( count >= 2048 )); then clipped=1; return; fi
        value=''
        if [[ ! -e $base/$attr ]]; then
            status=missing
        elif value=$(rd "$base/$attr"); then
            status=read
            (( ${#value} >= 4096 )) && status=possibly-truncated
        else
            status=unavailable
            value=''
        fi
        tsv "$base/$attr" "$status" "$value"
        (( count+=1 ))
    done
}

collect_tuning() {
    local count=0 clipped=0 d q n=0 nic rc
    {
        tsv path status value
        sample_fields /proc/sys/vm swappiness page-cluster vfs_cache_pressure vfs_cache_pressure_denom \
            dirty_bytes dirty_background_bytes dirty_ratio dirty_background_ratio dirty_writeback_centisecs \
            dirty_expire_centisecs watermark_scale_factor compaction_proactiveness laptop_mode max_map_count \
            numa_stat zone_reclaim_mode min_slab_ratio min_unmapped_ratio
        sample_fields /proc/sys/fs aio-nr aio-max-nr inotify/max_queued_events inotify/max_user_instances inotify/max_user_watches
        sample_fields /proc/sys/kernel sched_autogroup_enabled sched_rr_timeslice_ms numa_balancing
        sample_fields /sys/kernel/mm transparent_hugepage/enabled transparent_hugepage/defrag \
            transparent_hugepage/shrink_underused lru_gen/enabled lru_gen/min_ttl_ms ksm/run swap/vma_ra_enabled
        sample_fields /sys/module/zswap/parameters enabled compressor max_pool_percent
        sample_fields /proc/pressure cpu io memory
        sample_fields /proc/sys/net/core default_qdisc netdev_max_backlog netdev_budget netdev_budget_usecs \
            rmem_max wmem_max dev_weight dev_weight_rx_bias dev_weight_tx_bias gro_normal_batch busy_poll busy_read
        sample_fields /proc/sys/net/ipv4 tcp_congestion_control tcp_available_congestion_control \
            tcp_tso_rtt_log tcp_rcvbuf_low_rtt tcp_pingpong_thresh tcp_backlog_ack_defer \
            tcp_min_tso_segs tcp_tso_win_divisor tcp_moderate_rcvbuf tcp_rmem tcp_wmem tcp_autocorking \
            tcp_ecn tcp_limit_output_bytes tcp_slow_start_after_idle tcp_mtu_probing tcp_fastopen
        for d in /sys/block/zram[0-9]*; do
            [[ -d $d ]] || continue
            sample_fields "$d" disksize comp_algorithm mm_stat io_stat bd_stat
        done
        for d in /sys/fs/f2fs/*; do
            [[ -f $d/free_segments ]] || continue
            sample_fields "$d" free_segments dirty_segments pending_discard gc_mode gc_idle gc_idle_interval \
                gc_min_sleep_time gc_max_sleep_time discard_idle_interval readdir_ra iostat_enable lifetime_write_kbytes
        done
        for d in /sys/block/{nvme*n*,sd*,vd*,mmcblk*}; do
            [[ -d $d/queue ]] || continue
            sample_fields "$d/queue" scheduler nomerges nr_requests read_ahead_kb rq_affinity \
                wbt_lat_usec max_sectors_kb max_hw_sectors_kb logical_block_size iostats io_poll discard_max_bytes rotational
            sample_fields "$d" stat
        done
        for d in /sys/class/net/*; do
            [[ -d $d/device ]] || continue
            (( count < 2048 )) || { clipped=1; break; }
            sample_fields "$d" mtu operstate carrier tx_queue_len gro_flush_timeout napi_defer_hard_irqs \
                threaded statistics/rx_dropped statistics/tx_dropped statistics/rx_errors statistics/tx_errors \
                statistics/rx_packets statistics/tx_packets
            for q in "$d"/queues/{rx,tx}-*; do
                [[ -d $q ]] || continue
                (( count < 2048 )) || { clipped=1; break; }
                case $q in
                    */rx-*) sample_fields "$q" rps_cpus rps_flow_cnt ;;
                    */tx-*) sample_fields "$q" xps_cpus byte_queue_limits/limit ;;
                esac
            done
        done
    } > "$D/tuning.tsv" || return 1
    printf 'tuning_records=%s\ntuning_limit=2048\ntuning_limit_reached=%s\n' "$count" "$clipped" >> "$D/collection.txt"
    {
        hdr 'kernel and uptime (s)'
        uname -r
        rd /proc/uptime
        hdr 'memory (kB)'
        awk '/^(MemTotal|MemAvailable|SwapTotal|SwapFree|Dirty|Writeback|AnonHugePages|SReclaimable|SUnreclaim):/' /proc/meminfo
        hdr 'swap tiers (type, size KiB, used KiB, priority)'
        awk 'NR>1 {print ($1 ~ /^\/dev\/zram[0-9]+$/ ? "zram" : $2),$3,$4,$5}' /proc/swaps
        hdr 'VM counters since boot'
        awk '/^(pswpin|pswpout|pgmajfault|oom_kill|compact_stall|compact_fail|allocstall_normal|workingset_refault_file) /' /proc/vmstat
        run zramctl --bytes --output ALGORITHM,DISKSIZE,DATA,COMPR,TOTAL,STREAMS
        run lsblk -o KNAME,TYPE,SIZE,ROTA,SCHED,FSTYPE
    } > "$D/tuning-system.txt"
    {
        hdr 'per-CPU softnet counters (hex, first three columns: processed, dropped, time_squeeze)'
        timeout 2 awk 'NR<=512 {print $1,$2,$3}' /proc/net/softnet_stat 2>/dev/null
        run nstat -asz TcpRetransSegs TcpExtTCPTimeouts TcpExtTCPRcvQDrop UdpRcvbufErrors UdpSndbufErrors
        for d in /sys/class/net/*; do
            [[ -d $d/device ]] || continue
            (( n++ < 8 )) || { echo '(interface limit reached)'; break; }
            nic=$(basename -- "$d")
            [[ $nic =~ ^[a-zA-Z0-9_][a-zA-Z0-9_.-]*$ ]] || continue
            hdr "$nic driver=$(link_name "$d/device/driver")"
            if have ethtool; then
                for q in -k -l -g; do
                    hdr "ethtool $q $nic"
                    timeout -k 1 3 ethtool "$q" "$nic" 2>&1 | head -c 8192
                    rc=${PIPESTATUS[0]}
                    (( rc == 0 )) || printf '(exit %s)\n' "$rc"
                done
            else
                echo '(ethtool not installed)'
            fi
        done
    } > "$D/tuning-network.txt"
    cat >> "$D/README.txt" <<'INFO'

tuning.tsv          Selected settings and pressure metrics, with read status.
tuning-system.txt   Memory, swap tiers, VM counters and block layout.
tuning-network.txt  Network counters, offloads, channels and ring limits.
Counters are snapshots. Compare deltas from the same boot and workload.
missing/unavailable do not mean zero. Inspect the archive before sharing.
INFO
}

ROOT=0; [[ $EUID -eq 0 ]] && ROOT=1
[[ -d $OUTDIR ]] || { echo "Output directory does not exist: $OUTDIR" >&2; exit 2; }
if (( RAW_ACPI && !ROOT )); then
    echo "--raw-acpi requires root" >&2
    exit 2
fi
if (( TUNING_ONLY )); then
    NAME=lpm-tuning
else
    PRODUCT=$(rd /sys/class/dmi/id/product_name | tr -c 'A-Za-z0-9._\n-' '_' | tr -d '\n')
    VERSION=$(rd /sys/class/dmi/id/product_version | tr -c 'A-Za-z0-9._\n-' '_' | tr -d '\n')
    NAME="lpm-${VERSION:-${PRODUCT:-unknown}}"
    [[ $VERSION == *[Ss]ystem* || -z $VERSION ]] && NAME="lpm-${PRODUCT:-unknown}"
fi
WORK=$(mktemp -d) || exit 1
D="$WORK/$NAME"
mkdir -p "$D" || exit 1
trap 'rm -rf "$WORK"' EXIT

VENDOR=$(awk -F': ' '/^vendor_id/{print $2; exit}' /proc/cpuinfo)
echo "lpm-collect: $NAME  ($VENDOR, root=$ROOT)"
(( ROOT || TUNING_ONLY )) || echo "  unprivileged collection — protected firmware and MSR data may be unavailable"

collect_full() {
mkdir -p "$D/acpi" || exit 1
echo "  mapping kernel and firmware interfaces"
discover_interfaces
{
    dbus_interfaces --system \
        org.freedesktop.UPower /org/freedesktop/UPower \
        org.freedesktop.login1 /org/freedesktop/login1 \
        org.freedesktop.PowerProfiles /org/freedesktop/PowerProfiles \
        net.hadess.PowerProfiles /net/hadess/PowerProfiles \
        org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles
    if (( !ROOT )); then
        dbus_interfaces --user \
            org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop \
            org.kde.KWin /KWin org.kde.KWin /ColorCorrect \
            com.feralinteractive.GameMode /com/feralinteractive/GameMode
    fi
} > "$D/dbus-interfaces.txt"
cat > "$D/README.txt" <<'EOF'
Centurion interface discovery archive

interfaces.tsv     Kernel interfaces, mode/owner/group, and selected text values.
devices.tsv        Device paths, resolved paths, bus/class, driver, module and modalias.
device-nodes.tsv   Existing character-device and bridge endpoints, without opening them.
hid-report-descriptors.tsv  HID report layouts exported by the kernel, as hex.
dbus-interfaces.txt  Introspection replies for known session and system objects.
driver-interfaces.txt  Module versions, aliases and parameter descriptions.
acpi-tables.tsv    Loaded ACPI table names and sizes.
collection.txt     Interface scan counts and the record limit.

The TSV fields are tab-separated. Backslashes and embedded newlines, tabs and
carriage returns are escaped as \\, \n, \t and \r.
metadata-only means the interface was listed without reading its value.
unavailable means the value could not be read or the read timed out.
Mode bits describe filesystem access. They do not establish valid ranges,
required capabilities, firmware support, or whether a write will succeed.
EOF
{
    tsv path bytes
    for t in /sys/firmware/acpi/tables/* /sys/firmware/acpi/tables/dynamic/*; do
        [[ -f $t ]] && tsv "$t" "$(stat -c %s -- "$t" 2>/dev/null)"
    done
} > "$D/acpi-tables.tsv"
{
    tsv device_path status descriptor_hex
    for path in /sys/bus/hid/devices/*; do
        descriptor="$path/report_descriptor"
        [[ -e $descriptor ]] || continue
        if hex=$(timeout 2 od -An -v -N 4097 -tx1 -- "$descriptor" 2>/dev/null | tr -d ' \n'; exit "${PIPESTATUS[0]}"); then
            if (( ${#hex} > 8192 )); then
                tsv "$path" truncated "${hex:0:8192}"
            else
                tsv "$path" read "$hex"
            fi
        else
            tsv "$path" unavailable ''
        fi
    done
} > "$D/hid-report-descriptors.tsv"
{
    if have modinfo; then
        # Include bound drivers discovered on this model alongside likely
        # out-of-tree or currently unbound firmware bridges.
        {
            printf '%s\n' acpi_call msr legion_laptop ideapad_laptop thinkpad_acpi \
                lenovo_wmi_gamezone lenovo_wmi_other lenovo_wmi_events ryzen_smu \
                amd_pmf amd_pmc ucsi_acpi hid_lenovo
            awk -F '\t' '$1 ~ "^/sys/bus/(wmi|acpi|platform|hid)/" && $5 ~ "^[A-Za-z0-9_-]+$" { print $5 }' "$D/devices.tsv"
        } | sort -u | while IFS= read -r module; do
            hdr "$module"
            for field in version alias parm; do
                printf '[%s]\n' "$field"
                timeout 2 modinfo -F "$field" "$module" 2>&1 || break
            done
        done
    else
        echo "(modinfo not installed)"
    fi
} > "$D/driver-interfaces.txt"

# ── kernel ──────────────────────────────────────────────────────────────────
{
    hdr uname; uname -srvmo
    hdr "selected kernel boot parameters"
    rd /proc/cmdline | awk '{ for (i=1; i<=NF; i++)
        if ($i ~ /^(amd_pstate|intel_pstate|cpufreq.default_governor|processor.max_cstate|intel_idle.max_cstate|mem_sleep_default|acpi_osi|acpi_backlight|pcie_aspm|iommu|amd_iommu|intel_iommu|nvidia_drm.modeset)(=|$)/) print $i }'
    hdr os-release; rd /etc/os-release
    hdr /proc/sys/kernel/tainted; rd /proc/sys/kernel/tainted
    hdr scheduler
    rd /sys/kernel/debug/sched/features 2>/dev/null
    ls /sys/kernel/sched_ext 2>/dev/null && tree /sys/kernel/sched_ext 1
    for k in /proc/sys/kernel/sched_*; do [[ -f $k ]] && echo "$k: $(rd "$k")"; done
    # debugfs tunables (needs root): base_slice_ns, llc_balancing/* (cache-aware scheduling), ...
    tree /sys/kernel/debug/sched 2
    # resctrl: L3 cache / memory-bandwidth allocation and monitoring (cat_l3, mba, cqm_mbm_* CPU flags).
    # Not mounted by default: when it is not, only the mount state is shown.
    hdr "resctrl mount"; grep -E ' resctrl ' /proc/mounts || echo "(not mounted: mount -t resctrl resctrl /sys/fs/resctrl)"
    [[ -d /sys/fs/resctrl/info ]] && tree /sys/fs/resctrl/info 3
    hdr "kernel config (selected)"
    { zcat /proc/config.gz 2>/dev/null || cat "/boot/config-$(uname -r)" 2>/dev/null; } |
        grep -E '^(# )?CONFIG_([A-Z0-9_]*)(AMD|INTEL|X86_|PSTATE|CPU_FREQ|CPU_IDLE|HZ|PREEMPT|SCHED|LENOVO|IDEAPAD|ACPI|WMI|THINKPAD|HWMON|RAPL|POWERCAP|NTSYNC|DRM|TYPEC|THERMAL|NVME|HID|I2C|BACKLIGHT|SECURITY_LOCKDOWN|PCIE_BWCTRL|MITIGATION|RESCTRL|F2FS|ZRAM|ZSWAP|BLK_WBT|IOSCHED|TCP_CONG|NET_SCH|PSI|LRU_GEN|TRANSPARENT_HUGEPAGE)'
    run lsmod
} > "$D/kernel.txt"

# ── CPU (common + vendor-specific) ─────────────────────────────────────────
{
    run lscpu
    run lscpu -e
    hdr "/proc/cpuinfo (cpu0)"; awk '/^$/{exit} {print}' /proc/cpuinfo
    hdr microcode; grep -m1 microcode /proc/cpuinfo; tree /sys/devices/system/cpu/cpu0/microcode 1
    tree /sys/devices/system/cpu/cpufreq 2
    tree /sys/devices/system/cpu/cpuidle 1
    tree /sys/devices/system/cpu/cpu0/cpuidle 2
    hdr "per-cpu max freq / acpi_cppc"
    for c in /sys/devices/system/cpu/cpu[0-9]*; do
        printf '%s max=%s base=%s cppc_highest=%s pref_rank=%s\n' "${c##*/}" \
            "$(rd "$c/cpufreq/cpuinfo_max_freq")" "$(rd "$c/cpufreq/base_frequency")" \
            "$(rd "$c/acpi_cppc/highest_perf")" "$(rd "$c/cpufreq/amd_pstate_prefcore_ranking")"
    done
    tree /sys/devices/system/cpu/cpu0/acpi_cppc 1
    tree /sys/devices/system/cpu/smt 1
    tree /sys/devices/system/cpu/vulnerabilities 1
    tree /sys/class/powercap 3
    hdr "cpu topology / hybrid"
    for t in /sys/devices/cpu_core /sys/devices/cpu_atom; do [[ -d $t ]] && echo "$t cpus=$(rd "$t/cpus")"; done
    for c in /sys/devices/system/cpu/cpu[0-9]*; do
        echo "${c##*/} pkg=$(rd "$c/topology/physical_package_id") die=$(rd "$c/topology/die_id") core=$(rd "$c/topology/core_id") cluster=$(rd "$c/topology/cluster_id") l3=$(rd "$c/cache/index3/shared_cpu_list")"
    done

    case $VENDOR in
    AuthenticAMD)
        hdr "AMD"
        tree /sys/devices/system/cpu/amd_pstate 1
        for p in /sys/bus/platform/drivers/amd_x3d_vcache /sys/bus/platform/drivers/amd_pmf \
                 /sys/bus/platform/drivers/amd_pmc /sys/bus/platform/drivers/amd_hsmp \
                 /sys/bus/platform/drivers/amd-pmc; do
            [[ -d $p ]] && { hdr "$p"; ls -l "$p"; for dev in "$p"/*:*/ "$p"/AMDI*/; do [[ -d $dev ]] && tree "$dev" 1; done; }
        done
        tree /sys/devices/platform/hsmp 2
        tree /sys/kernel/debug/amd_pmc 1
        tree /sys/kernel/ryzen_smu_drv 1
        run ryzenadj --info
        hdr "AMD MSRs (cpu0)"
        # HWCR, P-state current limit/status, P0-P2 defs, RAPL unit / core / package energy
        msr 0 0xc0010015 0xc0010061 0xc0010063 0xc0010064 0xc0010065 0xc0010066 0xc0010299 0xc001029a 0xc001029b
        ;;
    GenuineIntel)
        hdr "Intel"
        tree /sys/devices/system/cpu/intel_pstate 1
        tree /sys/devices/system/cpu/intel_uncore_frequency 2
        tree /sys/bus/pci/drivers/proc_thermal 1
        for d in /sys/bus/pci/devices/*; do
            [[ -d $d/tcc_offset_degree_celsius || -d $d/power_limits || -d $d/workload_request ]] && tree "$d" 2
        done
        tree /sys/class/thermal/cooling_device0 1
        hdr "Intel MSRs (cpu0)"
        # PLATFORM_INFO, TEMPERATURE_TARGET (TjMax/TCC), TURBO_RATIO_LIMIT, POWER_CTL, RAPL unit,
        # PKG_POWER_LIMIT, PKG_POWER_INFO, PP0 limit, PLATFORM_POWER_LIMIT, HWP caps/request, MISC_ENABLE, FIRMWARE lock
        msr 0 0xce 0x1a2 0x1ad 0x1fc 0x606 0x610 0x614 0x638 0x65c 0x771 0x774 0x1a0
        hdr "Intel undervolt mailbox (0x150) — no transaction performed"
        ;;
    *) hdr "unknown CPU vendor: $VENDOR" ;;
    esac
} > "$D/cpu.txt"

# ── platform / firmware ────────────────────────────────────────────────────
{
    hdr "/sys/bus/platform/drivers"; ls /sys/bus/platform/drivers
    hdr "bound platform devices"
    for d in /sys/bus/platform/devices/*; do
        printf '%s -> %s\n' "${d##*/}" "$(basename "$(readlink -f "$d/driver" 2>/dev/null)")"
    done
    for p in /sys/bus/platform/devices/VPC2004:* /sys/bus/platform/devices/PNP0C09:* \
             /sys/devices/platform/legion /sys/devices/platform/thinkpad_acpi \
             /sys/bus/platform/drivers/ideapad_acpi/*:* /sys/bus/platform/drivers/legion/*; do
        [[ -d $p ]] && tree "$p" 1
    done
    tree /sys/module/ideapad_laptop/parameters 1
    tree /sys/module/legion_laptop/parameters 1
} > "$D/platform-drivers.txt"

{ for p in /sys/class/firmware-attributes/*; do tree "$p" 3; done; } > "$D/firmware-attributes.txt"
{
    for p in /sys/class/platform-profile/*; do tree "$p" 1; done
    for p in /sys/firmware/acpi/platform_profile /sys/firmware/acpi/platform_profile_choices; do
        [[ -r $p ]] && { hdr "$p"; rd "$p"; }
    done
} > "$D/platform-profile.txt"

{
    for h in /sys/class/hwmon/hwmon*; do
        hdr "$h ($(rd "$h/name")) -> $(readlink -f "$h/device" 2>/dev/null)"
        for f in "$h"/*; do [[ -f $f && -r $f ]] && printf '%s: %s\n' "${f##*/}" "$(rd "$f" | tr '\n' ' ')"; done
    done
    run sensors
    tree /sys/class/thermal 2
} > "$D/hwmon.txt"

{
    run lspci -nnk
    run lspci -vvv -nn
    run lsusb
    run lsusb -t
    hdr hidraw
    for h in /sys/class/hidraw/hidraw*; do echo "${h##*/}: $(grep -E 'HID_ID|HID_NAME|HID_PHYS' "$h/device/uevent" 2>/dev/null | tr '\n' ' ')"; done
} > "$D/lspci.txt"

{
    for p in /sys/class/power_supply/*; do tree "$p" 1; done
    run upower -d
} > "$D/charge.txt"

tree /sys/class/dmi/id 1 > "$D/dmi.txt"

{
    for p in /sys/bus/wmi/devices/*; do tree "$p" 1; done
    hdr "wmi drivers"; ls /sys/bus/wmi/drivers 2>/dev/null
} > "$D/wmi.txt"

# ── GPU / storage / misc (one file each, only extras) ──────────────────────
{
    for c in /sys/class/drm/card[0-9]*; do
        [[ ${c##*/} =~ ^card[0-9]+$ ]] || continue
        dev=$(readlink -f "$c/device")
        runtime=$(rd "$dev/power/runtime_status")
        hdr "$c -> $dev driver=$(link_name "$dev/driver") runtime=$runtime"
        (( GPU_ACTIVE )) || [[ $runtime != suspend* ]] || continue
        for f in power_dpm_force_performance_level pp_power_profile_mode pp_od_clk_voltage pp_dpm_sclk pp_dpm_mclk \
                 gt_min_freq_mhz gt_max_freq_mhz gt_RP0_freq_mhz gt_RPn_freq_mhz; do
            [[ -r $dev/$f || -r $c/$f ]] && printf '%s:\n%s\n' "$f" "$(rd "$dev/$f" || rd "$c/$f")"
        done
    done
    if (( GPU_ACTIVE )); then run nvidia-smi -q; fi
    tree /proc/driver/nvidia 2
} > "$D/gpu.txt"

{
    run lsblk -o NAME,MODEL,SIZE,TRAN,ROTA,SCHED,FSTYPE
    for n in /sys/class/nvme/nvme*; do tree "$n" 1; done
    # Omit nvme list because its table exposes raw drive serials.
    (( ROOT )) && for n in /dev/nvme[0-9]; do [[ -e $n ]] && run nvme id-ctrl "$n" -H; done
} > "$D/storage.txt"

# AML tables are useful for mapping firmware methods offline. Restrict the
# raw archive to AML tables and bound each read.
if (( RAW_ACPI )); then
    for t in /sys/firmware/acpi/tables/{DSDT,SSDT*} /sys/firmware/acpi/tables/dynamic/SSDT*; do
        [[ -f $t && -r $t ]] || continue
        name=${t##*/}
        [[ $t != */dynamic/* ]] || name="dynamic-$name"
        out="$D/acpi/$name.dat"
        if ! timeout 3 head -c 4194305 -- "$t" > "$out" || (( $(stat -c %s -- "$out") > 4194304 )); then
            rm -f -- "$out"
            printf 'acpi_skipped=%s\n' "$t" >> "$D/collection.txt"
        fi
    done
fi
if (( ROOT )); then
    run dmidecode > "$D/dmidecode.txt"
else
    echo "(not root)" > "$D/dmidecode.txt"
fi

}

if (( !TUNING_ONLY )); then collect_full; fi
echo "  collecting tuning settings and counters"
collect_tuning || exit 1

# ── mask identifiers ───────────────────────────────────────────────────────
mask_identifiers() {
    find "$D" \( -name '*.txt' -o -name '*.tsv' \) -exec sed -i -E \
    -e 's/(Device Serial Number)[[:space:]]+.*/\1 <masked>/I' \
    -e 's/((Serial Number|Asset Tag|UUID|serial|product_uuid)[^:]*: ).*/\1<masked>/I' \
    -e 's/^([[:space:]]*(sn|subnqn|subsysnqn|nguid|eui64)[[:space:]]*:).*/\1 <masked>/I' \
    -e 's/\b([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}\b/xx:xx:xx:xx:xx:xx/g' {} +
}
mask_identifiers || exit 1
# (WMI GUIDs are left as they are: they name firmware interfaces, not this machine)

OUT="$OUTDIR/$NAME.tar.gz"
ARCHIVE="$WORK/archive.tar.gz"
tar -C "$WORK" -czf "$ARCHIVE" "$NAME" || exit 1
if (( ROOT )) && [[ ${SUDO_UID:-} =~ ^[0-9]+$ && ${SUDO_GID:-} =~ ^[0-9]+$ ]]; then
    chown -- "$SUDO_UID:$SUDO_GID" "$ARCHIVE" || exit 1
fi
mv -T -- "$ARCHIVE" "$OUT" || exit 1
echo "done: $OUT ($(du -h -- "$OUT" | cut -f1))"
