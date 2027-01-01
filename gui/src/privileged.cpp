#include "operationevents.h"
#include "consolelog.h"
#include "simulationguard.h"
#include "privileged.h"
#include "operationregistry.h"
#include "systools.h"
#include "tuningnavigation.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QTimeZone>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <memory>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace privileged {

static operations::Registry registry;
static std::uint64_t coSearchLease = 0;
static int coSearchLockFd = -1;

bool coSearchActive() { return coSearchLease && registry.active().contains(coSearchLease); }

QString coSearchUnavailable() {
    return QCoreApplication::translate("privileged", "Unavailable during CO Search.");
}

bool coSearchBlocks(const QString &helper, const QJsonObject &request) {
    const QString op = request.value("op").toString();
    if (helper == QLatin1String("ryzen-co-helper") || helper == QLatin1String("intel-uv-helper")) {
        const auto claims = operations::classify(helper.toStdString(), op.toStdString());
        return std::any_of(claims.claims.begin(), claims.claims.end(),
                           [](const operations::Claim &claim) { return claim.access == operations::Access::Write; });
    }
    if (helper == QLatin1String("legion-profile-helper")) {
        const QString device = request.value("device").toString();
        const QString key = request.value("key").toString();
        return request.contains("profile") || device == QLatin1String("charge_type")
            || device == QLatin1String("charge_end_threshold") || device == QLatin1String("charge_behaviour")
            || (request.value("wmae_toggle").toString() == QLatin1String("set")
                && (key == QLatin1String("rapid_charge") || key == QLatin1String("dgpu")))
            || (request.value("wmae_toggle").toString() == QLatin1String("set_level") && key == QLatin1String("sub_level"));
    }
    if (helper == QLatin1String("legion-firmware-helper") || helper == QLatin1String("legion-gpu-helper"))
        return op == QLatin1String("set_cpu_oc") || op == QLatin1String("set_gpu_mode") || op == QLatin1String("set_igpu_mode") || op == QLatin1String("dgpu_restore");
    if (helper == QLatin1String("sysadmin-helper")) {
        const QString key = request.value("key").toString();
        return op == QLatin1String("drop_caches") || (op == QLatin1String("sysfs_set")
            && (key == QLatin1String("cpu_boost") || key == QLatin1String("cpu_uncap")
                || key == QLatin1String("zswap") || key == QLatin1String("dgpu_power")));
    }
    if (helper == QLatin1String("sysadmin-config-helper"))
        return op == QLatin1String("module") || op == QLatin1String("testing_write");
    if (helper == QLatin1String("tune-admin-helper") && (op == QLatin1String("calibrate_now") || op == QLatin1String("verify_now"))) return true;
    if (helper == QLatin1String("tune-helper") || helper == QLatin1String("tune-profile-helper")) {
        if (op == QLatin1String("apply") || op == QLatin1String("restore_keys")) {
            QStringList keys = request.value("values").toObject().keys();
            for (const auto &key : request.value("keys").toArray()) keys.append(key.toString());
            return keys.isEmpty() || std::any_of(keys.begin(), keys.end(), [](const QString &key) {
                return std::none_of(std::begin(tuningnavigation::entries), std::end(tuningnavigation::entries),
                                    [&key](const auto &entry) {
                    const QLatin1String home(entry.home);
                    return key == QLatin1String(entry.key)
                        && (home == QLatin1String("network") || home == QLatin1String("storage"));
                });
            });
        }
        static const QStringList blocked{"apply_preset", "apply_scene_preset", "restore", "restore_defaults",
            "boot", "set_boot", "snapshot", "preset_save", "preset_delete", "boost", "isolate_join",
            "release", "prune", "calibrate_on_boot", "testing_restore", "testing_preset_apply"};
        return blocked.contains(op);
    }
    return helper == QLatin1String("backup-helper");
}

