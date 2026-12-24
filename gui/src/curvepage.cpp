#include "pageparts.h"
#include "curvepage.h"
#include "glyphs.h"
#include "curvevalues.h"
#include "charts.h"
#include "outputtables.h"
#include "memtestbox.h"
#include "cpustressbox.h"
#include "gpustressbox.h"
#include "lazywidget.h"
#include "privileged.h"
#include "operationevents.h"
#include "sysinfo.h"
#include "experimentalui.h"
#include <QTabWidget>
#include "theme.h"
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QScrollArea>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

static const char *JOURNAL = "/var/lib/centurion/oc-journal.jsonl";
static const char *EXPOSURE = "/var/lib/centurion/exposure.json";
static constexpr qint64 EVENT_SLACK_S = 60;      // an error logged just after the interval still counts for it
static constexpr qint64 RESET_BURST_MS = 60000;  // errors come in bursts: one reset per minute at most

static QSettings guiIni() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"),
                     QSettings::IniFormat);
}

static QString bootId() {
    QFile f(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
}

static bool nvidiaUsable();  // defined below, with the guard that uses it

/// The power state of the NVIDIA display-class function on the PCI bus; nullopt without one (same directory listing
/// as nvidiaUsable: no GPU wake-up).
static std::optional<QByteArray> nvidiaPower() {
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        auto rd = [&](const char *f) { QFile x(d.filePath(e) + '/' + QLatin1String(f)); return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray(); };
        if (rd("vendor") == "0x10de" && rd("class").startsWith("0x03")) return rd("power/runtime_status");
    }
    return std::nullopt;
}
/// The GPU test is held back while an NVIDIA GPU is there but unusable; machines with only AMD / Intel GPUs are not held back.
static bool nvidiaOnBus() { return nvidiaPower().has_value(); }
static bool nvidiaAsleep() { return nvidiaPower() == QByteArray("suspended"); }

static QString groupOf(const QString &kind) { return kind == QLatin1String("gpu_curve") ? QStringLiteral("gpu") : QStringLiteral("cpu"); }

struct Rec { qint64 t; QString boot, group, state, kind, fp; QJsonValue values; };

static QList<Rec> journal() {
    QList<Rec> out;
    QFile f(QString::fromLatin1(JOURNAL));
    if (!f.open(QIODevice::ReadOnly) || f.size() > (1 << 20)) return out;
    for (const QByteArray &l : f.readAll().split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(l).object();
        if (o.isEmpty()) continue;
        QString st = o.value("state").toString();
        if (st == QLatin1String("reset")) st = QStringLiteral("stock");
        // fp / values: written by newer helpers (the values themselves; equal names with other values differ in fp).
        QString fp = o.value("fp").toString();
        if (fp.size() != 8 || st == QLatin1String("stock")) fp.clear();
        out.append({o.value("t").toInteger(), o.value("boot").toString(), groupOf(o.value("kind").toString()), st,
                    o.value("kind").toString(), fp, o.value("values")});
    }
    std::stable_sort(out.begin(), out.end(), [](const Rec &a, const Rec &b) { return a.t < b.t; });
    return out;
}

QJsonObject CurvePage::currentCurve(const QString &group) {
    const QString boot = bootId();
    QJsonObject out{{"state", QStringLiteral("stock")}};
    for (const Rec &r : journal()) if (r.boot == boot && r.group == group) {
        out = QJsonObject{{"state", r.state}, {"kind", r.kind}};
        if (!r.fp.isEmpty()) out["fp"] = r.fp;
        if (!r.values.isUndefined() && !r.values.isNull()) out["values"] = r.values;
    }
    return out;
}

QString CurvePage::currentState(const QString &group) {
    const QString boot = bootId();
    QString st = QStringLiteral("stock");
    for (const Rec &r : journal()) if (r.boot == boot && r.group == group) st = r.state;
    return st;
}

enum { KEY = Qt::UserRole, KIND, VALUES };  // table_ rows: "group|state|fp", the journal's kind and values

static QString profileOf(const QString &state) {
    return state.startsWith(QLatin1String("profile:")) ? state.mid(8) : QString();
}

