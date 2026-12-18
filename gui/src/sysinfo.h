#pragma once
// Static hardware inventory and live sensor readouts for the Home tab —
// port of the helper functions in home_tab.py. Everything is sysfs /
// procfs; the only external process is nvidia-smi, which callers run
// asynchronously (see HomeTab) so the GUI thread never blocks on it.
#include "telemetrycache.h"
#include "sensorincarnation.h"
#include <QByteArray>
#include <QList>
#include <QPair>
#include <QMap>
#include <QString>
#include <cmath>
#include <optional>
#include <memory>

namespace sysinfo {

using Row = QPair<QString, QString>;
using Opt = std::optional<QString>;

std::optional<QString> dmi(const QString &field);         // raw
std::optional<QString> dmiClean(const QString &field);    // placeholder strings filtered
Opt cpuModel();

/// Supported Lenovo DMI identity. Same rule as the helpers (machine.rs).
/// `reason` is set when it returns false.
bool supportedMachine(QString *reason = nullptr);

/// Models listed in the shared table or recognized by their gaming platform code.
bool knownModel();

/// Plain-text DMI / CPU / kernel summary for a support report (no serial numbers).
QString reportInfo();
/// reportInfo() plus the helper's machine policy: the read-only inventory of an unsupported machine.
QString machineInventory();

/// IdeaPad-style keyboards: the EC's Fn-lock bit is "F1–F12 primary", the
/// opposite of what the Fn-lock switch means on Legion / LOQ (same rule as
/// machine.rs fn_lock_inverted).
bool fnLockInverted();

enum class CpuVendor { Amd, Intel, Other };
/// vendor_id from /proc/cpuinfo (read once; CENTURION_CPU_VENDOR=amd|intel overrides, dev only).
CpuVendor cpuVendor();
inline bool isIntel() { return cpuVendor() == CpuVendor::Intel; }
inline bool isAmd() { return cpuVendor() == CpuVendor::Amd; }
Opt ramTotal();
Opt kernel();
Opt biosInfo();
Opt systemInfo();

// Display reads: short-lived shared cache, missing/in-flight returns nullopt.
// Numeric cpuTempC() and batteryState() remain direct safety/transaction reads.
enum class MetricUnit { Celsius, Rpm, Watts, Percent };
struct NumericMetric { QString key, source, device; MetricUnit unit; double value; };
struct BatteryState;
struct PresentationReading {
    Opt text;
    QMap<QString, double> values; // unit-bearing D-Bus compatibility keys
    telemetry::Quality quality = telemetry::Quality::Unavailable;
    telemetry::Tick captured{}, ttl{};
    QList<NumericMetric> metrics{};
    QString bootId{};
    std::uint64_t generation = 0; // acquisition provenance; empty device means unverified
    struct Source {
        QByteArray path;
        sensorincarnation::Identity identity;
        bool directory;
    };
    QList<Source> sources{};
    std::optional<qint64> suspendNs{};
    // Rich battery details for display only, outside the D-Bus key map.
    std::shared_ptr<const BatteryState> batteryDetails{};
    // Package only (no core subdomains), for compact power displays.
    std::optional<double> packageWatts{};
    bool fresh() const;
    // Never substitute a zero or parse a formatted label for a missing sample.
    std::optional<double> freshCpuTempC() const {
        if (!fresh()) return {};
        const auto it = values.constFind(QStringLiteral("cpu_temp_c"));
        if (it == values.cend() || !std::isfinite(it.value())) return {};
        return it.value();
    }
};
telemetry::Tick presentationClock();
qint64 suspendOffsetNs();  // CLOCK_BOOTTIME - CLOCK_MONOTONIC, or -1 when unavailable
bool sameAwakePeriod(qint64 before, qint64 after);
enum class PresentationMetric { CpuTemp, Fans, Storage, Power, Igpu, Battery, PackagePower };
PresentationReading presentationReading(PresentationMetric metric);
struct PresentationSnapshot {
    QList<QPair<QString, PresentationReading>> readings;
    QMap<QString, QString> text() const;
    QMap<QString, double> values() const;
};
/// Shared six display slots. Call from a worker, not the GUI event loop.
PresentationSnapshot presentationSnapshot();
Opt cpuTemp();
std::optional<double> cpuTempC();  // same sensor as cpuTemp(), as a number
Opt fans();
Opt storage();
Opt power();
Opt igpu();
Opt battery();
/// The same readings as numbers (D-Bus SensorValues): cpu_temp_c, fanN_rpm, nvmeN_temp_c, power_<hwmon>_w,
/// igpu_temp_c, battery_percent, battery_power_w, battery_health_percent — each only when present.
QMap<QString, double> sensorValues();

/// Every hwmon temperature input. `id` survives reboots (device path, driver, input number). A GPU that is
/// runtime-suspended is not woken: its sensors are listed without a value. Call from a worker thread.
struct TemperatureSensor { QString id, hardware, name; std::optional<double> celsius; };
QList<TemperatureSensor> temperatureSensors();

/// One battery's numbers in watts / watt-hours (charge_* × voltage where the driver reports µAh).
struct BatteryState {
    bool present = false;
    QString status;                 // Charging / Discharging / Full / Not charging
    int capacity = -1;              // %
    double powerW = -1;             // instantaneous draw / charge rate, -1 = unknown
    double energyWh = -1, fullWh = -1, designWh = -1;
    int cycles = -1;
    std::optional<sensorincarnation::Identity> source{}; // direct reads, for interval accounting
    bool energyUsesLiveVoltage = false; // Voltage sag alone can change the estimate.
    /// Minutes until empty (discharging) or full (charging) at the current rate; -1 = unknown.
    int minutesLeft() const;
};
BatteryState batteryState();
bool batteryPresent();  // a system battery exists (no sysfs value read)
QString formatMinutes(int m);
Opt cpuPackagePower();  // shared display sample from successive RAPL counters
Opt memoryTemps();      // "DIMM 1 44°C  ·  DIMM 2 41°C" (spd5118 / jc42 hwmon)
Opt usbcInputs();       // UCSI power-delivery sources that are online
Opt gpuMode();          // "Hybrid" / "dGPU only (MUX)"

// Kernel and CPU facts for the Home inventory (unprivileged sysfs/procfs reads; technical tokens only, so
// nothing here needs translating).
Opt schedulerSummary();  // "EEVDF + BORE · PREEMPT_DYNAMIC · sched_ext"
Opt cpuLayout();         // "16C/32T · SMT on · L3 96 MiB + 32 MiB"
Opt cpuPowerSummary();   // "amd-pstate-epp · powersave · EPP balance_performance · boost on"
Opt ccdPowerSummary();   // Live policy values by AMD L3 domain.
Opt memoryPolicy();      // "THP madvise · swappiness 150 · zram 2"

// nvidia-smi output parsers (the process itself is run by the caller)
Opt parseGpuName(const QByteArray &out);
Opt parseGpuLive(const QByteArray &out);

} // namespace sysinfo