static void clearCoSearchLock() {
    if (!coSearchLease || coSearchActive()) return;
    coSearchLease = 0;
    ::close(std::exchange(coSearchLockFd, -1));
    operations::notifyChanged();
}
static QString describe(const operations::Entry &e) {
    const char *phase = QT_TRANSLATE_NOOP("privileged", "Running");
    switch (e.phase) {
    case operations::Phase::Running: break;
    case operations::Phase::TimedOut: phase = QT_TRANSLATE_NOOP("privileged", "Timed out; process still tracked"); break;
    case operations::Phase::OwnerGone: phase = QT_TRANSLATE_NOOP("privileged", "Owner closed; process still tracked"); break;
    case operations::Phase::Exited:
        switch (e.outcome) {
        case operations::Outcome::Unknown: phase = QT_TRANSLATE_NOOP("privileged", "Exited; outcome unknown"); break;
        case operations::Outcome::ReportedOk: phase = QT_TRANSLATE_NOOP("privileged", "Exited; helper reported OK (not independent verification)"); break;
        case operations::Outcome::ReportedFailure: phase = QT_TRANSLATE_NOOP("privileged", "Exited; helper reported failure"); break;
        case operations::Outcome::NotStarted: phase = QT_TRANSLATE_NOOP("privileged", "Failed to start"); break;
        case operations::Outcome::Conflict: phase = QT_TRANSLATE_NOOP("privileged", "Rejected: conflicting resource reservation"); break;
        }
        break;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(e.time.time_since_epoch()).count();
    const QString resource = e.lease && e.resource == "CO Search session"
        ? QCoreApplication::translate("privileged", "CO Search session") : QString::fromStdString(e.resource);
    return QStringLiteral("%1 · #%2 · %3 · %4").arg(QDateTime::fromMSecsSinceEpoch(qint64(ms),QTimeZone::utc()).toString(Qt::ISODateWithMs))
        .arg(qulonglong(e.id)).arg(resource, QCoreApplication::translate("privileged", phase));
}
QStringList activeOperations() {
    QStringList out;
    for (const auto &[id, e] : registry.active()) { Q_UNUSED(id); out << describe(e); }
    return out;
}
bool resourceActive(const QString &helperName) {
    for (const auto &item : registry.active()) if (item.second.resource == helperName.toStdString()) return true;
    return false;
}
QStringList operationHistory() {
    QStringList out; for (const auto &e : registry.history()) out << describe(e); return out;
}

std::uint64_t acquireCpuCurveLease(QObject *ctx) {
    if (!ctx) return 0;
    const auto id = registry.tryLease("CO Search session", {{operations::Resource::CpuCurve, operations::Access::Write}});
    Q_EMIT operations::events().helperChanged();
    if (!id) return 0;
    QObject::connect(ctx, &QObject::destroyed, QCoreApplication::instance(), [id] {
        registry.abandonLease(*id);
        Q_EMIT operations::events().helperChanged();
    });
    return *id;
}

std::uint64_t acquireCoSearchLease(QObject *ctx) {
    if (!ctx || coSearchActive()) return 0;
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString dir = runtime + QStringLiteral("/centurion");
    if (runtime.isEmpty() || !QDir().mkpath(dir)) return 0;
    const int fd = ::open(QFile::encodeName(dir + QStringLiteral("/co-search.lock")).constData(),
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return 0;
    int locked;
    do { locked = ::flock(fd, LOCK_EX | LOCK_NB); } while (locked != 0 && errno == EINTR);
    using operations::Access;
    using operations::Resource;
    const auto id = locked == 0
        ? registry.tryLease("CO Search session", {{Resource::CpuCurve, Access::Write}, {Resource::CoSearchProtection, Access::Write}})
        : std::nullopt;
    if (!id) { ::close(fd); return 0; }
    coSearchLease = *id;
    coSearchLockFd = fd;
    QObject::connect(ctx, &QObject::destroyed, QCoreApplication::instance(), [id] {
        registry.abandonLease(*id);
        clearCoSearchLock();
        Q_EMIT operations::events().helperChanged();
    });
    Q_EMIT operations::events().helperChanged();
    operations::notifyChanged();
    return *id;
}
bool releaseCpuCurveLease(std::uint64_t id) {
    const bool released = registry.releaseLease(id);
    if (released) {
        clearCoSearchLock();
        Q_EMIT operations::events().helperChanged();
    }
    return released;
}

static constexpr int EXIT_DISMISSED = 126, EXIT_NOT_AUTHORIZED = 127;

QString helperPath(const QString &relative) {
    return QStringLiteral(CENTURION_HELPER_DIR "/") + relative;
}

QString pkexecPath() {
    for (const auto &path : {QStringLiteral("/usr/bin/pkexec"), QStringLiteral("/bin/pkexec")}) {
        if (QFileInfo(path).isExecutable()) return path;
    }
    return {};
}

static bool passwordKept = false;

void notePassword(const QString &helperName) {
    passwordKept |= helperName == QLatin1String("netguard-helper") || helperName == QLatin1String("sysadmin-helper");
}

void dropKeptPassword() {
    if (!std::exchange(passwordKept, false)) return;
    const QString program = QStringLiteral("/usr/bin/pkcheck");
    const QStringList arguments{QStringLiteral("--revoke-temp")};
    consolelog::detached(program, arguments);
    QProcess::startDetached(program, arguments);
}

QString Result::message() const {
    if (!reached) return error;
    const QString e = json.value(QStringLiteral("error")).toString();
    return e.isEmpty() ? json.value(QStringLiteral("message")).toString() : e;
}

QString Result::firmwareMessage() const {
    QStringList lines;
    if (!message().isEmpty()) lines << message();
    for (const auto &entry : json.value("results").toArray()) {
        const auto item = entry.toObject();
        if (item.value("ok").toBool()) continue;
        QString key = item.value("what").toString();
        if (key.isEmpty()) key = QFileInfo(item.value("path").toString()).dir().dirName();
        if (item.value("requested").isDouble()) key += QStringLiteral(" = %1").arg(item.value("requested").toInt());
        QString detail = item.value("error").toString();
        if (detail.isEmpty()) detail = item.value("message").toString();
        const QString undo = item.value("rollback_error").toString();
        if (!undo.isEmpty()) detail += QStringLiteral(" (rollback: %1)").arg(undo);
        if (!detail.isEmpty()) lines << (key.isEmpty() ? detail : key + ": " + detail);
    }
    return lines.join(QStringLiteral("; "));
}

void run(const QString &helper, const QJsonObject &payload, QObject *ctx, Callback cb, int timeoutMs) {
    run(helper, QJsonDocument(payload).toJson(QJsonDocument::Compact), ctx, std::move(cb), timeoutMs);
}

static void runInternal(const QString &helper, const QByteArray &payload, QObject *ctx, Callback cb, int timeoutMs,
                        bool waitForExit, std::function<void()> onTimeout, std::uint64_t lease) {
    QPointer<QObject> guard(ctx);
    auto fail = [&](const QString &msg) {
        Result r; r.error = msg;
        QTimer::singleShot(0, ctx, [cb, r] { cb(r); });
    };
    if (simulationguard::active.load()) {
        ++simulationguard::blockedRoot;
        return fail(QStringLiteral("simulation: privileged request blocked"));
    }
    // install.sh's PGO training run walks every tab of a real GUI build: it
    // must never reach a root helper (hardware writes during a compile).
    if (qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return fail(QStringLiteral("disabled during the PGO training run"));
    const QString basename = QFileInfo(helper).fileName();
    const auto request = QJsonDocument::fromJson(payload).object();
    const bool protectedOperation = coSearchBlocks(basename, request);
    const bool searchOwner = lease && lease == coSearchLease && coSearchActive();
    if (protectedOperation && coSearchActive() && !searchOwner) return fail(coSearchUnavailable());
    // Fixed locations, like the Rust side: never resolve pkexec through $PATH.
    QString pkexec;
#ifdef CENTURION_PRIVILEGED_FIXTURE
    // Compiled only into the dedicated CTest binary. No pkexec, no host helper.
    pkexec = QCoreApplication::applicationFilePath();
#else
    pkexec = pkexecPath();
    if (pkexec.isEmpty()) return fail(QCoreApplication::translate("privileged", "pkexec was not found. Install polkit (%1).").arg(systools::installCommand(QStringLiteral("pkexec"))));
    if (!QFileInfo(helper).isFile()) return fail(QCoreApplication::translate("privileged", "helper not found: %1").arg(helper));
#endif

    // Not parented to `ctx`: a QProcess destructor kills *and waits* for its
    // child. Once pkexec has exec'd the root helper, our kill() is refused
    // (EPERM), so destroying a still-running QProcess — on timeout, or when
    // the owning tab goes away — blocked the GUI thread until the helper
    // exited on its own. The process now lives until it has really finished
    // and only then deletes itself; `guard` decides whether the callback runs.
    // Reservation and registration occur in the same event-loop turn, before pkexec starts.
    // No new GUI-side gate is imposed on emergency reset or session cleanup; backend locks remain authoritative.
    const auto helperName=basename.toStdString();
    const auto op=request.value(QStringLiteral("op")).toString().toStdString();
    auto claims = operations::classify(helperName,op);
    if (protectedOperation && !lease)
        claims.claims.push_back({operations::Resource::CoSearchProtection, operations::Access::Read});
    if (searchOwner && std::none_of(claims.claims.begin(), claims.claims.end(), [](const operations::Claim &claim) {
        return claim.resource == operations::Resource::CpuCurve;
    })) lease = 0;
    // Orchestrated sequences must not use the unowned emergency override:
    // starting a reset before a previous write exits can leave the curve dirty.
    if (waitForExit) claims.recoveryOverride = false;
    const auto reservation=registry.tryBegin(helperName,std::move(claims),lease);
    Q_EMIT operations::events().helperChanged();
    if(!reservation) return fail(QCoreApplication::translate("privileged", "A conflicting operation is still running; no helper was started."));
    const auto operation=*reservation;
    notePassword(basename);
    auto *proc = new QProcess(QCoreApplication::instance());
    consolelog::watch(proc, payload);
    if (ctx) QObject::connect(ctx, &QObject::destroyed, proc, [operation] {
        registry.transition(operation, operations::Phase::OwnerGone);
        Q_EMIT operations::events().helperChanged();
    });
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    auto done = std::make_shared<bool>(false);
    auto timedOut = std::make_shared<bool>(false);
    auto oversized = std::make_shared<bool>(false);
    auto stdoutBuf = std::make_shared<QByteArray>();
    auto stderrBuf = std::make_shared<QByteArray>();
    const qsizetype outputLimit = helperName == "health-reader" && op == "ksnap" ? 80 * 1024 * 1024 : 4 * 1024 * 1024;
    constexpr qsizetype errorLimit = 4096;
    auto drainOut = [=] {
        const auto chunk = proc->readAllStandardOutput();
        if (*oversized) return; // continue draining even when root ignores kill()
        if (chunk.size() > outputLimit - stdoutBuf->size()) {
            *oversized = true; stdoutBuf->clear(); proc->kill();
        } else stdoutBuf->append(chunk);
    };
    auto drainErr = [=] {
        const auto chunk = proc->readAllStandardError();
        if (stderrBuf->size() < errorLimit) stderrBuf->append(chunk.left(errorLimit - stderrBuf->size()));
    };

    auto finish = [=](const Result &r) {
        if (*done) return;
        *done = true;
        timer->stop();
        if (guard) cb(r);
    };
    const QPointer<QProcess> processGuard(proc);
    auto requestKill = [processGuard] {
#ifndef CENTURION_PRIVILEGED_FIXTURE
        if (processGuard) processGuard->kill();
#else
        // Simulate an authorized root process that the GUI cannot kill.
        Q_UNUSED(processGuard);
#endif
    };

    QObject::connect(timer, &QTimer::timeout, proc, [=] {
        *timedOut = true;
        registry.transition(operation, operations::Phase::TimedOut);
        Q_EMIT operations::events().helperChanged();
        Result r;
        r.error = QCoreApplication::translate("privileged", "the helper did not finish in time. If an authorization dialog is still open, close it and try again. Otherwise the helper may still be finishing in the background (it stops on its own within a few minutes): check the current values before retrying.");
        if (waitForExit) {
            if (guard && onTimeout) onTimeout();
            // Root may ignore kill(). Keep the lease and callback until finished().
            requestKill();
        } else {
            requestKill();
            finish(r);
        }
    });
    QObject::connect(proc, &QProcess::errorOccurred, proc, [=](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        registry.finish(operation, operations::Outcome::NotStarted);
        clearCoSearchLock();
        Q_EMIT operations::events().helperChanged();
        Result r; r.error = QCoreApplication::translate("privileged", "could not start pkexec: %1").arg(proc->errorString());
        proc->deleteLater();
        finish(r);
    });
    QObject::connect(proc, &QProcess::finished, proc, [=](int code, QProcess::ExitStatus exitStatus) {
        proc->deleteLater();
        if (*done) {
            registry.finish(operation, operations::Outcome::Unknown); // timeout: process has actually exited
            clearCoSearchLock();
            Q_EMIT operations::events().helperChanged();
            return;
        }
        drainOut(); drainErr();
        Result r;
        const QByteArray &rawOut = *stdoutBuf;
        const QByteArray out = rawOut.trimmed();
        const QString err = QString::fromUtf8(*stderrBuf).trimmed();
        // The helper prints exactly one JSON line; take the last line in case
        // anything else slipped onto stdout first.
        const QByteArray last = out.mid(out.lastIndexOf('\n') + 1);
        const QJsonDocument doc = QJsonDocument::fromJson(last);
        if (*timedOut) {
            r.error = QCoreApplication::translate("privileged", "The helper timed out; it has now exited, but its result is unknown.");
        } else if (*oversized || exitStatus != QProcess::NormalExit) {
            r.error = QCoreApplication::translate("privileged", "The helper crashed or exceeded the reply size limit; its result is unknown.");
        } else if (doc.isObject() && !doc.object().isEmpty() && code != 0 && doc.object().value(QStringLiteral("ok")).toBool()) {
            r.error = QCoreApplication::translate("privileged", "The helper reported success but exited with code %1; its result is unknown.").arg(code);
        } else if (doc.isObject() && !doc.object().isEmpty()) {
            r.reached = true;
            r.json = doc.object();
            // Version handshake: an older install's helpers send no or another helper_version.
            static bool warned = false;
            const QString hv = r.json.value(QStringLiteral("helper_version")).toString();
            if (!warned && hv != QStringLiteral(CENTURION_VERSION)) {
                warned = true;
                qWarning("centurion: %s reports version '%s', the GUI is %s; reinstall so they match",
                         qPrintable(helper), qPrintable(hv.isEmpty() ? QStringLiteral("unknown") : hv), CENTURION_VERSION);
            }
        } else if (code == EXIT_DISMISSED) {
            r.error = QCoreApplication::translate("privileged", "the authorization request was dismissed.");
        } else if (code == EXIT_NOT_AUTHORIZED) {
            r.error = err.isEmpty() ? QCoreApplication::translate("privileged", "polkit did not authorize this action.")
                                    : QCoreApplication::translate("privileged", "polkit did not authorize this action: %1").arg(err);
            if (!helper.startsWith(QStringLiteral(CENTURION_HELPER_DIR "/")))
                r.error += QStringLiteral("\n\n") + QCoreApplication::translate("privileged", "This helper is outside %1, so the pinned polkit actions do not apply to it.")
                                                        .arg(QStringLiteral(CENTURION_HELPER_DIR));
        } else {
            r.error = err.isEmpty() ? QCoreApplication::translate("privileged", "helper exited with code %1.").arg(code) : err;
        }
        registry.finish(operation, !r.reached ? operations::Outcome::Unknown :
            r.ok() ? operations::Outcome::ReportedOk : operations::Outcome::ReportedFailure);
        clearCoSearchLock();
        Q_EMIT operations::events().helperChanged();
        finish(r);
    });
    // A runaway helper must not grow the GUI's memory without bound: helpers
    // answer with one short JSON line, so anything past 4 MiB is garbage.
    QObject::connect(proc, &QProcess::readyReadStandardOutput, proc, drainOut);
    QObject::connect(proc, &QProcess::readyReadStandardError, proc, drainErr);

    proc->setProgram(pkexec);
    proc->setArguments({helper});
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    proc->start();
    if (!processGuard || proc->state() == QProcess::NotRunning) return;  // FailedToStart already handled
    proc->write(payload);
    proc->closeWriteChannel();
    timer->start(timeoutMs);
}

void run(const QString &helper, const QByteArray &payload, QObject *ctx, Callback cb, int timeoutMs) {
    runInternal(helper, payload, ctx, std::move(cb), timeoutMs, false, {}, 0);
}
void runUntilExit(const QString &helper, const QJsonObject &payload, QObject *ctx, Callback cb, int timeoutMs,
                  std::function<void()> onTimeout, std::uint64_t lease) {
    runUntilExit(helper, QJsonDocument(payload).toJson(QJsonDocument::Compact), ctx, std::move(cb), timeoutMs, std::move(onTimeout), lease);
}
void runUntilExit(const QString &helper, const QByteArray &payload, QObject *ctx, Callback cb, int timeoutMs,
                  std::function<void()> onTimeout, std::uint64_t lease) {
    runInternal(helper, payload, ctx, std::move(cb), timeoutMs, true, std::move(onTimeout), lease);
}

} // namespace privileged
