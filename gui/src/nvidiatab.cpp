#include "operationevents.h"
#include "tablefit.h"
#include "smartwatch.h"
#include "onscreen.h"
#include "platformprofile.h"
#include "presetstorage.h"
#include "consolelog.h"
#include "unlock.h"
#include "navigationtargets.h"
#include "nvidiatab.h"
#include "refreshrate.h"
#include "vfcoveragehistory.h"
#include "vflive.h"
#include "vfshape.h"
#include "undervoltdialog.h"
#include "uvevidence.h"
#include "profilediff.h"
#include "trialbar.h"
#include "privileged.h"
#include "userhelper.h"
#include "pageparts.h"
#include "wraprow.h"
#include "theme.h"
#include "experimentalui.h"
#include "vfcurvewidget.h"
#include <QPointer>
#include <QElapsedTimer>
#include <QThread>
#include <memory>
#include <atomic>
#include <utility>
#include <QUuid>
#include "curvereadback.h"
#include "curvejournal.h"
#include "diagsources.h"

#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTableWidget>
#include <QHeaderView>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMetaMethod>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QCoreApplication>
#include <QProcess>
#include <QPushButton>
#include "nvml.h"
#include "nvregdialog.h"
#include <QSlider>
#include <QSplitter>
#include <QScrollArea>
#include <QGridLayout>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <array>
#include <tuple>
#include <optional>
#include <vector>
#include <cmath>
#include <cstring>
#include <dlfcn.h>

static const QString SCRATCH = QStringLiteral("_live");
static const QString STAR = QStringLiteral(" ★");
// Driver limits: +1000 MHz up, -2000 MHz down (a flattened undervolt curve
// pulls its top points well past -1000; matches nvcurve MIN/MAX_DELTA_KHZ).
static constexpr int MAX_OFFSET = 1000, MIN_OFFSET = -2000;
// Range of the single Core offset box; anything outside is shown as a per-point curve.
static constexpr int CORE_MIN = -500, CORE_MAX = 500;

static QString helperPath() { return privileged::helperPath(QStringLiteral("nvcurve-root-helper")); }
static int floorDiv(qint64 a, int b) { return int(std::floor(double(a) / b)); }  // Python //

// ── NvAPI temperatures (hotspot, VRAM) — in-process, only while visible ─────
// Same sources as `nvcurve sensors` (crates/nvcurve/src/hal/sensors.rs):
// thermal channel 9 = hotspot up to Ada, channel 15 = GDDR6/6X memory,
// channel 10 = GDDR7 memory; Blackwell's hotspot and per-partition GDDR7
// temperatures come from GPU registers. All values are range-checked.
class NvApiTemps {
public:
    static NvApiTemps *open() {
        void *h = dlopen("libnvidia-api.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return nullptr;
        auto *t = new NvApiTemps(h);
        if (!t->gpu_) { delete t; return nullptr; }
        return t;
    }
    ~NvApiTemps() {
        if (auto unload = fn<int (*)()>(0xD22BDD7E); unload && gpu_) unload();
        dlclose(lib_);
    }
    std::optional<int> hotspot(bool blackwell) { return blackwell ? regTemp(0x00AD0AA0) : channel(9); }
    std::optional<int> vram(bool blackwell) {
        if (!blackwell) return channel(15);
        if (auto p = partitionsMax()) return p;
        return channel(10);
    }
private:
    struct Therm { unsigned version; int mask; int values[40]; };
    struct RegOp { unsigned short flags, status; unsigned offset; unsigned long long writeMask, value; };
    struct RegOps { unsigned version, count; RegOp op[256]; };
    static_assert(sizeof(Therm) == 168 && sizeof(RegOp) == 24 && sizeof(RegOps) == 6152);

    template <typename F> F fn(unsigned id) { return qi_ ? reinterpret_cast<F>(qi_(id)) : nullptr; }
    explicit NvApiTemps(void *h) : lib_(h) {
        qi_ = reinterpret_cast<void *(*)(unsigned)>(dlsym(lib_, "nvapi_QueryInterface"));
        auto init = fn<int (*)()>(0x0150E828);
        auto enumGpus = fn<int (*)(void **, unsigned *)>(0xE5AC921F);
        if (!init || !enumGpus || init() != 0) return;
        void *gpus[64] = {};
        unsigned n = 0;
        if (enumGpus(gpus, &n) == 0 && n > 0) gpu_ = gpus[0];
        therm_ = fn<int (*)(void *, Therm *)>(0x65FE3AAD);
        reg_ = fn<int (*)(void *, RegOps *)>(0x2EB3C140);
    }
    bool thermRead(int mask, Therm &t) {
        t = Therm{};
        t.version = unsigned(sizeof(Therm)) | (2u << 16);
        t.mask = mask;
        return therm_ && therm_(gpu_, &t) == 0;
    }
    std::optional<int> channel(int i) {
        if (!therm_) return std::nullopt;
        if (mask_ == 0) {  // widest channel mask the driver accepts, probed once
            Therm t;
            if (!thermRead(1, t)) { therm_ = nullptr; return std::nullopt; }
            mask_ = 1;
            for (int b = 1; b < 31 && thermRead(mask_ | (1 << b), t); ++b) mask_ |= 1 << b;
        }
        Therm t;
        if (!thermRead(mask_, t)) return std::nullopt;
        const int c = t.values[i] / 256;
        return c > 0 && c < 255 ? std::optional(c) : std::nullopt;
    }
    std::optional<unsigned long long> reg(unsigned offset) {
        if (!reg_) return std::nullopt;
        auto *ops = new RegOps{};
        ops->version = unsigned(sizeof(RegOps)) | (1u << 16);
        ops->count = 1;
        ops->op[0].flags = 1 | 4 | 16;  // read, 32-bit, global
        ops->op[0].offset = offset;
        const bool ok = reg_(gpu_, ops) == 0 && ops->op[0].status == 0;
        const unsigned long long v = ops->op[0].value;
        delete ops;
        if (!ok) return std::nullopt;
        return v;
    }
    std::optional<int> regTemp(unsigned offset) {
        auto v = reg(offset);
        if (!v) return std::nullopt;
        const int c = int((*v & 0xFFFF) / 256);
        return c > 0 && c < 255 ? std::optional(c) : std::nullopt;
    }
    std::optional<int> partitionsMax() {
        std::optional<int> best;
        auto parse = [](unsigned long long v) { return 2 * int(std::min<unsigned long long>(v, 0x50)) - 40; };
        auto poisoned = [](unsigned long long v) { return (v & 0xFFFF0000ull) == 0xBADF0000ull; };
        // Probe the partition layout once (see hal/sensors.rs partition_layout): absent /
        // floorswept partitions are not read again on every poll. An empty result is kept too
        // (all reads poisoned): re-probing it every poll is the PRI-error stream itself.
        if (!partsProbed_) {
            partsProbed_ = true;
            clamshell_ = reg(0x00900200).value_or(0) >> 22 & 1;
            for (unsigned p = 0; p <= 8; ++p)
                if (auto st = reg(0x009024D0 + p * 0x4000); st && !poisoned(*st)) parts_.push_back(p);
        }
        if (parts_.empty()) return std::nullopt;
        const bool clamshell = clamshell_;
        for (unsigned p : parts_) {
            auto st = reg(0x009024D0 + p * 0x4000);
            if (!st || poisoned(*st)) continue;
            for (const auto &pair : {std::array{std::pair{0x0u, 24u}, std::pair{0x8u, 26u}},
                                     std::array{std::pair{0x4u, 25u}, std::pair{0xCu, 27u}}}) {
                for (const auto &[slot, bit] : pair) {
                    if (!(*st >> bit & 1)) continue;
                    auto d = reg(0x009024C0 + p * 0x4000 + slot);
                    if (!d || *d == 0 || *d == 0xFFFFFFFFull || poisoned(*d)) continue;
                    const unsigned long long pc0 = *d >> 16 & 0xFF, pc1 = *d >> 24 & 0xFF;
                    if (pc0 == 0 || pc0 == 0xFF) continue;
                    for (unsigned long long raw : {pc0, clamshell ? pc1 : 0ull}) {
                        if (raw == 0 || raw == 0xFF) continue;
                        const int c = parse(raw);
                        if (c > 0 && c < 150 && (!best || c > *best)) best = c;
                    }
                    break;
                }
            }
        }
        return best;
    }
    void *lib_, *gpu_ = nullptr;
    void *(*qi_)(unsigned) = nullptr;
    int (*therm_)(void *, Therm *) = nullptr;
    int (*reg_)(void *, RegOps *) = nullptr;
    int mask_ = 0;
    std::vector<unsigned> parts_;
    bool partsProbed_ = false;
    bool clamshell_ = false;
};

// A single worker owns both driver sessions. All opens, queries and shutdowns
// run off the GUI thread; the page only consumes immutable snapshots.
struct NvidiaStatusSample {
    bool available = false, tempsAvailable = false, blackwell = false, pmQueried = false, tempsQueried = false;
    QString uuid;
    unsigned clock = 0;
    std::optional<unsigned> temp, power, limit, memClock, state;
    std::optional<Nvml::Usage> usage;
    std::optional<unsigned long long> reasons;
    std::optional<Nvml::PowerMizer> pm;
    std::optional<int> hotspot, vram;
};
Q_DECLARE_METATYPE(NvidiaStatusSample)

class NvidiaStatusWorker final : public QObject {
    Q_OBJECT
public:
    void invalidate(quint64 generation) { wantedGeneration_.store(generation); }
    void sample(quint64 generation, bool readPm, bool readTemps) {
        if (generation != wantedGeneration_.load()) return;
        NvidiaStatusSample s;
        s.pmQueried = readPm;
        // A missing driver at first show is not a permanent failure. The GUI
        // applies a bounded delay between attempts and only polls an awake GPU.
        if (!attempted_) { attempted_ = true; nvml_.reset(Nvml::open()); }
        if (!nvml_) attempted_ = false;
        if (generation != wantedGeneration_.load()) return;
        if (nvml_) {
            s.available = true;
            s.uuid = nvml_->uuid();
            s.usage = nvml_->usage();
            s.state = nvml_->state();
            s.temp = nvml_->temp();
            s.power = nvml_->powerMw();
            s.limit = nvml_->enforcedLimitMw();
            s.clock = nvml_->clock(0).value_or(0);
            s.memClock = nvml_->clock(2);
            s.reasons = nvml_->eventReasons();
            if (readPm) s.pm = nvml_->powerMizer();
            if (generation != wantedGeneration_.load()) return;
            if (!tempsTried_) {
                tempsTried_ = true;
                blackwell_ = nvml_->architecture().value_or(0) >= 10;
                // Blackwell private-register reads are exclusively owned by the
                // root sensor stream, which serializes with GPU writes.
                if (!blackwell_) temps_.reset(NvApiTemps::open());
            }
            s.blackwell = blackwell_;
            s.tempsAvailable = bool(temps_);
            if (temps_ && readTemps) {
                s.tempsQueried = true;
                s.hotspot = temps_->hotspot(blackwell_);
                s.vram = temps_->vram(blackwell_);
            }
        }
        if (generation == wantedGeneration_.load()) Q_EMIT sampled(generation, s);
    }
    void voltageClock(quint64 generation, quint64 token) {
        // Read the frequency *after* the voltage subprocess completes, as before.
        if (generation != wantedGeneration_.load()) return;
        Q_EMIT voltageClockReady(generation, token, nvml_ ? nvml_->clock(0).value_or(0) : 0);
    }
    void close() {
        temps_.reset();
        nvml_.reset();
        attempted_ = tempsTried_ = blackwell_ = false;
        Q_EMIT closed();
    }
Q_SIGNALS:
    void sampled(quint64 generation, NvidiaStatusSample sample);
    void closed();
    void voltageClockReady(quint64 generation, quint64 token, unsigned clock);
private:
    std::atomic<quint64> wantedGeneration_{0};
    std::unique_ptr<Nvml> nvml_;
    std::unique_ptr<NvApiTemps> temps_;
    bool attempted_ = false, tempsTried_ = false, blackwell_ = false;
};

// ── UI ──────────────────────────────────────────────────────────────────────

static QLabel *lbl(const QString &t, const char *color, bool bold = false, QLabel *l = nullptr) {
    if (!l) l = new QLabel;
    l->setText(t);
    theme::setLiveSheet(l, [color, bold] { return QStringLiteral("color:%1;%2").arg(QString::fromLatin1(color), bold ? " font-weight:600;" : ""); });
    return l;
}

// "Temp: 56 °C": Classic names every reading in one line; in Experimental the tile's caption names it.
static void setMetric(QLabel *label, const char *name, const QString &value) {
    const QString text = theme::experimentalEnabled() ? (label->textFormat() == Qt::PlainText ? value : pageparts::figure(value)) : QLatin1String(name) + QStringLiteral(": ") + value;
    if (label->text() != text) label->setText(text);
}

/// "0% · memory 26%" for the Load tile.
static QString memoryLoad(const QString &percent) { return QStringLiteral("· ") + NvidiaTab::tr("memory %1").arg(percent); }

// Dedicated metric hues remain distinguishable even in monochrome/custom
// palettes. Choose the light/dark shade against the current card surface.
static QLabel *metricLabel(const QString &text, const char *light, const char *dark, bool bold = true, QLabel *label = new QLabel) {
    label->setText(text);
    theme::setLiveSheet(label, [light, dark, bold] {
        // A tile's caption already tells the readings apart; eight colours in a row would shout over the curve.
        if (theme::experimentalEnabled()) return QStringLiteral("color:%1;").arg(theme::FG);
        const QColor bg(theme::BG1);
        QColor a(light), b(dark);
        QColor color = theme::contrastRatio(a, bg) >= theme::contrastRatio(b, bg) ? a : b;
        const QColor target = theme::contrastingTextColor(bg);
        for (int n = 0; n < 10 && theme::contrastRatio(color, bg) < 4.5; ++n)
            color = QColor((color.red()*4+target.red())/5, (color.green()*4+target.green())/5,
                           (color.blue()*4+target.blue())/5);
        return QStringLiteral("color:%1;%2").arg(color.name(), bold ? " font-weight:600;" : "");
    });
    return label;
}

/// Per-user GUI state (not a profile): the cap compensation the user measured.
static QString nvStatePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + QStringLiteral("/centurion/nvidia-state.ini");
}

// The boxes the Cap and Lock keys write, by their names in a profile.
static constexpr std::initializer_list<QLatin1String> CAP_KEYS{QLatin1String("gpu_clock_cap_mhz"), QLatin1String("gpu_clock_comp_mhz")},
    LOCK_KEYS{QLatin1String("mem_locked_min_mhz"), QLatin1String("mem_locked_max_mhz")};

/// Tells a step (arrow, wheel, key) from a typed number: for several points one moves them all, the other sets them all.
class StepSpin final : public QSpinBox {
public:
    int moved = 0;  ///< while a step reports its new value: how far it went
    void stepBy(int steps) override {
        interpretText();  // a number still being typed counts first
        const int before = value();
        const bool blocked = blockSignals(true);
        QSpinBox::stepBy(steps);
        blockSignals(blocked);
        moved = value() - before;
        if (moved && !blocked) Q_EMIT valueChanged(value());
        moved = 0;
    }
};

static QSpinBox *spin(int lo, int hi, const QString &suffix, int w, QSpinBox *s = new QSpinBox) {
    s->setRange(lo, hi);
    s->setSuffix(suffix);
    s->setFixedWidth(w);
    return s;
}

