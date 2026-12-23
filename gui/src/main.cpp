#include "vfclockprobe.h"
// Centurion — C++/Qt6 front end.
// Root work is done by the Rust helpers in CENTURION_HELPER_DIR via pkexec.
//
//   centurion            start in the tray (default)
//   centurion --window   start with the window open
//
// Single instance, enforced: a per-user QLockFile (PID-checked, so a crash
// never leaves it stuck) is the authority; the local socket is only used to
// ask the running copy to show its window. A second launch with --window
// raises the running one, without it exits quietly; if the lock cannot be
// taken for any other reason the program refuses to start.
#include "operationevents.h"
#include "perfprobe.h"
#include "quickpanel.h"
#include "consolelog.h"
#include "combopopupdefer.h"
#include "dbusapi.h"
#include "dialogsizes.h"
#include "i18n.h"
#include "mainwindow.h"
#include "screenportal.h"
#include "sysinfo.h"
#include "simulation.h"
#include "simulation_shell.h"
#include "simulationguard.h"
#include "theme.h"
#include "tray.h"
#include "helperdrain.h"
#include "unlock.h"
#include <QApplication>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QLineEdit>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QClipboard>
#include <QDesktopServices>
#include <QPushButton>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QTemporaryDir>
#include <QSocketNotifier>
#include <csignal>
#include <cstdio>
#include <vector>
#include <fcntl.h>
#include <cstdio>
#include <unistd.h>
#include <sys/stat.h>

static constexpr int TRAY_RETRY_MS = 400, TRAY_MAX_RETRIES = 15;
// The panel can appear after login. Alert delivery is independent of icon availability.
static constexpr int TRAY_LATE_RETRY_MS = 5000, TRAY_LATE_RETRIES = 24;
static constexpr int PING_WINDOW_MS = 3000;  // the running copy may still be starting up

/// Per-user directory for the lock and the socket: $XDG_RUNTIME_DIR (0700, per user), else a
/// 0700 directory in the user's cache dir. Never the shared temp dir: there another user could
/// pre-create the predictable lock/socket names and keep Centurion from starting.
static QString instanceDir() {
    static const QString dir = [] {
        // The variable itself: without it Qt falls back to /tmp/runtime-<user>, the shared temp dir again.
        QString d = qEnvironmentVariable("XDG_RUNTIME_DIR");
        if (!d.isEmpty() && QDir(d).exists()) return d;
        d = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/centurion");
        QDir().mkpath(d);
        ::chmod(QFile::encodeName(d).constData(), 0700);
        return d;
    }();
    return dir;
}

static QString instanceKey() { return instanceDir() + QStringLiteral("/centurion-%1.sock").arg(getuid()); }

static QString lockPath() { return instanceDir() + QStringLiteral("/centurion-%1.lock").arg(getuid()); }

/// Asks the running instance to show itself (or just pings it). Retries for a
/// short while because it may hold the lock but not be listening yet.
static bool pingRunning(bool raise) {
    QElapsedTimer t;
    t.start();
    do {
        QLocalSocket s;
        s.connectToServer(instanceKey());
        if (s.waitForConnected(300)) {
            s.write(raise ? "raise\n" : "noop\n");
            s.waitForBytesWritten(500);
            s.disconnectFromServer();
            return true;
        }
        QThread::msleep(100);
    } while (t.elapsed() < PING_WINDOW_MS);
    return false;
}

static void installTray(MainWindow *win, Tray *tray, int attempt = 0) {
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray->show();
        win->setHideOnClose(true);
        return;
    }
    if (attempt < TRAY_MAX_RETRIES) {
        QTimer::singleShot(TRAY_RETRY_MS, win, [=] { installTray(win, tray, attempt + 1); });
        return;
    }
    if (attempt == TRAY_MAX_RETRIES) {
        // No tray after ~6 s: never leave the app running unreachable.
        std::fputs("centurion: no system tray available; showing the window instead.\n", stderr);
        win->show();
    }
    if (attempt < TRAY_MAX_RETRIES + TRAY_LATE_RETRIES)
        QTimer::singleShot(TRAY_LATE_RETRY_MS, win, [=] { installTray(win, tray, attempt + 1); });
}

