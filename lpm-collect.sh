#!/usr/bin/env bash
# lpm-collect — hardware and kernel interface discovery for Centurion.
# Writes lpm-hardware.tar.gz (or lpm-tuning.tar.gz) without changing kernel settings or loading modules. Gentoo dependency installation is opt-in.
set -u
export LC_ALL=C
umask 077

case ${1:-} in
    --monitor|--share)
        exec python3 "$(dirname -- "$0")/centurion-monitor.py" "$@"
        ;;
esac

OUTDIR=.
GPU_ACTIVE=0
TUNING_ONLY=0
DEPS_MODE=auto
usage() {
    cat <<'EOF'
Usage: lpm-collect.sh [-o DIR] [--tuning-only] [--gpu-active] [--install-deps|--no-install-deps]
  lpm-collect.sh --monitor [--interval SECONDS]   Record hardware history until Ctrl-C
  lpm-collect.sh --share [-o DIR]                 Export shareable capabilities only
Collects kernel, firmware and D-Bus interface discovery data.
  -o DIR        Output directory (default: current directory)
  --tuning-only Collect only tuning settings, memory, I/O and network counters
  --gpu-active  Query NVIDIA directly, which can wake the GPU
  --install-deps  Gentoo only: install missing packages without another prompt (requires root)
  --no-install-deps  Do not offer dependency installation
On Gentoo, an interactive root run offers installation of missing tools with emerge --ask.
Non-interactive runs do not install unless --install-deps is supplied.
No systemd or NVIDIA driver package is installed by this script.
Run as root to include locally disassembled, filtered ACPI methods and exposed MSRs.
Requires python3; iasl (ACPICA) is optional. Never exports raw firmware.
Best-effort privacy filtering: inspect the archive before sharing.
EOF
}
while (( $# )); do
    case $1 in
        -o) [[ -n ${2:-} ]] || { usage >&2; exit 2; }; OUTDIR=$2; shift ;;
        --tuning-only) TUNING_ONLY=1 ;;
        --gpu-active) GPU_ACTIVE=1 ;;
        --install-deps) [[ $DEPS_MODE != skip ]] || { echo "Conflicting dependency options" >&2; exit 2; }; DEPS_MODE=yes ;;
        --no-install-deps) [[ $DEPS_MODE != yes ]] || { echo "Conflicting dependency options" >&2; exit 2; }; DEPS_MODE=skip ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

if (( TUNING_ONLY && GPU_ACTIVE )); then
    echo "--tuning-only excludes --gpu-active" >&2
    exit 2
fi

rd() { timeout -k 1 2 head -c 4096 -- "$1" 2>/dev/null; }
have() { command -v "$1" >/dev/null 2>&1; }
# BEGIN GENTOO DEPS
# Detect Gentoo without executing /etc/os-release as a shell script.
is_gentoo() {
    local line
    [[ -r /etc/os-release ]] || return 1
    while IFS= read -r line; do
        case "$line" in ID=gentoo|ID='"gentoo"'|ID="'gentoo'") return 0 ;; esac
    done < /etc/os-release
    return 1
}

# Map executable names to official Gentoo package atoms. No overlay,
# autounmask, driver installation, kernel changes or world update.
gentoo_missing_packages() {
    local package tool
    local -A added=()
    while (( $# )); do
        package=$1; tool=$2; shift 2
        if ! have "$tool" && [[ ! ${added[$package]+x} ]]; then
            printf '%s\n' "$package"
            added[$package]=1
        fi
    done
}

gentoo_dependency_plan() {
    local vendor=$1 tuning=$2
    local -a pairs=(
        dev-lang/python python3
        sys-apps/coreutils timeout sys-apps/coreutils head
        sys-apps/coreutils stat sys-apps/coreutils sort
        sys-apps/coreutils mktemp sys-apps/coreutils readlink
        sys-apps/coreutils tr sys-apps/coreutils mv
        sys-apps/coreutils basename sys-apps/coreutils cat
        sys-apps/coreutils ls sys-apps/coreutils du
        sys-apps/coreutils chown sys-apps/coreutils mkdir sys-apps/coreutils rm
        sys-apps/findutils find sys-apps/gawk awk
        sys-apps/grep grep sys-apps/sed sed
        app-arch/tar tar app-arch/gzip gzip app-arch/gzip zcat
        sys-apps/util-linux lsblk sys-apps/util-linux zramctl
        sys-apps/iproute2 nstat sys-apps/ethtool ethtool
    )
    if (( ! tuning )); then
        pairs+=(
            sys-apps/util-linux lscpu sys-apps/pciutils lspci
            sys-apps/usbutils lsusb sys-apps/kmod lsmod sys-apps/kmod modinfo
            sys-power/iasl iasl
        )
        case "$vendor" in
            AuthenticAMD) pairs+=(sys-apps/msr-tools rdmsr sys-power/RyzenAdj ryzenadj) ;;
            GenuineIntel) pairs+=(sys-apps/msr-tools rdmsr) ;;
        esac
    fi
    gentoo_missing_packages "${pairs[@]}"
}