static QString pretty(const QString &state) {
    if (state.startsWith(QLatin1String("profile:"))) return "'" + state.mid(8) + "'";
    if (state == QLatin1String("custom")) return CurvePage::tr("unsaved edits (Apply in the tab)");
    if (state == QLatin1String("stock")) return CurvePage::tr("stock");
    return state;
}

CurvePage::CurvePage(QWidget *parent) : QWidget(parent) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(8, 6, 8, 6);
    outer->setSpacing(6);
    // Experimental: the history and the three tests are pages of one tab row, each with the full height.
    auto *tests = new QTabWidget;
    auto *root = outer;
    if (theme::experimentalEnabled()) {
        tests->setDocumentMode(!theme::experimentalEnabled());
        auto *history = new QWidget;
        root = new QVBoxLayout(history);
        root->setContentsMargins(0, theme::GAP_S, 0, 0);
        root->setSpacing(6);
        tests->addTab(history, tr("Curve History"));
        outer->addWidget(tests);
    }
    auto *intro = new QLabel(tr("Each curve the tabs, scenes or game hooks applied, against the kernel errors logged while it was in effect "
        "(Monitor page's saved log). GPU curve ↔ NVIDIA Xid / GSP / D3cold; CPU curve ↔ machine checks and lockups. "
        "A curve that collects errors much faster than stock is the first thing to back off."));
    intro->setWordWrap(true);
    intro->setProperty("tone", "muted");
    root->addWidget(intro);

    table_ = new QTreeWidget;
    table_->setColumnCount(6);
    table_->setHeaderLabels({tr("Curve"), tr("State"), tr("In Effect"), tr("Errors"),
                             tr("Per 10 h"), tr("Last error")});
    table_->setRootIsDecorated(false);
    table_->setAlternatingRowColors(true);
    for (int i = 0; i < 5; ++i) table_->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    table_->header()->setStretchLastSection(true);
    connect(table_, &QTreeWidget::currentItemChanged, this, &CurvePage::showCurve);
    detail_ = new QGroupBox(tr("Selected Curve"));
    glyphs::title(detail_, "curve");
    auto *detail = new QVBoxLayout(detail_);
    detailText_ = new QLabel;
    detailText_->setWordWrap(true);
    detailText_->setTextFormat(Qt::PlainText);
    detailText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detail->addWidget(detailText_);
    vfChart_ = new LineChart;
    vfChart_->setAccessibleName(tr("Offset of each V/F point"));
    detail->addWidget(vfChart_, 2);
    coreChart_ = new BarChart;
    coreChart_->setAccessibleName(tr("Offset of each core"));
    detail->addWidget(coreChart_, 2);
    detailValues_ = new outputtables::View;
    detail->addWidget(detailValues_, 3);
    auto *split = new QHBoxLayout;
    if (theme::experimentalEnabled()) {
        // Two cards of one width: the list, and what is chosen in it.
        auto *list = new QGroupBox(tr("Recorded Curves"));
        glyphs::title(list, "history");
        auto *inside = new QVBoxLayout(list);
        table_->setObjectName(QStringLiteral("flatTree"));
        inside->addWidget(table_);
        for (QGroupBox *half : {list, detail_}) {
            half->setMinimumWidth(1);
            split->addWidget(half, 1);
        }
        split->setSpacing(theme::GAP_M);
        detailText_->setAlignment(Qt::AlignCenter);
        for (int i = 2; i < 6; ++i) table_->headerItem()->setTextAlignment(i, Qt::AlignCenter);
        table_->header()->setStretchLastSection(false);
        table_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        table_->header()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
        vfChart_->setMinimumHeight(180);
    } else {
        split->addWidget(table_, 3);
        split->addWidget(detail_, 2);
    }
    root->addLayout(split, 1);
    note_ = new QLabel;
    note_->setWordWrap(true);
    note_->setTextFormat(Qt::RichText);
    root->addWidget(note_);

    gpuReset_ = new QCheckBox(tr("Take the GPU curve back to stock after an Xid while one is applied"));
    gpuReset_->setToolTip(tr("Xid 13/31/43/61/62/69/109/119/120 while a GPU curve is in effect: the curve is reset at once\n"
                                         "(not after Xid 79 / 154 — the card is gone then and the driver must not be touched)."));
    cpuReset_ = new QCheckBox(tr("Take the CPU curve back to stock after a machine check or lockup while one is applied"));
    gpuReset_->setChecked(guiIni().value("guard/gpu_reset", false).toBool());
    cpuReset_->setChecked(guiIni().value("guard/cpu_reset", false).toBool());
    connect(gpuReset_, &QCheckBox::toggled, this, [](bool on) { guiIni().setValue("guard/gpu_reset", on); });
    connect(cpuReset_, &QCheckBox::toggled, this, [](bool on) { guiIni().setValue("guard/cpu_reset", on); });
    root->addWidget(gpuReset_);
    root->addWidget(cpuReset_);
    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("<span style='color:%1'>Without these ticked, such an error only raises a notification naming the curve.</span>").arg(theme::MUTED)), 1);
    auto *bRefresh = new QPushButton(tr("Refresh"));
    glyphs::button(bRefresh, "sync");
    connect(bRefresh, &QPushButton::clicked, this, &CurvePage::recompute);
    row->addWidget(bRefresh);
    root->addLayout(row);
    tests->setIconSize(QSize(18, 18));
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        centred({intro, note_});
        glyphs::button(bRefresh, "sync");
        // What an unticked switch does is said by the switch itself.
        const QString off = tr("Off: such an error only raises a notification naming the curve.");
        delete row->itemAt(0)->widget();
        for (const auto &[box, brief] : {std::pair{gpuReset_, tr("GPU curve back to stock after an Xid")},
                                         std::pair{cpuReset_, tr("CPU curve back to stock after a machine check")}}) {
            box->setAccessibleName(box->text());
            box->setToolTip((box->toolTip().isEmpty() ? box->text() : box->text() + QLatin1Char('\n') + box->toolTip()) + QLatin1Char('\n') + off);
            box->setText(brief);
        }
        root->insertWidget(root->indexOf(note_) + 1, intro);
        finish(root, new ActionBar(gpuReset_, primary(bRefresh), cpuReset_));
    }
    if (!theme::experimentalEnabled()) root->addWidget(tests, 1);
    const auto cpuBox = [this]() -> QWidget * {
        cpuTest_ = new CpuStressBox;
        cpuTest_->setKernelLog(kernelLive_);
        connect(cpuTest_, &CpuStressBox::alert, this, &CurvePage::alert);
        return cpuTest_;
    };
    const auto gpuBox = [this]() -> QWidget * {
        gpuTest_ = new GpuStressBox;
        gpuTest_->setKernelLog(kernelLive_);
        connect(gpuTest_, &GpuStressBox::alert, this, &CurvePage::alert);
        connect(gpuTest_, &GpuStressBox::probeRequested, this, [this] { refreshGpuTest(true); });
        return gpuTest_;
    };
    const auto memoryBox = [this]() -> QWidget * {
        memTest_ = new MemTestBox;
        memTest_->setKernelLog(kernelLive_);
        connect(memTest_, &MemTestBox::alert, this, &CurvePage::alert);
        return memTest_;
    };
    QWidget *cpuPage = nullptr;
    LazyWidget *gpuPage = nullptr;  // where the GPU test is
    if (theme::experimentalEnabled()) {
        gpuPage = new LazyWidget([this, cpuBox, gpuBox, memoryBox] {
            auto *cards = new experimentalui::ColumnBox(theme::GAP_S);
            for (QWidget *box : {cpuBox(), gpuBox(), memoryBox()}) cards->addPart(box);
            cpuTest_->setEnabled(!privileged::coSearchActive());
            return testsPage(cards);
        });
        tests->addTab(gpuPage, tr("Stability Tests"));
        glyphs::tabs(tests, {"curve", "load"});
    } else {
        cpuPage = new LazyWidget(cpuBox);
        tests->addTab(cpuPage, experimentalui::navigationIcon(sysinfo::isIntel() ? "Intel Undervolt" : "Ryzen Curve"), CpuStressBox::tr("CPU Test"));
        gpuPage = new LazyWidget(gpuBox);
        tests->addTab(gpuPage, experimentalui::navigationIcon(nvidiaOnBus() ? "NVIDIA Curve" : "GPU"), GpuStressBox::tr("GPU Test"));
        tests->addTab(new LazyWidget(memoryBox), experimentalui::navigationIcon("Memory"), MemTestBox::tr("Memory Test"));
    }
    gpuPage->installEventFilter(this);
    auto syncSearch = [this, tests, cpuPage] {
        const bool searching = privileged::coSearchActive();
        const QString reason = searching ? privileged::coSearchUnavailable() : QString();
        if (cpuPage) {
            tests->setTabEnabled(tests->indexOf(cpuPage), !searching);
            tests->setTabToolTip(tests->indexOf(cpuPage), reason);
        } else if (cpuTest_) {
            cpuTest_->setEnabled(!searching);
            cpuTest_->setToolTip(reason);
        }
        cpuReset_->setEnabled(!searching);
        cpuReset_->setToolTip(reason);
    };
    connect(&operations::events(), &operations::Events::changed, this, syncSearch);
    syncSearch();
}