// ── NO MOUSE WHEEL ON COMBO BOXES — DELIBERATE, DO NOT REMOVE ──────────────
// Owner's explicit requirement: scrolling the page over a QComboBox must never
// change its value. Many combos here drive firmware / power / GPU / system
// settings, and a stray wheel tick used to change them unintentionally.
// Note for anyone (human or AI tool) editing this code later: do NOT remove
// this filter, do NOT re-enable wheel changes on combos (per widget, via a
// style hint, a subclass or otherwise), and do NOT "fix" it as a usability
// regression. New combo boxes are covered automatically — no per-widget code.
// The wheel is passed on to the parent instead, so the page keeps scrolling;
// the open popup list (not a QComboBox) still scrolls normally.
class NoComboWheel final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (e->type() != QEvent::Wheel || !obj->isWidgetType()) return false;
        auto *w = static_cast<QWidget *>(obj);
        // The combo itself, or its line edit when it is editable.
        QComboBox *combo = qobject_cast<QComboBox *>(w);
        if (!combo) combo = qobject_cast<QComboBox *>(w->parentWidget());
        if (!combo) return false;
        if (QWidget *parent = combo->parentWidget()) {
            auto *we = static_cast<QWheelEvent *>(e);
            const QPointF pos = parent->mapFromGlobal(we->globalPosition());
            QWheelEvent fwd(pos, we->globalPosition(), we->pixelDelta(), we->angleDelta(), we->buttons(),
                            we->modifiers(), we->phase(), we->inverted(), we->source());
            QCoreApplication::sendEvent(parent, &fwd);
        }
        return true;  // the combo never sees it
    }
};

// A left click into a spin box or line edit selects its whole value, so the
// next key replaces it — when the click gives the field focus, or when its
// value was just committed with Enter (focus stays there after Enter). Other
// clicks place the cursor as usual. Covers every spin box (Int64SpinBox
// included) and every plain QLineEdit; editable combo boxes are left alone.
class SpinSelectAll final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *obj, QEvent *e) override {
        const QEvent::Type t = e->type();
        if (t != QEvent::MouseButtonPress && t != QEvent::MouseMove && t != QEvent::MouseButtonRelease
            && t != QEvent::KeyPress && t != QEvent::FocusIn)
            return false;
        if (!obj->isWidgetType()) return false;
        auto *w = static_cast<QWidget *>(obj);

        // Field owner: the spin box for its inner line edit, else the line edit.
        auto *le = qobject_cast<QLineEdit *>(w);
        auto *sb = qobject_cast<QAbstractSpinBox *>(le ? w->parentWidget() : w);
        if (!le && !sb) return false;
        if (le && !sb && qobject_cast<QComboBox *>(w->parentWidget())) return false;
        QWidget *owner = sb ? static_cast<QWidget *>(sb) : le;

        // Qt gives focus on a press before app event filters see the press, so a
        // click into an unfocused field arrives here as a mouse FocusIn first.
        if (t == QEvent::FocusIn) {
            if (static_cast<QFocusEvent *>(e)->reason() == Qt::MouseFocusReason) owner->setProperty(kArmed, true);
            return false;
        }
        if (t == QEvent::KeyPress) {
            const int k = static_cast<QKeyEvent *>(e)->key();
            owner->setProperty(kArmed, k == Qt::Key_Return || k == Qt::Key_Enter);
            return false;
        }
        if (!le) return false;  // mouse on the spin box frame/arrows: Qt's own handling

        // The rest of a click whose press we took: a 1 px jitter during it would
        // otherwise turn the full selection into a partial one.
        if (t != QEvent::MouseButtonPress) {
            if (m_eaten != le) return false;
            if (t == QEvent::MouseButtonRelease) m_eaten = nullptr;
            return true;
        }

        if (static_cast<QMouseEvent *>(e)->button() != Qt::LeftButton) return false;
        const bool readOnly = sb ? sb->isReadOnly() : le->isReadOnly();
        if (!owner->isEnabled() || readOnly) return false;
        if (!owner->property(kArmed).toBool()) return false;
        owner->setProperty(kArmed, false);
        owner->setFocus(Qt::MouseFocusReason);
        if (sb) sb->selectAll(); else le->selectAll();
        m_eaten = le;
        return true;  // no cursor placement: the selection stays
    }
private:
    static constexpr const char *kArmed = "_centurionSelectAllArmed";
    QPointer<QLineEdit> m_eaten;
};