collector_is_root() { (( EUID == 0 )); }
collector_is_interactive() { [[ -t 0 && -t 1 ]]; }

gentoo_dependencies() {
    local mode=$1 tuning=$2 vendor='' line
    local -a missing=() remaining=() cmd=()
    if [[ $mode == skip ]]; then return 0; fi
    if ! is_gentoo; then
        [[ $mode != yes ]] || echo "  --install-deps applies only to Gentoo; no packages installed" >&2
        return 0
    fi
    if ! have emerge; then
        echo "  Gentoo detected but emerge is unavailable; skipping package installation" >&2
        return 0
    fi
    while IFS= read -r line; do
        case "$line" in
            vendor_id*AuthenticAMD) vendor=AuthenticAMD; break ;;
            vendor_id*GenuineIntel) vendor=GenuineIntel; break ;;
        esac
    done < /proc/cpuinfo
    mapfile -t missing < <(gentoo_dependency_plan "$vendor" "$tuning")
    (( ${#missing[@]} )) || return 0
    printf '  Missing Gentoo packages:' >&2
    printf ' %s' "${missing[@]}" >&2
    printf '\n' >&2
    cmd=(emerge --ignore-default-opts --oneshot --noreplace --autounmask=n --ask)
    # Never invoke sudo or silently change the machine. On a normal root TTY
    # Portage shows its planned changes and asks for consent.
    if ! collector_is_root; then
        printf '  To install, run as root:' >&2; printf ' %q' "${cmd[@]}" "${missing[@]}" >&2; printf '\n' >&2
        [[ $mode != yes ]] || return 1
        return 0
    fi
    if [[ $mode == yes ]]; then
        cmd=(emerge --ignore-default-opts --oneshot --noreplace --autounmask=n --ask=n)
    elif ! collector_is_interactive; then
        echo "  Non-interactive session: skipping installation (use --install-deps to opt in)" >&2
        return 0
    fi
    # Run before collection starts, with no output redirected into the archive.
    # If Portage is refused, blocked or fails, optional sections remain usable.
    if ! "${cmd[@]}" "${missing[@]}"; then
        echo "  Dependency installation was declined or failed; continuing with available tools" >&2
        [[ $mode != yes ]] || return 1
        return 0
    fi
    hash -r
    mapfile -t remaining < <(gentoo_dependency_plan "$vendor" "$tuning")
    if (( ${#remaining[@]} )); then
        printf '  Tools still missing after installation (check PATH/USE flags):' >&2
        printf ' %s' "${remaining[@]}" >&2; printf '\n' >&2
        [[ $mode != yes ]] || return 1
    fi
}
# END GENTOO DEPS

[[ -d $OUTDIR ]] || { echo "Output directory does not exist: $OUTDIR" >&2; exit 2; }
gentoo_dependencies "$DEPS_MODE" "$TUNING_ONLY" || exit 1
have python3 || { echo "python3 is required for privacy filtering" >&2; exit 1; }
for required in timeout head stat sort mktemp readlink tr mv basename cat ls du mkdir rm find awk grep sed tar gzip; do
    have "$required" || { echo "$required is required for collection" >&2; exit 1; }
done
hdr() { printf '\n===== %s\n' "$*"; }
# run CMD... : prints the command, then its output; notes a missing tool instead of failing
run() {
    hdr "$*"
    if have "$1"; then
        timeout -k 1 20 "$@" 2>/dev/null || printf '(exit %s)\n' "$?"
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
        interface_status "$f" || continue
        v=$(rd "$f" | head -c 2000 | tr '\0' ' ')
        printf '%s: %s\n' "$f" "${v//$'\n'/ | }"
    done
}
# msr CPU REG... : reads MSRs with rdmsr (msr module, root)
msr() {
    local c=$1; shift
    have rdmsr || { echo "(rdmsr not installed: msr-tools)"; return; }
    [[ -r /dev/cpu/$c/msr ]] || { echo "(/dev/cpu/$c/msr unavailable; no module loaded by collector)"; return; }
    for r in "$@"; do printf 'cpu%s %s = %s\n' "$c" "$r" "$(timeout 2 rdmsr -p "$c" -0 "$r" 2>/dev/null)"; done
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
        modalias|hid|adr|path|status|notify_id|setable|instance_count|object_id|guid|\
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
        lockdown|allow_writes|version|smu_version|smu_fw_version|pm_table_version|highest_perf|lowest_perf|nominal_perf|lowest_nonlinear_perf|base_frequency|scaling_cur_freq|amd_pstate_prefcore_ranking|temp[0-9]*_input|fan[0-9]*_input|pwm[0-9]*|capacity|cycle_count|energy_full|energy_full_design|energy_now|power_now|voltage_now|current_now|manufacturer|model_name|technology|online) return 0 ;;
        *) return 1 ;;
    esac
}

interface_inventory() {
    local depth=$1 root=$2 read_values=${3:-1} mode file status value
    [[ -e $root ]] || return 0
    while IFS= read -r -d '' mode && IFS= read -r -d '' file; do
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
        tsv "$file" "$mode" "-" "-" "$status" "$value"
        (( IF_COUNT+=1 ))
    done < <(find -H "$root" -xdev -maxdepth "$depth" -type f -printf '%m\0%p\0' 2>/dev/null)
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
            stat -Lc $'%n\t%a\t-\t-' -- "$path"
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
        hdr "$service $object"
        if have busctl; then
            # Export only API names/signatures, not XML annotations, child nodes,
            # property values or service error messages.
            timeout -k 1 4 busctl "$scope" --json=short --no-pager --auto-start=no --allow-interactive-authorization=no --timeout=2 \
                call "$service" "$object" org.freedesktop.DBus.Introspectable Introspect 2>/dev/null |
                python3 -c '
import json,re,sys,xml.etree.ElementTree as ET
try:
    xml=json.load(sys.stdin)["data"]
    if isinstance(xml,list) and len(xml)==1: xml=xml[0]
    if not isinstance(xml,str) or len(xml)>1048576: raise ValueError()
    root=ET.fromstring(xml)
    for interface in root.findall("interface"):
        name=interface.get("name","")
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_.]*",name): continue
        for member in interface:
            if member.tag not in ("method","signal","property"): continue
            member_name=member.get("name","")
            if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*",member_name): continue
            fields=[member.get("type","")] if member.tag=="property" else [a.get("type","") for a in member.findall("arg")]
            if all(re.fullmatch(r"[ybnqiuxtdhsogav(){}]+",x) for x in fields):
                print(name, member.tag, member_name, " ".join(fields))
except (ValueError,KeyError,TypeError,ET.ParseError):
    print("(API schema unavailable)")
'
        fi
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
        run lsblk -d -o KNAME,TYPE,SIZE,ROTA,SCHED,FSTYPE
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
            hdr "nic$((n-1)) driver=$(link_name "$d/device/driver")"
            if have ethtool; then
                for q in -k -l -g; do
                    hdr "ethtool $q nic$((n-1))"
                    timeout -k 1 3 ethtool "$q" "$nic" 2>/dev/null | sed "s/^Features for .*/Features:/" | head -c 8192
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
if (( TUNING_ONLY )); then
    NAME=lpm-tuning
else
    NAME=lpm-hardware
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
        org.freedesktop.PowerProfiles /org/freedesktop/PowerProfiles \
        net.hadess.PowerProfiles /net/hadess/PowerProfiles \
        org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles

} > "$D/dbus-interfaces.txt"
cat > "$D/README.txt" <<'EOF'
Centurion interface discovery archive

interfaces.tsv     Kernel interfaces, mode and selected text values; owner/group omitted (-).
devices.tsv        Device paths, resolved paths, bus/class, driver, module and modalias.
device-nodes.tsv   Existing character-device and bridge endpoints, without opening them.
hid-report-descriptors.tsv  HID report descriptor size and longest feature report, in bytes (no raw bytes).
dbus-interfaces.txt  Introspection for selected system services.
driver-interfaces.txt  Module versions, aliases and parameter descriptions.
acpi-tables.tsv    Loaded ACPI table names and sizes.
acpi/              Filtered DSDT/SSDT ASL for inspection, not executable firmware.
privacy.txt        Filtering status and limitations; no raw ACPI or SMBIOS bytes.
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
# stat gives the page size (4096) for a sysfs file: the descriptor has to be read. Only two numbers leave this step.
python3 -I - > "$D/hid-report-descriptors.tsv" <<'PY_HID'
from pathlib import Path


def longest_feature_report(d):
    """Bytes of the longest feature report with its report number, 0 without one."""
    size = count = number = at = 0
    bits, stack = {}, []
    while at < len(d):
        prefix = d[at]
        if prefix == 0xFE:  # long item: its length stands in the next byte
            at += 3 + (d[at + 1] if at + 1 < len(d) else 0)
            continue
        n = (0, 1, 2, 4)[prefix & 3]
        value = int.from_bytes(d[at + 1:at + 1 + n], 'little')
        at += 1 + n
        tag = prefix & 0xFC
        if tag == 0x74:
            size = value
        elif tag == 0x94:
            count = value
        elif tag == 0x84:
            number = value
        elif tag == 0xA4:
            stack.append((size, count, number))
        elif tag == 0xB4 and stack:
            size, count, number = stack.pop()
        elif tag == 0xB0:
            bits[number] = bits.get(number, 0) + size * count
    return max((1 + (b + 7) // 8 for b in bits.values()), default=0)


def rows(base):
    yield 'device_path\tdescriptor_bytes\tlongest_feature_report_bytes'
    for path in sorted(base.glob('*')):
        if not (path / 'report_descriptor').exists():
            continue
        try:
            with open(path / 'report_descriptor', 'rb') as f:
                d = f.read(4096)  # HID_MAX_DESCRIPTOR_SIZE
            yield f'{path}\t{len(d)}\t{longest_feature_report(d)}'
        except OSError:
            yield f'{path}\tunavailable\tunavailable'


if __name__ == '__main__':
    print('\n'.join(rows(Path('/sys/bus/hid/devices'))))
PY_HID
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
                timeout 2 modinfo -F "$field" "$module" 2>/dev/null || break
            done
        done
    else
        echo "(modinfo not installed)"
    fi
} > "$D/driver-interfaces.txt"

# ── kernel ──────────────────────────────────────────────────────────────────
{
    hdr uname; uname -srm
    hdr os-release; rd /etc/os-release | grep -E '^(ID|ID_LIKE|VERSION_ID|NAME)='
    hdr /proc/sys/kernel/tainted; rd /proc/sys/kernel/tainted
    hdr scheduler
    rd /sys/kernel/debug/sched/features 2>/dev/null
    ls /sys/kernel/sched_ext 2>/dev/null && tree /sys/kernel/sched_ext 1
    for k in /proc/sys/kernel/sched_*; do
        [[ -f $k ]] || continue
        value=$(rd "$k"); [[ $value =~ ^[0-9[:space:]-]+$ ]] && echo "$k: $value"
    done
    # debugfs tunables (needs root): base_slice_ns, llc_balancing/* (cache-aware scheduling), ...
    tree /sys/kernel/debug/sched 2
    # resctrl: L3 cache / memory-bandwidth allocation and monitoring (cat_l3, mba, cqm_mbm_* CPU flags).
    # Not mounted by default: when it is not, only the mount state is shown.
    hdr "resctrl mount"; [[ -d /sys/fs/resctrl/info ]] && echo mounted || echo not-mounted
    [[ -d /sys/fs/resctrl/info ]] && tree /sys/fs/resctrl/info 3
    hdr "kernel config (selected)"
    { zcat /proc/config.gz 2>/dev/null || cat "/boot/config-$(uname -r)" 2>/dev/null; } |
        grep -E '^(# )?CONFIG_([A-Z0-9_]*)(AMD|INTEL|X86_|PSTATE|CPU_FREQ|CPU_IDLE|HZ|PREEMPT|SCHED|LENOVO|IDEAPAD|ACPI|WMI|THINKPAD|HWMON|RAPL|POWERCAP|NTSYNC|DRM|TYPEC|THERMAL|NVME|HID|I2C|BACKLIGHT|SECURITY_LOCKDOWN|PCIE_BWCTRL|MITIGATION|RESCTRL|F2FS|ZRAM|ZSWAP|BLK_WBT|IOSCHED|TCP_CONG|NET_SCH|PSI|LRU_GEN|TRANSPARENT_HUGEPAGE)' | grep -E '^(# CONFIG_[A-Z0-9_]+ is not set|CONFIG_[A-Z0-9_]+=(y|m|n|[0-9]+|0x[0-9a-fA-F]+))$'
    run lsmod
} > "$D/kernel.txt"

# ── CPU (common + vendor-specific) ─────────────────────────────────────────
{
    run lscpu
    run lscpu -e
    hdr "/proc/cpuinfo (cpu0)"; awk '/^$/{exit} /^(vendor_id|cpu family|model[[:space:]]*:|model name|stepping|microcode|cpu MHz|cache size|flags|bugs|bogomips|address sizes|cpu cores|siblings)[[:space:]]*:*/ {print}' /proc/cpuinfo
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
            [[ -d $p ]] && { hdr "$p"; ls "$p"; for dev in "$p"/*:*/ "$p"/AMDI*/; do [[ -d $dev ]] && tree "$dev" 1; done; }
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
        for f in "$h"/*; do [[ -f $f && -r $f ]] && interface_status "$f" && printf '%s: %s\n' "${f##*/}" "$(rd "$f" | tr '\n' ' ')"; done
    done
    tree /sys/class/thermal 2
} > "$D/hwmon.txt"

{
    run lspci -nnk
    run lsusb
    run lsusb -t
    hdr hidraw
    for h in /sys/class/hidraw/hidraw*; do echo "${h##*/}: $(grep -E '^HID_ID=' "$h/device/uevent" 2>/dev/null | tr '\n' ' ')"; done
} > "$D/lspci.txt"

{
    for p in /sys/class/power_supply/*; do tree "$p" 1; done
} > "$D/charge.txt"

{
    for field in sys_vendor product_name product_version product_family product_sku board_vendor board_name board_version bios_vendor bios_version bios_date bios_release ec_firmware_release chassis_vendor chassis_type; do
        value=$(rd "/sys/class/dmi/id/$field") || continue
        printf '%s: %s\n' "$field" "$value"
    done
} > "$D/dmi.txt"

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
    if (( GPU_ACTIVE )); then
        run nvidia-smi --query-gpu=name,pci.bus_id,driver_version,vbios_version,memory.total,power.limit,power.default_limit,power.min_limit,power.max_limit,clocks.max.graphics,clocks.max.memory --format=csv,noheader
    fi
} > "$D/gpu.txt"

{
    run lsblk -d -o KNAME,MODEL,SIZE,TRAN,ROTA,SCHED,FSTYPE
    for n in /sys/class/nvme/nvme*; do tree "$n" 1; done
    # Omit nvme list because its table exposes raw drive serials.

} > "$D/storage.txt"

# Raw firmware and dmidecode are never written into the archive.

}

if (( !TUNING_ONLY )); then collect_full; fi
echo "  collecting tuning settings and counters"
collect_tuning || exit 1

python3 - "$D" "$WORK" "$ROOT" <<'PY_PRIVACY' || exit 1
import os
import re
import shutil
import socket
import struct
import uuid
import subprocess
import sys
import time
from pathlib import Path

# Never silently fall back to the original AML. The disassembly is an analysis
# artifact, not a replacement firmware image.
MAX_TABLE = 4 * 1024 * 1024
MAX_TABLES = 128
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|[A-Za-z_][A-Za-z_0-9]*|0[xX][0-9a-fA-F]+|[0-9]+|\s+|.', re.S)
GUID = r'[0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}'
MAC = r'(?i)(?<![0-9a-f])(?:[0-9a-f]{2}[:-]){5}[0-9a-f]{2}(?![0-9a-f])'
PRODUCT_KEY = r'(?i)\b(?:[A-Z0-9]{5}-){4}[A-Z0-9]{5}\b'
HARDWARE_ID = re.compile(r'(?:[A-Z]{3}[0-9A-F]{4}|ACPI[0-9A-F]{4}|[A-Z]{4}[0-9A-F]{4})\Z')


def read_small(path, limit=4096):
    try:
        with path.open('rb') as f:
            return f.read(limit).decode('utf-8', errors='strict').strip()
    except (OSError, UnicodeError):
        return ''


def local_identifiers():
    # Read identifiers only into memory to reject occurrences elsewhere. Never
    # write them to the archive, a manifest or a diagnostic message.
    paths = [Path('/etc/machine-id'), Path('/var/lib/dbus/machine-id')]
    dmi = Path('/sys/class/dmi/id')
    paths += [dmi / field for field in ('product_serial', 'product_uuid', 'board_serial',
              'chassis_serial', 'board_asset_tag', 'chassis_asset_tag')]
    for pattern in ('/sys/class/net/*/address', '/sys/class/net/*/perm_address',
                    '/sys/class/nvme/*/serial', '/sys/class/power_supply/*/serial_number',
                    '/sys/block/*/device/serial', '/sys/block/*/device/wwid'):
        paths.extend(Path('/').glob(pattern.lstrip('/')))
    values = {read_small(p) for p in paths}
    values.add(socket.gethostname())
    values.update(os.getenv(k, '') for k in ('USER', 'LOGNAME', 'SUDO_USER', 'HOSTNAME'))
    # Generic firmware placeholders are not actual identities.
    return sorted({v for v in values if len(v) >= 3 and len(v) <= 512 and
                   not v.lower().startswith(('to be filled', 'default string', 'not specified')) and
                   v.lower() not in ('root', 'localhost', 'unknown', 'none', 'not applicable')},
                  key=len, reverse=True)


def scrub(text, identifiers, preserve_wmi=False):
    text = re.sub(r'(?i)\b[A-Z0-9._%+-]+@[A-Z0-9.-]+\.[A-Z]{2,}\b', '[redacted]', text)
    for value in identifiers:
        text = re.sub(r'(?<![A-Za-z0-9])' + re.escape(value) + r'(?![A-Za-z0-9])',
                      '[redacted]', text, flags=re.I)
        # Covered common encodings as well as the literal value.
        compact = re.sub(r'[:-]', '', value)
        if len(compact) >= 12 and re.fullmatch(r'[0-9a-fA-F]+', compact):
            text = re.sub(re.escape(compact), '[redacted]', text, flags=re.I)
    text = re.sub(MAC, '[redacted]', text)
    text = re.sub(PRODUCT_KEY, '[redacted]', text)
    text = re.sub(r"(?i)\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b", "[redacted]", text)
    if not preserve_wmi:
        text = re.sub(GUID, '[redacted]', text)
    text = re.sub(r'(?i)(?:/home/|/Users/|/run/user/|/media/|/mnt/)[^\s,;"\t]+', '[redacted-path]', text)
    text = re.sub(r'(?i)\b[A-Z0-9._%+-]+@[A-Z0-9.-]+\.[A-Z]{2,}\b', '[redacted]', text)
    text = re.sub(r'(?i)\b(?:serial(?:[ _-]?(?:number|no))?|asset[ _-]?tag|product_uuid|machine[ _-]?id|wwid|subsysnqn|subnqn|nguid|eui64|password|passwd|secret|token|hostname)\s*[:=]\s*[^\n\t]*', '[redacted-field]', text)
    return text


def filtered_asl(source, identifiers):
    tokens = [t for t in TOKEN.findall(source) if not t.isspace() and
              not t.startswith(('/*', '//'))]
    # Reconstruct normalized ASL with whitespace only between tokens that
    # originally need it. Keep the original formatting for readable method bodies.
    raw = TOKEN.findall(source)
    sig = [i for i,t in enumerate(raw) if not t.isspace() and not t.startswith(('/*','//'))]
    def match(pos, op, close):
        depth = 0
        for j in range(pos, len(sig)):
            token = raw[sig[j]]
            if token == op:
                depth += 1
            elif token == close:
                depth -= 1
                if depth == 0:
                    return j
        raise ValueError('unbalanced ASL')
    # Reject unexpected non-source / failed disassembly.
    if not tokens or tokens[0] != 'DefinitionBlock':
        raise ValueError('not a definition block')
    prev = lambda j: raw[sig[j]] if j >= 0 else ''
    i = 0
    while i < len(sig):
        idx = sig[i]
        token = raw[idx]
        if token in ('Buffer', 'ResourceTemplate') and i+1 < len(sig) and prev(i+1) == '(':
            end = match(i+1, '(', ')')
            if end+1 < len(sig) and prev(end+1) == '{':
                stop = match(end+1, '{', '}')
                body = [prev(j) for j in range(end+2, stop)]
                # _WDG has a documented 20-byte record layout. Preserve only
                # valid static literal entries; arbitrary buffers are removed.
                wdg = (token == 'Buffer' and i >= 4 and
                       [prev(j) for j in range(i-4, i)] == ['Name','(','_WDG',','])
                vals = []
                if wdg and all(b == ',' or re.fullmatch(r'0[xX][0-9a-fA-F]{1,2}|[0-9]{1,3}', b) for b in body):
                    vals = [int(b, 16 if b.lower().startswith('0x') else 10) for b in body if b != ',']
                private_guids = set()
                for identity in identifiers:
                    try:
                        u = uuid.UUID(identity)
                        private_guids.update((u.bytes,u.bytes_le))
                    except ValueError:
                        pass
                if not (vals and len(vals)%20 == 0 and all(0 <= v <= 255 for v in vals)
                        and all(vals[j+19] & ~0x0f == 0 and vals[j+18] > 0
                                and (vals[j+17] == 0 if vals[j+19] & 8 else
                                     re.fullmatch(rb'[A-Z0-9]{2}', bytes(vals[j+16:j+18])))
                                and bytes(vals[j:j+16]) not in private_guids
                                for j in range(0,len(vals),20))):
                    for j in range(sig[end+1]+1, sig[stop]):
                        raw[j] = ''
                    raw[sig[end+1]] = '{ /* payload removed */ '
                i = stop+1
                continue
        if token.startswith('"'):
            content = token[1:-1]
            # Preserve standard ACPI IDs and interface UUIDs used by _DSM.
            if not ((prev(i-2) == 'ToUUID' and prev(i-1) == '(' and re.fullmatch(GUID,content))
                    or (prev(i-2) == 'EisaId' and prev(i-1) == '(' and HARDWARE_ID.fullmatch(content))
                    or (i >= 4 and [prev(j) for j in range(i-4,i)] in
                        (['Name','(','_HID',','],['Name','(','_CID',',']) and HARDWARE_ID.fullmatch(content))):
                raw[idx] = '"[redacted]"'
        i += 1
    # Strip all original comments, including iASL header/dump and source paths.
    result = ''.join(t if not t.startswith(('/*','//')) else '\n' for t in raw)
    return '// Filtered ASL for analysis only; not safe to compile or load.\n' + scrub(result, identifiers, preserve_wmi=True)


def acpi_export(destination, scratch, root, identifiers, bases=None):
    if not root:
        return 'unavailable (not root)'
    iasl = shutil.which('iasl')
    if not iasl:
        return 'unavailable (install ACPICA iasl)'
    private = scratch / 'private-aml'
    private.mkdir(mode=0o700)
    files = []
    count = 0
    try:
        for base in (bases if bases is not None else
                     (Path('/sys/firmware/acpi/tables'), Path('/sys/firmware/acpi/tables/dynamic'))):
            for path in sorted(base.glob('*')):
                if not re.fullmatch(r'(?:DSDT|SSDT)[0-9]*', path.name):
                    continue
                if len(files) == MAX_TABLES:
                    break
                try:
                    with path.open('rb') as f:
                        data = f.read(MAX_TABLE+1)
                    if (not 36 <= len(data) <= MAX_TABLE or data[:4] not in (b'DSDT',b'SSDT')
                            or not path.name.startswith(data[:4].decode('ascii'))
                            or struct.unpack_from('<I',data,4)[0] != len(data) or sum(data)%256):
                        continue
                    name = f'{data[:4].decode().lower()}-{len(files):03d}.aml'
                    (private/name).write_bytes(data)
                    files.append(name)
                except OSError:
                    continue
        if not files:
            return 'unavailable (no valid DSDT/SSDT)'
        def run(*args, timeout):
            try:
                return subprocess.run([iasl, *args], cwd=private, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, timeout=timeout).returncode == 0
            except (OSError, subprocess.TimeoutExpired):
                return False
        how = ''
        if not run('-da', '-db', '-dl', *files, timeout=90):
            # Together the tables share one namespace. Two that define the same name (tables for different
            # CPUs do) make iasl give up on all of them, so each one gets its own.
            how = ' one by one (together they do not disassemble)'
            for name in files:
                (private / name).with_suffix('.dsl').unlink(missing_ok=True)
            deadline = time.monotonic() + 90
            done = [time.monotonic() < deadline and run('-db', '-dl', name, timeout=30) for name in files]
            if not any(done):
                return 'disassembly failed; no AML exported'
        for name in files:
            dsl = private / Path(name).with_suffix('.dsl')
            try:
                if dsl.stat().st_size > MAX_TABLE*12:
                    continue
                filtered = filtered_asl(dsl.read_text(encoding='ascii'), identifiers)
                (destination/dsl.name).write_text(filtered, encoding='utf-8')
                count += 1
            except (OSError, UnicodeError, ValueError, RecursionError):
                continue
        return f'{count}/{len(files)} validated tables exported as filtered ASL{how}'
    finally:
        shutil.rmtree(private)


def main():
    destination, scratch = map(Path, sys.argv[1:3])
    root = sys.argv[3] == '1'
    ids = local_identifiers()
    if (destination/'acpi').is_dir():
        status = acpi_export(destination/'acpi', scratch, root, ids)
    else:
        status = 'not requested'
    nic_names = {str(path): f'/sys/class/net/nic{idx}' for idx,path in
                 enumerate(sorted(Path('/sys/class/net').glob('*')))}
    for path in destination.rglob('*'):
        if path.is_symlink():
            raise ValueError('unexpected symlink')
        if path.is_dir():
            continue
        if path.suffix == '.dsl' and path.parent == destination/'acpi':
            continue
        if path.suffix not in ('.txt','.tsv') or path.parent != destination:
            raise ValueError('unexpected archive file')
        text = path.read_text(encoding='utf-8', errors='replace')
        text = re.sub(r'[\x00-\x08\x0b-\x1f\x7f]', '', text)
        # Keep interface GUIDs only in records specifically concerning WMI.
        lines = []
        for line in text.splitlines():
            for real, alias in nic_names.items():
                line = re.sub(re.escape(real) + r'(?=/|[\t\s:]|$)', alias, line)
            wmi = '/sys/bus/wmi/' in line or bool(re.search(r'(?i)\bwmi:' + GUID, line))
            lines.append(scrub(line, ids, wmi))
        path.write_text('\n'.join(lines)+'\n', encoding='utf-8')
    (destination/'privacy.txt').write_text(
        'Policy: balanced, best-effort data minimization.\n'
        f'ACPI: {status}\n'
        'No raw AML/SMBIOS, Windows license tables, arbitrary buffer payloads or unfiltered disassembler output.\n'
        'Method logic, numeric constants, hardware model and interface GUIDs remain useful for diagnosis.\n'
        'Unknown OEM identifiers or encoded data may remain; hardware combinations can fingerprint a device.\n'
        'Review the archive before sharing. Filtered ASL is not suitable for compiling or loading.\n',
        encoding='utf-8')


if __name__ == '__main__':
    main()
PY_PRIVACY

OUT="$OUTDIR/$NAME.tar.gz"
ARCHIVE="$WORK/archive.tar.gz"
set -o pipefail
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$WORK" -cf - "$NAME" | gzip -n > "$ARCHIVE" || exit 1
if (( ROOT )) && [[ ${SUDO_UID:-} =~ ^[0-9]+$ && ${SUDO_GID:-} =~ ^[0-9]+$ ]]; then
    chown -- "$SUDO_UID:$SUDO_GID" "$ARCHIVE" || exit 1
fi
mv -T -- "$ARCHIVE" "$OUT" || exit 1
echo "done: $OUT ($(du -h -- "$OUT" | cut -f1))"
