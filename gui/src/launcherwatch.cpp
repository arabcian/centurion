#include "launcherwatch.h"
#include "consolelog.h"
#include "optimizetab.h"
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

static constexpr int SLOW_MS = 15000, FAST_MS = 5000;
// No launcher running: a launcher takes longer than this to start a game, so look less often.
static constexpr int IDLE_MS = 30000;
static constexpr int START_SWEEPS = 2, END_SWEEPS = 2;
static constexpr qint64 MAX_ENVIRON = 256 * 1024;

LauncherWatch::LauncherWatch(QObject *parent) : QObject(parent) {
    slow_ = new QTimer(this);
    slow_->setTimerType(Qt::VeryCoarseTimer);
    slow_->setInterval(SLOW_MS);
    connect(slow_, &QTimer::timeout, this, &LauncherWatch::slowTick);
    fast_ = new QTimer(this);
    fast_->setTimerType(Qt::CoarseTimer);
    fast_->setInterval(FAST_MS);
    connect(fast_, &QTimer::timeout, this, &LauncherWatch::fastTick);
    if (!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) setEnabled(configured());
}

// Quitting the GUI ends what it started: otherwise the session would only go away at tune-helper's next
// prune (owner gone), with the game scene still set.
LauncherWatch::~LauncherWatch() {
    if (job_) {  // a /proc sweep is short; its queued result goes with this object
        job_->wait();
        delete job_;
    }
    for (const Game &g : std::as_const(games_)) if (g.active) gamemode(QStringLiteral("POST"), g.name);
}

bool LauncherWatch::configured() {
    QFile f(OptimizeTab::configFile());
    if (!f.open(QIODevice::ReadOnly) || f.size() > 256 * 1024) return false;
    return QJsonDocument::fromJson(f.readAll()).object().value("detect_launchers").toBool();
}

void LauncherWatch::setEnabled(bool on) {
    if (on == enabled_) return;
    enabled_ = on;
    ++generation_;  // a sweep still running belongs to the previous state
    if (!on) {
        slow_->stop();
        fast_->stop();
        for (const Game &g : std::as_const(games_)) if (g.active) gamemode(QStringLiteral("POST"), g.name);
        games_.clear();
        launcher_ = false;
        return;
    }
    slow_->start();
    slowTick();
}

static QList<int> ownPids() {
    QList<int> out;
    const uid_t me = ::getuid();
    const int self = ::getpid();
    QDirIterator entries(QStringLiteral("/proc"), QDir::Dirs | QDir::NoDotAndDotDot);
    while (entries.hasNext()) {
        entries.next();
        const QString e = entries.fileName();
        bool ok = false;
        const int pid = e.toInt(&ok);
        if (!ok || pid == self) continue;
        struct stat st {};
        if (::stat(QByteArray("/proc/") + e.toLatin1(), &st) == 0 && st.st_uid == me) out << pid;
    }
    return out;
}

static QByteArray readProc(int pid, const char *what, qint64 max = 4096) {
    QFile f(QStringLiteral("/proc/%1/%2").arg(pid).arg(QLatin1String(what)));
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    // /proc files report size 0: read in small chunks (QFile::read(max) would allocate `max` up front).
    QByteArray out;
    char buf[4096];
    while (out.size() < max) {
        const qint64 n = f.read(buf, qMin<qint64>(sizeof buf, max - out.size()));
        if (n <= 0) break;
        out.append(buf, int(n));
    }
    return out;
}

static bool launcherRunning(const QList<int> &pids) {
    for (int pid : pids) {
        const QByteArray comm = readProc(pid, "comm", 64).trimmed();
        if (comm == "heroic" || comm == "bottles" || comm.startsWith("bottles-")) return true;
    }
    return false;
}

void LauncherWatch::slowTick() {
    // While the 5 s sweeps run they look for the launcher too. A sweep from here would only take their turn
    // (one sweep at a time, a tick that finds one running is dropped): every 15 s the two timers meet, and a
    // game's start or end then waited a whole extra period.
    if (!enabled_ || fast_->isActive()) return;
    // The environment sweep that follows a launcher's appearance reuses this sweep's process list.
    sweep(true);
}

