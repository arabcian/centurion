#pragma once
// Diagnostics › Live measurements, without the drawing: what the kernel files and tools say, the numbers that follow
// from two samples, and one sentence of judgement for each measurement. Qt6::Core only.
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QLocale>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <optional>

namespace measurements {

using Counts = QMap<QString, quint64>;

// Practical limits of Centurion, not standards. Every judgement below uses these and nothing else.
namespace limits {
inline constexpr double IO_PRESSURE_WATCH = 10, IO_PRESSURE_BAD = 30;          // % of the time programs waited for a drive
inline constexpr double READ_WAIT_MS = 20, WRITE_WAIT_MS = 50, SPINNING = 2;   // a spinning drive may take twice as long
inline constexpr double FREE_SEGMENTS = 5;                                     // % of an F2FS volume in whole free blocks
inline constexpr double CORE_FULL = 90, CORES_IDLE = 50;                       // one core busy while the average is low
inline constexpr double IRQ_SHARE = 60, IRQ_RATE = 5000;                       // % on one core, and only from this many a second
inline constexpr double WAIT_WATCH_US = 1000, WAIT_BAD_US = 5000, CPU_PRESSURE_WATCH = 10, CPU_PRESSURE_BAD = 30;
inline constexpr double WAIT_GOOD_US = 100, WAIT_FELT_US = 2000;
inline constexpr int USB_EVENTS = 3, USB_HOURS = 24;                           // at one port
inline constexpr int SIGNAL_WATCH = -70, SIGNAL_BAD = -80, SIGNAL_FULL = -50, SIGNAL_NONE = -90;
inline constexpr double RETRIES = 20, LOSS_BAD = 5;                            // %
inline constexpr double XRUNS_BAD = 5;                                         // a minute
inline constexpr double HISTORY_BREAK = 2.5;                                   // longer than this many intervals: the line breaks
}  // namespace limits

enum class Level { Unknown, Good, Watch, Problem };
struct Verdict {
    Level level = Level::Unknown;
    QString strong, text;
};
/// A line of a list with a bar.
struct Row { QString name; double value = 0; QString text, tip = {}; };

/// At most `most` lines; the smaller ones are added up in a last one, "4 others". `say` writes a value.
template <class Say> QList<Row> shorten(QList<Row> rows, int most, Say say);
QString others(int count);
/// How numbers in the sentences are written: the language of the app.
void setNumbers(const QLocale &locale);

QSet<int> cpuList(const QString &list);
/// The increase of a counter; none where a sample lacks it or it went back.
std::optional<quint64> increase(const Counts &now, const Counts &before, const QString &key);
/// "some avg10" of a /proc/pressure file, in percent.
std::optional<double> pressure(const QString &text);
QString bytes(double value);

// ── Processor layout ────────────────────────────────────────────────────────

struct Topology {
    QMap<int, QString> threads;  ///< CPU → the CPUs of its core, "0,16"
    QMap<int, QString> cache;    ///< CPU → the CPUs that share its L3 cache
    bool amd = false;
};
struct Core { int number; QString group; QList<int> cpus; };
QList<Core> cores(const Topology &layout);

// ── Storage ─────────────────────────────────────────────────────────────────

struct Drive {
    QString name, model = {};
    bool apart = false, spinning = false;  ///< zram, loop, dm…: not a drive of its own
    quint64 reads = 0, readSectors = 0, readMs = 0, writes = 0, writeSectors = 0, writeMs = 0, waiting = 0, busyMs = 0, queueMs = 0;
};
struct Volume {
    QString device, mount = {};
    quint64 size = 0;
    std::optional<quint64> free, partly;  ///< segments of 2 MiB
    std::optional<quint64> writtenKb;
    double percent(double segments) const;
    double segments() const { return double(size) / (2 << 20); }
};
struct StorageReading {
    QList<Drive> drives;
    QList<Volume> volumes;
    std::optional<double> held;
};
QList<Drive> parseDiskstats(const QString &text);
/// Device number ("259:3") → where it is mounted; the shortest path where there are several.
QMap<QString, QString> parseMounts(const QString &mountinfo);

struct DriveRate {
    Drive drive;
    double read = 0, write = 0;  ///< MB/s
    std::optional<double> readWait, writeWait;  ///< ms per request
    double queue = 0, busy = 0;
};
struct Storage {
    bool compared = false;
    double seconds = 0, read = 0, write = 0;
    std::optional<double> wait, held;
    quint64 waiting = 0;
    QList<DriveRate> drives, apart;
    int busiest = -1;
    QList<Row> writers;  ///< bytes per second
    QList<Volume> volumes;
};
Storage storage(const StorageReading &now, const StorageReading &before, const Counts &counts, const Counts &earlier, double seconds);
Verdict judge(const Storage &s);

// ── Scheduler and interrupts ────────────────────────────────────────────────

struct IrqPlacement {
    QSet<int> local, effective, allowed;
    bool shared = false;
};
/// The CPUs a busy device interrupt fits best; empty where nothing better than today is known.
QList<int> suggestion(const IrqPlacement &placement, const QString &group, quint64 total, const QMap<int, double> &load, const QMap<int, QString> &threads);
/// Load of every CPU, 0 to 1.
QMap<int, double> loads(const Counts &now, const Counts &before);

struct Placement { QString name, raw, group; double share = 0; QList<int> better; };
struct CoreValue { Core core; std::optional<double> value; };
struct Scheduling {
    bool compared = false, balanced = false;
    double load = 0, perSecond = 0;
    QList<CoreValue> cores;  ///< % of the busier thread
    int busiest = -1;
    QList<Row> interrupts;   ///< per second
    double oneCore = 0;      ///< % of all interrupts on the CPU that takes the most
    int oneCpu = -1;
    QList<Placement> placements;
};
struct SchedulerReading {
    QMap<QString, IrqPlacement> placement;  ///< by "IRQ 45 …"
    QMap<QString, QString> devices;         ///< "IRQ 45 …" → what the device is called
    Topology layout;
    bool balance = false;
};
Scheduling scheduling(const SchedulerReading &now, const Counts &counts, const Counts &earlier, double seconds);
Verdict judge(const Scheduling &s);
QString interruptName(const QString &key, const QString &device);
QString groupName(const Topology &layout, const QString &cache);
/// "EEVDF", "BMQ", "scx_lavd"; empty where the kernel does not tell.
QString schedulerName(const QString &extState, const QString &extName, const QString &config, bool eevdf);

// ── Latency ─────────────────────────────────────────────────────────────────

struct Latency {
    bool compared = false, counted = true;  ///< counted: the kernel keeps scheduler statistics
    double seconds = 0;
    std::optional<double> mean, held;  ///< µs; %
    QList<CoreValue> cores;            ///< µs, the worse thread
    int slowest = -1;
    std::optional<double> ticks;
    quint64 wakes = 0;
    QList<Row> programs, wakers, softirqs;  ///< ms in the interval; times; per second
};
Latency latency(const Counts &counts, const Counts &earlier, const Topology &layout, std::optional<double> held, bool counted, double seconds);
Verdict judge(const Latency &l);
QString wakerName(const QString &source);

// ── Kernel changes ──────────────────────────────────────────────────────────

struct Feature { QString name, raw; };
struct Changes {
    bool saved = false;
    QString running, baseline;
    QDateTime at;
    QList<Feature> missing, added;
    int same = 0;
};
QString featureName(const QString &raw);
Changes changes(const QString &running, const QJsonObject &now, const QJsonObject &baseline, const QDateTime &at);
Verdict judge(const Changes &c);

// ── USB ─────────────────────────────────────────────────────────────────────

enum class UsbKind { Disconnect, Reset, Error, Power, New };
struct UsbEvent {
    QString time, boot, text, port;
    UsbKind kind = UsbKind::New;
    bool descriptor = false;  ///< the device did not answer at all
};
struct UsbDevice { QString port, name, ids, state, control; int events = 0; bool hub = false; };
struct UsbReading { QList<UsbDevice> devices; QList<UsbEvent> events; };
struct Usb {
    QList<UsbDevice> devices, hubs;
    QList<UsbEvent> events;
    int problems = 0, disconnects = 0, resets = 0, errors = 0;
    QString worstPort;  ///< with the most problems in the last day
    int worst = 0;
    bool descriptor = false;
};
std::optional<UsbEvent> usbEvent(const QString &time, const QString &boot, const QString &text);
Usb usb(const UsbReading &reading, const QDateTime &now);
Verdict judge(const Usb &u);
QString usbKind(UsbKind kind);

// ── Wi-Fi ───────────────────────────────────────────────────────────────────

struct Link {
    QString interface, network;
    bool connected = false, detailed = false;  ///< detailed: read with iw
    std::optional<int> signal;                 ///< dBm
    std::optional<double> receive, send;       ///< Mbit/s
    int frequency = 0, width = 0;              ///< MHz
    std::optional<quint64> packets, retries, failed;
    std::optional<double> retried;             ///< % of what was sent since the sample before
    std::optional<quint64> lost;               ///< failed since the sample before
};
QList<Link> parseWireless(const QString &procText);
/// `iw dev X link` and `iw dev X station dump`, either may come first.
void readLink(Link &link, const QString &iwLink);
void readStation(Link &link, const QString &dump);
void compare(Link &now, const Link &before);
double signalShare(int dbm);
QString band(int frequency);
int channel(int frequency);

struct Probe {
    QString interface, address;
    int sent = 0;
    QList<std::optional<double>> replies;  ///< ms, one per packet
    std::optional<double> least, mean, most;
    double loss() const;
};
std::optional<Probe> parsePing(const QString &interface, const QString &address, const QString &text);
struct Wifi { QList<Link> links; std::optional<Probe> probe; QString missing; };
Verdict judge(const Wifi &w);

// ── PipeWire ────────────────────────────────────────────────────────────────

struct Node {
    QChar state;
    int id = 0, quantum = 0, rate = 0;
    std::optional<double> busy;  ///< % of the time one period has
    quint64 errors = 0;
    QString format, name;
    bool follows = false;
    std::optional<quint64> fresh;  ///< dropouts since the sample before
    bool runs() const { return state == QLatin1Char('R') || state == QLatin1Char('T') || state == QLatin1Char('t'); }
    std::optional<double> period() const { return quantum > 0 && rate > 0 ? std::optional(1000.0 * quantum / rate) : std::nullopt; }
};
/// The last pass of `pw-top -b`: the first one has no numbers yet.
QList<Node> parseTop(const QString &text);
struct Audio {
    QList<Node> running, resting;
    bool compared = false;
    double seconds = 0;
    quint64 fresh = 0, total = 0;
    std::optional<double> period, load;
    int busiest = -1;
};
Audio audio(QList<Node> now, const QList<Node> &before, double seconds);
Verdict judge(const Audio &a);

// ── Results of the separate actions ─────────────────────────────────────────

struct SsdWrites { QString drive; double host = 0, nand = 0; double ratio() const { return host > 0 ? nand / host : 0; } };
QString sentence(const SsdWrites &w);
/// A list of a trace capture, added up by name. `key`: "writes", "dirty", "waits", "work".
QList<Row> traced(const QJsonObject &reply, const QString &key);
struct Lane { QString device; QList<QPair<double, bool>> steps; int requests = 0; };  ///< seconds, awake
QList<Lane> lanes(const QJsonObject &reply);

template <class Say> QList<Row> shorten(QList<Row> rows, int most, Say say) {
    if (rows.size() <= most || most < 2) return rows;
    double rest = 0;
    const int count = int(rows.size()) - most + 1;
    for (qsizetype i = most - 1; i < rows.size(); ++i) rest += rows.at(i).value;
    rows.resize(most - 1);
    rows << Row{others(count), rest, say(rest)};
    return rows;
}

}  // namespace measurements