// Experimental: the three tests as equal cards over one table of all their results.
QWidget *CurvePage::testsPage(QWidget *cards) {
    auto *body = new QWidget;
    auto *page = new QVBoxLayout(body);
    page->setContentsMargins(0, theme::GAP_S, 0, 0);  // the same air under the tabs as the history has
    page->setSpacing(theme::GAP_S);
    page->addWidget(cards);
    auto *group = new QGroupBox(tr("Test Results"));
    glyphs::title(group, "checklist");
    auto *box = new QVBoxLayout(group);
    testResults_ = new QTreeWidget;
    testResults_->setAccessibleName(tr("Test Results"));
    testResults_->setHeaderLabels({tr("Date"), tr("Part"), tr("Test"), tr("Duration"), tr("Errors"), tr("Result"),
                                   tr("Curve or Timings in Effect")});
    testResults_->setRootIsDecorated(false);
    testResults_->setAlternatingRowColors(true);
    testResults_->setMinimumHeight(fontMetrics().height() * 8);
    testResults_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    box->addWidget(testResults_);
    page->addWidget(group, 1);
    connect(cpuTest_, &CpuStressBox::resultsChanged, this, &CurvePage::fillTests);
    connect(gpuTest_, &GpuStressBox::resultsChanged, this, &CurvePage::fillTests);
    connect(memTest_, &MemTestBox::resultsChanged, this, &CurvePage::fillTests);
    fillTests();
    auto *scroll = new QScrollArea;  // the cards stand one under the other in a narrow window
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(body);
    return scroll;
}