void LauncherWatch::retune() {
    const bool want = enabled_ && (launcher_ || !games_.isEmpty());
    if (want && !fast_->isActive()) fast_->start();
    else if (!want) fast_->stop();
}

/// Wine's own programs and installers: never a game.
static bool systemExe(const QString &exe) {
    static const QSet<QString> sys{
        "services.exe", "winedevice.exe", "plugplay.exe", "explorer.exe", "rpcss.exe", "svchost.exe", "conhost.exe",
        "start.exe", "wineboot.exe", "winemenubuilder.exe", "tabtip.exe", "rundll32.exe", "msiexec.exe", "cmd.exe",
        "regedit.exe", "reg.exe", "winecfg.exe", "control.exe", "taskmgr.exe", "notepad.exe", "uninstaller.exe",
        "iexplore.exe", "wineconsole.exe", "mscorsvw.exe", "ngen.exe", "dxsetup.exe", "crashpad_handler.exe"};
    static const QRegularExpression inst(QStringLiteral("^(setup|install|unins|vc_?redist|vcredist|dotnet|ndp|directx|oalinst|physx|ue4prereq|uninstall)"),
                                         QRegularExpression::CaseInsensitiveOption);
    return sys.contains(exe) || inst.match(exe).hasMatch();
}

static bool bottlesPrefix(const QString &prefix) {
    // ~/.local/share/bottles/bottles/<name>, Flatpak ~/.var/app/com.usebottles.bottles/data/bottles/bottles/<name>.
    return prefix.contains(QLatin1String("/bottles/bottles/")) || prefix.contains(QLatin1String("com.usebottles.bottles"));
}