NvidiaTab::NvidiaTab(QWidget *parent) : QWidget(parent) {
    QWidget *workspace = this;
    QVBoxLayout *frame = nullptr;  // Experimental: profiles | the scrolled page | the action bar
    if (theme::experimentalEnabled()) {
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto *scroll = pageparts::even(new QScrollArea);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        workspace = new QWidget;
        scroll->setWidget(workspace);
        outer->addWidget(scroll);
        outer->setSpacing(theme::GAP_XS);
        frame = outer;
    } else {
        // In a low window the page scrolls instead of laying its rows over each other.
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->addWidget(new pageparts::LowPage(workspace = new QWidget));
    }
    auto *root = new QVBoxLayout(workspace);
    trial_ = new TrialBar(QStringLiteral("nvidia/trial"), TrialBar::Mode::Helper);
    if (!theme::experimentalEnabled()) root->addWidget(trial_);  // else in the action bar
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(theme::experimentalEnabled() ? theme::GAP_S : 5);

    // Status + profiles
    const bool experimental = theme::experimentalEnabled();
    QWidget *status = experimental ? new QWidget : new QGroupBox(tr("GPU Status"));
    auto *sv = new QVBoxLayout(status);
    if (experimental) { sv->setContentsMargins(0, 0, 0, 0); sv->setSpacing(theme::GAP_S); }
    auto *stats = new QHBoxLayout;
    temp_ = metricLabel("Temp: -- °C", "#FFAE73", "#A64400");
    power_ = metricLabel("Power: -- W", "#F3CF65", "#896200");
    clock_ = metricLabel("Clock: -- MHz", "#83BFFF", "#145DA0");
    memClock_ = metricLabel("Mem Clock: -- MHz", "#99DB7D", "#367226");
    hotspot_ = metricLabel("Hotspot: -- °C", "#FF8794", "#AE233C");
    vram_ = metricLabel("VRAM: -- °C", "#C5A4FF", "#7042AA");
    throttle_ = lbl("Limit: --", theme::FG_DIM);
    throttle_->setToolTip(tr("Why the GPU is not boosting higher right now (NVML clock event reasons).\n"
                          "power = at the power limit · thermal = temperature limit · — = boosting freely.\n"
                          "While undervolting: 'power' at the same clocks with less power means the UV works."));
    if (!experimental)
        for (QLabel *l : {temp_, hotspot_, vram_, power_, clock_, memClock_, throttle_}) { stats->addWidget(l); stats->addSpacing(10); }
    usage_ = metricLabel(theme::experimentalEnabled() ? "—" : "GPU — · MEM —", "#6CE0D2", "#006F65");
    usage_->setToolTip(tr("GPU busy time and memory read/write activity, in percent."));
    // In a tile, "GPU asleep / unavailable" is cut with dots (the tip has it whole): once wider, the tiles would stay in twice the rows.
    state_ = metricLabel(experimental ? "· P—" : "P—", "#F1A7D9", "#9B327A", true, experimental ? new livetiles::FactLine : new QLabel);
    pageparts::ReadingTiles *tiles = nullptr;
    if (experimental) {
        // One tile per reading, like the CPU Curve page: the caption names it, the number is what you read.
        // The performance state belongs to the clocks: beside the core clock's caption.
        state_->setProperty("role", "sensorName");
        for (QLabel *l : {temp_, hotspot_, vram_, power_, clock_, memClock_, throttle_}) l->setText(QStringLiteral("—"));
        throttle_->setTextFormat(Qt::PlainText);
        throttle_->setMinimumWidth(1);  // several reasons at once must not widen the tile
        // Beside the caption, not the figure: there it would make this tile the widest and halve the tiles in a row.
        memoryUse_ = new QLabel(memoryLoad(QStringLiteral("100%")));
        memoryUse_->setProperty("role", "sensorName");
        tiles = new pageparts::ReadingTiles;
        for (const auto &[value, caption, glyph, ink] : std::initializer_list<std::tuple<QLabel *, QString, const char *, const char *const *>>{
                 {temp_, tr("Temperature"), "temp", &theme::OK}, {hotspot_, tr("Hotspot"), "temp", &theme::ACCENT},
                 {vram_, tr("Video memory"), "memory", &theme::PURPLE}, {clock_, tr("Core clock"), "clock", &theme::OK},
                 {memClock_, tr("Memory clock"), "clock", &theme::OK}, {power_, tr("Power"), "power", &theme::ACCENT},
                 {usage_, tr("Load"), "load", &theme::PURPLE}, {throttle_, tr("Held back by"), "limit", &theme::OK}})
            tiles->add(caption, new dials::GlyphTile(QString::fromLatin1(glyph), 36, ink), value->toolTip(), value, value == clock_ ? state_ : value == usage_ ? memoryUse_ : nullptr);
        // It changes every second: the room of its longest text is kept from the start.
        memoryUse_->ensurePolished();
        memoryUse_->setMinimumWidth(memoryUse_->sizeHint().width());
        memoryUse_->clear();
    } else {
        stats->addWidget(usage_);
        stats->addSpacing(8);
        stats->addWidget(state_);
        stats->addStretch();
        sv->addLayout(stats);
    }

    auto *prow = new QHBoxLayout;
    if (!experimental) {
        prow->addWidget(lbl("Profile:", theme::MUTED));
    }
    auto *bSave = new QPushButton(tr("Save As…"));
    if (!experimental) bSave->setObjectName("btnAccent");
    connect(bSave, &QPushButton::clicked, this, &NvidiaTab::saveProfileAs);
    if (!experimental) prow->addWidget(bSave);
    profiles_ = new QComboBox;
    navigationtargets::mark(profiles_, QStringLiteral("nv.profile"), QStringLiteral("Curve profile"), QStringLiteral("V/F profil"));
    profiles_->setMinimumWidth(150);
    profiles_->setToolTip(tr("✓ Saved profile"));
    connect(profiles_, &QComboBox::activated, this, &NvidiaTab::onProfileSelected);
    if (!experimental) prow->addWidget(profiles_, 1);
    auto *bDef = new QPushButton(tr("★ Default"));
    bDef->setToolTip(tr("Toggle this profile as the boot-time auto-load profile"));
    connect(bDef, &QPushButton::clicked, this, &NvidiaTab::toggleDefault);
    auto *bApplyProf = new QPushButton(tr("Apply Profile"));
    bApplyProf->setToolTip(tr("Apply the selected saved profile to the GPU as-is. While the window is locked, a new or changed profile asks for the unlock PIN."));
    connect(bApplyProf, &QPushButton::clicked, this, [this] {
        const QString n = profiles_->currentData().toString();
        if (!n.isEmpty()) applyNamedProfile(n);
    });
    auto *bDel = new QPushButton(tr("Delete"));
    bDel->setObjectName("btnDanger");
    connect(bDel, &QPushButton::clicked, this, &NvidiaTab::deleteProfile);
    auto *bDrv = new QPushButton(tr("Driver options…"));
    navigationtargets::mark(bDrv, QStringLiteral("nv.driver"), QStringLiteral("Driver options"), QStringLiteral("module parameters sürücü seçenekleri"));
    bDrv->setToolTip(tr("nvidia / nvidia-drm module options (modprobe.d), applied at the next boot."));
    connect(bDrv, &QPushButton::clicked, this, [this] { NvRegDialog(this).exec(); });
    if (!experimental) for (auto *button : {bApplyProf, bDef, bDel, bDrv}) prow->addWidget(button);
    auto *compareProfiles = new QPushButton(tr("Compare…"));
    connect(compareProfiles, &QPushButton::clicked, this, [this] {
        profilediff::show(this, profileNames(), [this](const QString &name) { return profilediff::read(profilesDir_ + '/' + name + ".json"); }, {}, presetstorage::label);
    });
    auto *bTransactions = new QPushButton(tr("V/F History"));
    connect(bTransactions,&QPushButton::clicked,this,&NvidiaTab::showCurveTransactions);
    auto *historyButton = new QPushButton(tr("V/F coverage history"));
    if (!experimental) historyButton->setObjectName("btnMini");
    connect(historyButton, &QPushButton::clicked, this, &NvidiaTab::showCoverageHistory);
    if (!experimental) prow->addWidget(compareProfiles);
    if (experimental) {
        delete prow;
        delete stats;
        profiles_->setMinimumWidth(170);
        // Choosing and applying at the left, the two histories in the middle, keeping at the right.
        auto *head = new pageparts::ActionBar(pageparts::strip({profiles_, bApplyProf, bSave, compareProfiles}),
                                              pageparts::strip({bTransactions, historyButton}), pageparts::strip({bDrv, bDef, bDel}));
        auto *line = new QHBoxLayout;
        line->setContentsMargins(theme::GAP_S, theme::GAP_S, theme::GAP_S, 0);
        line->addWidget(head->bare());
        frame->insertLayout(0, line);
        sv->addWidget(tiles);
    } else {
        sv->addLayout(prow);
    }
    root->addWidget(status);

    // Point info
    auto *ih = new QHBoxLayout;
    selLabel_ = lbl(tr("Selected: -"), theme::WARN, true);
    voltLabel_ = lbl(tr("Voltage: - mV"), theme::INFO);
    freqLabel_ = lbl(tr("Freq: - MHz"), theme::OK);
    offLabel_ = lbl(tr("Offset: - MHz"), theme::ACCENT);
    // Experimental: as wide as their longest values, so the three cards stand side by side only where those fit.
    for (const auto &[l, longest] : std::initializer_list<std::pair<QLabel *, QString>>{
             {selLabel_, tr("Selected: %1 pts").arg(888)}, {voltLabel_, tr("Voltage: %1 mV").arg(8888)},
             {freqLabel_, tr("Freq: %1 MHz").arg(8888)}, {offLabel_, tr("Offset: %1 MHz").arg(-8888)}}) {
        const QString text = l->text();
        if (experimental) l->setText(longest);
        l->setMinimumWidth(l->sizeHint().width());
        l->setText(text);
        if (!experimental) ih->addWidget(l);
    }
    auto *stepping = new StepSpin;
    pointSpin_ = spin(MIN_OFFSET, MAX_OFFSET, " MHz", 92, stepping);
    pointSpin_->setEnabled(false);
    pointSpin_->setKeyboardTracking(false);  // a typed number is one edit, not one for each digit
    pointSpin_->setToolTip(tr("Total offset for the selected point(s). With several points a typed number sets them all, an arrow moves them all by the same step."));
    connect(pointSpin_, &QSpinBox::valueChanged, this, [this, stepping](int v) {
        if (busy_ || vf_->selection().isEmpty()) return;
        rememberCurveEdit();
        const int step = stepping->moved;
        for (int i : vf_->selection()) { touchFlatten(i); setOffsetClamped(i, step ? offsetOf(i) + step : v); }
        curveModified_ = true;
        updateCoreOffsetUi();
        recompute();
    });
    if (!experimental) {
        ih->addWidget(pointSpin_);
        ih->addStretch();
        ih->addWidget(lbl("Flatten after index:", theme::MUTED));
    }
    flattenSpin_ = spin(-1, 999, "", 64);
    flattenSpin_->setSpecialValueText(" ");
    flattenSpin_->setValue(-1);
    flattenSpin_->setToolTip(tr("Every point above this index gets the same frequency as this point (press Enter)"));
    connect(flattenSpin_->findChild<QLineEdit *>(), &QLineEdit::returnPressed, this, [this] {  // Enter only, not focus loss
        flattenSpin_->interpretText();
        const int s = flattenSpin_->value();
        if (s < 0) return;
        if (s >= base_.size()) { log(tr("Flatten: there is no point %1. This curve has %2 points.").arg(s).arg(base_.size())); return; }
        // LACT's "Flatten right" (VfCurveEditorMsg::FlattenCurve), one to one: the target is the
        // anchor point's current frequency, and from the anchor to the last point every point gets
        // offset = target − its base frequency. No clock lock, no compensation.
        // The offsets below are only the preview: Apply / the profile send (s, target) and the helper
        // recomputes them from the base it reads right before the write (the base moves with temperature).
        if (busy_) return;
        rememberCurveEdit();
        const int target = int(base_[s].y()) + offsetOf(s);
        for (int i = s; i < base_.size(); ++i) setOffsetClamped(i, target - int(base_[i].y()));
        // The driver never runs a point more than ~1000 MHz below stock (it
        // stores deeper offsets but ignores them): say so before applying.
        int first = -1, last = -1;
        for (int i = s + 1; i < base_.size(); ++i)
            if (target - int(base_[i].y()) < -1000) { if (first < 0) first = i; last = i; }
        if (first >= 0)
            log(QStringLiteral("ℹ️ Points %1–%2 would need more than -1000 MHz; the driver will not take them that low, "
                               "so the top may not stay flat there (a Core cap of %3 MHz would hold it).").arg(first).arg(last).arg(target));
        // The flat top goes into the Core cap box (written with Cap / Apply Offsets, + compensation).
        startFlatten(s, target);
        curveModified_ = true;
        updateCoreOffsetUi();
        recompute();
        log(QStringLiteral("Flatten applied from index %1").arg(s));
    });
    if (!experimental) ih->addWidget(flattenSpin_);

    // Curve
    auto *curve = new QGroupBox(experimental ? QString() : tr("V/F Curve"));  // Experimental: the title stands among the tools
    if (experimental) { curve->setProperty("tint", "gpu"); curve->setProperty("bare", true); curve->setAccessibleName(tr("V/F Curve")); }
    navigationtargets::mark(curve, QStringLiteral("nv.curve"), QStringLiteral("V/F Curve"), QStringLiteral("voltage frequency undervolt voltaj frekans eğrisi"));
    auto *cv = new QVBoxLayout(curve);
    cv->setSpacing(4);
    if (!experimental) cv->addLayout(ih);
    vf_ = new VfCurveWidget;
    vf_->setToolTip(tr("Click a point to select it, drag a selected point to move it and the points selected with it.\n"
                    "Ctrl+click toggles a point, Shift+click selects a range, Ctrl/Shift+drag on empty space box-selects.\n"
                    "Ctrl+A selects all, then drag empty space to shift the whole curve.\n"
                    "←/→ extend the selection, ↑/↓ nudge by 1 MHz (Ctrl: 5, Shift: 15), Space toggles, Esc clears.\n"
                    "Wheel zooms at the cursor, Shift+wheel pans, +/− zoom, 0 fits."));
    connect(vf_, &VfCurveWidget::selectionChanged, this, &NvidiaTab::onSelectionChanged);
    connect(vf_, &VfCurveWidget::pointEdited, this, [this](int i, int f) {
        if (busy_ || i < 0 || i >= base_.size()) return;
        rememberCurveEdit();
        touchFlatten(i);
        setOffsetClamped(i, f - int(base_[i].y()));
        curveModified_ = true;
        updateCoreOffsetUi();
        recompute();
    });
    connect(vf_, &VfCurveWidget::selectionShifted, this, [this](int d) {
        if (busy_ || !d || vf_->selection().isEmpty()) return;
        rememberCurveEdit();
        for (int i : vf_->selection()) { touchFlatten(i); setOffsetClamped(i, offsetOf(i) + d); }
        curveModified_ = true;
        updateCoreOffsetUi();
        recompute();
    });
    connect(vf_, &VfCurveWidget::curveDragged, this, [this](int total, bool first) {
        if (busy_) { vf_->cancelDrag(); return; }
        // Every step counts from the draft at the press: a point that met its limit comes back with the others, and the
        // whole drag is one undo step.
        if (first) { rememberCurveEdit(); dragFrom_ = curveDraft(); }
        pointOffsets_ = dragFrom_.offsets;
        draftExactKhz_ = dragFrom_.exact;
        flatFrom_ = dragFrom_.flatFrom;
        showCap(dragFrom_.cap);
        curveModified_ = dragFrom_.modified || total;
        if (total) for (int i : vf_->selection()) { touchFlatten(i); setOffsetClamped(i, offsetOf(i) + total); }
        updateCoreOffsetUi();
        recompute();
    });
    auto *layersHost = new QWidget, *zoomHost = new QWidget;
    if (!experimental) cv->addWidget(vf_, 1);
    auto *layers = new QHBoxLayout;
    if (experimental) { layers->setContentsMargins(0, 0, 0, 0); layers->setSpacing(theme::GAP_M); layersHost->setLayout(layers); }
    auto *baseLayer = new QCheckBox(tr("Reference (dashed)"));
    auto *readLayer = new QCheckBox(tr("Last read (dotted)"));
    baseLayer->setChecked(true); readLayer->setChecked(true);
    baseLayer->setToolTip(tr("Offset-free base if provided by the driver, otherwise reconstructed. Not necessarily factory stock."));
    readLayer->setToolTip(tr("Last curve returned by the driver, not live telemetry."));
    auto updateLayers = [this, baseLayer, readLayer] { vf_->setReferenceVisibility(baseLayer->isChecked(), readLayer->isChecked()); };
    connect(baseLayer, &QCheckBox::toggled, this, updateLayers);
    connect(readLayer, &QCheckBox::toggled, this, updateLayers);
    layers->addWidget(baseLayer); layers->addWidget(readLayer);
    layers->addWidget(new QLabel(tr("Solid: draft")));
    auto *analysis = new QCheckBox(tr("Anomalies"));
    analysis->setToolTip(tr("Triangles flag unusual changes relative to the base. Hover a point for details."));
    connect(analysis, &QCheckBox::toggled, vf_, &VfCurveWidget::setAnalysis);
    layers->addWidget(analysis);
    if (!experimental) layers->addStretch();
    auto *planner = new QPushButton(tr("Undervolt planner…"));
    navigationtargets::mark(planner, QStringLiteral("nv.planner"), QStringLiteral("Undervolt planner"), QStringLiteral("voltage saving power voltaj düşürme planlayıcı"));
    planner->setToolTip(tr("Pick a goal or a clock: the planner lists the lower voltages that could hold it, what your tests showed, and the next step."));
    connect(planner, &QPushButton::clicked, this, &NvidiaTab::planUndervolt);
    if (!experimental) layers->addWidget(planner);
    auto *diff = new QPushButton(tr("Point comparison…"));
    navigationtargets::mark(diff, QStringLiteral("nv.points"), QStringLiteral("Point comparison"), QStringLiteral("readback delta nokta karşılaştırma"));
    connect(diff, &QPushButton::clicked, this, [this] {
        QDialog dlg(this);
        dlg.setObjectName(QStringLiteral("vfPointComparison"));
        dlg.setWindowTitle(tr("V/F Curve — Point Comparison"));
        dlg.resize(840, 480);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Last accepted snapshot: %1. Reference and draft are calculated; last-read frequencies are historical, not live clocks. No hardware writes are performed.")
            .arg(readSnapshotTime_.isEmpty() ? tr("Unavailable") : readSnapshotTime_));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *table = new QTableWidget(base_.size(), 6);
        table->setHorizontalHeaderLabels({tr("Index"), tr("Voltage (mV)"), tr("Reference (MHz)"), tr("Last read (MHz)"), tr("Draft (MHz)"), tr("Draft offset (MHz)")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        TableFit::apply(table);
        for (int i = 0; i < base_.size(); ++i) {
            const QStringList cells{QString::number(pointIds_.value(i, i)), QString::number(base_[i].x()), QString::number(base_[i].y()),
                i < readFreq_.size() ? QString::number(readFreq_[i]) : QStringLiteral("—"),
                QString::number(vf_->points().value(i).y()), QString::number(offsetOf(i))};
            for (int c = 0; c < cells.size(); ++c) table->setItem(i, c, new QTableWidgetItem(cells[c]));
        }
        layout->addWidget(table, 1);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        layout->addWidget(bb); dlg.exec();
    });
    if (!experimental) {
        layers->addWidget(diff);
        layers->addWidget(bTransactions);
        cv->addLayout(layers);
    }
    // Compact zoom/pan bar (wheel = zoom at cursor, Shift+wheel = pan, +/−/0 keys).
    auto *gb = new QHBoxLayout;
    gb->setSpacing(6);
    if (experimental) { gb->setContentsMargins(0, 0, 0, 0); zoomHost->setLayout(gb); }
    auto mini = [](int lo, int hi, int w) {
        auto *sl = new QSlider(Qt::Horizontal);
        sl->setObjectName("miniSlider");
        sl->setRange(lo, hi);
        sl->setFixedWidth(w);
        sl->setFixedHeight(14);
        return sl;
    };
    auto *zoomSl = mini(100, int(VfCurveWidget::MAX_ZOOM * 100), 104);
    zoomSl->setToolTip(tr("Zoom the voltage axis (mouse wheel over the graph zooms at the cursor)"));
    auto *zoomLbl = lbl("1.0×", theme::FG_DIM);
    zoomLbl->setFixedWidth(34);
    auto *panSl = mini(0, 1000, 180);
    panSl->setToolTip(tr("Move the zoomed window left/right (Shift+wheel over the graph)"));
    auto *bFit = new QPushButton(tr("Fit"));
    bFit->setObjectName("btnMini");
    bFit->setToolTip(tr("Show the whole curve (key: 0)"));
    liveButton_ = new QPushButton(tr("Show live V/F"));
    if (!experimental) liveButton_->setObjectName("btnMini");
    liveButton_->setCheckable(true);
    liveButton_->setToolTip(tr("Driver voltage when available. Otherwise rings show estimated matches on the last readback."));
    // Both change while the page is open. In Experimental they stand in the room beside the keys and never move the graph.
    const auto reading = [experimental]() -> QLabel * { return experimental ? new pageparts::Reading : nullptr; };
    liveLabel_ = lbl(QString(), theme::OK, true, reading());
    connect(liveButton_, &QPushButton::toggled, this, [this](bool on) {
        if (!on) { pauseLive(); return; }
        liveRefused_ = false;
        if (!liveReady()) {
            liveRefused_ = true;
            stopLive();
            liveLabel_->setText(tr("Read the curve and verify the GPU first."));
            return;
        }
        voltageFailures_ = 0;
        updateClock();
    });
    // Only a click changes the wish: hiding the page or a write that failed also unchecks the button.
    connect(liveButton_, &QPushButton::clicked, this, [this](bool on) {
        liveWanted_ = on || liveRefused_;
        if (on) vf_->revealLive();
    });
    probeResult_ = lbl(QString(), theme::INFO, false, reading());
    probeBtn_ = new QPushButton(tr("Measure SM clock"));
    probeBtn_->setToolTip(tr("Runs a short CUDA workload. It can change boost clocks. A gap alone does not prove clock stretching."));
    connect(probeBtn_, &QPushButton::clicked, this, &NvidiaTab::probeClock);
    if (!experimental) {
        auto *coverageBar = new QHBoxLayout;
        coverageBar->addWidget(liveButton_);
        coverageBar->addWidget(historyButton);
        coverageBar->addWidget(liveLabel_);
        coverageBar->addStretch();
        coverageBar->addWidget(probeResult_);
        coverageBar->addWidget(probeBtn_);
        cv->addLayout(coverageBar);
    }
    gb->addSpacing(4);
    gb->addWidget(lbl(tr("Zoom"), theme::MUTED));
    gb->addWidget(zoomSl);
    gb->addWidget(zoomLbl);
    gb->addSpacing(4);
    gb->addWidget(lbl("◀", theme::MUTED));
    gb->addWidget(panSl);
    gb->addWidget(lbl("▶", theme::MUTED));
    gb->addWidget(bFit);
    connect(zoomSl, &QSlider::valueChanged, vf_, [this](int v) { vf_->setZoom(v / 100.0); });
    connect(panSl, &QSlider::valueChanged, vf_, [this](int v) { vf_->setPan(v / 1000.0); });
    connect(bFit, &QPushButton::clicked, vf_, &VfCurveWidget::fitAxes);
    connect(vf_, &VfCurveWidget::viewChanged, this, [this, zoomSl, panSl, zoomLbl] {
        const QSignalBlocker a(zoomSl), b(panSl);
        zoomSl->setValue(int(std::lround(vf_->zoom() * 100)));
        panSl->setValue(int(std::lround(vf_->pan() * 1000)));
        panSl->setEnabled(vf_->zoom() > 1.0001);
        zoomLbl->setText(QStringLiteral("%1×").arg(vf_->zoom(), 0, 'f', 1));
    });
    panSl->setEnabled(false);
    if (!experimental) gb->addStretch();
    auto *bAll = new QPushButton(tr("Select All"));
    connect(bAll, &QPushButton::clicked, vf_, &VfCurveWidget::selectAll);
    auto *bRg = new QPushButton(tr("Reset Graph"));
    bRg->setToolTip(tr("Discard unapplied edits and show the last curve read from the GPU"));
    connect(bRg, &QPushButton::clicked, this, &NvidiaTab::discardEdits);
    if (!experimental) { gb->addWidget(bAll); gb->addWidget(bRg); }
    undoCurveBtn_ = new QPushButton(tr("Undo curve"));
    redoCurveBtn_ = new QPushButton(tr("Redo curve"));
    undoCurveBtn_->setToolTip(tr("Undo an unapplied V/F edit; never writes to the GPU."));
    redoCurveBtn_->setToolTip(undoCurveBtn_->toolTip());
    connect(undoCurveBtn_, &QPushButton::clicked, this, [this] { restoreCurveDraft(false); });
    connect(redoCurveBtn_, &QPushButton::clicked, this, [this] { restoreCurveDraft(true); });
    restoreEditsBtn_ = new QPushButton(tr("Restore Edits"));
    restoreEditsBtn_->setToolTip(tr("Puts the unsaved edits that the last Read Curve replaced back into the editor; never writes to the GPU."));
    connect(restoreEditsBtn_, &QPushButton::clicked, this, &NvidiaTab::restoreKeptDraft);
    if (experimental) {
        auto *test = new QPushButton(tr("GPU test…"));
        navigationtargets::mark(test, QStringLiteral("nv.test"), QStringLiteral("GPU stability test"), QStringLiteral("undervolt stability kararlılık testi"));
        test->setToolTip(tr("Opens the GPU core test in Health → Curve Stability. Its result is kept with the curve in use and shows up in the planner."));
        connect(test, &QPushButton::clicked, this, &NvidiaTab::gpuTestRequested);
        for (auto *key : {undoCurveBtn_, redoCurveBtn_, bRg}) key->setAccessibleName(key->text());
        cv->addWidget((new pageparts::ActionBar(layersHost, pageparts::cardTitle(tr("V/F Curve"), "curve"), pageparts::strip({planner, test, diff})))->bare());
        cv->addWidget(vf_, 1);
        cv->addWidget((new pageparts::ActionBar(pageparts::strip({liveButton_, probeBtn_}), zoomHost,
                                                pageparts::strip({bAll, undoCurveBtn_, redoCurveBtn_, restoreEditsBtn_, bRg})))
                          ->readings({liveLabel_, probeResult_}, 240)->bare());
    } else {
        gb->addWidget(undoCurveBtn_); gb->addWidget(redoCurveBtn_); gb->addWidget(restoreEditsBtn_);
        cv->addLayout(gb);
    }
    updateCurveHistory();
    if (!theme::experimentalEnabled()) root->addWidget(curve, 1);

    // Controls
    QWidget *ctl = experimental ? new QWidget : new QGroupBox(tr("Controls"));
    auto *cvl = new QVBoxLayout(ctl);
    if (experimental) cvl->setContentsMargins(0, 0, 0, 0);
    cvl->setSpacing(4);
    auto *ch = experimental ? new QHBoxLayout : pageparts::wrapRow();
    auto *ch2 = experimental ? new QHBoxLayout : pageparts::wrapRow();
    // Experimental: three equal groups, two rows each, instead of three ragged rows.
    experimentalui::ColumnBox *groups = nullptr;
    QGridLayout *offsets = nullptr, *limits = nullptr;
    if (experimental) {
        cvl->addWidget(groups = new experimentalui::ColumnBox(theme::GAP_M, true));
        offsets = groups->addColumn(tr("Clock offsets"), "offset");
        limits = groups->addColumn(tr("Clock limits"), "limit");
        // The selected point: what it is in one line, what changes it in the next.
        auto *point = groups->addColumn(tr("Selected point"), "sliders");
        auto *facts = pageparts::strip({selLabel_, voltLabel_, freqLabel_, offLabel_}, theme::GAP_M);
        point->addWidget(facts, 0, 0, 1, 2, Qt::AlignCenter);
        for (auto *wide : {pointSpin_, flattenSpin_}) wide->setMaximumWidth(QWIDGETSIZE_MAX);
        point->addWidget(lbl(tr("Offset"), theme::MUTED), 1, 0);
        auto *edits = new QHBoxLayout;
        edits->setSpacing(theme::GAP_S);
        edits->addWidget(pointSpin_, 1);
        edits->addWidget(lbl(tr("Flatten after index:"), theme::MUTED));
        edits->addWidget(flattenSpin_, 1);
        point->addLayout(edits, 1, 1);
    } else {
        cvl->addLayout(ch);
        cvl->addLayout(ch2);
    }
    if (!experimental) ch->addWidget(lbl("Core:", theme::MUTED));
    coreSpin_ = spin(CORE_MIN, CORE_MAX, " MHz", 96);
    coreSpin_->setKeyboardTracking(false);
    coreSpin_->setToolTip(tr("Core offset for the V/F curve. Like LACT's curve shift it is applied from 30 % of the curve up\n"
                          "(point 38 of 127): the idle / low-voltage points keep their stock clocks."));
    connect(coreSpin_, &QSpinBox::valueChanged, this, [this](int v) { if (busy_) return; rememberCurveEdit(); draftExactKhz_.clear(); coreOffset_ = v; dropFlatten(); recompute(); });
    memSpin_ = spin(-3000, 3000, " MHz", 96);
    memSpin_->setToolTip(tr("VRAM offset in MHz of memory clock. NVIDIA's own tools count the transfer rate, which is twice\n"
                         "the clock: 1500 here is 3000 there. It is written once."));
    if (experimental) {
        for (auto *wide : {coreSpin_, memSpin_}) wide->setMaximumWidth(QWIDGETSIZE_MAX);
        offsets->addWidget(lbl(tr("Core"), theme::MUTED), 0, 0);
        offsets->addWidget(coreSpin_, 0, 1);
        offsets->addWidget(lbl(tr("Memory"), theme::MUTED), 1, 0);
        offsets->addWidget(memSpin_, 1, 1);
    } else {
        ch->addWidget(coreSpin_);
        ch->addSpacing(8);
        ch->addWidget(lbl("Memory:", theme::MUTED));
        ch->addWidget(memSpin_);
        ch->addSpacing(8);
        ch->addWidget(lbl("VRAM lock:", theme::MUTED));
    }
    lockMinSpin_ = spin(0, 20000, " MHz", 92);
    navigationtargets::mark(lockMinSpin_, QStringLiteral("nv.vram.min"), QStringLiteral("VRAM lock minimum"), QStringLiteral("memory clock bellek frekans kilidi"));
    lockMinSpin_->setSpecialValueText("–");
    lockMinSpin_->setToolTip(tr("Min memory clock (MHz). 0 → uses Max for both."));
    lockMaxSpin_ = spin(0, 20000, " MHz", 92);
    navigationtargets::mark(lockMaxSpin_, QStringLiteral("nv.vram.max"), QStringLiteral("VRAM lock maximum"), QStringLiteral("memory clock bellek frekans kilidi"));
    lockMaxSpin_->setSpecialValueText("–");
    lockMaxSpin_->setToolTip(tr("Max memory clock (MHz) — the actual lock target."));
    ch->addWidget(lockMinSpin_);
    ch->addWidget(lbl("–", theme::MUTED));
    ch->addWidget(lockMaxSpin_);
    auto *bLock = new QPushButton(tr("Lock")), *bUnlock = new QPushButton(tr("Unlock"));
    bLock->setToolTip(tr("Lock VRAM clock to Min–Max now"));
    bUnlock->setToolTip(tr("Unlock VRAM clock"));
    connect(bLock, &QPushButton::clicked, this, &NvidiaTab::vramLock);
    connect(bUnlock, &QPushButton::clicked, this, &NvidiaTab::vramUnlock);
    ch->addWidget(bLock);
    ch->addWidget(bUnlock);
    if (experimental) {
        limits->addWidget(lbl(tr("Memory lock"), theme::MUTED), 0, 0);
        limits->addLayout(ch, 0, 1);
        for (QWidget *wide : {static_cast<QWidget *>(lockMinSpin_), static_cast<QWidget *>(lockMaxSpin_)}) {
            wide->setMaximumWidth(QWIDGETSIZE_MAX);
            ch->setStretchFactor(wide, 1);
        }
    } else {
        ch->addStretch();
    }
    // Core clock cap (NVML locked clocks). The driver will not take per-point
    // offsets below its floor, so a flatten can stop short of its target; a cap
    // at the flatten frequency makes the GPU use the lowest-voltage point that
    // reaches it — the flat top, whatever the points above it say.
    if (!experimental) ch2->addWidget(lbl("Core cap:", theme::MUTED));
    coreCapSpin_ = spin(209, 4000, " MHz", 96);
    navigationtargets::mark(coreCapSpin_, QStringLiteral("nv.cap"), QStringLiteral("Core clock cap"), QStringLiteral("GPU frequency çekirdek frekans sınırı"));  // minimum (209) is 'off': the driver takes 210+ only
    coreCapSpin_->setKeyboardTracking(false);
    coreCapSpin_->setSpecialValueText(QStringLiteral("off"));
    coreCapSpin_->setToolTip(tr("Highest core clock the GPU may use (NVML locked clocks). The driver keeps every curve\n"
                             "point within ~1000 MHz of stock whatever offset it stores, so a flatten cannot pull the\n"
                             "top points all the way down — the cap does: the GPU then runs the lowest-voltage point\n"
                             "that reaches it. It is saved with the profile and applied with\n"
                             "Apply Offsets. Cap / Uncap change it right away."));
    ch2->addWidget(coreCapSpin_);
    ch2->addWidget(lbl("+", theme::MUTED));
    capCompSpin_ = spin(0, 500, " MHz", 90);
    capCompSpin_->setKeyboardTracking(false);
    navigationtargets::mark(capCompSpin_, QStringLiteral("nv.cap.comp"), QStringLiteral("Core cap compensation"), QStringLiteral("clock offset frekans telafi"));  // 80 clipped the "z" of "0 MHz"
    capCompSpin_->setToolTip(tr("Compensation added to the core cap when it is written.\n"
                             "Blackwell GPUs run ~90-115 MHz below a locked clock: measure the gap\n"
                             "(target − clock under load) and enter it here, so the GPU lands on the value you set.\n"
                             "Saved with the profile; 0 = off."));
    capCompSpin_->setValue(std::clamp(QSettings(nvStatePath(), QSettings::IniFormat).value("core_cap_comp_mhz", 0).toInt(), 0, 500));
    connect(capCompSpin_, &QSpinBox::valueChanged, this, [this](int v) {
        if (!restoringCurve_) QSettings(nvStatePath(), QSettings::IniFormat).setValue("core_cap_comp_mhz", v);
    });
    // Graph overlay: how far up the curve the compensation lets the GPU climb.
    auto syncCapComp = [this] {
        vf_->setCapComp(coreCapSpin_->value() >= 210 ? coreCapSpin_->value() : 0, capCompSpin_->value());
    };
    previousCap_ = coreCapSpin_->value();
    previousComp_ = capCompSpin_->value();
    const auto rememberCap = [this] {
        if (!restoringCurve_ && !busy_ && !base_.isEmpty()) {
            auto before = curveDraft(); before.cap = previousCap_; before.comp = previousComp_;
            if (undoCurve_.isEmpty() || !(undoCurve_.last() == before)) undoCurve_.append(before);
            if (undoCurve_.size() > 32) undoCurve_.removeFirst();
            redoCurve_.clear(); updateCurveHistory();
        }
        previousCap_ = coreCapSpin_->value();
        previousComp_ = capCompSpin_->value();
    };
    connect(coreCapSpin_, &QSpinBox::valueChanged, this, rememberCap);
    connect(capCompSpin_, &QSpinBox::valueChanged, this, rememberCap);
    connect(coreCapSpin_, &QSpinBox::valueChanged, this, syncCapComp);
    connect(capCompSpin_, &QSpinBox::valueChanged, this, syncCapComp);
    syncCapComp();
    ch2->addWidget(capCompSpin_);
    auto *bCap = new QPushButton(tr("Cap")), *bUncap = new QPushButton(tr("Uncap"));
    connect(bCap, &QPushButton::clicked, this, [this] {
        const int mx = capSent();
        if (mx < 210 || mx > 4000) { log(tr("Core clock cap including compensation must be 210–4000 MHz.")); return; }
        runHelper({{"op", "set_gpu_clocklock"}, {"min_mhz", 0}, {"max_mhz", mx}}, QString(), "Failed to cap the core clock",
                  [this](bool ok, const QJsonObject &) {
            if (!ok) return;
            capBeforeFlat_ = coreCapSpin_->value();  // asked for by hand now: it outlives the flatten
            limitsWritten(CAP_KEYS);
        });
    });
    connect(bUncap, &QPushButton::clicked, this, [this] {
        runHelper({{"op", "reset_gpu_clocklock"}}, QString(), "Failed to uncap the core clock",
                  [this](bool ok, const QJsonObject &) { if (ok) { coreCapSpin_->setValue(0); limitsWritten(CAP_KEYS); } });
    });
    ch2->addWidget(bCap);
    ch2->addWidget(bUncap);
    if (experimental) {
        limits->addWidget(lbl(tr("Core cap"), theme::MUTED), 1, 0);
        limits->addLayout(ch2, 1, 1);
        for (QWidget *wide : {static_cast<QWidget *>(coreCapSpin_), static_cast<QWidget *>(capCompSpin_)}) {
            wide->setMaximumWidth(QWIDGETSIZE_MAX);
            ch2->setStretchFactor(wide, 1);
        }
    } else {
        ch2->addSpacing(8);
        ch2->addWidget(lbl("PowerMizer:", theme::MUTED));
    }
    powerMizer_ = new QComboBox;
    navigationtargets::mark(powerMizer_, QStringLiteral("nv.powermizer"), QStringLiteral("PowerMizer"), QStringLiteral("performance power profile güç performans profili"));
    powerMizer_->setEnabled(false);
    powerMizer_->setToolTip(tr("Auto — the driver decides (default)\n"
                            "Adaptive — clocks drop as soon as load drops\n"
                            "Prefer maximum performance — clocks stay up: no down-clock stutter, more idle power\n"
                            "Prefer consistent performance — steady clocks for benchmarking\n"
                            "Needs driver 580+. Not kept across reboots."));
    connect(powerMizer_, &QComboBox::activated, this, [this] {
        runHelper({{"op", "set_powermizer"}, {"mode", powerMizer_->currentData().toString()}}, QString(),
                  "Could not set PowerMizer", [this](bool, const QJsonObject &) { syncPowerMizer(); });
    });
    if (!experimental) {
        ch2->addWidget(powerMizer_);
        ch2->addStretch();
    }
    readBtn_ = new QPushButton(tr("Read Curve"));
    connect(readBtn_, &QPushButton::clicked, this, &NvidiaTab::readCurve);
    auto *bApply = new QPushButton(tr("Apply Offsets"));
    bApply->setObjectName("btnAccent");
    connect(bApply, &QPushButton::clicked, this, &NvidiaTab::applyOffsets);
    auto *bValidate = new QPushButton(tr("Validate Draft"));
    bValidate->setToolTip(tr("Read-only live validation using the same V/F preflight as Apply. May wake the GPU; never writes settings or requests administrator privileges."));
    connect(bValidate, &QPushButton::clicked, this, &NvidiaTab::validateDraft);
    for (auto *spin : {coreCapSpin_, capCompSpin_, memSpin_, lockMinSpin_, lockMaxSpin_})
        connect(spin, &QSpinBox::valueChanged, vf_, [this] { vf_->setInvalidPoints({}); });
    resetBtn_ = new QPushButton(tr("Reset All"));
    resetBtn_->setObjectName("btnDanger");
    connect(resetBtn_, &QPushButton::clicked, this, [this] { resetAll(); });
    resetBtn_->setToolTip(tr("Everything back to stock: curve offsets, NVML offsets in every P-state (other tools\n"
                             "can leave some in P2/P5), core and VRAM clock locks, power limit, PowerMizer → Auto."));
    if (experimental) {
        powerMizer_->setMinimumWidth(120);
        auto *foot = new QHBoxLayout;
        foot->setContentsMargins(theme::GAP_S, 0, theme::GAP_S, theme::GAP_S);
        QWidget *mizer = pageparts::strip({lbl("PowerMizer", theme::MUTED), powerMizer_});
        trial_->fitBar(mizer);
        foot->addWidget(new pageparts::ActionBar(pageparts::strip({resetBtn_}), new pageparts::Keys(readBtn_, bApply, bValidate),
                                                 pageparts::strip({mizer, trial_})));
        frame->addLayout(foot);
    } else {
        for (auto *button : {readBtn_, bValidate, bApply, resetBtn_}) ch2->addWidget(button);
    }

    if (theme::experimentalEnabled()) {
        // Give the actual V/F graph the full page width. The former right
        // sidebar (and a static instruction card) shrank the working graph.
        // Profile actions live in the compact status band above it.
        root->addWidget(curve, 1);
        root->addWidget(ctl);
    } else {
        root->addWidget(ctl);
    }
    actionButtons_ = {bSave, bDef, bApplyProf, bDel, bLock, bUnlock, bCap, bUncap, readBtn_, bValidate, bApply, resetBtn_, bRg};
    for (auto *button : {bSave, bDef, bLock, bCap, bApply, bDel, bRg}) button->setProperty("requiresUnlock", true);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] { setBusy(busy_); });
    setBusy(false);

    log_ = new QPlainTextEdit;
    log_->setObjectName("terminal");
    log_->setReadOnly(true);
    log_->setMinimumHeight(log_->fontMetrics().lineSpacing() * 3 + 8);
    log_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    if (theme::experimentalEnabled()) log_->setFixedHeight(log_->minimumHeight() + theme::GAP_S);
    log_->setMaximumBlockCount(1000);
    if (theme::experimentalEnabled()) {
        root->addWidget(experimentalui::disclosure(tr("ACTIVITY LOG  ·  Driver output"), log_, true));
    }
    root->addWidget(log_);

    statsTimer_ = new QTimer(this);
    refreshrate::follow(statsTimer_, refreshrate::Group::Graphics, 2000);
    connect(statsTimer_, &QTimer::timeout, this, [this] { if (!pause_->skip()) pollStats(); });
    pause_ = new onscreen::PollPause(this, [this] {
        statsTimer_->stop();
        // At a level that asks for a password the stream stays: starting it again would ask again.
        if (smart::silentHelperAccess()) stopSensorStream();
        closeStats();
    }, [this] {
        if (!isVisible()) return;
        pmRefreshPending_ = true;
        pollStats();
        statsTimer_->start();
    });

    refreshProfiles();
    // First read happens on first show (it may raise a polkit prompt; don't
    // do that while the app is starting hidden in the tray).
}