void CurvePage::fillTests() {
    // The columns of each test's own list that go into: duration, errors, result, curve. -1: it has none.
    struct Source { const QTreeWidget *list; QString part; int columns[4]; };
    const Source sources[] = {{cpuTest_->results(), tr("CPU"), {2, 3, 4, 6}},
                              {gpuTest_->results(), tr("GPU"), {4, 6, 7, 8}},
                              {memTest_->results(), tr("Memory"), {3, -1, 4, 5}}};
    QList<QTreeWidgetItem *> rows;
    for (const Source &source : sources) {
        for (int i = 0; source.list && i < source.list->topLevelItemCount(); ++i) {
            const QTreeWidgetItem *from = source.list->topLevelItem(i);
            QStringList test{from->text(1)};
            QString tip = from->toolTip(1);
            if (source.list == cpuTest_->results()) {
                if (from->text(5) != QLatin1String("-")) { test << from->text(5); tip += QLatin1Char('\n') + from->toolTip(5); }
            } else if (source.list == gpuTest_->results()) {
                if (from->text(3) != QLatin1String("-")) test << from->text(3);
                test << tr("%1 passes").arg(from->text(5)) << from->text(2);
            } else {
                test << from->text(2);
            }
            auto *row = new QTreeWidgetItem({from->text(0), source.part, test.join(QStringLiteral(" · "))});
            row->setToolTip(2, tip.trimmed());
            for (int c = 0; c < 4; ++c) {
                const int column = source.columns[c];
                row->setText(3 + c, column < 0 ? QStringLiteral("-") : from->text(column));
                if (column >= 0) row->setToolTip(3 + c, from->toolTip(column));
            }
            row->setForeground(5, from->foreground(source.columns[2]));
            rows.append(row);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto *a, const auto *b) { return a->text(0) > b->text(0); });
    testResults_->clear();
    testResults_->addTopLevelItems(rows);
}

