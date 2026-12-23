#include "lighting.h"
#include "consolelog.h"
#include "lightingaccess.h"
#include "simulationguard.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QTimer>
#include <algorithm>
#include <initializer_list>
#include <memory>
#include <optional>
#include <functional>
#include <utility>

namespace lighting {

static constexpr int DIRECT_TIMEOUT_MS = 15000;

/// Longest Feature report an interface's HID report descriptor declares, with
/// the report-ID byte (same walk as centurion-spectrum's max_feature_report_len).
static int maxFeatureReportLen(const QByteArray &d) {
    struct St { quint32 size, count; quint8 id; };
    quint32 size = 0, count = 0;
    quint8 id = 0;
    QList<St> stack;
    QHash<quint8, quint64> bits;
    for (qsizetype i = 0; i < d.size();) {
        const quint8 b = quint8(d[i]);
        if (b == 0xFE) {  // long item
            if (i + 1 >= d.size()) return -1;
            i += 3 + quint8(d[i + 1]);
            continue;
        }
        static const int LEN[] = {0, 1, 2, 4};
        const int n = LEN[b & 3];
        if (i + 1 + n > d.size()) return -1;
        quint32 v = 0;
        for (int k = n - 1; k >= 0; --k) v = (v << 8) | quint8(d[i + 1 + k]);
        switch (b & 0xFC) {
        case 0x74: size = v; break;
        case 0x94: count = v; break;
        case 0x84: id = quint8(v); break;
        case 0xA4: stack.append({size, count, id}); break;
        case 0xB4: { if (stack.isEmpty()) return -1; const St s = stack.takeLast(); size = s.size; count = s.count; id = s.id; break; }
        case 0xB0: bits[id] += quint64(size) * count; break;
        default: break;
        }
        i += 1 + n;
    }
    int best = -1;
    for (auto it = bits.cbegin(); it != bits.cend(); ++it)
        best = std::max(best, int((it.value() + 7) / 8) + (it.key() != 0 ? 1 : 0));
    return best;
}

/// (vendor, product) from a hidraw uevent's HID_ID line, as centurion-spectrum's hid_ids reads it.
static std::optional<std::pair<unsigned, unsigned>> hidIds(const QByteArray &uevent) {
    for (const QByteArray &line : uevent.split('\n')) {
        if (!line.startsWith("HID_ID=")) continue;
        const QList<QByteArray> p = line.mid(7).split(':');
        bool ok1 = false, ok2 = false;
        if (p.size() != 3) return std::nullopt;
        const unsigned vendor = p[1].toUInt(&ok1, 16), product = p[2].toUInt(&ok2, 16);
        if (!ok1 || !ok2 || vendor > 0xFFFF || product > 0xFFFF) return std::nullopt;
        return std::pair{vendor, product};
    }
    return std::nullopt;
}

/// Some hidraw interface under `root` whose ids and descriptor satisfy `matches` (sysfs only).
static bool anyInterface(const QString &root, const std::function<bool(unsigned, unsigned, const QByteArray &)> &matches) {
    const QDir d(root);
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        QFile f(d.filePath(e) + QStringLiteral("/device/uevent"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const auto ids = hidIds(f.readAll());
        if (!ids) continue;
        QFile desc(d.filePath(e) + QStringLiteral("/device/report_descriptor"));
        if (desc.open(QIODevice::ReadOnly) && matches(ids->first, ids->second, desc.readAll())) return true;
    }
    return false;
}

static const QString HidrawRoot = QStringLiteral("/sys/class/hidraw");
static bool knownFamily(unsigned product) {
    const unsigned family = product & 0xFF00;
    return family == 0xC100 || family == 0xC900 || family == 0xC600;
}

bool isSpectrumCandidate(unsigned vendor, int featureLen) { return vendor == 0x048D && featureLen == REPORT_LEN; }
bool isZone4(unsigned vendor, unsigned product, int featureLen) {
    return vendor == 0x048D && (product & 0xFF00) == 0xC900 && featureLen == 33;
}

bool spectrumPresentAt(const QString &root) {
    return anyInterface(root, [](unsigned v, unsigned, const QByteArray &d) { return isSpectrumCandidate(v, maxFeatureReportLen(d)); });
}

bool zone4PresentAt(const QString &root) {
    return anyInterface(root, [](unsigned v, unsigned p, const QByteArray &d) { return isZone4(v, p, maxFeatureReportLen(d)); });
}

bool present() {
    // Dev aid (like CENTURION_FWATTR_BASE): show the tab without the hardware; the helper still decides.
    if (qEnvironmentVariableIsSet("CENTURION_LIGHTING_FORCE")) return true;
    static const bool p = spectrumPresentAt(HidrawRoot);
    return p;
}

bool zone4Present() {
    if (qEnvironmentVariableIsSet("CENTURION_ZONE4_FORCE")) return true;
    static const bool p = zone4PresentAt(HidrawRoot);
    return p;
}

bool lampArrayPresent() {
    // Same families as centurion-spectrum's lamparray::find (is_spectrum_product).
    return anyInterface(HidrawRoot, [](unsigned v, unsigned p, const QByteArray &d) {
        if (v != 0x048D || !knownFamily(p)) return false;
        if (!d.startsWith(QByteArrayLiteral("\x05\x59\x09\x01"))) return false;
        for (const auto &id : {QByteArrayLiteral("\x85\x01\x09\x02"), QByteArrayLiteral("\x85\x02\x09\x20"),
                               QByteArrayLiteral("\x85\x03\x09\x22"), QByteArrayLiteral("\x85\x04\x09\x50"),
                               QByteArrayLiteral("\x85\x05\x09\x60"), QByteArrayLiteral("\x85\x06\x09\x70")})
            if (!d.contains(id)) return false;
        return true;
    });
}

QString typeName(int t) {
    switch (t) {
    case ScrewRainbow: return QCoreApplication::translate("ReactiveLighting", "Spiral rainbow");
    case RainbowWave: return QCoreApplication::translate("LightingTab", "Rainbow wave");
    case ColorChange: return QCoreApplication::translate("LightingTab", "Colour change");
    case ColorPulse: return QCoreApplication::translate("LightingTab", "Colour pulse");
    case ColorWave: return QCoreApplication::translate("LightingTab", "Colour wave");
    case Smooth: return QCoreApplication::translate("LightingTab", "Smooth");
    case Rain: return QCoreApplication::translate("LightingTab", "Rain");
    case Ripple: return QCoreApplication::translate("LightingTab", "Ripple");
    case AudioBounce: return QCoreApplication::translate("LightingTab", "Audio bounce");
    case AudioRipple: return QCoreApplication::translate("LightingTab", "Audio ripple");
    case Static: return QCoreApplication::translate("LightingTab", "Static");
    case TypeLighting: return QCoreApplication::translate("LightingTab", "Type lighting");
    case AuroraSync: return QCoreApplication::translate("LightingTab", "Aurora sync");
    }
    return QCoreApplication::translate("LightingTab", "Unknown (%1)").arg(t);
}

bool needsHost(int t) { return t == AudioBounce || t == AudioRipple || t == AuroraSync || t < 1 || t > AuroraSync; }
bool hasSpeed(int t) { return t != Static && !needsHost(t); }
bool hasDirection(int t) { return t == RainbowWave || t == ColorWave; }
bool hasClockwise(int t) { return t == ScrewRainbow; }
bool hasColorMode(int t) {
    return t == Static || t == ColorChange || t == ColorPulse || t == ColorWave || t == Smooth
        || t == Rain || t == Ripple || t == TypeLighting;
}
bool multiColor(int t) { return hasColorMode(t) && t != Static; }
QList<int> editableTypes() {
    return {Static, ColorChange, ColorPulse, ColorWave, Smooth, Rain, Ripple, TypeLighting, RainbowWave, ScrewRainbow};
}

QJsonObject toJson(const Effect &e) {
    QJsonArray colors, keys;
    for (const QColor &c : e.colors) colors.append(c.name(QColor::HexRgb).mid(1));
    for (int k : e.keys) keys.append(k);
    return {{"type", e.type}, {"speed", e.speed}, {"direction", e.direction}, {"clockwise", e.clockwise},
            {"color_mode", e.colorMode}, {"colors", colors}, {"keys", keys}};
}

Effect fromJson(const QJsonObject &o) {
    Effect e;
    e.type = o.value("type").toInt();
    e.speed = o.value("speed").toInt();
    e.direction = o.value("direction").toInt();
    e.clockwise = o.value("clockwise").toInt();
    e.colorMode = o.value("color_mode").toInt();
    for (const QJsonValue &c : o.value("colors").toArray()) e.colors << QColor('#' + c.toString());
    for (const QJsonValue &k : o.value("keys").toArray()) e.keys << k.toInt();
    return e;
}

int encodedLen(const QList<Effect> &effects) {
    int n = 4 + 3;  // report header + profile preamble
    for (const Effect &e : effects) n += 1 + 13 + 1 + int(e.colors.size()) * 3 + 1 + int(e.keys.size()) * 2;
    return n;
}

bool isPerimeter(int kc) { return (kc >= 0x03E9 && kc <= 0x03FA) || (kc >= 0x01F5 && kc <= 0x01FE); }

QString keyLabel(int kc) {
    // Legends by keycode, from legion-spectrum-control (MIT, Copyright (c) 2026
    // alstergee) — its license text is reproduced in NOTICE.
    static const QHash<int, QString> labels = [] {
        QHash<int, QString> h;
        const std::pair<int, const char *> t[] = {
            {1, "Esc"}, {2, "F1"}, {3, "F2"}, {4, "F3"}, {5, "F4"}, {6, "F5"}, {7, "F6"}, {8, "F7"}, {9, "F8"},
            {10, "F9"}, {11, "F10"}, {12, "F11"}, {13, "F12"}, {14, "Ins"}, {15, "PrtSc"}, {16, "Del"},
            {17, "Home"}, {18, "End"}, {19, "PgUp"}, {20, "PgDn"}, {22, "`"}, {23, "1"}, {24, "2"}, {25, "3"},
            {26, "4"}, {27, "5"}, {28, "6"}, {29, "7"}, {30, "8"}, {31, "9"}, {32, "0"}, {33, "-"}, {34, "="},
            {56, "Bksp"}, {38, "Num"}, {39, "/"}, {40, "*"}, {41, "−"}, {64, "Tab"}, {66, "Q"}, {67, "W"},
            {68, "E"}, {69, "R"}, {70, "T"}, {71, "Y"}, {72, "U"}, {73, "I"}, {74, "O"}, {75, "P"}, {76, "["},
            {77, "]"}, {78, "\\"}, {79, "7"}, {80, "8"}, {81, "9"}, {104, "+"}, {85, "Caps"}, {109, "A"},
            {110, "S"}, {88, "D"}, {89, "F"}, {90, "G"}, {113, "H"}, {114, "J"}, {91, "K"}, {92, "L"},
            {93, ";"}, {119, "Enter"}, {121, "4"}, {123, "5"}, {124, "6"}, {106, "Shift"}, {130, "Z"},
            {131, "X"}, {111, "C"}, {112, "V"}, {135, "B"}, {136, "N"}, {115, "M"}, {116, ","}, {117, "."},
            {118, "/"}, {141, "Shift"}, {142, "1"}, {144, "2"}, {146, "3"}, {167, "Ent"}, {127, "Ctrl"},
            {128, "Fn"}, {150, "❖"}, {151, "Alt"}, {152, ""}, {154, "Alt"}, {155, "⬢"}, {157, "↑"},
            {163, "0"}, {165, "."}, {156, "←"}, {159, "↓"}, {161, "→"},
        };
        for (const auto &[k, v] : t) h.insert(k, QString::fromUtf8(v));
        return h;
    }();
    return labels.value(kc);
}

KeyMap KeyMap::fromJson(const QJsonObject &o) {
    KeyMap m;
    m.rows = o.value("rows").toInt();
    m.cols = o.value("cols").toInt();
    const auto grid = o.value("grid").toArray(), extra = o.value("extra").toArray();
    if (m.rows <= 0 || m.rows > 255 || m.cols <= 0 || m.cols > (REPORT_LEN - 6) / 3 ||
        grid.size() != m.rows * m.cols || extra.size() > m.cols) return {};
    const auto read = [](const QJsonArray &array, QVector<int> &keys) {
        keys.reserve(array.size());
        for (const auto &v : array) {
            const int key = v.toInt(-1);
            if (key < 0 || key > 65535) return false;
            keys << key;
        }
        return true;
    };
    if (!read(grid, m.grid) || !read(extra, m.extra) || m.unique().isEmpty()) return {};
    return m;
}

QList<int> KeyMap::unique() const {
    QList<int> out;
    QSet<int> seen;
    for (const QVector<int> *v : {&grid, &extra})
        for (int k : *v)
            if (k && !seen.contains(k)) { seen.insert(k); out << k; }
    return out;
}

Zone KeyMap::zoneOf(int kc) const {
    if (isPerimeter(kc)) return Zone::Perimeter;
    if (extra.contains(kc)) return Zone::Logo;
    return Zone::Keyboard;
}

QList<int> KeyMap::zone(Zone z) const {
    QList<int> out;
    for (int k : unique()) if (zoneOf(k) == z) out << k;
    return out;
}

QList<KeyMap::Span> KeyMap::spans() const {
    QList<Span> out;
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols;) {
            const int k = at(r, c), start = c;
            while (c < cols && at(r, c) == k) ++c;
            if (k) out.append({k, r, start, c - start});
        }
    return out;
}

// ── helper call ─────────────────────────────────────────────────────────────

static QString lockedMessage() {
    return QCoreApplication::translate("LightingAccess", "Unlock keyboard lighting before making changes.");
}

static void runRequest(const QJsonObject &req, QObject *ctx, privileged::Callback cb,
                       LightingAccess *access = nullptr, bool scene = false) {
    QPointer<QObject> guard(ctx);
    auto fail = [&](const QString &msg) {
        privileged::Result r; r.error = msg;
        QTimer::singleShot(0, ctx, [cb, r] { cb(r); });
    };
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN"))
        return fail(QCoreApplication::translate("LightingAccess", "lighting helper disabled during simulation or training"));
    const QString helper = privileged::helperPath(QStringLiteral("lighting-helper"));
    if (!QFileInfo(helper).isFile()) return fail(QCoreApplication::translate("LightingAccess", "helper not found: %1").arg(helper));
    const bool elevated = access != nullptr || scene;
    const auto session = access ? access->session() : 0;
    if (access && !session) return fail(lockedMessage());
    const auto program = elevated ? privileged::pkexecPath() : helper;
    if (program.isEmpty()) return fail(QCoreApplication::translate("LightingAccess", "pkexec was not found"));
    const QByteArray payload = QJsonDocument(req).toJson(QJsonDocument::Compact);

    // Keep the transaction busy until the actual process exit, even when a
    // device I/O syscall delays SIGKILL. Never start fallback/rollback early.
    auto *proc = new QProcess(QCoreApplication::instance());
    consolelog::watch(proc, payload);
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    struct State { bool done = false, sent = false; QString failure; QByteArray out; };
    auto state = std::make_shared<State>();
    const QPointer<LightingAccess> sessionOwner(access);
    const auto sessionValid = [sessionOwner, session, scene] { return scene || (sessionOwner && sessionOwner->session() == session); };
    const auto send = [=] {
        state->sent = true;
        proc->write(payload);
        proc->closeWriteChannel();
    };
    const auto cancel = [=] {
        if (state->sent || !state->failure.isEmpty()) return;
        state->failure = lockedMessage();
        proc->closeWriteChannel();
    };
    if (access) {
        QObject::connect(access, &LightingAccess::changed, proc, [=] { if (!sessionValid()) cancel(); });
        QObject::connect(ctx, &QObject::destroyed, proc, cancel);
    }
    auto finish = [=](const privileged::Result &r) {
        if (std::exchange(state->done, true)) return;
        timer->stop();
        if (guard) cb(r);
    };
    const auto drain = [=] {
        const auto chunk = proc->readAllStandardOutput();
        proc->readAllStandardError();
        if (!state->failure.isEmpty()) return;
        constexpr qsizetype limit = 4 * 1024 * 1024;
        if (chunk.size() > limit - state->out.size()) {
            state->failure = QCoreApplication::translate("LightingAccess", "lighting-helper exceeded the reply size limit");
            state->out.clear(); proc->kill();
            return;
        }
        state->out.append(chunk);
        if (elevated && !state->sent) {
            const auto newline = state->out.indexOf('\n');
            if (newline < 0) return;
            const auto first = QJsonDocument::fromJson(state->out.left(newline)).object();
            if (!first.value("ready").toBool()) return;
            state->out.remove(0, newline + 1);
            if (guard && sessionValid() && proc->state() == QProcess::Running) send();
            else cancel();
        }
    };
    QObject::connect(proc, &QProcess::readyReadStandardOutput, proc, drain);
    QObject::connect(proc, &QProcess::readyReadStandardError, proc, drain);
    QObject::connect(timer, &QTimer::timeout, proc, [=] {
        if (state->failure.isEmpty()) state->failure = QCoreApplication::translate("LightingAccess", "lighting-helper timed out; result unknown");
        proc->kill();
    });
    QObject::connect(proc, &QProcess::errorOccurred, proc, [=](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        privileged::Result r; r.error = QCoreApplication::translate("LightingAccess", "could not start lighting-helper: %1").arg(proc->errorString());
        proc->deleteLater(); finish(r);
    });
    QObject::connect(proc, &QProcess::finished, proc, [=](int code, QProcess::ExitStatus status) {
        drain(); proc->deleteLater();
        privileged::Result r;
        if (!state->failure.isEmpty()) r.error = state->failure;
        else if (status != QProcess::NormalExit) r.error = QCoreApplication::translate("LightingAccess", "lighting-helper crashed; result unknown");
        else if (elevated && !state->sent && (code == 126 || code == 127)) {
            r.error = QCoreApplication::translate("LightingAccess", "Keyboard lighting authorization was cancelled or denied.");
        } else {
            const QByteArray out = state->out.trimmed();
            const auto doc = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1));
            const auto reply = doc.object();
            if (reply.value("ok").isBool() && (state->sent || !reply.value("ok").toBool())
                && (code == 0 || !reply.value("ok").toBool())) { r.reached = true; r.json = reply; }
            else r.error = QCoreApplication::translate("LightingAccess", "lighting-helper invalid reply or unsuccessful exit (%1)").arg(code);
        }
        finish(r);
    });
    proc->setProgram(program);
    if (elevated) proc->setArguments({QStringLiteral("--disable-internal-agent"), helper, QStringLiteral("--request")});
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    proc->start();
    if (proc->state() == QProcess::NotRunning) return;
    if (!elevated) send();
    timer->start(elevated ? 60000 : DIRECT_TIMEOUT_MS);
}