#ifdef CENTURION_HOME_TEST
extern std::optional<QString> testNvidiaPci;
#endif
bool NvidiaTab::present() {
#ifdef CENTURION_HOME_TEST
    if (testNvidiaPci) return !testNvidiaPci->isEmpty();
#endif
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        auto rd = [&](const char *f) { QFile x(d.filePath(e) + '/' + QLatin1String(f)); return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray(); };
        if (rd("vendor") == "0x10de" && rd("class").startsWith("0x03")) return true;
    }
    return false;
}

NvidiaTab::~NvidiaTab() {
    stopLive();
    stopSensorStream();
    // A process that still runs is ended by ~QWidget, after this object's own members are gone: its finished() must not
    // reach the handlers here any more.
    for (auto *job : findChildren<QProcess *>(Qt::FindDirectChildrenOnly)) job->disconnect(this);
    if (statusThread_) statusThread_->quit(); // worker/driver cleanup occurs on that thread
}

void NvidiaTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (firstShow_) {
        firstShow_ = false;
        // Dev aid: CENTURION_NVCURVE_FAKE=/path/read.json renders a canned curve.
        if (const QString fake = qEnvironmentVariable("CENTURION_NVCURVE_FAKE"); !fake.isEmpty()) {
            QFile f(fake);
            if (f.open(QIODevice::ReadOnly) && f.size() <= 1024 * 1024) {
                auto fixture = QJsonDocument::fromJson(f.read(1024 * 1024 + 1)).object();
                fixture["request_id"] = QStringLiteral("fixture");
                if (curvereadback::identity(fixture, QStringLiteral("fixture"))) takeGpuPoints(fixture.value("vf_curve").toArray(), true);
            }
            curveReadbackValid_ = false;
            // CENTURION_NVCURVE_VIEW="zoom,pan" (e.g. "4,0.3") for zoomed screenshots.
            if (const QStringList v = qEnvironmentVariable("CENTURION_NVCURVE_VIEW").split(','); v.size() == 2) {
                vf_->setZoom(v[0].toDouble());
                vf_->setPan(v[1].toDouble());
            }
        } else {
            QTimer::singleShot(0, this, [this] {
                if (isVisible()) readCurveIfUntouched();
                else firstShow_ = true;
            });
        }
    }
    else if (qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE")) {
        QTimer::singleShot(0, this, &NvidiaTab::readCurveIfUntouched);
    }
    if (!qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE")) return;
    if (!statusWorker_) {
        statusThread_ = new QThread;
        statusWorker_ = new NvidiaStatusWorker;
        statusWorker_->invalidate(statusGeneration_);
        qRegisterMetaType<NvidiaStatusSample>();
        statusWorker_->moveToThread(statusThread_);
        connect(statusThread_, &QThread::finished, statusWorker_, &QObject::deleteLater);
        connect(statusThread_, &QThread::finished, statusThread_, &QObject::deleteLater);
        connect(statusWorker_, &NvidiaStatusWorker::sampled, this, &NvidiaTab::applyStats, Qt::QueuedConnection);
        connect(statusWorker_, &NvidiaStatusWorker::closed, this, [this] {
            statusClosing_ = false; statusTimedOut_ = false; sampleAge_.invalidate();
            if (isVisible() && !busy_) pollStats();
        }, Qt::QueuedConnection);
        connect(statusWorker_, &NvidiaStatusWorker::voltageClockReady, this, &NvidiaTab::finishVoltage, Qt::QueuedConnection);
        statusThread_->start();
    }
    pmRefreshPending_ = true;
    pollStats();
    statsTimer_->start();
}