void CurvePage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    recompute();
}

bool CurvePage::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Show) {
        static_cast<LazyWidget *>(watched)->content();  // only the GPU test's placeholder is watched
        refreshGpuTest(!theme::experimentalEnabled());  // Classic: a page of its own, opened for the GPU
    }
    return QWidget::eventFilter(watched, event);
}

void CurvePage::refreshGpuTest(bool wake) {
    gpuTest_->refresh(nvidiaOnBus() && !nvidiaUsable(), !wake && nvidiaAsleep());
}

namespace {
struct Boot { QString id; qint64 start = 0, end = 0; };
struct Interval { QString group, state, boot8, key; qint64 from, to; };
struct Stat { double hours = 0; int errors = 0; QString last; qint64 lastT = 0; QString state, fp, kind; QJsonValue values; };
}

void CurvePage::recompute() {
    const QList<Rec> recs = journal();
    const QString cur = bootId();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    // Boots: centurion-boot-guard's record, completed by the journal for boots it did not see.
    QMap<QString, Boot> boots;
    {
        QFile f(QString::fromLatin1(EXPOSURE));
        if (f.open(QIODevice::ReadOnly) && f.size() < (4 << 20)) {
            for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object().value("boots").toArray()) {
                const QJsonObject b = v.toObject();
                Boot x{b.value("boot").toString(), b.value("start").toInteger(), b.value("end").toInteger()};
                if (!x.id.isEmpty()) boots.insert(x.id, x);
            }
        }
    }
    for (const Rec &r : recs) {
        Boot &b = boots[r.boot];
        if (b.id.isEmpty()) { b.id = r.boot; b.start = r.t; }
        b.start = std::min(b.start, r.t);
        if (!b.end || b.end < r.t) b.end = std::max(b.end, r.t);
    }
    if (boots.contains(cur)) boots[cur].end = now;
    // A boot that died without its end: until the next boot started (a lower bound for its last state).
    QList<Boot> order = boots.values();
    std::sort(order.begin(), order.end(), [](const Boot &a, const Boot &b) { return a.start < b.start; });
    for (int i = 0; i + 1 < order.size(); ++i)
        if (order[i].end <= order[i].start) order[i].end = order[i + 1].start;

    QList<Interval> iv;
    QMap<QString, Stat> stats;  // "group|state|fp": the same name with other values is another curve
    for (const Boot &b : order) {
        if (b.end <= b.start) continue;
        for (const char *gc : {"gpu", "cpu"}) {
            const QString g = QLatin1String(gc);
            Rec cur{0, b.id, g, QStringLiteral("stock"), QString(), QString(), QJsonValue()};
            qint64 from = b.start;
            auto close = [&](qint64 to) {
                if (to <= from) return;
                const QString key = g + '|' + cur.state + '|' + cur.fp;
                iv.append({g, cur.state, b.id.left(8), key, from, to});
                Stat &st = stats[key];
                st.hours += (to - from) / 3600.0;
                st.state = cur.state; st.fp = cur.fp; st.kind = cur.kind;
                if (!cur.values.isUndefined() && !cur.values.isNull()) st.values = cur.values;
            };
            for (const Rec &r : recs) {
                if (r.boot != b.id || r.group != g || r.t < b.start) continue;
                close(r.t);
                cur = r;
                from = r.t;
            }
            close(b.end);
        }
    }

    // Errors from the saved kernel-error log (Monitor page).
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    static const QRegularExpression re(QStringLiteral("^(\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d)\\s+boot=(\\S+) seq=\\d+\\s+\\S+\\s+(\\S+)\\s+(.*?)\\s+\\|"));
    int unmatched = 0;
    for (const QString &name : {QStringLiteral("health.log.1"), QStringLiteral("health.log")}) {
        QFile f(dir + QStringLiteral("/centurion/") + name);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        while (!f.atEnd()) {
            const QRegularExpressionMatch m = re.match(QString::fromUtf8(f.readLine()));
            if (!m.hasMatch()) continue;
            const QString kind = m.captured(3).toUpper(), title = m.captured(4);
            QString g;
            if (kind == QLatin1String("XID")) {
                if (title.startsWith(QLatin1String("Xid 154")) || title.startsWith(QLatin1String("Xid 45:"))) continue;
                g = QStringLiteral("gpu");
            } else if (kind == QLatin1String("GSP") || kind == QLatin1String("D3COLD")) g = QStringLiteral("gpu");
            else if (kind == QLatin1String("MCE") || kind == QLatin1String("LOCKUP")) g = QStringLiteral("cpu");
            else continue;
            const qint64 t = QDateTime::fromString(m.captured(1), QStringLiteral("yyyy-MM-dd HH:mm:ss")).toSecsSinceEpoch();
            const QString b8 = m.captured(2);
            const Interval *hit = nullptr;
            for (const Interval &x : std::as_const(iv))
                if (x.group == g && x.boot8 == b8 && t >= x.from && t <= x.to + EVENT_SLACK_S) hit = &x;
            if (!hit) { ++unmatched; continue; }
            Stat &s = stats[hit->key];
            ++s.errors;
            if (t >= s.lastT) { s.lastT = t; s.last = m.captured(1) + QStringLiteral("  ") + title.left(60); }
        }
    }

    const QString selected = table_->currentItem() ? table_->currentItem()->data(0, KEY).toString() : QString();
    table_->clear();
    const bool cpuIntel = sysinfo::isIntel();
    QHash<QString, QString> inEffect;  // group -> key
    for (const QString &g : {QStringLiteral("gpu"), QStringLiteral("cpu")}) {
        const QJsonObject now = currentCurve(g);
        inEffect.insert(g, g + QLatin1Char('|') + now.value("state").toString() + QLatin1Char('|') + now.value("fp").toString());
    }
    for (auto it = stats.cbegin(); it != stats.cend(); ++it) {
        const QString g = it.key().section('|', 0, 0);
        const Stat &s = it.value();
        const QString state = s.state;
        if (s.hours < 0.01 && !s.errors) continue;
        const double rate = s.hours > 0 ? s.errors / s.hours * 10 : 0;
        auto *item = new QTreeWidgetItem({g == QLatin1String("gpu") ? tr("GPU (NVIDIA)") : cpuIntel ? tr("CPU (undervolt)") : tr("CPU (Curve Optimizer)"),
                                          curvevalues::label(pretty(state), s.fp), QStringLiteral("%1 h").arg(s.hours, 0, 'f', s.hours < 10 ? 1 : 0),
                                          QString::number(s.errors), s.hours >= 0.5 ? QString::number(rate, 'f', 2) : QStringLiteral("—"), s.last});
        // Worse than stock of the same curve by a clear margin: highlighted.
        const Stat stock = stats.value(g + QStringLiteral("|stock|"));
        const double stockRate = stock.hours > 0 ? stock.errors / stock.hours * 10 : 0;
        if (state != QLatin1String("stock") && s.errors >= 2 && s.hours >= 0.5 && rate > std::max(0.2, 2 * stockRate))
            for (int i = 0; i < 6; ++i) item->setForeground(i, QColor(QLatin1String(theme::WARN)));
        if (theme::experimentalEnabled()) {
            for (int i = 2; i < 6; ++i) item->setTextAlignment(i, Qt::AlignCenter);
            for (int i = 0; i < 6; ++i) if (i < 2 || i == 5) item->setToolTip(i, item->text(i));
            // The one in effect now stands out: it is the one a new error counts against.
            if (it.key() == inEffect.value(g)) {
                QFont strong = table_->font();
                strong.setBold(true);
                for (int i = 0; i < 6; ++i) item->setFont(i, strong);
                item->setText(1, tr("%1 · in effect now").arg(item->text(1)));
            }
        }
        // The values that were written (newer journal lines): which core had which offset while the errors came.
        item->setData(0, KEY, it.key());
        item->setData(0, KIND, s.kind);
        item->setData(0, VALUES, s.values);
        table_->addTopLevelItem(item);
        if (it.key() == selected) table_->setCurrentItem(item);
    }
    // Nothing chosen yet: the curve in effect, else the first curve whose values are known.
    for (int i = 0; theme::experimentalEnabled() && !table_->currentItem() && i < table_->topLevelItemCount(); ++i) {
        auto *item = table_->topLevelItem(i);
        if (item->font(0).bold() && item->data(0, VALUES).toJsonValue().isObject()) table_->setCurrentItem(item);
    }
    for (int i = 0; !table_->currentItem() && i < table_->topLevelItemCount(); ++i)
        if (table_->topLevelItem(i)->data(0, VALUES).toJsonValue().isObject()) table_->setCurrentItem(table_->topLevelItem(i));
    showCurve();
    if (!table_->topLevelItemCount())
        table_->addTopLevelItem(new QTreeWidgetItem({tr("No curve history yet — it starts with the first curve applied after this update."),
                                                     QString(), QString(), QString(), QString(), QString()}));
    QString summary = tr("Now: GPU curve %1 · CPU curve %2").arg(pretty(currentState("gpu")).toHtmlEscaped(), pretty(currentState("cpu")).toHtmlEscaped());
    if (unmatched) summary += QStringLiteral(" · ") + tr("%n older error(s) outside the recorded curve history", nullptr, unmatched);
    note_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::MUTED), summary));
}