/// The keys the detection needs from /proc/<pid>/environ (at most MAX_ENVIRON bytes), read in 4 KiB
/// pieces: the environment itself is not kept. `wrapped`: some entry contains CENTURION_WRAPPED=1.
struct EnvKeys { bool read = false, wrapped = false; QString heroicApp, prefix; };
static EnvKeys envKeys(int pid) {
    EnvKeys k;
    QFile f(QStringLiteral("/proc/%1/environ").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return k;
    auto take = [&k](QByteArrayView kv) {
        if (kv.contains("CENTURION_WRAPPED=1")) k.wrapped = true;
        if (kv.startsWith("HEROIC_APP_NAME=")) k.heroicApp = QString::fromUtf8(kv.sliced(16));
        else if (kv.startsWith("WINEPREFIX=")) k.prefix = QString::fromUtf8(kv.sliced(11));
    };
    QByteArray entry;  // an entry cut by a read
    char buf[4096];
    qint64 total = 0;
    while (total < MAX_ENVIRON) {
        const qint64 n = f.read(buf, qMin<qint64>(sizeof buf, MAX_ENVIRON - total));
        if (n <= 0) break;
        total += n;
        k.read = true;
        QByteArrayView rest(buf, n);
        for (qsizetype end; (end = rest.indexOf('\0')) >= 0; rest = rest.sliced(end + 1)) {
            if (entry.isEmpty()) take(rest.first(end));
            else { entry.append(rest.first(end)); take(entry); entry.clear(); }
        }
        entry.append(rest);
    }
    if (!entry.isEmpty()) take(entry);
    return k;
}

/// key → (name, source) of the games running now, from the processes in `pids`.
static QHash<QString, QPair<QString, QString>> runningGames(const QList<int> &pids) {
    QHash<QString, QPair<QString, QString>> now;  // key → (name, source)
    for (int pid : pids) {
        const EnvKeys env = envKeys(pid);
        if (!env.read || env.wrapped) continue;
        const QString &heroicApp = env.heroicApp, &prefix = env.prefix;
        if (!heroicApp.isEmpty()) {
            if (readProc(pid, "comm", 64).trimmed() == "heroic") continue;  // Heroic itself (never set there, but be sure)
            now.insert("heroic:" + heroicApp, {heroicApp.left(128), QStringLiteral("Heroic")});
            continue;
        }
        if (prefix.isEmpty() || !bottlesPrefix(prefix)) continue;
        // Wine sets argv[0] to the Windows path of the program.
        const QByteArray cmdline = readProc(pid, "cmdline", 4096);
        QString exe = QString::fromUtf8(cmdline.constData()).section(QLatin1Char('\\'), -1).section(QLatin1Char('/'), -1);
        if (!exe.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) continue;
        exe = exe.toLower();
        if (systemExe(exe)) continue;
        QString name = exe.left(exe.size() - 4);
        now.insert("bottles:" + prefix + '|' + exe, {name.left(128), QStringLiteral("Bottles")});
    }
    return now;
}

void LauncherWatch::fastTick() {
    if (!enabled_) return;
    sweep(false);
}

/// One /proc sweep on a worker thread: whether a launcher runs, and the running games: always when
/// `gamesIfLauncher` is false, otherwise only when a launcher was found. One sweep at a time: a tick that
/// comes while one runs is dropped, not queued.
void LauncherWatch::sweep(bool gamesIfLauncher) {
    if (job_) return;
    const quint64 generation = generation_;
    job_ = QThread::create([this, gamesIfLauncher, generation] {
        auto out = std::make_shared<SweepResult>();
        const QList<int> pids = ownPids();
        out->launcher = launcherRunning(pids);
        out->checkedGames = !gamesIfLauncher || out->launcher;
        if (out->checkedGames) out->games = runningGames(pids);
        QMetaObject::invokeMethod(this, [this, out, generation] { if (generation == generation_) apply(*out); }, Qt::QueuedConnection);
    });
    connect(job_, &QThread::finished, this, [this, generation] {
        job_->deleteLater();
        job_ = nullptr;
        if (generation != generation_ && enabled_) slowTick();  // switched off and on during the sweep: start over
    });
    job_->start(QThread::LowPriority);
}

void LauncherWatch::apply(const SweepResult &r) {
    if (!enabled_) return;
    launcher_ = r.launcher;
    const int interval = launcher_ ? SLOW_MS : IDLE_MS;
    if (slow_->interval() != interval) slow_->setInterval(interval);
    if (!r.checkedGames) { retune(); return; }
    for (auto it = r.games.cbegin(); it != r.games.cend(); ++it) {
        Game &g = games_[it.key()];
        g.name = it.value().first;
        g.source = it.value().second;
        g.missing = 0;
        if (!g.active && ++g.seen >= START_SWEEPS) {
            g.active = true;
            gamemode(QStringLiteral("PRE"), g.name);
            Q_EMIT gameStarted(g.name, g.source);
        }
    }
    for (auto it = games_.begin(); it != games_.end();) {
        if (r.games.contains(it.key())) { ++it; continue; }
        if (!it->active) { it = games_.erase(it); continue; }
        if (++it->missing < END_SWEEPS) { ++it; continue; }
        gamemode(QStringLiteral("POST"), it->name);
        Q_EMIT gameEnded(it->name, it->source);
        it = games_.erase(it);
    }
    retune();
}

void LauncherWatch::gamemode(const QString &verb, const QString &game) {
    QString tool = QStandardPaths::findExecutable(QStringLiteral("centurion-gamemode"));
    if (tool.isEmpty()) tool = QStringLiteral("/usr/bin/centurion-gamemode");
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("CENTURION_GAME"), game);
    // Detached (PRE / POST can wait for polkit and helpers for minutes; POST must also run when the GUI
    // quits), so the parent chain no longer leads here: name the GUI as the session owner explicitly.
    env.insert(QStringLiteral("CENTURION_OWNER_PID"), QString::number(::getpid()));
    p.setProcessEnvironment(env);
    p.setProgram(tool);
    p.setArguments({verb});
    p.setStandardOutputFile(QProcess::nullDevice());
    consolelog::detached(p.program(), p.arguments());
    p.startDetached();
}