/// Refresh only an untouched editor, and never wake a sleeping card.
void NvidiaTab::readCurveIfUntouched() {
    if (!isVisible() || busy_ || trialActive() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return;
    refreshProfiles();
    if (!lastReadDraft_.isEmpty() && draftProfileData() != lastReadDraft_) return;
    if (gpuAwake()) readCurve();
}

bool NvidiaTab::gpuAwake() const {
    const QDir pci(pciDevicesDir_);
    int cards = 0;
    bool awake = false;
    for (const QString &name : pci.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        const QString path = pci.filePath(name);
        if (pp::readText(path + "/vendor").value_or(QString()) != "0x10de" ||
            !pp::readText(path + "/class").value_or(QString()).startsWith("0x03")) continue;
        ++cards;
        const auto runtime=pp::readText(path + "/power/runtime_status");
        awake = runtime && *runtime=="active";
    }
    return cards == 1 && awake;
}

void NvidiaTab::curveWrittenByScene() {
    if (busy_) { sceneWrote_ = true; return; }  // looked at when the running operation has ended
    if (lastReadDraft_.isEmpty()) return;  // nothing shown yet
    curveReadbackValid_ = false; // an external write invalidates this editor's baseline
    stopLive();
    if (draftProfileData() != lastReadDraft_)
        log(tr("A scene changed the GPU curve. Your unsaved edits are kept; Read Curve shows the values in use."));
    else readCurveIfUntouched();  // a hidden page reads when it is opened again
}

void NvidiaTab::showUsage(const QString &gpu, const QString &memory) {
    if (!theme::experimentalEnabled()) usage_->setText(QStringLiteral("GPU %1 · MEM %2").arg(gpu, memory));
    else {
        usage_->setText(gpu);
        memoryUse_->setText(gpu == QStringLiteral("—") ? QString() : memoryLoad(memory));
    }
}

void NvidiaTab::showState(const QString &state) {
    if (!theme::experimentalEnabled()) { state_->setText(state); return; }
    state_->setText(QStringLiteral("· ") + state);
    state_->setToolTip(state.startsWith(QLatin1Char('P')) ? tr("NVIDIA performance state: P0 is the fastest.") : state);
}

void NvidiaTab::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    stopLive();
    statsTimer_->stop();
    if (clockJob_) { auto *job = clockJob_; clockJob_ = nullptr; job->kill(); }
    probeBtn_->setEnabled(true);
    probeResult_->clear();
    showUsage(QStringLiteral("—"), QStringLiteral("—"));
    showState(QStringLiteral("P—"));
    stopSensorStream();
    streamFailed_ = false;
    streamAt_ = 0;
    closeStats();
    gpuUuid_.clear();
    clockMHz_ = 0;
    powerMizer_->clear();
    powerMizer_->setEnabled(false);
    setMetric(temp_, "Temp", "— °C"); setMetric(power_, "Power", "— W");
    setMetric(clock_, "Clock", "— MHz"); setMetric(memClock_, "Mem Clock", "— MHz");
    setMetric(hotspot_, "Hotspot", "— °C"); setMetric(vram_, "VRAM", "— °C");
    setMetric(throttle_, "Limit", QStringLiteral("—"));
    theme::setLiveSheet(throttle_, [] { return QStringLiteral("color:%1;").arg(theme::experimentalEnabled() ? theme::FG : theme::FG_DIM); });
}

// Drops the sample in flight and lets NVML go: an open NVML keeps the graphics card from sleeping.
void NvidiaTab::closeStats() {
    ++statusGeneration_;
    statsPending_ = false;
    pmQueryInFlight_ = false;
    // A quick hide/show queues close before the new generation's sample.
    // Never wait for driver cleanup on the UI thread.
    if (statusWorker_) {
        auto *worker = statusWorker_;
        worker->invalidate(statusGeneration_);
        if (!statusClosing_) {
            statusClosing_ = true; sampleAge_.start();
            QMetaObject::invokeMethod(worker, [worker] { worker->close(); }, Qt::QueuedConnection);
        }
    }
}

void NvidiaTab::pollStats() {
    if (!isVisible() || !statusWorker_ || busy_) return;
    if (statsPending_ || statusClosing_) {
        if (sampleAge_.isValid() && sampleAge_.elapsed() >= 8000 && !statusTimedOut_) {
            statusTimedOut_=true;
            showState(tr("GPU driver query timed out"));
            for (auto *l:{usage_,temp_,power_,clock_,memClock_,hotspot_,vram_,throttle_}) l->setText(QStringLiteral("—"));
            if (memoryUse_) memoryUse_->clear();
            stopLive(); stopSensorStream();
            log(tr("GPU driver did not respond; waiting for the existing worker, not starting a duplicate session."));
        }
        return;
    }
    if (!gpuAwake()) {
        // No driver access merely to determine whether a suspended GPU is awake.
        if (!gpuUuid_.isEmpty() || sensorStream_) {
            stopLive(); stopSensorStream(); closeStats();
            gpuUuid_.clear(); clockMHz_ = 0;
            showUsage(QStringLiteral("—"), QStringLiteral("—"));
            for (auto *l : {temp_, power_, clock_, memClock_, hotspot_, vram_, throttle_})
                l->setText(QStringLiteral("—"));
            powerMizer_->setEnabled(false);
        }
        showState(tr("GPU asleep / unavailable"));
        pmRefreshPending_ = true;
        return;
    }
    if (statsBackoff_.isValid() && statsBackoff_.elapsed() < 10000) return;
    statsBackoff_.invalidate();
    statsPending_ = true; sampleAge_.start();
    const auto generation = statusGeneration_;
    const bool pm = std::exchange(pmRefreshPending_, false);
    pmQueryInFlight_ = pm;
    const bool temps = !tempsAge_.isValid() || tempsAge_.elapsed() >= 5000;
    if (temps) tempsAge_.start();
    auto *worker = statusWorker_;
    QMetaObject::invokeMethod(worker, [worker, generation, pm, temps] {
        worker->sample(generation, pm, temps);
    }, Qt::QueuedConnection);
}

void NvidiaTab::applyStats(quint64 generation, const NvidiaStatusSample &s) {
    if (generation != statusGeneration_ || !isVisible()) return;
    statsPending_ = false;
    statusTimedOut_=false; sampleAge_.invalidate();
    pmQueryInFlight_ = false;
    if (s.uuid.compare(readGpuDevice_.value("uuid").toString(), Qt::CaseInsensitive) != 0)
        stopLive();
    gpuUuid_ = s.uuid;
    if (!s.available) {
        statsBackoff_.start();
        pmRefreshPending_ = true;
        for (QLabel *l : {temp_, power_, clock_, memClock_}) l->setToolTip(tr("NVML (libnvidia-ml.so.1) not available"));
    } else {
        for (QLabel *l : {temp_, power_, clock_, memClock_}) l->setToolTip(QString());
    }
    showUsage(s.usage ? QStringLiteral("%1%").arg(s.usage->gpu) : QStringLiteral("—"), s.usage ? QStringLiteral("%1%").arg(s.usage->memory) : QStringLiteral("—"));
    showState(s.state ? QStringLiteral("P%1").arg(*s.state) : QStringLiteral("P—"));
    setMetric(temp_, "Temp", s.temp ? QStringLiteral("%1 °C").arg(*s.temp) : QStringLiteral("— °C"));
    setMetric(power_, "Power", s.power ? QStringLiteral("%1 W").arg(*s.power / 1000.0, 0, 'f', 1) : QStringLiteral("— W"));
    clockMHz_ = s.clock;
    updateClock();
    if (s.available) resumeLive();
    setMetric(memClock_, "Mem Clock", s.memClock ? QStringLiteral("%1 MHz").arg(*s.memClock) : QStringLiteral("— MHz"));
    const QString t = s.reasons ? throttleText(heldReasons(*s.reasons, s.usage ? std::optional(s.usage->gpu) : std::nullopt, s.power, s.limit)) : QString();
    const QString before = throttle_->text();
    setMetric(throttle_, "Limit", !s.reasons ? tr("N/A") : !t.isEmpty() ? t : theme::experimentalEnabled() ? tr("none") : QStringLiteral("—"));
    if (throttle_->text() != before) {
        theme::setLiveSheet(throttle_, [empty=t.isEmpty()] { return QStringLiteral("color:%1;").arg(!empty ? theme::WARN : theme::experimentalEnabled() ? theme::FG : theme::FG_DIM); });
    }
    if (s.available && !s.tempsAvailable && !s.blackwell)
        for (QLabel *l : {hotspot_, vram_})
            l->setToolTip(tr("NvAPI unavailable for this user — `sudo nvcurve sensors` reads it as root"));
    // An idle card (0 %) is sampled like a busy one: these are the gauges of the open page. Leaving the page or
    // minimizing the window closes the driver sessions, and a card that sleeps by then is never woken to be read.
    if (s.blackwell && !sensorStream_ && !retiringSensorStream_ && !streamFailed_) startSensorStream();
    if (s.blackwell && !sensorStream_ && QDateTime::currentMSecsSinceEpoch() - streamAt_ >= 5000) {
        setMetric(hotspot_, "Hotspot", QStringLiteral("— °C"));
        setMetric(vram_, "VRAM", QStringLiteral("— °C"));
    }
    if (s.tempsQueried && QDateTime::currentMSecsSinceEpoch() - streamAt_ >= 5000) {
        setMetric(hotspot_, "Hotspot", s.hotspot ? QStringLiteral("%1 °C").arg(*s.hotspot) : QStringLiteral("— °C"));
        setMetric(vram_, "VRAM", s.vram ? QStringLiteral("%1 °C").arg(*s.vram) : QStringLiteral("— °C"));
    }
    if (s.pmQueried) {
        static const std::pair<unsigned, const char *> MODES[] = {
            {2, "auto"}, {0, "adaptive"}, {1, "max"}, {3, "consistent"}};
        static const char *const LABELS[] = {"Adaptive", "Prefer max performance", "Auto", "Prefer consistent"};
        const QSignalBlocker b(powerMizer_);
        powerMizer_->clear();
        if (!s.pm) powerMizer_->addItem(QStringLiteral("n/a"));
        else {
            for (const auto &[id, key] : MODES)
                if (s.pm->supported & (1u << id)) powerMizer_->addItem(QString::fromLatin1(LABELS[id]), QString::fromLatin1(key));
            for (const auto &[id, key] : MODES)
                if (id == s.pm->current) powerMizer_->setCurrentIndex(powerMizer_->findData(QString::fromLatin1(key)));
        }
        powerMizer_->setEnabled(!pmRefreshPending_ && !busy_ && unlock::Manager::instance().unlocked() && powerMizer_->count() > 1);
    }
    if (pmRefreshPending_) pollStats();
}

void NvidiaTab::startSensorStream() {
    if (retiringSensorStream_ || sensorStream_) return;
    QString pkexec;
    for (const char *c : {"/usr/bin/pkexec", "/bin/pkexec"})
        if (QFileInfo(QString::fromLatin1(c)).isFile()) { pkexec = QString::fromLatin1(c); break; }
    const QString helper = privileged::helperPath(QStringLiteral("nvcurve-sensors"));
    if (pkexec.isEmpty() || !QFileInfo(helper).isExecutable()) {
        streamFailed_ = true;
        hotspot_->setToolTip(tr("Blackwell hotspot needs root: nvcurve-sensors is not installed"));
        return;
    }
    // Parented to the app, not the tab: once pkexec has exec'd the root helper
    // we can't kill it (EPERM) — it exits on its own when stdin closes.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    sensorStream_ = p;
    p->setProgram(pkexec);
    p->setArguments({helper});
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] {
        if (sensorStream_ != p || !gpuAwake()) return;
        QByteArray last;
        while (p->canReadLine()) last = p->readLine();
        const QJsonObject o = QJsonDocument::fromJson(last).object();
        if (o.isEmpty() || o.contains("error")) return;
        const auto device=o.value("device_identity").toObject();
        if (device.isEmpty() || device.value("uuid").toString().compare(gpuUuid_,Qt::CaseInsensitive)!=0) return;
        streamAt_ = QDateTime::currentMSecsSinceEpoch();
        const QJsonValue h = o.value("hotspot_c"), v = o.value("vram_c");
        setMetric(hotspot_, "Hotspot", h.isDouble() ? QStringLiteral("%1 °C").arg(h.toInt()) : QStringLiteral("— °C"));
        setMetric(vram_, "VRAM", v.isDouble() ? QStringLiteral("%1 °C").arg(v.toInt()) : QStringLiteral("— °C"));
        QStringList parts;
        for (const QJsonValue &x : o.value("vram_partitions").toArray())
            parts << QStringLiteral("%1 %2°").arg(x.toArray().at(0).toString()).arg(x.toArray().at(1).toInt());
        vram_->setToolTip(parts.isEmpty() ? QString() : tr("Hottest memory sensor. All: %1").arg(parts.join("  ")));
    });
    // Context is `p` (it outlives the tab: the helper exits only once its stdin closes, after
    // ~NvidiaTab): `self` guards every touch of the tab, as in the Ryzen / Intel tabs.
    QPointer<NvidiaTab> self(this);
    connect(p, &QProcess::finished, p, [self, p](int code) {
        if (self && self->retiringSensorStream_ == p) self->retiringSensorStream_=nullptr;
        if (self && self->sensorStream_ == p) {
            self->sensorStream_ = nullptr;
            if (code != 0) {  // denied / no agent: don't ask again until the tab is reopened
                self->streamFailed_ = true;
                self->hotspot_->setToolTip(tr("Blackwell hotspot needs root and the sensor helper was not authorized"));
            }
        }
        p->deleteLater();
    });
    connect(p, &QProcess::errorOccurred, p, [self, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        if (self && self->retiringSensorStream_ == p) self->retiringSensorStream_=nullptr;
        if (self && self->sensorStream_ == p) { self->sensorStream_ = nullptr; self->streamFailed_ = true; }
        p->deleteLater();
    });
    p->start();
}

void NvidiaTab::stopSensorStream() {
    if (!sensorStream_) return;
    QProcess *p = sensorStream_;
    sensorStream_ = nullptr;
    retiringSensorStream_=p;
    disconnect(p, &QProcess::readyReadStandardOutput, this, nullptr);
    p->closeWriteChannel();  // helper sees EOF and exits; finished() deletes it
    if (p->state() == QProcess::Starting) p->kill();
}

void NvidiaTab::syncPowerMizer() {
    pmRefreshPending_ = true;
    powerMizer_->setEnabled(false);
    pollStats();
}

void NvidiaTab::log(const QString &s) {
    log_->appendPlainText(QTime::currentTime().toString("[HH:mm:ss] ") + s);
}

// ── helper plumbing ─────────────────────────────────────────────────────────

void NvidiaTab::setBusy(bool b) {
    busy_ = b;
    operations::notifyChanged();
    const bool canEdit = !b && unlock::Manager::instance().unlocked();
    for (QPushButton *p : std::as_const(actionButtons_))
        p->setEnabled(p->property("requiresUnlock").toBool() ? canEdit : !b);
    powerMizer_->setEnabled(canEdit && !pmRefreshPending_ && !pmQueryInFlight_ && powerMizer_->count() > 1);
    vf_->setEnabled(!b);
    vf_->setEditable(canEdit);  // locked, the graph can still be looked at
    flattenSpin_->setEnabled(canEdit);
    coreSpin_->setEnabled(canEdit && !curveModified_);
    pointSpin_->setEnabled(canEdit && !vf_->selection().isEmpty());
    profiles_->setEnabled(!b);
    for (auto *spin : {coreCapSpin_, capCompSpin_, memSpin_, lockMinSpin_, lockMaxSpin_}) spin->setEnabled(canEdit);
    updateCurveHistory();
}