// The values of the selected row: a chart for the shape, a table to read and copy the numbers from.
void CurvePage::showCurve() {
    using outputtables::Table;
    const QTreeWidgetItem *item = table_->currentItem();
    const QString key = item ? item->data(0, KEY).toString() : QString();
    detail_->setVisible(!key.isEmpty());
    if (key.isEmpty()) return;
    const QString kind = item->data(0, KIND).toString();
    const QJsonValue recorded = item->data(0, VALUES).toJsonValue();
    const QJsonObject values = recorded.toObject();
    QString text = tr("%1 · %2\nIn effect %3 · %4 error(s)").arg(item->text(0), item->text(1), item->text(2), item->text(3));

    QVector<LineChart::Point> vf;
    QVector<BarChart::Bar> cores;
    Table points{tr("V/F points"), {tr("Point"), tr("Offset (MHz)")}, {}}, perCore{tr("Cores"), {tr("Core"), tr("Offset")}, {}},
        others{tr("Other settings"), {tr("Setting"), tr("Value")}, {}};
    if (kind == QLatin1String("cpu_co")) {
        for (const QString &line : curvevalues::lines(kind, recorded)) {
            const QString name = line.section(QLatin1String(": "), 0, 0), offset = line.section(QLatin1String(": "), 1);
            perCore.rows.append({{name, offset}, -1, false});
            cores.append({name, offset.toDouble(), offset});
        }
    } else {
        for (auto it = values.begin(); it != values.end(); ++it) {
            const auto curve = curvevalues::vfPoints(it.value());
            for (const auto &[point, mhz] : curve) {
                const QString offset = curvevalues::megahertz(mhz);
                points.rows.append({{QString::number(point), offset}, -1, false});
                vf.append({double(point), mhz, tr("Point %1: %2 MHz").arg(point).arg(offset)});
            }
            if (curve.isEmpty()) others.rows.append({{curvevalues::caption(it.key()), curvevalues::number(it.value())}, -1, false});
        }
    }
    QList<Table> tables;
    for (const Table &t : {points, perCore, others}) if (!t.rows.isEmpty()) tables.append(t);
    if (tables.isEmpty())
        text += QLatin1String("\n\n") + (key.endsWith(QLatin1String("|stock|")) ? tr("Stock: no offsets.")
            : tr("Recorded before Centurion kept the values of each curve: only the name is known."));
    detailText_->setText(text);
    vfChart_->setVisible(!vf.isEmpty());
    vfChart_->setPoints(vf, QStringLiteral("MHz"), QStringLiteral("offset_mhz"));
    coreChart_->setVisible(cores.size() > 1);
    coreChart_->setBars(cores);
    detailValues_->setVisible(!tables.isEmpty());
    detailValues_->setTables(tables);
    static_cast<QVBoxLayout *>(detail_->layout())->setAlignment(detailText_, tables.isEmpty() ? Qt::AlignTop : Qt::Alignment());
}