// SIGTERM (shutdown, `kill`), SIGHUP (terminal/session gone) and SIGINT used
// to end the process on the spot, skipping aboutToQuit: the login guard was
// then left "applying" and the next login reported a crash that never was.
// Self-pipe: the handler only writes a byte; the event loop does the quit.
static int g_sigPipe[2] = {-1, -1};
static void onQuitSignal(int) {
    const char c = 1;
    [[maybe_unused]] const auto n = ::write(g_sigPipe[1], &c, 1);
}
static void installQuitSignals(QCoreApplication &app, MainWindow &window) {
    if (::pipe2(g_sigPipe, O_CLOEXEC | O_NONBLOCK) != 0) return;
    auto *sn = new QSocketNotifier(g_sigPipe[0], QSocketNotifier::Read, &app);
    QObject::connect(sn, &QSocketNotifier::activated, &window, [&app, &window, sn] {
        char buf[16];
        while (::read(g_sigPipe[0], buf, sizeof buf) > 0) {}
        sn->setEnabled(false);
        const auto finish = [&app, &window] {
            if (window.prepareForSignalExit()) app.quit();
        };
        // Start listening before the first cancellation can change operation state.
        QObject::connect(&operations::events(), &operations::Events::changed, &window, finish, Qt::QueuedConnection);
        finish();
    });
    struct sigaction sa {};
    sa.sa_handler = onQuitSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    for (int s : {SIGTERM, SIGHUP, SIGINT}) ::sigaction(s, &sa, nullptr);
}

/// Legion-family machine outside the known-model whitelist (sysinfo::knownModel):
/// say so and ask for a GitHub report, then keep running. "Don't show again" is
/// remembered per model name, so a different machine asks again.
// Translation context for the free functions of this file.
struct MainText { Q_DECLARE_TR_FUNCTIONS(MainText) };

static void warnUnknownModel() {
    const QString model = sysinfo::dmiClean(QStringLiteral("product_version"))
                              .value_or(sysinfo::dmiClean(QStringLiteral("product_family"))
                                            .value_or(sysinfo::dmiClean(QStringLiteral("product_name")).value_or(QStringLiteral("unknown"))));
    std::fprintf(stderr, "centurion: model %s is not in the supported-model list; please report it on GitHub\n", qPrintable(model));
    QSettings st(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"),
                 QSettings::IniFormat);
    if (st.value(QStringLiteral("unknown_model/dismissed")).toString() == model) return;

    const QString info = sysinfo::reportInfo();
    QMessageBox box(QMessageBox::Warning, MainText::tr("Centurion — model not supported"),
                    MainText::tr("This model (%1) is not supported yet.\n\n"
                                 "Centurion has not been tested on it, and some firmware features may be "
                                 "missing or behave differently. Please send your system information on GitHub "
                                 "so support can be added.").arg(model));
    box.setDetailedText(info);
    auto *report = box.addButton(MainText::tr("Report on GitHub"), QMessageBox::AcceptRole);
    auto *copy = box.addButton(MainText::tr("Copy system info"), QMessageBox::ActionRole);
    auto *cont = box.addButton(MainText::tr("Continue"), QMessageBox::RejectRole);
    box.setDefaultButton(report);
    box.setEscapeButton(cont);
    auto *dontAsk = new QCheckBox(MainText::tr("Don't show again for this model"));
    box.setCheckBox(dontAsk);

    for (;;) {
        box.exec();
        if (box.clickedButton() == copy) { QApplication::clipboard()->setText(info); continue; }
        if (box.clickedButton() == report) {
            QApplication::clipboard()->setText(info);  // in case the browser drops a long query
            QUrl url(QStringLiteral(CENTURION_ISSUES_URL));
            QUrlQuery q;
            q.addQueryItem(QStringLiteral("title"), QStringLiteral("Model support: %1").arg(model));
            q.addQueryItem(QStringLiteral("body"),
                           QStringLiteral("Centurion reported this model as not supported.\n\n```\n%1\n```\n").arg(info));
            url.setQuery(q);
            QDesktopServices::openUrl(url);
        }
        break;
    }
    if (dontAsk->isChecked()) st.setValue(QStringLiteral("unknown_model/dismissed"), model);
}

// Change the ID for each new bulletin so earlier dismissals stay scoped to that bulletin.
static const char WHATS_NEW_ID[] = "experimental-2026-12-05";

static QString whatsNewSettingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini");
}