static QString curveJournalPath() {
    const auto dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return dir.isEmpty() ? QString() : dir + QStringLiteral("/centurion/vf-transactions-v1.json");
}
void NvidiaTab::showCurveTransactions() {
    auto *dlg = new QDialog(this); dlg->setObjectName(QStringLiteral("vfTransactionHistory")); dlg->setAttribute(Qt::WA_DeleteOnClose); dlg->resize(850,550);
    dlg->setWindowTitle(tr("V/F Transaction History"));
    auto *layout = new QVBoxLayout(dlg);
    auto *note = new QLabel(tr("Recorded helper replies and frozen readback. A point match does not verify clock locks or stability. This history cannot restore hardware."));
    note->setWordWrap(true); layout->addWidget(note);
    const auto path = curveJournalPath();
    const auto entries = path.isEmpty() ? std::optional<QJsonArray>{} : tunejournal::read(path);
    if (!entries) note->setText(tr("V/F history is unreadable or invalid; it has not been overwritten."));
    auto *table = new QTableWidget(dlg); table->setColumnCount(4);
    table->setHorizontalHeaderLabels({tr("Time"),tr("Operation"),tr("Evidence"),tr("GPU UUID")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    TableFit::apply(table);
    auto *detail = new QPlainTextEdit(dlg); detail->setReadOnly(true);
    layout->addWidget(table,1); layout->addWidget(detail,1);
    if (entries) for (qsizetype i=entries->size();i>0;--i) {
        const auto row = entries->at(i-1).toObject(); const auto ev = row.value("evidence").toObject();
        const int at = table->rowCount(); table->insertRow(at);
        auto *first = new QTableWidgetItem(row.value("time").toString()); first->setData(Qt::UserRole,profilediff::display(row)); table->setItem(at,0,first);
        table->setItem(at,1,new QTableWidgetItem(row.value("operation").toString()));
        table->setItem(at,2,new QTableWidgetItem(ev.value("status").toString()));
        table->setItem(at,3,new QTableWidgetItem(ev.value("device").toObject().value("uuid").toString()));
    }
    connect(table,&QTableWidget::itemSelectionChanged,dlg,[table,detail]{
        const auto *item = table->item(table->currentRow(),0);
        detail->setPlainText(item ? item->data(Qt::UserRole).toString() : QString());
    });
    if (table->rowCount()) table->selectRow(0);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,dlg,&QDialog::close); dlg->show();
}

bool NvidiaTab::runHelper(const QJsonObject &payload, const QString &okMsg, const QString &failMsg, Done done) {
    if (!qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE") || busy_) {
        const auto why = busy_ ? tr("Another operation is still running — please wait.") : tr("Hardware operations are disabled for the curve fixture.");
        log(why);
        if (done) QTimer::singleShot(0, this, [done, why] { done(false, QJsonObject{{"error",why}}); });
        return false;
    }
    const QString op = payload.value("op").toString();
    pauseLive();
    // Reading the curve changes nothing on the card: the gauges and the PowerMizer box stay as they are.
    if (op != QStringLiteral("read_gpu_curve")) {
        stopSensorStream();
        closeStats();
        pmRefreshPending_ = true;
    }
    setBusy(true);
    const auto requestId = payload.value("request_id").toString();
    const bool tracked = !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && !requestId.isEmpty() &&
        (op == QStringLiteral("apply_gpu_offsets") || op == QStringLiteral("apply_named_profile") || op == QStringLiteral("reset_all"));
    const auto journalPath = tracked ? curveJournalPath() : QString();
    QJsonObject tx;
    if (tracked) tx = {{"id",requestId},{"operation",op},{"time",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                   {"boot",diagsrc::bootId()},{"requested",payload},{"evidence",QJsonObject{{"status","pending"}}}};
    const bool journaled = tracked && !journalPath.isEmpty() && QDir().mkpath(QFileInfo(journalPath).absolutePath()) && tunejournal::store(journalPath,tx,false);
    if (tracked && !journaled) log(tr("V/F transaction journal unavailable; existing history preserved."));
    // An apply is followed until the helper has really exited: one that ends after the time-out has still
    // written the curve, and its trial must start.
    const bool apply = op == QStringLiteral("apply_gpu_offsets") || op == QStringLiteral("apply_named_profile");
    const auto timedOut = std::make_shared<bool>(false);
    const auto reply = [=, this](const privileged::Result &r) mutable {
        if (journaled) {
            const auto file = op == QStringLiteral("reset_all") ? QStringLiteral("nvcurve_reset_result.json") : QStringLiteral("nvcurve_apply_result.json");
            const auto observed = r.ok() ? curvejournal::readResult(runDir_ + '/' + file) : QJsonObject{};
            tx["completed"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            tx["evidence"] = curvejournal::inspect(payload,observed,r.reached,r.ok());
            if (!tunejournal::store(journalPath,tx,true)) log(tr("Could not record V/F reply; pending evidence preserved."));
        }
        setBusy(false);
        if (r.ok()) {
            // First line is the result; any further line is a helper warning (e.g. no V3 base tuples, no lock
            // read-back). Mark those so they are not mistaken for errors or for part of the result.
            const QStringList lines = r.json.value("message").toString().split('\n', Qt::SkipEmptyParts);
            for (qsizetype i = 0; i < lines.size(); ++i) log(i == 0 ? lines[i] : QStringLiteral("ℹ️ ") + lines[i]);
            if (!okMsg.isEmpty()) log("✔ " + okMsg);
        } else {
            log("✘ " + failMsg + ": " + r.message());
        }
        const bool hardwareWrite = apply || op.startsWith(QStringLiteral("reset_")) ||
            op == QStringLiteral("set_gpu_clocklock") || op == QStringLiteral("set_vram_memlock") ||
            op == QStringLiteral("set_powermizer") || op == QStringLiteral("keep_gpu_trial");
        if (hardwareWrite && !r.ok() && !r.json.value("locked").toBool()) {  // refused for the PIN: nothing was written
            curveReadbackValid_ = false;
            log(tr("GPU state is not verified after the failed operation. Read Curve before editing again."));
        }
        if (apply && !r.ok() && (*timedOut || !r.reached)) {
            log(tr("Apply result is unknown. The curve may have changed; check the live state."));
            // A matching root receipt can authorize recovery; otherwise never reset blindly.
            if (payload.value("trial").toBool() && !requestId.isEmpty()) startTrial(requestId);
        }
        // Writes that set or release the core cap: the boxes follow them below.
        static const QStringList capOps{"apply_gpu_offsets", "apply_named_profile", "reset_gpu_curve", "reset_all",
                                        "set_gpu_clocklock", "reset_gpu_clocklock"};
        if (r.ok() && capOps.contains(op)) knownCap_ = recordedCap().value_or(0);
        restoringCurve_ = true;
        QPointer<NvidiaTab> alive(this);
        if (done) done(r.ok(), r.json);
        if (!alive) return;
        restoringCurve_ = false;
        if (busy_) return;  // `done` started the next operation
        if (std::exchange(sceneWrote_, false)) curveWrittenByScene();
        if (busy_) return;
        if (liveReady()) resumeLive();
        else stopLive();
        pollStats();  // now, not at the next tick: the PowerMizer box waits for this sample
    };
    // 120 s for the password and the helper's own limit of 180 s.
    const bool writes = op == QStringLiteral("keep_gpu_trial") || apply || op.startsWith(QStringLiteral("reset_")) ||
        op.startsWith(QStringLiteral("set_")) || op == QStringLiteral("write_nvcurve_profile") ||
        op == QStringLiteral("delete_nvcurve_profile");
    if (writes) privileged::runUntilExit(helperPath(), payload, this, reply, 300000, [timedOut] { *timedOut = true; });
    else privileged::run(helperPath(), payload, this, reply, 120000);
    return true;
}

/// Match the atomic root result to this exact request. An older helper or
/// another concurrent caller may leave a file, but it cannot verify this request.
bool NvidiaTab::loadCurveFile(const QString &file, const QString &requestId, QJsonArray *out, const QJsonObject &expectedDevice, QJsonObject *result) {
    const auto o = curvejournal::readResult(runDir_ + '/' + file);
    const auto identity = curvereadback::identity(o, requestId);
    if (!identity) {
        log(tr("Curve readback is invalid or belongs to another request. Update the helper if necessary.")); return false;
    }
    if (!expectedDevice.isEmpty() && expectedDevice != identity->device) {
        log(tr("GPU identity changed; read the curve again before applying edits.")); return false;
    }
    if (result) *result = o;
    *out = o.value("vf_curve").toArray();
    readGpuName_ = identity->gpu;
    const bool otherGpu = readGpuDevice_.value("uuid") != identity->device.value("uuid");
    readGpuDevice_ = identity->device;
    if (otherGpu) refreshProfiles();  // the ★ belongs to one GPU
    if (readGpuDevice_.isEmpty()) log(tr("GPU UUID identity unavailable; edited Apply and Validate are disabled."));
    applyMemOffset(o);
    syncMemLock(o.value("mem_lock_record"));
    evidenceReadback_={{"memory",o.value("mem_offset_mhz")},{"power_mw",o.value("power_limit_mw")},{"mem_lock",o.value("mem_lock_record")}};
    return true;
}

/// VRAM lock boxes ← the lock in effect, so that no older draft or profile is written again with the next Apply.
void NvidiaTab::syncMemLock(const QJsonValue &record) {
    const auto range = record.toObject().value("range");
    const int min = range.toArray().at(0).toInt(), max = range.toArray().at(1).toInt();
    const bool known = range.isNull() || (max > 0 && max <= lockMaxSpin_->maximum() && min >= 0 && min <= max);
    lockMinSpin_->setValue(known ? min : 0);
    lockMaxSpin_->setValue(known ? max : 0);
    showLockKnown(known);
    if (!known) log(tr("The VRAM lock in effect is unknown. Lock or Unlock sets it; Apply Offsets leaves it as it is while Max is empty."));
}

void NvidiaTab::showLockKnown(bool known) {
    for (auto *box : {lockMinSpin_, lockMaxSpin_}) box->setSpecialValueText(known ? QStringLiteral("–") : QStringLiteral("?"));
}

/// Mem spin ← NVML memory offset (effective MHz) reported next to the curve.
/// Absent (older helper, NVML unavailable) → the spin is left untouched.
void NvidiaTab::applyMemOffset(const QJsonObject &result) {
    const QJsonValue m = result.value("mem_offset_mhz");
    const QSignalBlocker b(memSpin_);
    memReadbackKnown_ = m.isDouble() && std::isfinite(m.toDouble()) &&
        m.toDouble() >= memSpin_->minimum() && m.toDouble() <= memSpin_->maximum() &&
        std::trunc(m.toDouble()) == m.toDouble();
    if (!memReadbackKnown_) {
        memSpin_->setToolTip(tr("Unknown VRAM offset: read it successfully before applying an edited curve."));
        log(tr("VRAM offset is unavailable or outside the editor range; edited Apply is blocked."));
        return;
    }
    readMem_ = m.toInt();
    memSpin_->setValue(readMem_);
    memSpin_->setToolTip(tr("VRAM offset reported by NVML in effective MHz."));
}

/// GPU-domain points become the base curve. Memory-domain points are skipped:
/// their ClockBoostTable deltas are not the NVML memory offset (different unit,
/// driver-clamped), so they must never feed the mem spin — see applyMemOffset().
void NvidiaTab::takeGpuPoints(const QJsonArray &pts, bool keepOffsets) {
    QVector<QPointF> base;
    QVector<int> freqs, ids;
    QVector<qint64> voltages;
    QHash<int, int> offs;
    QHash<int,qint64> exact;
    for (const auto &v : pts) {
        const QJsonObject p = v.toObject();
        if (p.value("domain").toString() != "gpu") continue;
        const int off = floorDiv(qint64(p.value("freq_offset_kHz").toDouble()), 1000);
        const int cur = floorDiv(qint64(p.value("freq_kHz").toDouble()), 1000);
        const int mv = floorDiv(qint64(p.value("volt_uV").toDouble()), 1000);
        // freq − delta is the stock clock only while the driver runs the point at
        // stock + delta. It doesn't for deep negative offsets (held ~1000 MHz below
        // stock) or capped tops, and then every edit (drag, flatten, spin) was
        // computed against a wrong base: offsets grew on each read/apply round.
        // The driver's offset-free base frequency (V3 base tuple) is used when present.
        const qint64 baseK = qint64(p.value("base_kHz").toDouble());
        ids.append(p.value("index").toInt());
        voltages.append(p.value("volt_uV").toInteger());
        offs[base.size()] = off;
        exact[base.size()] = p.value("freq_offset_kHz").toInteger();
        freqs.append(cur);
        base.append(QPointF(mv, baseK > 0 ? floorDiv(baseK, 1000) : cur - off));
    }
    if (base.isEmpty()) { log("❌ No GPU points found in vf_curve."); return; }
    vf_->cancelDrag();
    clearCurveHistory();
    // The same points again (an Apply, a second read): the view and the selection stay as they were.
    const bool samePoints = pointIds_ == ids && pointVoltages_ == voltages;
    const auto selected = samePoints ? vf_->selection() : QSet<int>();
    const int current = vf_->current();
    const double zoom = samePoints ? vf_->zoom() : 1, pan = vf_->pan();
    base_ = base;
    pointIds_ = ids; pointVoltages_ = voltages; curveReadbackValid_ = true;
    readFreq_ = freqs;
    readSnapshotTime_ = QDateTime::currentDateTime().toString(Qt::ISODate);
    QVector<QPointF> readPoints;
    for (int i = 0; i < base.size(); ++i) readPoints.append(QPointF(base[i].x(), freqs[i]));
    vf_->setReferenceCurves(base, readPoints);
    readOffsets_ = keepOffsets ? offs : QHash<int, int>();
    readExactKhz_ = keepOffsets ? exact : QHash<int,qint64>();
    vf_->setPoints({});  // force re-fit for the new base
    resetGraphToLastRead();
    vf_->fitAxes();
    if (zoom > 1) { vf_->setZoom(zoom); vf_->setPan(pan); }
    if (!selected.isEmpty()) vf_->select(selected, current);
    lastReadDraft_ = draftProfileData();
    markTestedProfiles();  // they are judged on the base curve just read
}

// ── model ───────────────────────────────────────────────────────────────────

void NvidiaTab::setOffsetClamped(int i, int total) {
    // Offsets stay within the driver cap and never push a point below 0 MHz.
    // (The Python widget clamped *frequencies* to 800..3000, so dragging the
    // whole curve silently lifted idle points far below 800 MHz up to 800 —
    // a large positive offset nobody asked for.)
    total = std::clamp(total, MIN_OFFSET, maxOffset_);
    if (i < base_.size()) total = std::max(total, -int(base_[i].y()));
    draftExactKhz_.remove(i);
    pointOffsets_[i] = total - coreAt(i);
}

NvidiaTab::CurveDraft NvidiaTab::curveDraft() const {
    return {pointOffsets_, draftExactKhz_, coreOffset_, flatFrom_, flatMhz_, coreCapSpin_->value(), capCompSpin_->value(), capBeforeFlat_, curveModified_};
}
void NvidiaTab::updateCurveHistory() {
    if (undoCurveBtn_) undoCurveBtn_->setEnabled(!busy_ && unlock::Manager::instance().unlocked() && !undoCurve_.isEmpty());
    if (redoCurveBtn_) redoCurveBtn_->setEnabled(!busy_ && unlock::Manager::instance().unlocked() && !redoCurve_.isEmpty());
    if (restoreEditsBtn_) {
        restoreEditsBtn_->setEnabled(!busy_ && unlock::Manager::instance().unlocked());
        restoreEditsBtn_->setVisible(!keptDraft_.isEmpty());
    }
}
void NvidiaTab::clearCurveHistory() {
    undoCurve_.clear(); redoCurve_.clear(); updateCurveHistory();
}
void NvidiaTab::rememberCurveEdit() {
    if (base_.isEmpty()) return;
    const auto draft = curveDraft();
    if (undoCurve_.isEmpty() || !(undoCurve_.last() == draft)) undoCurve_.append(draft);
    if (undoCurve_.size() > 32) undoCurve_.removeFirst();
    redoCurve_.clear(); updateCurveHistory();
}
void NvidiaTab::restoreCurveDraft(bool redo) {
    if (busy_ || base_.isEmpty()) return;
    auto &source = redo ? redoCurve_ : undoCurve_;
    auto &target = redo ? undoCurve_ : redoCurve_;
    const auto current = curveDraft();
    while (!source.isEmpty() && source.last() == current) source.removeLast();
    if (source.isEmpty()) { updateCurveHistory(); return; }
    target.append(current);
    if (target.size() > 32) target.removeFirst();
    const auto draft = source.takeLast();
    pointOffsets_ = draft.offsets; draftExactKhz_ = draft.exact; coreOffset_ = draft.core;
    flatFrom_ = draft.flatFrom; flatMhz_ = draft.flatMhz; capBeforeFlat_ = draft.capBeforeFlat;
    curveModified_ = draft.modified;
    restoringCurve_ = true;
    coreCapSpin_->setValue(draft.cap);
    capCompSpin_->setValue(draft.comp);
    restoringCurve_ = false;
    updateCoreOffsetUi(); recompute(); onSelectionChanged(); updateCurveHistory();
}

void NvidiaTab::recompute() {
    QVector<QPointF> pts;
    pts.reserve(base_.size());
    for (int i = 0; i < base_.size(); ++i) pts.append(QPointF(base_[i].x(), std::max(0, int(base_[i].y()) + offsetOf(i))));
    vf_->setPoints(pts);
}

int NvidiaTab::capSent() const {
    const int cap = coreCapSpin_->value();
    return cap >= 210 ? cap + capCompSpin_->value() : 0;
}

/// The Core cap box without an undo step of its own.
void NvidiaTab::showCap(int mhz) {
    const bool restoring = std::exchange(restoringCurve_, true);
    coreCapSpin_->setValue(mhz);
    restoringCurve_ = restoring;
}

/// A flatten fills in the core cap. The cap it replaces comes back when the flatten is dropped.
void NvidiaTab::startFlatten(int from, int mhz) {
    if (!flattenPending() || coreCapSpin_->value() != flatMhz_) capBeforeFlat_ = coreCapSpin_->value();
    flatFrom_ = from;
    flatMhz_ = mhz;
    showCap(mhz);
}

/// A cap that no longer equals the flat top was set by hand and stays.
void NvidiaTab::dropFlatten() {
    if (flatFrom_ < 0) return;
    flatFrom_ = -1;
    if (coreCapSpin_->value() == flatMhz_) showCap(capBeforeFlat_);
}

void NvidiaTab::updateCoreOffsetUi() {
    // Once points diverge, a single "core offset" no longer describes the curve.
    const QSignalBlocker b(coreSpin_);
    if (curveModified_) {
        coreSpin_->setEnabled(false);
        coreSpin_->setRange(CORE_MIN - 1, CORE_MAX);
        coreSpin_->setSpecialValueText("⚠ curve");
        coreSpin_->setValue(CORE_MIN - 1);
        theme::setLiveSheet(coreSpin_, [] { return QStringLiteral("QSpinBox { color:%1; font-weight:600; }").arg(theme::DANGER); });
    } else {
        coreSpin_->setEnabled(!busy_ && unlock::Manager::instance().unlocked());
        coreSpin_->setSpecialValueText(QString());
        coreSpin_->setRange(CORE_MIN, CORE_MAX);
        coreSpin_->setValue(coreOffset_);
        theme::setLiveSheet(coreSpin_, [] { return QString(); });
    }
}

/// Uniform offsets collapse into the Core box — but only if it can show them
/// (it used to clamp, e.g. -600 → -500, while Apply still sent -600).
void NvidiaTab::adoptOffsets(const QHash<int, int> &offs) {
    // Collapse only when low-voltage points really are zero. Never silently discard them.
    draftExactKhz_.clear();
    QSet<int> uniq, low;
    for (int i = coreStart(); i < base_.size(); ++i) uniq.insert(offs.value(i, 0));
    for (int i = 0; i < coreStart() && i < base_.size(); ++i) low.insert(offs.value(i, 0));
    pointOffsets_.clear();
    const int single = uniq.isEmpty() ? 0 : *uniq.begin();
    const bool lowOk = low.isEmpty() || (low.size() == 1 && (*low.begin() == 0));
    if (uniq.size() <= 1 && lowOk && single >= CORE_MIN && single <= CORE_MAX) {
        coreOffset_ = single;
        curveModified_ = false;
    } else {
        coreOffset_ = 0;
        pointOffsets_ = offs;
        curveModified_ = true;
    }
}

void NvidiaTab::onSelectionChanged() {
    const auto &sel = vf_->selection();
    const QSignalBlocker pb(pointSpin_), fb(flattenSpin_);
    if (sel.isEmpty() || vf_->points().isEmpty()) {
        selLabel_->setText(tr("Selected: -"));
        voltLabel_->setText(tr("Voltage: - mV"));
        freqLabel_->setText(tr("Freq: - MHz"));
        offLabel_->setText(tr("Offset: - MHz"));
        pointSpin_->setEnabled(false);
        pointSpin_->setValue(0);
        // Typed-in index survives until a selection that filled it goes away.
        if (!flattenSel_.isEmpty()) { flattenSel_.clear(); flattenSpin_->setValue(-1); }
    } else {
        const int idx = sel.contains(vf_->current()) ? vf_->current() : *std::min_element(sel.begin(), sel.end());
        const QPointF p = vf_->points().value(idx);
        selLabel_->setText(sel.size() == 1 ? tr("Selected: 1 pt") : tr("Selected: %1 pts").arg(sel.size()));
        voltLabel_->setText(tr("Voltage: %1 mV").arg(p.x()));
        freqLabel_->setText(tr("Freq: %1 MHz").arg(p.y()));
        offLabel_->setText(tr("Offset: %1 MHz").arg(offsetOf(idx)));
        pointSpin_->setEnabled(!busy_ && unlock::Manager::instance().unlocked());
        pointSpin_->setValue(offsetOf(idx));
        // setPoints() announces the selection after every edit; only a real change of
        // the selection may overwrite the index typed into the Flatten box.
        if (sel != flattenSel_) {
            flattenSel_ = sel;
            flattenSpin_->setValue(*std::max_element(sel.begin(), sel.end()));
        }
    }
}

void NvidiaTab::resetGraphToLastRead() {
    clearCurveHistory();
    adoptOffsets(readOffsets_);
    draftExactKhz_ = readExactKhz_;
    flattenSel_.clear();
    {
        const QSignalBlocker b(flattenSpin_);
        flattenSpin_->setValue(-1);
    }
    updateCoreOffsetUi();
    vf_->clearSelection();
    recompute();
}

/// Back to the last read: the curve, and the limits an unapplied edit put into the boxes. A flatten fills in the core
/// cap, which the next Apply would otherwise still send.
void NvidiaTab::discardEdits() {
    if (busy_) return;
    flatFrom_ = -1;
    profiles_->setCurrentIndex(-1);
    resetGraphToLastRead();
    if (lastReadDraft_.isEmpty()) return;
    showProfileCap(lastReadDraft_);
    memSpin_->setValue(lastReadDraft_.value("mem_offset_mhz").toInt());
    lockMinSpin_->setValue(lastReadDraft_.value("mem_locked_min_mhz").toInt());
    lockMaxSpin_->setValue(lastReadDraft_.value("mem_locked_max_mhz").toInt());
    if (const int flat = lastReadDraft_.value("flatten_mhz").toInt(); flat > 0) {
        flatFrom_ = int(pointIds_.indexOf(lastReadDraft_.value("flatten_from").toInt(-1)));
        flatMhz_ = flat;
    }
}

/// These boxes were just written on their own: what they show is in use and no unsaved edit. The rest of the draft stays one.
void NvidiaTab::limitsWritten(std::initializer_list<QLatin1String> keys) {
    if (lastReadDraft_.isEmpty()) return;
    const QJsonObject now = draftProfileData();
    for (const auto key : keys) lastReadDraft_.insert(key, now.value(key));
}

// ── actions ─────────────────────────────────────────────────────────────────

void NvidiaTab::readCurve() {
    if (!qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE")) return;
    if (busy_) { log("⏳ Another operation is still running — please wait."); return; }  // else the button text would stick
    readBtn_->setText(tr("Reading…"));
    const QString t0 = QUuid::createUuid().toString(QUuid::WithoutBraces);
    runHelper({{"op", "read_gpu_curve"}, {"request_id", t0}}, QString(), "Curve read failed", [this, t0](bool ok, const QJsonObject &) {
        readBtn_->setText(tr("Read Curve"));
        curveReadbackValid_ = false;
        if (!ok) { log(tr("Previous graph retained as stale; Read Curve must succeed before applying.")); return; }
        QJsonArray pts;
        const auto draft = draftProfileData();
        const bool edited = !lastReadDraft_.isEmpty() && draft != lastReadDraft_;
        if (!loadCurveFile("nvcurve_read.json", t0, &pts)) return;
        syncCoreCap();
        flatFrom_ = -1;
        takeGpuPoints(pts, true);
        if (edited && draft != lastReadDraft_) keepDraft(draft);
        log(QStringLiteral("✅ V/F curve loaded (%1 GPU points, %2).")
                .arg(base_.size()).arg(curveModified_ ? QStringLiteral("per-point offsets")
                                                      : QStringLiteral("core offset %1 MHz").arg(coreOffset_)));
    });
}

/// Read Curve replaces the draft, also after a failed Apply, which asks for that read. Unsaved edits can be put back.
void NvidiaTab::keepDraft(const QJsonObject &draft) {
    const bool fits = draft.value("gpu_uuid").isString() && draft.value("gpu_uuid") == lastReadDraft_.value("gpu_uuid") &&
        draft.value("voltage_layout") == lastReadDraft_.value("voltage_layout");
    keptDraft_ = fits ? draft : QJsonObject();
    updateCurveHistory();
    log(fits ? tr("Your unsaved edits were set aside. Restore Edits puts them back on this curve.")
             : tr("The GPU or its curve points changed; the unsaved edits do not fit any more."));
}

void NvidiaTab::restoreKeptDraft() {
    if (busy_ || !applyProfileToUi(keptDraft_, tr("unsaved edits"))) return;
    keptDraft_ = {};
    updateCurveHistory();
}

QJsonObject NvidiaTab::exactDeltas() const {
    QJsonObject deltas;
    for (int i=0;i<base_.size();++i) {
        const int mhz=offsetOf(i);
        const qint64 exact=draftExactKhz_.value(i,qint64(mhz)*1000);
        const qint64 khz=floorDiv(exact,1000)==mhz ? exact : qint64(mhz)*1000;
        if (khz) deltas.insert(QString::number(pointIds_.at(i)),khz);
    }
    return deltas;
}
QJsonArray NvidiaTab::voltageLayout() const {
    QJsonArray out;
    for (qsizetype i=0;i<pointIds_.size();++i) out.append(QJsonArray{pointIds_.at(i),pointVoltages_.at(i)});
    return out;
}
QJsonObject NvidiaTab::draftProfileData() const {
    const QJsonObject deltas = exactDeltas();
    const int mem = memSpin_->value(), lmax = lockMaxSpin_->value();
    const int lmin = lockMinSpin_->value() ? lockMinSpin_->value() : lmax;
    return QJsonObject{{"name", SCRATCH}, {"curve_deltas", deltas},
                           {"gpu_uuid",readGpuDevice_.isEmpty()?QJsonValue():readGpuDevice_.value("uuid")},
                           {"voltage_layout",readGpuDevice_.isEmpty()?QJsonValue():QJsonValue(voltageLayout())},
                           {"mem_offset_mhz", mem}, {"power_limit_w", QJsonValue()},  // 0 must be sent: absent = 'leave the old offset'
                           {"mem_locked_min_mhz", lmax ? QJsonValue(lmin) : QJsonValue()},
                           {"mem_locked_max_mhz", lmax ? QJsonValue(lmax) : QJsonValue()},
                           {"gpu_clock_cap_mhz", coreCapSpin_->value() >= 210 ? QJsonValue(coreCapSpin_->value()) : QJsonValue()},
                           {"gpu_clock_comp_mhz", sentComp()},
                           {"flatten_from", flattenPending() ? QJsonValue(pointIds_.at(flatFrom_)) : QJsonValue()},
                           {"flatten_mhz", flattenPending() ? QJsonValue(flatMhz_) : QJsonValue()}};
}

/// Compensation belongs to a cap: the helper refuses a profile that has it without one.
QJsonValue NvidiaTab::sentComp() const {
    return coreCapSpin_->value() >= 210 && capCompSpin_->value() ? QJsonValue(capCompSpin_->value()) : QJsonValue();
}

/// The cap last written through nvcurve (0 = released). NVML can't report it; none if never written since boot.
std::optional<int> NvidiaTab::recordedCap() const {
    const auto o = curvejournal::readResult(coreCapFile_);
    if (!o.contains("max_mhz")) return std::nullopt;
    const auto dev=o.value("device").toObject();
    if (dev.isEmpty() || readGpuDevice_.isEmpty()) return std::nullopt;
    for (const auto *key: {"uuid","pci","driver","vbios"}) if (dev.value(key)!=readGpuDevice_.value(key)) return std::nullopt;
    return o.value("max_mhz").toInt();
}

/// Core cap box ← the cap in effect. The box plus the compensation is what gets written.
void NvidiaTab::syncCoreCap() {
    const auto cap = recordedCap();
    knownCap_ = cap.value_or(0);
    if (!cap) {
        if (coreCapSpin_->value()>=210) log(tr("Core cap record unavailable; the current lock cannot be verified."));
        return;
    }
    if (*cap == capSent()) return;
    const bool restoring = std::exchange(restoringCurve_, true);
    coreCapSpin_->setValue(*cap ? std::max(210, *cap - capCompSpin_->value()) : 0);
    // Below 210 + compensation the box cannot go lower: the compensation gives way, never the recorded limit.
    if (*cap) capCompSpin_->setValue(*cap - coreCapSpin_->value());
    restoringCurve_ = restoring;
}

/// True when the box says "off" but a scene, the autoload or the CLI set a cap this tab never showed:
/// writing the draft would release it. The box then shows it and the user decides again.
bool NvidiaTab::adoptUnseenCap() {
    const auto record=recordedCap();
    if (!record && knownCap_>0) {
        knownCap_=0;
        curveReadbackValid_=false;
        log(tr("Previously recorded core cap became unknown; read/reset the GPU before applying."));
        return true;
    }
    const int cap=record.value_or(0);
    if (cap == knownCap_) return false;
    syncCoreCap();
    log(tr("A core clock cap of %1 MHz was set outside this tab and is now shown in the Core cap box. "
           "Press again to keep it, or set the box to off first to release it.").arg(cap));
    return true;
}

void NvidiaTab::validateDraft() {
    if (busy_) return;
    if (!qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE") || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
        log(tr("Live validation is disabled in fixture or training mode.")); return;
    }
    if (!curveReadbackValid_ || !memReadbackKnown_ || base_.isEmpty() || pointIds_.size() != base_.size() || pointVoltages_.size() != base_.size()) {
        log(tr("Read a valid curve before validating edits.")); return;
    }
    if (readGpuDevice_.isEmpty()) { log(tr("GPU UUID identity unavailable; edited Apply and Validate are disabled.")); return; }
    const auto data = draftProfileData();
    QJsonArray expectedPoints;
    for (qsizetype i = 0; i < pointIds_.size(); ++i)
        expectedPoints.append(QJsonArray{pointIds_.at(i), pointVoltages_.at(i)});
    const auto ids = pointIds_; const auto volts = pointVoltages_; const auto gpu = readGpuName_; const auto device = readGpuDevice_;
    vf_->setInvalidPoints({});
    setBusy(true);
    userhelper::runProgram(QStandardPaths::findExecutable(QStringLiteral("nvcurve")), {QStringLiteral("validate-draft")},
        {{"profile_data", data}, {"expected_gpu", gpu}, {"expected_points", expectedPoints}, {"expected_device",device}}, this,
        [this, data, ids, volts, gpu, device](const QJsonObject &reply) {
            setBusy(false);
            if (std::exchange(sceneWrote_, false)) curveWrittenByScene();  // what was validated is no longer on the card
            if (!curveReadbackValid_ || ids != pointIds_ || volts != pointVoltages_ || gpu != readGpuName_ || device != readGpuDevice_ || data != draftProfileData()) {
                log(tr("Validation discarded: the curve or draft changed.")); return;
            }
            if (!reply.value("ok").toBool()) {
                QSet<int> invalid;
                for (const auto &v : reply.value("invalid_points").toArray()) {
                    const int row = ids.indexOf(v.toInt(-1));
                    if (row >= 0) invalid.insert(row);
                }
                vf_->setInvalidPoints(invalid);
                log(tr("Draft validation unavailable or rejected: %1").arg(reply.value("error").toString()));
                return;
            }
            const auto validation = reply.value("validation").toObject();
            const auto points = validation.value("points").toArray();
            if (validation.value("gpu").toString() != gpu || validation.value("device_identity").toObject() != device || points.isEmpty() || points.size() > ids.size() ||
                validation.value("scope").toString() != QStringLiteral("read_only_preflight_not_stability_or_apply_guarantee")) {
                log(tr("Invalid validation response; no result accepted.")); return;
            }
            QSet<int> seen;
            for (const auto &v : points) {
                const auto pt = v.toObject(); const int id = pt.value("index").toInt(-1); const int row = ids.indexOf(id);
                if (row < 0 || seen.contains(id) || pt.value("volt_uV").toInteger(-1) != volts.at(row) ||
                    !pt.value("base_kHz").isDouble() || !pt.value("requested_delta_kHz").isDouble() || !pt.value("projected_kHz").isDouble()) {
                    log(tr("Invalid validation response; no result accepted.")); return;
                }
                seen.insert(id);
            }
            log(tr("Read-only preflight passed for %1 points. Not a stability or Apply guarantee.").arg(points.size()));
            auto *dlg = new QDialog(this); dlg->setObjectName(QStringLiteral("vfDraftValidation")); dlg->setAttribute(Qt::WA_DeleteOnClose); dlg->setWindowTitle(tr("V/F Draft Validation")); dlg->resize(680, 460);
            auto *layout = new QVBoxLayout(dlg);
            auto *hint = new QLabel(tr("Frozen live preflight snapshot. Apply repeats all checks; projected values are not hardware readback or proof of stability."));
            hint->setWordWrap(true); layout->addWidget(hint);
            for (const auto &v : validation.value("warnings").toArray()) {
                auto *warning = new QLabel(v.toString()); warning->setTextFormat(Qt::PlainText); warning->setWordWrap(true); layout->addWidget(warning);
            }
            auto *table = new QTableWidget(points.size(), 5, dlg);
            table->setHorizontalHeaderLabels({tr("Point"), tr("Voltage (µV)"), tr("Base (kHz)"), tr("Requested Delta (kHz)"), tr("Projected (kHz)")});
            table->setEditTriggers(QAbstractItemView::NoEditTriggers);
            const QStringList keys{QStringLiteral("index"), QStringLiteral("volt_uV"), QStringLiteral("base_kHz"), QStringLiteral("requested_delta_kHz"), QStringLiteral("projected_kHz")};
            for (int i = 0; i < points.size(); ++i)
                for (int j = 0; j < keys.size(); ++j)
                    table->setItem(i, j, new QTableWidgetItem(QString::number(points.at(i).toObject().value(keys.at(j)).toInteger())));
            table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(table);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
            connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close); dlg->show();
        });
}

void NvidiaTab::applyOffsets() {
    if (busy_) return;
    if (!curveReadbackValid_ || !memReadbackKnown_) { log(tr("Read a valid curve and memory offset before applying edits.")); return; }
    if (readGpuDevice_.isEmpty()) { log(tr("GPU UUID identity unavailable; edited Apply and Validate are disabled.")); return; }
    if (base_.isEmpty()) { log("❌ No curve loaded yet — read the current curve or load a profile first."); return; }
    if (capSent() > 4000) { log(tr("Core cap plus compensation exceeds 4000 MHz.")); return; }
    if (adoptUnseenCap() || !offsetsWithinLimit() || !lockComplete()) return;
    const QJsonObject deltas = exactDeltas();
    const int mem = memSpin_->value(), lmax = lockMaxSpin_->value();
    bool gpuHasSettings = mem != readMem_;  // setting everything back to 0 is an apply, not a no-op
    for (qint64 o : std::as_const(readExactKhz_)) if (o) { gpuHasSettings = true; break; }
    if (deltas.isEmpty() && !gpuHasSettings && lmax == 0 && capSent() == 0 && knownCap_ == 0) { log("No offsets to apply."); return; }

    const QJsonObject data = draftProfileData();
    const QString t0 = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const int flatFrom = flattenPending() ? flatFrom_ : -1;
    QHash<int, int> requested;
    for (int i = 0; i < base_.size(); ++i) requested.insert(i, offsetOf(i));
    const QVector<QPointF> baseBefore = base_;
    const auto idsBefore = pointIds_; const auto voltsBefore = pointVoltages_; const auto gpuBefore = readGpuName_; const auto deviceBefore = readGpuDevice_;
    QJsonArray expectedPoints;
    for (qsizetype i = 0; i < pointIds_.size(); ++i)
        expectedPoints.append(QJsonArray{pointIds_.at(i), pointVoltages_.at(i)});
    runHelper({{"op", "apply_gpu_offsets"}, {"request_id", t0}, {"expected_gpu", gpuBefore},
               {"expected_points", expectedPoints}, {"expected_device",deviceBefore}, {"profile_name", SCRATCH}, {"profile_data", data}, {"trial",trial_->wanted()}},
              tr("Helper reported Apply completed; checking fresh readback."), "Apply failed", [this, t0, requested, baseBefore, flatFrom, idsBefore, voltsBefore, gpuBefore, deviceBefore](bool ok, const QJsonObject &) {
        // A refused or failed apply keeps the draft: it can be corrected and sent again. The helper checks
        // the live curve layout, GPU and offsets on every apply, whatever this readback says.
        if (!ok) return;
        curveReadbackValid_ = false;
        QJsonArray pts;
        keptDraft_ = {};
        clearCurveHistory();
        startTrial(t0);
        QJsonObject result;
        if (!loadCurveFile("nvcurve_apply_result.json", t0, &pts, deviceBefore, &result)) return;
        takeGpuPoints(pts, true);
        log("✅ Curve re-read from the GPU after apply.");
        if (flatFrom >= 0) log(tr("To check this undervolt, run the GPU core test (Health → Curve Stability). The planner remembers the result."));
        if (idsBefore != pointIds_ || voltsBefore != pointVoltages_ || gpuBefore != readGpuName_) {
            log(tr("Curve identity or voltage layout changed; requested offsets cannot be compared.")); return;
        }
        const auto identity = curvereadback::identity(result,t0);
        const auto plan = identity ? curvejournal::preparedPlan(result,*identity) : std::nullopt;
        if (plan) {
            int mismatches = 0;
            for (const auto &v : pts) {
                const auto p = v.toObject();
                if (p.value("domain").toString() != QStringLiteral("gpu")) continue;
                if (p.value("freq_offset_kHz").toInteger() != plan->at(p.value("index").toInt()).delta) ++mismatches;
            }
            log(mismatches ? tr("Actual Apply plan: %1 GPU point offsets differ from readback.").arg(mismatches)
                           : tr("Actual Apply plan: all GPU point offsets match readback; clock locks and stability are not verified."));
        } else if (flatFrom >= 0 || result.contains("apply_plan")) {
            log(tr("Actual Apply plan is missing or invalid; exact flatten/readback comparison unavailable."));
        } else reportClamping(baseBefore, requested);
    });
}

// Every verified write takes over the revert responsibility: a pending revert of an older trial must
// not reset what a newer apply or reset wrote.
void NvidiaTab::startTrial(const QString &requestId) {
    trialRequestId_ = requestId;
    managedTrialKept_ = false;
    const quint64 id = ++trialId_;
    if (!trial_->wanted() || requestId.isEmpty()) return;
    const auto owner = curvejournal::readResult(runDir_ + QStringLiteral("/nvcurve_trial_owner.json"));
    if (owner.value("request_id").toString() != requestId || owner.value("schema").toInt() != 2) {
        trial_->cancel();
        log(tr("Managed trial receipt missing. Check live GPU state; automatic rollback cannot be guaranteed."));
        return;
    }
    if (owner.value("state").toString() != QStringLiteral("active")) {
        checkTrialResult(id);
        return;
    }
    trial_->offerManaged(owner.value("deadline_ms").toInteger(), [this,id](TrialBar::Decision decision) {
        if (id != trialId_) return;
        if (decision == TrialBar::Decision::Expired) { checkTrialResult(id); return; }
        if (busy_) {
            log(tr("GPU busy; the root watchdog retains rollback ownership."));
            checkTrialResult(id); return;
        }
        const bool keep = decision == TrialBar::Decision::Keep;
        if (keep) keepPressedAt_ = TrialBar::nowMs();
        const QJsonObject payload{{"op",keep ? QStringLiteral("keep_gpu_trial") : QStringLiteral("reset_gpu_curve")},
                                  {"origin","trial"},{"trial_request_id",trialRequestId_}};
        runHelper(payload, QString(), tr("Trial decision failed"),
                  [this,id](bool, const QJsonObject &) { checkTrialResult(id); });
    });
}
void NvidiaTab::checkTrialResult(quint64 id, int attempt) {
    if (id != trialId_) return;
    const auto owner = curvejournal::readResult(runDir_ + QStringLiteral("/nvcurve_trial_owner.json"));
    if (owner.value("request_id").toString() != trialRequestId_) {
        trial_->showManagedResult(tr("Trial superseded or receipt unavailable"), false);
        curveReadbackValid_ = false; return;
    }
    const auto state = owner.value("state").toString();
    if (state == QStringLiteral("active") || state == QStringLiteral("pending") || state == QStringLiteral("restoring")) {
        if (attempt < 180) QTimer::singleShot(1000,this,[this,id,attempt]{ checkTrialResult(id,attempt+1); });
        else trial_->showManagedResult(tr("Recovery still pending; check the root trial journal"),false);
        return;
    }
    managedTrialKept_ = state == QStringLiteral("kept");
    const bool restored = state == QStringLiteral("restored");
    trial_->showManagedResult(tr("Trial: %1").arg(state), managedTrialKept_ || restored);
    if (!managedTrialKept_) {
        curveReadbackValid_ = false;
        log(tr("Trial result: %1. %2").arg(state,owner.value("detail").toString()));
        if ((restored || state == QStringLiteral("stock")) && !busy_) readCurve();
    }
}

void NvidiaTab::revertTrial(quint64 id) {
    if (id == trialId_) checkTrialResult(id);
}

bool nvidiaLockReleased(const QJsonObject &reply) {
    const auto status = reply.value(QStringLiteral("components")).toObject().value(QStringLiteral("mem_lock")).toString();
    return status == QStringLiteral("verified") || status == QStringLiteral("unsupported");
}

void NvidiaTab::clearReleasedLocks(const QJsonObject &reply) {
    if (!nvidiaLockReleased(reply)) return;
    lockMinSpin_->setValue(0);
    lockMaxSpin_->setValue(0);
}

bool NvidiaTab::trialActive() const {
    if (trial_ && trial_->running()) return true;
    const auto state=curvejournal::readResult(runDir_ + QStringLiteral("/nvcurve_trial_owner.json")).value("state").toString();
    return state=="active" || state=="pending" || state=="restoring";
}
bool NvidiaTab::trialKept() const { return managedTrialKept_; }
bool NvidiaTab::trialKeptSince(qint64 ms) const { return managedTrialKept_ && keepPressedAt_ >= ms; }

void NvidiaTab::resetAll(Told done) {
    if (!qEnvironmentVariableIsEmpty("CENTURION_NVCURVE_FAKE") || busy_) {
        const auto why = tr("Reset is unavailable while another operation or fixture is active.");
        log(why); if (done) done(false, why); return;
    }
    // The trial keeps its revert responsibility until this reset is confirmed (a cancelled password
    // prompt or a failed reset must not leave the trial's curve unprotected).
    resetBtn_->setText(tr("Resetting…"));
    const QString t0 = QUuid::createUuid().toString(QUuid::WithoutBraces);
    runHelper({{"op", "reset_all"}, {"request_id", t0}}, "Everything is back to stock.", "Reset All incomplete", [this, t0, done](bool ok, const QJsonObject &reply) {
        if (done) done(ok, reply.value("error").toString());
        resetBtn_->setText(tr("Reset All"));
        clearReleasedLocks(reply);  // partial results: clear only what the helper verified
        syncPowerMizer();
        if (!ok) { readCurve(); return; }
        curveReadbackValid_ = false;
        ++trialId_;
        managedTrialKept_ = false;  // what was kept is gone
        trial_->cancel();
        flatFrom_ = -1;
        profiles_->setCurrentIndex(-1);
        restoringCurve_ = true; coreCapSpin_->setValue(0); restoringCurve_ = false;
        // The boxes and the graph show what was read back, not an assumed reset.
        QJsonArray pts;
        if (loadCurveFile("nvcurve_reset_result.json", t0, &pts)) takeGpuPoints(pts, true);
        else readCurve();
    });
}

void NvidiaTab::vramLock() {
    const int mx = lockMaxSpin_->value(), mn = lockMinSpin_->value() ? lockMinSpin_->value() : mx;
    if (!mx) { log("⚠️ Enter a Max MHz value first (Min defaults to Max if left at 0)."); return; }
    if (mn > mx) { log("⚠️ VRAM lock: Min cannot be greater than Max."); return; }
    runHelper({{"op", "set_vram_memlock"}, {"min_mhz", mn}, {"max_mhz", mx}}, QString(), "Failed to lock VRAM clock",
              [this](bool ok, const QJsonObject &) { if (ok) { showLockKnown(true); limitsWritten(LOCK_KEYS); } });
}

void NvidiaTab::vramUnlock() {
    runHelper({{"op", "reset_vram_memlock"}}, QString(), "Failed to unlock VRAM clock", [this](bool ok, const QJsonObject &) {
        if (!ok) return;
        lockMinSpin_->setValue(0);  // otherwise the next Apply Offsets would silently lock again
        lockMaxSpin_->setValue(0);
        showLockKnown(true);
        limitsWritten(LOCK_KEYS);
    });
}

// ── profiles ────────────────────────────────────────────────────────────────

QStringList NvidiaTab::profileNames() const {
    QStringList out;
    for (QString f : QDir(profilesDir_).entryList({"*.json"}, QDir::Files | QDir::Readable, QDir::Name)) {
        f.chop(5);
        if (f != SCRATCH) out << f;
    }
    return out;
}

QString NvidiaTab::defaultProfileName() const {
    const QJsonObject c = nvcurveConfig();
    const QJsonObject m = c.value("auto_load_profiles").toObject();
    if (m.isEmpty()) return {};
    // Keyed by GPU as in ops.rs default_profile_for(): the UUID, else the index (this tab drives GPU 0).
    const QString read = readGpuDevice_.value("uuid").toString(), uuid = read.isEmpty() ? gpuUuid_ : read;
    if (m.contains(uuid)) return m.value(uuid).toString();
    return {}; // offline/index defaults are no longer considered verified
}

QJsonObject NvidiaTab::nvcurveConfig() const {
    QFile f(configFile_);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

/// False when an offset is above the helper's own limit: say so before the password prompt.
bool NvidiaTab::offsetsWithinLimit() {
    for (int i = 0; i < base_.size(); ++i) {
        if (offsetOf(i) <= maxOffset_) continue;
        log(tr("Point %1 is at +%2 MHz, above the limit of +%3 MHz (max_delta_khz in %4). Lower it first.")
                .arg(i).arg(offsetOf(i)).arg(maxOffset_).arg(configFile_));
        return false;
    }
    return true;
}

/// False when the VRAM lock boxes hold no range that can be sent: a Min alone would be left out without a word.
bool NvidiaTab::lockComplete() {
    const int min = lockMinSpin_->value(), max = lockMaxSpin_->value();
    if (min && !max) log(tr("VRAM lock: Min is set but Max is empty. Enter a Max or clear Min."));
    else if (min > max) log("⚠️ VRAM lock: Min cannot be greater than Max.");
    return min <= max;
}

void NvidiaTab::refreshProfiles() {
    const QString cur = profiles_->currentData().toString(), def = defaultProfileName();
    maxOffset_ = int(std::clamp<qint64>(nvcurveConfig().value("max_delta_khz").toInteger(500000), 0, MAX_OFFSET * 1000) / 1000);
    vf_->setOffsetRange(MIN_OFFSET, maxOffset_);
    profiles_->blockSignals(true);
    profiles_->clear();
    for (const QString &n : profileNames()) profiles_->addItem(presetstorage::label(n) + (n == def ? STAR : QString()), n);
    markTestedProfiles();
    profiles_->setCurrentIndex(profiles_->findData(cur));
    profiles_->blockSignals(false);
    if (profiles_->findData(selectedProfile_) < 0) selectedProfile_.clear();
    Q_EMIT profilesChanged();
}

/// Experimental: a word behind each saved profile the GPU core tests, or use, have said something about
/// (the tick in front of every entry only says "saved").
void NvidiaTab::markTestedProfiles() {
    const auto generation=++evidenceGeneration_;
    if (!theme::experimentalEnabled() || base_.isEmpty() || !profiles_->count() || evidenceJobRunning_) return;
    QStringList names;
    for (int i=0;i<profiles_->count();++i) names<<profiles_->itemData(i).toString();
    const auto def=defaultProfileName();
    const auto dir=profilesDir_;
    const auto source=evidenceSources_;
    const uvevidence::Gpu gpu{base_,pointIds_,readGpuDevice_.value("pci").toString(),readGpuName_,readGpuDevice_,evidenceReadback_};
    const int start=coreStart();
    auto verdicts=std::make_shared<QVector<uvplan::Verdict>>();
    evidenceJobRunning_=true;
    // Reading the journal and every profile can be expensive. Snapshot immutable
    // input on the UI thread, do I/O and judging off-thread, publish by generation.
    auto *thread=QThread::create([gpu,names,dir,source,start,verdicts]{
        const auto known=uvevidence::collect(gpu,source);
        for (const auto &name:names) {
            const auto profile=known.isEmpty()?std::nullopt:profilediff::read(dir+'/'+name+".json");
            const bool sameAux=profile && profile->value("mem_offset_mhz").toInt()==gpu.readback.value("memory").toInt() &&
                !profile->value("power_limit_w").isDouble() && !profile->value("mem_locked_max_mhz").isDouble() &&
                gpu.readback.value("mem_lock").toObject().value("range").isNull() &&
                profile->value("gpu_uuid").toString().compare(gpu.device.value("uuid").toString(),Qt::CaseInsensitive)==0;
            const auto curve=sameAux?uvplan::curveOf(*profile,gpu.base,gpu.ids):std::nullopt;
            verdicts->append(curve?uvplan::judge(*curve,known,start):uvplan::Verdict());
        }
    });
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    connect(thread,&QThread::finished,this,[this,generation,names,def,verdicts]{
        evidenceJobRunning_=false;
        if (generation!=evidenceGeneration_) { markTestedProfiles(); return; }
        for (int i=0;i<names.size() && i<verdicts->size();++i) {
            const int row=profiles_->findData(names.at(i));
            if (row<0) continue;
            QString label=presetstorage::label(names.at(i))+(names.at(i)==def?STAR:QString()),tip;
            const auto verdict=verdicts->at(i);
            if (verdict.state==uvplan::Verdict::State::Passed) {
                label+=QStringLiteral(" · ")+tr("pass evidence");
                tip=tr("Inferred from compatible recorded core test evidence, not proof this exact profile was tested.");
            } else if (verdict.state==uvplan::Verdict::State::Failed) {
                label+=QStringLiteral(" · ")+tr("failure evidence");
                tip=tr("Compatible recorded failure evidence; review the Health test before using this curve.");
            }
            profiles_->setItemText(row,label);
            profiles_->setItemData(row,tip.isEmpty()?QVariant():QVariant(tip),Qt::ToolTipRole);
        }
    });
    thread->start();
}

void NvidiaTab::onProfileSelected() {
    const QString name = profiles_->currentData().toString();
    if (name.isEmpty()) return;
    const auto restore = [this] { const QSignalBlocker b(profiles_); profiles_->setCurrentIndex(profiles_->findData(selectedProfile_)); };
    QFile f(profilesDir_ + '/' + name + ".json");
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) { log("❌ Cannot read profile: " + f.fileName()); restore(); return; }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) { log("❌ Profile is not valid JSON: " + pe.errorString()); restore(); return; }
    if (applyProfileToUi(d.object(), name)) selectedProfile_ = name;
    else restore();
}

bool NvidiaTab::applyProfileToUi(const QJsonObject &data, const QString &name) {
    if (base_.isEmpty()) { log("⚠️ Read the curve first, then load a profile onto it."); return false; }
    // Its offsets would go out as this tab's own edit, past the helper's check of the profile's GPU.
    const QString savedFor = data.value("gpu_name").toString();
    if (!savedFor.isEmpty() && !readGpuName_.isEmpty() && savedFor != readGpuName_) {
        log(tr("Profile '%1' was saved for %2, not for %3; not loaded.").arg(name, savedFor, readGpuName_)); return false;
    }
    const auto integer = [](const QJsonValue &v, int lo, int hi) {
        return v.isUndefined() || v.isNull() || (v.isDouble() && std::isfinite(v.toDouble()) &&
            std::trunc(v.toDouble()) == v.toDouble() && v.toDouble() >= lo && v.toDouble() <= hi);
    };
    const auto memory = data.contains("mem_offset_mhz") ? data.value("mem_offset_mhz") : data.value("vram_p0_offset_mhz");
    if (!integer(memory, memSpin_->minimum(), memSpin_->maximum()) ||
        !integer(data.value("mem_locked_min_mhz"), 1, lockMinSpin_->maximum()) ||
        !integer(data.value("mem_locked_max_mhz"), 1, lockMaxSpin_->maximum()) ||
        !integer(data.value("gpu_clock_cap_mhz"), 210, coreCapSpin_->maximum()) ||
        !integer(data.value("gpu_clock_comp_mhz"), 0, capCompSpin_->maximum()) ||
        !integer(data.value("flatten_from"), 0, 254) || !integer(data.value("flatten_mhz"), 210, 4000) ||
        (data.value("mem_locked_min_mhz").toInt() > data.value("mem_locked_max_mhz").toInt()) ||
        (data.value("gpu_clock_comp_mhz").toInt() > 0 && !data.value("gpu_clock_cap_mhz").isDouble()) ||
        data.value("gpu_clock_cap_mhz").toInt() + data.value("gpu_clock_comp_mhz").toInt() > 4000 ||
        (data.value("flatten_from").isDouble() != data.value("flatten_mhz").isDouble()) ||
        (!data.value("curve_deltas").isNull() && !data.value("curve_deltas").isUndefined() && !data.value("curve_deltas").isObject())) {
        log(tr("Profile contains invalid or unsupported clock values; not loaded.")); return false;
    }
    if (data.value("gpu_uuid").isString() || data.value("voltage_layout").isArray()) {
        if (data.value("gpu_uuid").toString().compare(readGpuDevice_.value("uuid").toString(),Qt::CaseInsensitive)!=0 ||
            data.value("voltage_layout").toArray()!=voltageLayout()) {
            log(tr("Profile GPU UUID or voltage layout has changed; not loaded.")); return false;
        }
    } else log(tr("Legacy profile has no GPU UUID/layout binding; re-save after verifying GPU."));
    const QJsonObject deltas = data.value("curve_deltas").toObject();
    for (auto it=deltas.begin();it!=deltas.end();++it) {
        bool ok=false; const int id=it.key().toInt(&ok);
        if (!ok || QString::number(id)!=it.key() || !pointIds_.contains(id)) {
            log(tr("Profile includes an unknown or noncanonical curve point.")); return false;
        }
    }

    // Exactly what profiles::native loads and apply writes through NVML (incl. the legacy key).
    // Never derived from memory-domain curve_deltas: apply doesn't use them as the mem offset.
    const int mem = (data.contains("mem_offset_mhz") ? data.value("mem_offset_mhz")
                                                     : data.value("vram_p0_offset_mhz")).toInt();

    const int requestedFlat = data.value("flatten_mhz").toInt();
    const int requestedFrom = data.value("flatten_from").toInt(-1);
    const auto flatIt = std::lower_bound(pointIds_.cbegin(), pointIds_.cend(), requestedFrom);
    if (requestedFlat > 0 && (requestedFrom < 0 || flatIt == pointIds_.cend())) {
        log(QStringLiteral("❌ Profile flatten range has no matching active GPU points; not loaded.")); return false;
    }
    QHash<int, int> offs;
    QHash<int,qint64> exact;
    for (int i = 0; i < base_.size(); ++i) {
        // A hand-edited profile must not slip a non-integer, non-finite or out-of-range
        // delta (nvapi MIN/MAX_DELTA_KHZ) into the preview; reject the whole profile instead.
        const QJsonValue value = deltas.value(QString::number(pointIds_.at(i)));
        bool valid = true;
        qint64 khz = 0;
        if (value.isString()) {
            khz = value.toString().toLongLong(&valid);
        } else if (!value.isUndefined()) {
            const double raw = value.toDouble();
            if (!value.isDouble() || !std::isfinite(raw) || std::trunc(raw) != raw || raw < -2000000 || raw > 1000000) valid = false;
            else khz = qint64(raw);
        }
        if (khz < -2000000 || khz > 1000000) valid = false;
        if (!valid) { log(QStringLiteral("❌ Profile has an invalid offset at point %1; not loaded.").arg(i)); return false; }
        offs[i] = floorDiv(khz, 1000);
        exact[i] = khz;
    }
    clearCurveHistory();
    adoptOffsets(offs);
    draftExactKhz_ = exact;

    memSpin_->setValue(mem);
    lockMinSpin_->setValue(data.value("mem_locked_min_mhz").toInt());
    lockMaxSpin_->setValue(data.value("mem_locked_max_mhz").toInt());
    if (const int lock = curvejournal::readResult(memLockFile_).value("max_mhz").toInt(); lock && !lockMaxSpin_->value())
        log(tr("This profile has no VRAM lock. The one set earlier (%1 MHz) stays on the GPU until you press Unlock.").arg(lock));
    showProfileCap(data);
    flatFrom_ = requestedFlat > 0 ? int(flatIt - pointIds_.cbegin()) : -1;
    flatMhz_ = requestedFlat;
    if (flatMhz_ <= 0) flatFrom_ = -1;
    capBeforeFlat_ = 0;
    flattenSel_.clear();
    {
        const QSignalBlocker b(flattenSpin_);
        flattenSpin_->setValue(-1);
    }
    updateCoreOffsetUi();
    vf_->clearSelection();
    recompute();
    log(QStringLiteral("✅ Profile loaded into the editor: %1 (core %2, mem %3). Press Apply Offsets to write it.")
            .arg(name).arg(curveModified_ ? QStringLiteral("per-point") : QString::number(coreOffset_)).arg(mem));
    return true;
}

void NvidiaTab::saveProfileAs() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    if (!curveReadbackValid_ || !memReadbackKnown_ || readGpuDevice_.isEmpty()) { log(tr("Read a valid curve, device identity and memory offset before saving edits.")); return; }
    if (capSent() > 4000) { log(tr("Core cap plus compensation exceeds 4000 MHz.")); return; }
    if (adoptUnseenCap() || !offsetsWithinLimit() || !lockComplete()) return;
    const auto draft = draftProfileData();
    bool ok = false;
    // A plan that is not a profile yet is named after what it does.
    QString proposed = profiles_->currentData().toString();
    if (proposed.isEmpty() && flattenPending()) proposed = uvplan::profileName(vf_->points(), base_, flatFrom_, flatMhz_);
    const QString name = QInputDialog::getText(this, "Profile Name", "Enter profile name:", QLineEdit::Normal,
                                               proposed, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (name == SCRATCH || name.size() > 64 || std::any_of(name.cbegin(), name.cend(), [](QChar c) {
        return !c.isLetterOrNumber() && !QStringLiteral(" _-()").contains(c);
    })) { log(tr("Invalid or reserved profile name.")); return; }
    const QString file = profilesDir_ + '/' + name + ".json";
    const bool replace = QFile::exists(file);
    if (replace && QMessageBox::question(this, tr("Replace profile"), tr("Profile '%1' already exists. Replace it?").arg(name),
                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    // A scene, a read or another program may have changed the GPU while the dialogs were open.
    if (busy_ || !curveReadbackValid_ || !memReadbackKnown_ || adoptUnseenCap() || draft != draftProfileData()) {
        log(tr("The GPU state or the draft changed while the profile was being named; nothing was saved."));
        return;
    }
    const QJsonObject deltas = exactDeltas();
    const int lmax = lockMaxSpin_->value(), lmin = lockMinSpin_->value() ? lockMinSpin_->value() : lmax;
    // The tab has no power limit box: a replaced profile keeps the one it has.
    const QJsonValue power = replace ? profilediff::read(file).value_or(QJsonObject()).value("power_limit_w") : QJsonValue();
    const QJsonObject data{{"name", name}, {"gpu_name", readGpuName_}, {"curve_deltas", deltas},
                           {"gpu_uuid",readGpuDevice_.value("uuid")},{"voltage_layout",voltageLayout()}, {"mem_offset_mhz", memSpin_->value()},
                           {"power_limit_w", power.isDouble() ? power : QJsonValue()},
                           {"mem_locked_min_mhz", lmax ? QJsonValue(lmin) : QJsonValue()},
                           {"mem_locked_max_mhz", lmax ? QJsonValue(lmax) : QJsonValue()},
                           {"gpu_clock_cap_mhz", coreCapSpin_->value() >= 210 ? QJsonValue(coreCapSpin_->value()) : QJsonValue()},
                           {"gpu_clock_comp_mhz", sentComp()},
                           {"flatten_from", flattenPending() ? QJsonValue(pointIds_.at(flatFrom_)) : QJsonValue()},
                           {"flatten_mhz", flattenPending() ? QJsonValue(flatMhz_) : QJsonValue()}};
    runHelper({{"op", "write_nvcurve_profile"}, {"name", name}, {"replace_existing", replace},
               {"content", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Indented))}},
              "Profile '" + name + "' saved.", "Profile '" + name + "' could not be saved", [this, name](bool ok, const QJsonObject &) {
        if (!ok) return;
        refreshProfiles();
        selectProfile(name);
    });
}

void NvidiaTab::toggleDefault() {
    const QString name = profiles_->currentData().toString();
    if (name.isEmpty()) { log("❌ No profile selected."); return; }
    const bool clear = defaultProfileName() == name;
    const QJsonObject payload = clear ? QJsonObject{{"op", "set_default_gpu_profile"}, {"clear", true}}
                                      : QJsonObject{{"op", "set_default_gpu_profile"}, {"name", name}};
    runHelper(payload, QString(), "Could not change the default profile", [this](bool, const QJsonObject &) { refreshProfiles(); });
}

void NvidiaTab::deleteProfile() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QString name = profiles_->currentData().toString();
    if (name.isEmpty()) return;
    if (QMessageBox::question(this, "Delete Profile", "Delete profile '" + name + "'? This cannot be undone.",
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    runHelper({{"op", "delete_nvcurve_profile"}, {"name", name}}, QString(), "Could not delete '" + name + "'",
              [this](bool, const QJsonObject &) { refreshProfiles(); });
}

void NvidiaTab::applyNamedProfile(const QString &name, Told done) {
    const QString t0 = QUuid::createUuid().toString(QUuid::WithoutBraces);
    runHelper({{"op", "apply_named_profile"}, {"request_id", t0}, {"name", name}, {"trial",trial_->wanted()}}, QString(), "Could not apply '" + name + "'",
              [this, t0, name, done](bool ok, const QJsonObject &reply) {
        if (!ok) {
            if (done) done(false, reply.value("error").toString());
            // From this page: only root knows whether the profile is approved, so the PIN is asked for once it said no.
            else if (reply.value("locked").toBool() && !unlock::Manager::instance().unlocked())
                QTimer::singleShot(0, this, [this, name] { unlock::Manager::instance().requestUnlockFor(this, [this, name] { applyNamedProfile(name); }); });
            return;
        }
        curveReadbackValid_ = false;
        startTrial(t0);
        if (done) done(true, {});
        selectProfile(name);        // tray quick-apply: the box still showed the previous pick
        QJsonArray pts;
        if (loadCurveFile("nvcurve_apply_result.json", t0, &pts)) {
            takeGpuPoints(pts, true);
            mirrorProfileLimits(name);  // requested limits, not hardware readback
            lastReadDraft_ = draftProfileData();
        }
    });
}

void NvidiaTab::selectProfile(const QString &name) {
    profiles_->setCurrentIndex(profiles_->findData(name));
    selectedProfile_ = profiles_->currentData().toString();
}

/// Core cap and compensation boxes ← a profile. Without a cap there is no compensation to restore; a cap
/// without one is sent as it stands. The measured value kept for the next start changes only when the user edits it.
void NvidiaTab::showProfileCap(const QJsonObject &profile) {
    const int cap = profile.value("gpu_clock_cap_mhz").toInt();
    restoringCurve_ = true;
    coreCapSpin_->setValue(cap);
    if (cap >= 210) capCompSpin_->setValue(profile.value("gpu_clock_comp_mhz").toInt());
    restoringCurve_ = false;
}

/// apply_profile() sets the core cap or removes it, and sets the VRAM lock if the profile has one
/// (otherwise leaves it): the boxes mirror exactly that.
void NvidiaTab::mirrorProfileLimits(const QString &name) {
    QFile f(profilesDir_ + '/' + name + ".json");
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) return;
    const QJsonObject d = QJsonDocument::fromJson(f.readAll()).object();
    showProfileCap(d);
    flatFrom_ = d.value("flatten_mhz").toInt() > 0 ? pointIds_.indexOf(d.value("flatten_from").toInt(-1)) : -1;
    flatMhz_ = d.value("flatten_mhz").toInt();
    capBeforeFlat_ = 0;
    if (d.value("mem_locked_max_mhz").toInt() > 0) {
        lockMinSpin_->setValue(d.value("mem_locked_min_mhz").toInt());
        lockMaxSpin_->setValue(d.value("mem_locked_max_mhz").toInt());
    }
}

/// After an apply: say where the GPU did not end up where it was asked to.
/// Two different driver behaviours, both seen as "the flatten did not hold":
///  - the stored freqDelta differs from the request (the driver clamped it);
///  - the delta was stored but the point's clock did not move by it (its
///    base shifted) — the driver keeps the effective clock above a floor.
void NvidiaTab::reportClamping(const QVector<QPointF> &baseBefore, const QHash<int, int> &requested) {
    if (base_.size() != baseBefore.size()) return;
    struct Run { int from, to, want, got, kind; };
    QList<Run> runs;
    int lowestGot = 0;
    for (int i = 0; i < base_.size(); ++i) {
        const int want = requested.value(i), stored = readOffsets_.value(i);
        const int wantFreq = int(baseBefore[i].y()) + want, gotFreq = readFreq_.value(i, int(base_[i].y()) + stored);
        int kind = 0;
        if (std::abs(stored - want) > 2) kind = 1;               // delta clamped
        else if (std::abs(gotFreq - wantFreq) > 15) kind = 2;    // clock did not follow
        if (!kind) continue;
        lowestGot = std::min(lowestGot, stored);
        const int got = kind == 1 ? stored : gotFreq, w = kind == 1 ? want : wantFreq;
        if (!runs.isEmpty() && runs.back().kind == kind && runs.back().to == i - 1) { runs.back().to = i; runs.back().got = got; }
        else runs.append({i, i, w, got, kind});
    }
    if (runs.isEmpty()) { log(tr("Readback matches requested curve offsets and frequencies within display tolerance; clock limits are not verified by this comparison.")); return; }
    for (const Run &r : runs) {
        const QString pts = r.from == r.to ? QStringLiteral("point %1").arg(r.from) : QStringLiteral("points %1–%2").arg(r.from).arg(r.to);
        log(r.kind == 1 ? QStringLiteral("⚠️ %1: the driver stored a smaller offset than requested (asked %2 MHz, kept %3 MHz).").arg(pts).arg(r.want).arg(r.got)
                        : QStringLiteral("⚠️ %1: offset stored, but the clock stayed above the request (asked %2 MHz, runs %3 MHz).").arg(pts).arg(r.want).arg(r.got));
    }
    log(QStringLiteral("ℹ️ The driver stores offsets down to %1 MHz but never runs a point more than ~1000 MHz below its stock "
                       "clock. Core cap holds the flat top instead (flatten fills it in; Apply Offsets and the profile include it).").arg(lowestGot));
}

static QString coverageHistoryPath() {
    return diagsrc::dataDir() + QStringLiteral("/vf-coverage-v1.json");
}

bool NvidiaTab::liveReady() const {
    return !busy_ && curveReadbackValid_ && !gpuUuid_.isEmpty()
        && gpuUuid_.compare(readGpuDevice_.value("uuid").toString(), Qt::CaseInsensitive) == 0;
}

void NvidiaTab::stopLive() {
    liveButton_->setChecked(false);
    liveLabel_->clear();
}

/// Takes the marks off the graph and ends a running voltage query. The button keeps its state.
void NvidiaTab::pauseLive() {
    if (voltageJob_) {
        auto *job = voltageJob_;
        voltageJob_ = nullptr;
        ++voltageToken_;
        if (job->state() == QProcess::NotRunning) job->deleteLater();
        else job->kill();
    }
    vf_->setLivePoints({});
    liveLabel_->clear();
}

/// The live view is on whenever it is wanted and the curve on screen is the card's own.
void NvidiaTab::resumeLive() {
    if (liveWanted_ && !liveButton_->isChecked() && liveReady()) liveButton_->setChecked(true);
}

void NvidiaTab::updateClock(bool probe) {
    const unsigned clock = clockMHz_;
    setMetric(clock_, "Clock", clock ? QStringLiteral("%1 MHz").arg(clock) : QStringLiteral("— MHz"));
    if (!liveButton_->isChecked()) return;
    if (probe && clock && voltageFailures_ < 2 && !voltageTool().isEmpty()) {
        readVoltage();
        if (voltageJob_ && !liveLabel_->text().isEmpty()) return;
    }
    const auto hits = vflive::candidates({readFreq_.constData(), size_t(readFreq_.size())}, clock);
    QVector<QPointF> points;
    for (int i : hits)
        points.append(QPointF(base_.at(i).x(), readFreq_.at(i)));
    vf_->setLivePoints(points);
    if (hits.empty()) {
        liveLabel_->setText(clock ? tr("%1 MHz · outside curve").arg(clock) : tr("Clock unavailable"));
        return;
    }
    const auto mv = [this](int i) { return QString::number(pointVoltages_.at(i) / 1000.0, 'f', 1); };
    liveLabel_->setText(hits.size() == 1
        ? tr("%1 MHz · estimated %2 mV").arg(clock).arg(mv(hits.front()))
        : tr("%1 MHz · estimated %2–%3 mV (%4 candidates)").arg(clock)
            .arg(mv(hits.front()), mv(hits.back())).arg(hits.size()));
}

void NvidiaTab::showCoverageHistory() {
    const auto history = vfcoverage::loadHistory(coverageHistoryPath());
    if (!history || history->isEmpty()) {
        QMessageBox::information(this, tr("V/F coverage history"), history
            ? tr("No saved V/F coverage sessions.") : tr("The V/F coverage history could not be read."));
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("vfCoverageHistory"));
    dialog.setWindowTitle(tr("V/F coverage history"));
    dialog.resize(680, 520);
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("Voltage is estimated from the last confirmed curve. Point shares can be compared for recordings of the same GPU and curve."));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *first = new QComboBox;
    auto *second = new QComboBox;
    first->setAccessibleName(tr("First recording"));
    second->setAccessibleName(tr("Second recording"));
    for (auto it = history->crbegin(); it != history->crend(); ++it) {
        const auto summary = tr("%1 · %2 samples · %3 points")
            .arg(it->started.toLocalTime().toString(Qt::ISODate))
            .arg(it->coverage.samples).arg(it->coverage.observedPoints());
        first->addItem(summary);
        second->addItem(summary);
    }
    second->setCurrentIndex(std::min(1, second->count() - 1));
    layout->addWidget(first);
    layout->addWidget(second);
    auto *output = new QPlainTextEdit;
    output->setReadOnly(true);
    layout->addWidget(output);
    const auto compare = [&] {
        const auto &a = history->at(history->size() - 1 - first->currentIndex());
        const auto &b = history->at(history->size() - 1 - second->currentIndex());
        const auto describe = [](const vfcoverage::Session &s) {
            const auto [lo, hi] = vfcoverage::estimatedRange(s);
            return tr("%1 samples · %2 points · estimated range %3–%4 mV").arg(s.coverage.samples)
                .arg(s.coverage.observedPoints()).arg(lo / 1000.0, 0, 'f', 1).arg(hi / 1000.0, 0, 'f', 1);
        };
        QStringList lines{describe(a), describe(b), QString()};
        if (!vfcoverage::comparable(a, b)) {
            lines << tr("The GPU or curve differs. Point shares cannot be compared.");
        } else {
            lines << tr("Estimated voltage · first recording share · second recording share");
            for (qsizetype i = 0; i < a.voltages.size(); ++i) {
                const int n = a.coverage.counts.at(i), m = b.coverage.counts.at(i);
                if (!n && !m) continue;
                lines << tr("Point %1 · %2 mV · %3% · %4%").arg(i).arg(a.voltages.at(i) / 1000.0, 0, 'f', 1)
                    .arg(100.0 * n / a.coverage.samples, 0, 'f', 1).arg(100.0 * m / b.coverage.samples, 0, 'f', 1);
            }
        }
        output->setPlainText(lines.join(QLatin1Char('\n')));
    };
    connect(first, &QComboBox::currentIndexChanged, &dialog, compare);
    connect(second, &QComboBox::currentIndexChanged, &dialog, compare);
    compare();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

// Child lifetime is scoped to this tab. Stop probing unsupported drivers
// until the next explicit activation. Never reuse mV from an older poll.
void NvidiaTab::readVoltage() {
    if (voltageJob_) return;
    auto *job = voltageJob_ = new QProcess(this);
    consolelog::watch(voltageJob_);
    const auto token = ++voltageToken_;
    QElapsedTimer started;
    started.start();
    auto finish = [this,job,started,token](bool ok) {
        if (job != voltageJob_ || token != voltageToken_) { job->deleteLater(); return; }
        if (!liveButton_->isChecked() || gpuUuid_.isEmpty() || !statusWorker_) {
            voltageJob_ = nullptr; job->deleteLater(); return;
        }
        const auto mv = vfshape::graphicsMillivolts(QString::fromLatin1(job->readAllStandardOutput()));
        if (!ok || started.elapsed() > 1500 || !mv) {
            voltageJob_ = nullptr;
            job->deleteLater();
            ++voltageFailures_;
            updateClock(false);
            return;
        }
        pendingVoltageMv_ = *mv;
        voltageStarted_ = started;
        const auto generation = statusGeneration_;
        auto *worker = statusWorker_;
        QMetaObject::invokeMethod(worker, [worker, generation, token] {
            worker->voltageClock(generation, token);
        }, Qt::QueuedConnection);
        // A driver query queued behind a slow sensor poll must not leave the
        // voltage measurement pending forever. Ignore its eventual stale reply.
        QTimer::singleShot(qMax(0, 1500 - int(started.elapsed())), this, [this, generation, token] {
            if (generation == statusGeneration_ && token == voltageToken_ && voltageJob_)
                finishVoltage(generation, token, 0);
        });
    };
    connect(job, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit && !code);
    });
    connect(job, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) finish(false);
    });
    QTimer::singleShot(1400, job, [job] { if (job->state() != QProcess::NotRunning) job->kill(); });
    job->start(voltageTool(), {"-i",gpuUuid_,"-q","-d","VOLTAGE"});
}