void run(const QJsonObject &req, QObject *ctx, privileged::Callback cb, LightingAccess *access) {
    const auto op = req.value("op").toString();
    const bool readOnly = op == QLatin1String("state") || op == QLatin1String("probe")
        || op == QLatin1String("effects") || op == QLatin1String("la_probe") || op == QLatin1String("z4_probe");
    if (!readOnly) {
        if (!access || !access->granted()) {
            privileged::Result r;
            r.error = lockedMessage();
            QTimer::singleShot(0, ctx, [cb, r] { cb(r); });
            return;
        }
        runRequest(req, ctx, std::move(cb), access);
        return;
    }
    const QPointer<LightingAccess> sessionOwner(access);
    const auto session = access ? access->session() : 0;
    runRequest(req, ctx, [req, ctx, cb, sessionOwner, session](const privileged::Result &r) {
        if (session && sessionOwner && sessionOwner->session() == session && r.reached && r.json.value("denied").toBool()) {
            runRequest(req, ctx, cb, sessionOwner);
            return;
        }
        cb(r);
    });
}

void runScene(const QJsonObject &req, QObject *ctx, privileged::Callback cb, bool approve) {
    QJsonObject marked = req;
    marked.remove(QStringLiteral("approve"));
    marked.insert(QStringLiteral("scene"), true);
    if (approve) marked.insert(QStringLiteral("approve"), true);
    runRequest(marked, ctx, std::move(cb), nullptr, true);
}

} // namespace lighting