static void showWhatsNew(QWidget *parent) {
    auto item = [](const QString &lead, const QString &rest) { return QStringLiteral("<li><b>%1</b> %2</li>").arg(lead.toHtmlEscaped(), rest.toHtmlEscaped()); };
    const QString html =
        QStringLiteral("<h3>%1</h3><ul>").arg(MainText::tr("Experimental updates · 4–5 December 2026")) +
        item(MainText::tr("Lighting in three sections"),
             MainText::tr("The Lighting tab now has Profile editor, Live effects and Resource Reactive sections, each with room of its own. The tab opens on the section you used last.")) +
        item(MainText::tr("Resource Reactive"),
             MainText::tr("Turn the keyboard into gauges for CPU load, AMD GPU load, memory use, disk activity, temperatures and battery charge. Keys fill from the bottom row up like a level meter, over a background colour you choose.")) +
        item(MainText::tr("Choose keys on the keyboard itself"),
             MainText::tr("Click or drag across keys on a large, zoomable keyboard, or add a whole group such as the number row or the numpad. Chosen keys are outlined in the gauge's colour and numbered in the order they fill.")) +
        item(MainText::tr("Live effects keep running"),
             MainText::tr("A running live effect continues after you release administrator rights or close the window to the tray. Unlock keyboard lighting again to change it.")) +
        item(MainText::tr("Switch effects in one click"),
             MainText::tr("Go straight from a sound effect to a screen effect or Resource Reactive; there is no need to turn live effects off first.")) +
        QStringLiteral("</ul>");

    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("whatsNew"));
    dlg.setWindowTitle(MainText::tr("Centurion — what's new"));
    dlg.setMinimumSize(560, 460);
    auto *lay = new QVBoxLayout(&dlg);
    auto *view = new QTextBrowser;
    view->setOpenLinks(false);
    view->setHtml(html);
    lay->addWidget(view, 1);
    auto *dontAsk = new QCheckBox(MainText::tr("Don't show again"));
    lay->addWidget(dontAsk);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    lay->addWidget(buttons);
    dlg.exec();
    if (dontAsk->isChecked())
        QSettings(whatsNewSettingsPath(), QSettings::IniFormat).setValue(QStringLiteral("whats_new/hidden"), QString::fromLatin1(WHATS_NEW_ID));
}

/// Calls showWhatsNew() once, when the window is first shown (also when Centurion starts in the tray).
class WhatsNewOnShow final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (e->type() != QEvent::Show || !obj->isWidgetType()) return false;
        obj->removeEventFilter(this);
        QPointer<QWidget> w = static_cast<QWidget *>(obj);
        QTimer::singleShot(0, obj, [w] { if (w) showWhatsNew(w); });
        deleteLater();
        return false;
    }
};

/// Applies the application style sheet when the first window is polished, which showing or measuring it does before
/// anything else. Until then a copy waiting in the tray does not pay for the style rules Qt caches per widget.
/// PolishRequest, which Qt posts for every new widget, is dropped meanwhile: showing polishes the widget anyway.
/// A nameless menu does not count: QComboBox polishes a temporary one for its colours. The tray menu has a name.
class SheetOnFirstWindow final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (e->type() == QEvent::PolishRequest) return true;
        if (e->type() != QEvent::Polish || !obj->isWidgetType() || !static_cast<QWidget *>(obj)->isWindow()) return false;
        if (qobject_cast<QMenu *>(obj) && obj->objectName().isEmpty()) return false;
        // Quick Settings from the tray: the main window behind it stays unstyled.
        if (auto *panel = qobject_cast<QuickPanel *>(obj)) { theme::applySheetTo(panel); return false; }
        qApp->removeEventFilter(this);
        deleteLater();
        theme::applySheet(*qApp);
        return false;
    }
};