void NvidiaTab::finishVoltage(quint64 generation, quint64 token, unsigned mhz) {
    if (generation != statusGeneration_ || token != voltageToken_ || !voltageJob_) return;
    voltageJob_->deleteLater();
    voltageJob_ = nullptr;
    if (!liveButton_->isChecked()) return;
    if (!mhz || voltageStarted_.elapsed() > 1500) {
        ++voltageFailures_;
        updateClock(false);
        return;
    }
    voltageFailures_ = 0;
    clockMHz_ = mhz;
    setMetric(clock_, "Clock", QStringLiteral("%1 MHz").arg(mhz));
    vf_->setLivePoints({QPointF(pendingVoltageMv_, mhz)});
    liveLabel_->setText(tr("%1 MHz · measured %2 mV").arg(mhz).arg(pendingVoltageMv_,0,'f',1));
}

QString NvidiaTab::voltageTool() const {
    for (const auto &path : voltageTools_) if (QFileInfo(path).isExecutable()) return path;
    return {};
}

void NvidiaTab::probeClock() {
    if (clockJob_ || busy_ || !isVisible()) return;
    if (gpuUuid_.isEmpty()) { probeResult_->setText(tr("GPU unavailable")); return; }
    auto *job = clockJob_ = new QProcess(this);
    consolelog::watch(clockJob_);
    probeBtn_->setEnabled(false);
    probeResult_->setText(tr("Sampling…"));
    auto finish = [this,job](int code) {
        job->deleteLater();
        if (job != clockJob_) return;
        clockJob_ = nullptr;
        probeBtn_->setEnabled(true);
        probeResult_->setText(code == 3 ? tr("Clocks unstable · retry") : tr("CUDA measurement unavailable"));
        if (code) return;
        const auto output = job->readAllStandardOutput();
        const auto probe = vfshape::summarizeProbe(output);
        if (!probe.valid()) return;
        probeResult_->setText((probe.stretching() ? tr("Possible stretching · gap %1%") : tr("SM gap %1%"))
                              .arg(probe.median,0,'f',1));
        log(tr("Reported / effective SM clock (MHz), accepted samples") + "\n" +
            QString::fromLatin1(output.trimmed()));
    };
    connect(job, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit ? code : 2);
    });
    connect(job, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) finish(2);
    });
    QTimer::singleShot(10000, job, [job] { if (job->state() != QProcess::NotRunning) job->kill(); });
    job->start(QCoreApplication::applicationFilePath(), {"--vf-clock-probe", gpuUuid_});
}