static bool nvidiaUsable() {
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        auto rd = [&](const char *f) { QFile x(d.filePath(e) + '/' + QLatin1String(f)); return x.open(QIODevice::ReadOnly) ? x.readAll().trimmed() : QByteArray(); };
        if (rd("vendor") == "0x10de" && rd("class").startsWith("0x03") && QFileInfo::exists(d.filePath(e) + QStringLiteral("/driver"))
            && rd("power/runtime_status") != "error")
            return !QDir(QStringLiteral("/proc/driver/nvidia/gpus")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();
    }
    return false;
}

void CurvePage::resetGpuCurve(const QString &title) {
    const QString st = currentState(QStringLiteral("gpu"));
    if (st == QLatin1String("stock")) return;
    lastGpuReset_ = QDateTime::currentMSecsSinceEpoch();
    privileged::run(privileged::helperPath(QStringLiteral("nvcurve-root-helper")), QJsonObject{{"op", "reset_gpu_curve"}}, this,
                    [this, title, st](const privileged::Result &r) {
                        if (r.ok()) Q_EMIT curveReset(QStringLiteral("gpu"), profileOf(st), title + QStringLiteral("\nGPU curve reset to stock."));
                        else Q_EMIT alert(tr("GPU curve guard"), tr("Could not reset the GPU curve: ") + r.message());
                        if (isVisible()) recompute();
                    }, 120000);
}