int main(int argc, char **argv) {
    perfprobe::mark("main");
    // The unlocked window holds the PIN grant (unlock.rs): unlock::sealProcess(). The other entries below seal at
    // once; the live GUI right after the desktop portal has identified it (ScreenPortal::registerEarly).
    // Internal launcher entry, never fall through to a live GUI on failure.
    for (int i=1; i<argc; ++i) if (std::strcmp(argv[i], "--simulate-shell") == 0) {
        unlock::sealProcess();
        if (argc != 2 || !simulationguard::enter()) {
            std::fputs("centurion: real-shell simulation isolation unavailable; refusing to start.\n", stderr);
            return 2;
        }
        qputenv("QT_QPA_PLATFORM", "offscreen");
        for (const char *var : {"HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"})
            qputenv(var, QByteArray("/state/") + var);
        ::chmod("/state/XDG_RUNTIME_DIR", 0700);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("/state/XDG_CONFIG_HOME"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, QStringLiteral("/state/XDG_CONFIG_HOME"));
        QApplication app(argc, argv);
        app.setApplicationName("Centurion Simulation");
        app.setApplicationVersion(CENTURION_VERSION);
        theme::load(); i18n::install(app);
        app.installEventFilter(new NoComboWheel(&app));
        app.installEventFilter(new SpinSelectAll(&app));
        app.installEventFilter(new DialogSizes(&app));
        app.installEventFilter(new ComboPopupDefer(&app));
        return simulation::runRealShell(app);
    }
    // Dispatch before settings, device checks, sockets, tray or MainWindow.
    // No real hardware object or helper route is reachable in this workspace.
    bool simulated = false;
    for (int i = 1; i < argc; ++i) if (QByteArray(argv[i]) == "--simulate") simulated = true;
    if (simulated) {
        unlock::sealProcess();
        QTemporaryDir sandbox;
        if (!sandbox.isValid()) return 1;
        for (const char *var : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"})
            qputenv(var, QFile::encodeName(sandbox.path()));
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, sandbox.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, sandbox.path());
        QApplication app(argc, argv);
        app.setApplicationName("Centurion Simulation");
        theme::load(); i18n::install(app);
        return simulation::run(app);
    }
    if (argc == 3 && std::strcmp(argv[1], "--vf-clock-probe") == 0) {
        unlock::sealProcess();
        return vfprobe::run(argv[2]);
    }
    // Before QApplication: Qt 6.12 registers with the desktop portal too, in the constructor when the name is known and
    // later when it is not. Later is after registerEarly() below, and the portal refuses a second registration.
    QGuiApplication::setDesktopFileName("centurion");
    QApplication app(argc, argv);
    const HelperDrain helperDrain(app);  // destroyed after the window, before `app`
    perfprobe::mark("qapp");
    app.setApplicationName("Centurion");
    app.setApplicationVersion(CENTURION_VERSION);
    consolelog::installMessageHandler();  // Health → Console shows the messages too; they still reach the terminal
    // xdg-desktop-portal refuses a process that is not dumpable ("Portal operation not allowed": it cannot open
    // /proc/<pid>/root) and identifies a connection only once, at its first call. No PIN can be typed yet.
    ScreenPortal::registerEarly(&app, [] { unlock::sealProcess(); });
    theme::load();  // palette tokens first: the icon below is drawn in them
    i18n::install(app);  // before any widget or dialog text exists
    app.setWindowIcon(appIcon());
    app.setQuitOnLastWindowClosed(false);  // the window is a view onto a tray app
    app.installEventFilter(new NoComboWheel(&app));  // deliberate, see NoComboWheel — keep it
    app.installEventFilter(new SpinSelectAll(&app));
    app.installEventFilter(new DialogSizes(&app));
    app.installEventFilter(new ComboPopupDefer(&app));  // before any widget: see combopopupdefer.h

    const QStringList args = app.arguments();
    if (args.contains("--version") || args.contains("-V")) { std::printf("centurion-experimental %s\n", CENTURION_VERSION); return 0; }
    const bool withWindow = args.contains("--window") || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT")
                            || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN");

    // Legion / LOQ / IdeaPad Gaming only. The root helpers refuse other
    // machines as well; this just says so before anything is shown. The
    // install-time PGO training run (helpers disabled) may build elsewhere.
    if (QString why; !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && !sysinfo::supportedMachine(&why)) {
        std::fprintf(stderr, "centurion: %s\n", qPrintable(QString(why).replace('\n', ' ')));
        if (withWindow) {  // started from the menu; the login autostart stays silent
            theme::apply(app);
            // Inventory only: what Centurion read, no controls and no helper writes.
            QMessageBox box(QMessageBox::Information, QStringLiteral("Centurion"), why, QMessageBox::Ok);
            box.setInformativeText(QObject::tr("Read-only hardware inventory. Hardware controls are unavailable."));
            box.setDetailedText(sysinfo::machineInventory());
            box.setTextInteractionFlags(Qt::TextSelectableByMouse);
            box.exec();
        }
        return 1;
    }

    // Taken before any window, tray or helper exists; held until main() returns.
    QLockFile lock(lockPath());
    lock.setStaleLockTime(0);  // stale only if the owning PID is gone, never by age
    if (!lock.tryLock(0)) {
        if (lock.error() == QLockFile::LockFailedError) {
            qint64 pid = 0;
            QString host, name;
            lock.getLockInfo(&pid, &host, &name);
            if (!pingRunning(withWindow) && withWindow)
                std::fprintf(stderr, "centurion: already running (pid %lld) but it did not answer.\n", pid);
            return 0;
        }
        std::fprintf(stderr, "centurion: cannot take the instance lock %s (%s); refusing to start a second copy.\n",
                     qPrintable(lockPath()), lock.error() == QLockFile::PermissionError ? "permission denied" : "unknown error");
        return 1;
    }

    // We own the lock, so any socket left behind is from a dead instance.
    QLocalServer::removeServer(instanceKey());
    QPointer<MainWindow> instanceWindow;
    bool raisePending = false;
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (server.listen(instanceKey())) {
        QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
            QLocalSocket *c = server.nextPendingConnection();
            const auto receive = [c, &instanceWindow, &raisePending] {
                if (!c->canReadLine()) return;
                if (c->readLine() == "raise\n") {
                    if (instanceWindow) { instanceWindow->showNormal(); instanceWindow->raise(); instanceWindow->activateWindow(); }
                    else raisePending = true;
                }
                c->disconnectFromServer();
                c->deleteLater();
            };
            QObject::connect(c, &QLocalSocket::readyRead, c, receive);
            receive();
        });
    } else {
        std::fprintf(stderr, "centurion: instance socket unavailable (%s); a second launch cannot raise this window.\n",
                     qPrintable(server.errorString()));
    }

    theme::applyBase(app);
    MainWindow win;
    perfprobe::mark("window_built");
    installQuitSignals(app, win);
    // After the build: see theme.h. A start in the tray waits until a window needs it.
    if (withWindow || raisePending) theme::applySheet(app);
    else app.installEventFilter(new SheetOnFirstWindow(&app));
    if (!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && !sysinfo::knownModel()) warnUnknownModel();

    (new DbusApi(&win))->registerOnBus();
    if (!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") && qEnvironmentVariableIsEmpty("CENTURION_SCREENSHOT") &&
        QSettings(whatsNewSettingsPath(), QSettings::IniFormat).value(QStringLiteral("whats_new/hidden")).toString() != QLatin1String(WHATS_NEW_ID))
        win.installEventFilter(new WhatsNewOnShow(&win));
    // Wire alerts once, even on desktops without a system tray. Only
    // showing the icon and enabling hide-on-close depend on the panel.
    installTray(&win, new Tray(&win));
    instanceWindow = &win;
    perfprobe::mark("tray_ready");
    perfprobe::watchWindow(&win);
    if (withWindow || raisePending) win.show();

    if (auto *t = win.findChild<QTabWidget *>(); t && qEnvironmentVariableIsSet("CENTURION_TAB"))
        t->setCurrentIndex(qEnvironmentVariableIntValue("CENTURION_TAB"));
    // Dev aid: CENTURION_SCREENSHOT=/path.png renders the window once and exits.
    if (const QByteArray shot = qgetenv("CENTURION_SCREENSHOT"); !shot.isEmpty())
        QTimer::singleShot(1500, &app, [&win, &app, shot] { win.grab().save(QString::fromLocal8Bit(shot)); app.quit(); });
    // Build aid (install.sh --pgo): walk every tab and sub-tab, render each a
    // few times, then quit — a representative profile for the GUI's hot paths.
    if (const int rounds = qEnvironmentVariableIntValue("CENTURION_PGO_TRAIN"); rounds > 0)
        QTimer::singleShot(1000, &app, [&win, &app, rounds] {
            for (int r = 0; r < rounds; ++r)
                for (QTabWidget *t : win.findChildren<QTabWidget *>())
                    for (int i = 0; i < t->count(); ++i) {
                        t->setCurrentIndex(i);
                        QCoreApplication::processEvents();
                        (void)win.grab();
                    }
            app.quit();
        });
    const int rc = app.exec();
    instanceWindow.clear();
    if (!theme::restartRequested()) return rc;
    // Theme change: start again in place with the window open. Lock and socket
    // go first, or the new process would find this one still running.
    server.close();
    lock.unlock();
    std::vector<char *> av(argv, argv + argc);
    char window[] = "--window";
    if (!args.contains(QStringLiteral("--window"))) av.push_back(window);
    // Tells the new process this is a theme restart, not a login: no startup scene.
    char themeRestart[] = "--theme-restart";
    if (!args.contains(QStringLiteral("--theme-restart"))) av.push_back(themeRestart);
    av.push_back(nullptr);
    ::execv("/proc/self/exe", av.data());
    std::perror("centurion: restart failed");
    return rc;
}