// What tests and use have shown about curves of the GPU that was read.
QVector<uvplan::Evidence> NvidiaTab::evidence() const {
    if (base_.isEmpty() || readGpuDevice_.isEmpty()) return {};
    return uvevidence::collect({base_, pointIds_, readGpuDevice_.value("pci").toString(), readGpuName_, readGpuDevice_,evidenceReadback_}, evidenceSources_);
}

// Undervolt planner: the result is a draft, like an edit by hand. Validate and Apply stay separate steps.
void NvidiaTab::planUndervolt() {
    if (busy_ || !curveReadbackValid_ || base_.isEmpty() || !unlock::Manager::instance().unlocked()) {
        log(tr("Unlock editing and read the GPU curve first."));
        return;
    }
    const auto base = base_;
    const auto volts = pointVoltages_;
    const auto ids = pointIds_;
    const auto gpu = readGpuDevice_;
    const auto draft = curveDraft();
    const int n = int(base.size());
    if (n != volts.size() || n != ids.size() || coreStart() >= n) return;
    UndervoltDialog::Input in;
    in.base = base;
    in.volts = volts;
    for (int i = 0; i < n; ++i) in.readback.append(QPointF(base[i].x(), readFreq_.value(i, int(base[i].y()))));
    in.start = coreStart();
    in.maxOffset = maxOffset_;
    // Open where the draft stands: its flat top, else the core cap, else the selected point's stock clock, else the
    // clock the planner held last.
    const auto selected = vf_->selection();
    const int kept = QSettings(nvStatePath(), QSettings::IniFormat).value(QStringLiteral("planner_clock_mhz"), 0).toInt();
    in.clock = flatFrom_ >= 0 ? flatMhz_ : coreCapSpin_->value() >= 210 ? coreCapSpin_->value()
        : !selected.isEmpty() ? int(base[*std::max_element(selected.cbegin(), selected.cend())].y())
        : kept > 0 ? kept : uvplan::goalClock(base, in.start, uvplan::Goal::Balanced);
    in.draftPoint = flatFrom_;
    in.evidence = evidence();
    const auto written = curvehistory::current(QStringLiteral("gpu"), evidenceSources_).value(QStringLiteral("values"));
    if (written.isObject()) in.applied = uvplan::curveOf(written.toObject(), base, ids).value_or(QVector<QPointF>());
    in.canTest = isSignalConnected(QMetaMethod::fromSignal(&NvidiaTab::gpuTestRequested));

    UndervoltDialog dlg(in, this);
    const bool accepted = dlg.exec() == QDialog::Accepted;
    if (dlg.testWanted()) { Q_EMIT gpuTestRequested(); return; }
    if (!accepted || dlg.curve().size() != n) return;
    const auto step = dlg.step();
    if (busy_ || !unlock::Manager::instance().unlocked() || !curveReadbackValid_ ||
        base != base_ || ids != pointIds_ || gpu != readGpuDevice_ || volts != pointVoltages_ || draft != curveDraft()) {
        log(tr("Curve changed. Open the planner again."));
        return;
    }
    QSettings(nvStatePath(), QSettings::IniFormat).setValue(QStringLiteral("planner_clock_mhz"), dlg.clock());
    rememberCurveEdit();
    for (int i = 0; i < n; ++i) setOffsetClamped(i, int(dlg.curve()[i].y() - base[i].y()));
    // A flat top is sent as a flatten with its cap; a curve that boosts on is only its points, without a cap.
    const bool stop = dlg.top() == uvplan::Top::Stop;
    if (stop) startFlatten(step.point, dlg.clock());
    else { flatFrom_ = -1; flatMhz_ = 0; showCap(0); }
    curveModified_ = true;
    updateCoreOffsetUi();
    recompute();
    log(tr("Plan copied to the draft: %1 MHz at %2 mV. Validate it, then apply.").arg(dlg.clock()).arg(volts[step.point] / 1000.));
}

#include "nvidiatab.moc"