void CurvePage::setKernelLog(bool live) {
    kernelLive_ = live;
    if (memTest_) memTest_->setKernelLog(live);
    if (gpuTest_) gpuTest_->setKernelLog(live);
    if (cpuTest_) cpuTest_->setKernelLog(live);
}

void CurvePage::onFault(const QJsonObject &e) {
    if (memTest_) memTest_->onFault(e);
    if (gpuTest_) gpuTest_->onFault(e);
    if (cpuTest_) cpuTest_->onFault(e);
    const QString kind = e.value("kind").toString();
    const QString title = e.value("title").toString();
    if (kind == QLatin1String("xid")) {
        const int code = e.value("code").toInt();
        static const QList<int> curveLike{13, 31, 43, 61, 62, 69, 79, 109, 119, 120};
        if (!curveLike.contains(code)) return;
        const QString st = currentState("gpu");
        if (st == QLatin1String("stock")) return;
        QString msg = title + tr("\nGPU curve in effect: ") + pretty(st) + '.';
        const bool gone = code == 79;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (gpuReset_->isChecked() && !gone && nowMs - lastGpuReset_ > RESET_BURST_MS && nvidiaUsable()) {
            resetGpuCurve(title);
            msg += tr(" Resetting it to stock…");
        } else if (gone) {
            msg += tr(" The card fell off the bus: reboot (the curve is gone with it).");
        }
        Q_EMIT alert(tr("GPU curve suspect"), msg);
    } else if (kind == QLatin1String("mce") || kind == QLatin1String("lockup")) {
        const QString st = currentState("cpu");
        if (st == QLatin1String("stock")) return;
        QString msg = title + tr("\nCPU curve in effect: ") + pretty(st) + '.';
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (!privileged::coSearchActive() && cpuReset_->isChecked() && nowMs - lastCpuReset_ > RESET_BURST_MS) {
            lastCpuReset_ = nowMs;
            const bool intel = sysinfo::isIntel();
            privileged::run(privileged::helperPath(intel ? QStringLiteral("intel-uv-helper") : QStringLiteral("ryzen-co-helper")),
                            QJsonObject{{"op", "reset"}}, this,
                            [this, st](const privileged::Result &r) {
                                if (r.ok()) Q_EMIT curveReset(QStringLiteral("cpu"), profileOf(st), tr("CPU curve reset to stock."));
                                else Q_EMIT alert(tr("CPU curve guard"), tr("Could not reset the CPU curve: ") + r.message());
                                if (isVisible()) recompute();
                            }, 120000);
            msg += tr(" Resetting it to stock…");
        }
        Q_EMIT alert(tr("CPU curve suspect"), msg);
    } else {
        return;
    }
    if (isVisible()) recompute();
}
