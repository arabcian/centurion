#include "presetstorage.h"
#include "privileged.h"
#include "tray.h"
#include "quickpanel.h"
#include "trayicons.h"
#include "tunehistory.h"
#include "traymenu.h"
#include "operationevents.h"

#include <QCursor>
#include "experimentalui.h"
#include "coolingpage.h"
#include "launcherwatch.h"
#include "driftwatch.h"
#include "lidwatch.h"
#include "smartwatch.h"
#include "healthtab.h"
#include "hometab.h"
#include "inteltab.h"
#include "lightingaccess.h"
#include "lightingtab.h"
#include "reactivelighting.h"
#include "mainwindow.h"
#include "notifyprefs.h"
#include "nvidiatab.h"
#include "optimizetab.h"
#include "ryzentab.h"
#include "platformprofile.h"
#include "sceneicons.h"
#include "scenes.h"
#include "scenestab.h"
#include "theme.h"
#include "unlock.h"
#include "glyphs.h"
#include <QActionGroup>
#include <QApplication>
#include <algorithm>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QDesktopServices>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QVersionNumber>
#include <QSettings>
#include <QPainter>
#include <QPixmap>
#include <QRectF>
#include <QSvgRenderer>
#include <QTimer>

static constexpr int MAX_ALERT_PREVIEWS = 5;
static constexpr int APPLY_COOLDOWN_MS = 2500;
static constexpr int TUNE_HISTORY_MS = 1500;
static constexpr int COOLING_CHECK_MS = 3 * 60 * 1000;  // after login settles
static constexpr int CO_VERIFY_POLL_MS = 60000;
static constexpr int CARD_CHECK_MS = 1500;  // the card of the menu is on the screen by then, or never
static constexpr int CARD_REFRESH_MS = 100;  // a write reports its start and its steps in a row
static constexpr int POWER_SETTLE_MS = 700;  // Fn+Q steps through the modes: only the last one counts
static constexpr int PICTURE_PX = 128;
static const QString SCENE_TOPIC = QStringLiteral("scene"), POWER_TOPIC = QStringLiteral("power");
static const QString CO_VERIFY_ALERT = QStringLiteral("/run/centurion/ryzen-co-verify-alert.json");

static QImage scenePicture(const QString &name, int badge = sceneicons::None) {
    const auto studio = scenes::load(name).value_or(scenes::Scene{}).studio;
    return sceneicons::scene(studio.value("icon").toString(), sceneicons::color(studio), PICTURE_PX, badge);
}

/// Every common size is drawn from the vector instead of scaling one bitmap down (the tray asks for 22-24 px).
static QIcon renderedIcon(const QByteArray &svg) {
    QSvgRenderer r(svg);
    QIcon icon;
    if (!r.isValid()) return icon;
    for (int s : {16, 22, 24, 32, 36, 44, 48, 64, 128, 256}) {
        QPixmap pm(s, s);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        r.render(&p, QRectF(0, 0, s, s));
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

/// The compiled-in SVG `name` in the colours of the theme. Start-up asks for the same icon several times
/// (application, window, header, tray): each set of colours is drawn once.
static QIcon brandIcon(const QString &name) {
    static QHash<QString, QIcon> rendered;
    const QString key = name + QLatin1String(theme::ACCENT) + QLatin1String(theme::BG0) + QLatin1String(theme::BG1)
                        + QLatin1String(theme::BG4) + QLatin1String(theme::BORDER);
    if (const auto it = rendered.constFind(key); it != rendered.cend()) return *it;
    if (rendered.size() >= 6) rendered.clear();  // each tried theme or accent leaves half a megabyte per icon behind
    QFile f(QStringLiteral(":/%1.svg").arg(name));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QByteArray svg = f.readAll();
    if (theme::experimentalEnabled() && theme::richGraphics()) {
        // The helmet and the frame take the accent, never too dark for the lines drawn on them.
        // The crest is the same in every theme.
        static constexpr float MIN_LIGHTNESS = 0.66f;
        QColor metal = QColor(QLatin1String(theme::ACCENT)).toHsl();
        if (metal.lightnessF() < MIN_LIGHTNESS)
            metal = QColor::fromHslF(std::max(0.f, float(metal.hslHueF())), metal.hslSaturationF(), MIN_LIGHTNESS);
        svg.replace("#eba55b", metal.name().toLatin1()).replace("#33445a", theme::BG4).replace("#131a24", theme::BG0);
        if (QColor(QLatin1String(theme::BG0)).lightnessF() > 0.5) svg.replace("#0a0e14", theme::BORDER);  // the lower edge of a light tile
    } else {
        svg.replace("#eba55b", theme::ACCENT).replace("#191a1e", theme::BG1);
    }
    return *rendered.insert(key, renderedIcon(svg));
}

QIcon appIcon() {
    return brandIcon(theme::experimentalEnabled() && theme::richGraphics() ? QStringLiteral("centurion") : QStringLiteral("centurion-classic"));
}

/// The same helmet without the tile and with fewer, larger parts: it fills the 16-24 px of a panel, and its
/// dark outline separates it from light and dark panels alike.
static QIcon trayIcon() {
    return theme::experimentalEnabled() && theme::richGraphics() ? brandIcon(QStringLiteral("centurion-tray")) : appIcon();
}

Tray::Tray(MainWindow *win) : QSystemTrayIcon(trayIcon(), win), win_(win), menu_(new QMenu), notifier_(new Notifier(this)) {
    theme::bindPresentation(this, [this] { setIcon(trayIcon()); });
    if (auto *reactive = win_->reactiveLighting())
        connect(reactive, &ReactiveLighting::failed, this, [this](const QString &msg) { notify(tr("Keyboard lighting"), msg); });
    setToolTip("Centurion Experimental");
    menu_->setObjectName(QStringLiteral("trayMenu"));  // main.cpp: SheetOnFirstWindow
    // Rebuilt on every open: profiles can change behind our back.
    connect(menu_, &QMenu::aboutToShow, this, &Tray::rebuild);
    // Keyboard administrator rights enabled from this menu end one minute after the menu closes.
    if (auto *access = win_->lightingAccess()) {
        adminRelease_.setSingleShot(true);
        adminRelease_.setInterval(60 * 1000);
        connect(&adminRelease_, &QTimer::timeout, access, &LightingAccess::release);
        followMenu(menu_);
        if (auto *lt = win_->lighting()) {
            connect(access, &LightingAccess::changed, this, &Tray::runLightSwitch);
            connect(lt, &LightingTab::stateChanged, this, &Tray::runLightSwitch);
            // The page shows it too, but nobody sees that behind a closed window.
            connect(lt, &LightingTab::failed, this, [this, lt](const QString &msg) { if (!lt->isVisible()) notify(tr("Keyboard lighting"), msg); });
        }
        connect(access, &LightingAccess::changed, this, [this, access] {
            if (!adminFromTray_ || access->pending()) return;
            if (!access->granted()) {
                adminFromTray_ = false;
                adminRelease_.stop();
            } else if (!menuOpen() && !(quick_ && quick_->isVisible())) {
                adminRelease_.start();
            }
        });
        connect(access, &LightingAccess::failed, this, [this](const QString &msg) { notify(tr("Keyboard lighting"), msg); });
    }
    // An alert left before this session started was not caused by it: do not replay it.
    if (const QFileInfo alert(CO_VERIFY_ALERT); alert.exists()) coVerifySeen_ = alert.lastModified().toMSecsSinceEpoch();
    // One operation can write the file more than once, and at login the window comes up first.
    tuneSoon_.setSingleShot(true);
    connect(&tuneSoon_, &QTimer::timeout, this, &Tray::checkTuneHistory);
    const auto soon = [this] { tuneSoon_.start(TUNE_HISTORY_MS); };
    connect(&tuneWatch_, &QFileSystemWatcher::fileChanged, this, soon);
    connect(&tuneWatch_, &QFileSystemWatcher::directoryChanged, this, soon);
    soon();
    coVerifyPoll_.setTimerType(Qt::VeryCoarseTimer);
    coVerifyPoll_.setInterval(CO_VERIFY_POLL_MS);
    connect(&coVerifyPoll_, &QTimer::timeout, this, &Tray::checkCoVerifyAlert);
    coVerifyPoll_.start();
    connect(&coVerifyWatch_, &QFileSystemWatcher::directoryChanged, this, &Tray::checkCoVerifyAlert);
    watchCoVerify();
    // Left click: Quick Settings. Double or middle click: the window, as before.
    quick_ = new QuickPanel(win_, [this] { return claimCooldown(); }, [this] { win_->reveal(); });
    connect(this, &QSystemTrayIcon::activated, this, [this](ActivationReason r) {
        if (r == Trigger) {
            if (quick_->isVisible()) quick_->hide();
            else if (!quick_->justHidden()) {
                adminRelease_.stop();  // rights granted from the tray stay while the panel is open
                const QRect icon = geometry();
                quick_->popup(icon.isValid() ? icon.center() : QCursor::pos());
            }
        } else if (r == DoubleClick || r == MiddleClick) {
            quick_->hide();
            toggleWindow();
        }
    });
    if (auto *access = win_->lightingAccess()) {
        connect(quick_, &QuickPanel::unlockRequested, this, [this, access] {
            if (access->granted() || access->pending()) return;
            adminFromTray_ = true;
            access->grant();
        });
        connect(quick_, &QuickPanel::closed, this, [this, access] {
            if (adminFromTray_ && access->granted() && !menuOpen()) adminRelease_.start();
        });
    }
    setUpMenu();
    rebuild();

    // Hardware/driver faults found by the Health tab's background scan.
    connect(win_->health(), &HealthTab::alert, this, [this](const QString &category, const QString &severity, const QString &t, const QString &m) {
        gatedNotify(category, severity, t, m);
    });
    // The dGPU stayed awake on battery (DgpuUsage): one alert per stretch, with a button to its page.
    connect(win_->health(), &HealthTab::dgpuAwake, this, [this](qint64 minutes, const QString &holders) {
        const QString who = holders.isEmpty() ? tr("Nothing identified as holding it.") : tr("Held by: %1").arg(holders);
        notify(tr("dGPU awake for %1 min on battery").arg(minutes), who + tr("\nHealth → dGPU power for details."),
               {{tr("Show"), [this] { win_->health()->openDgpuPage(); win_->showTab(QStringLiteral("Health")); }}});
    });
    // Fan guard dropped fixed fan speeds after a temperature spike.
    connect(win_->home(), &HomeTab::alert, this, [this](const QString &t, const QString &m) { notify(t, m); });
    // Curve guard reset a curve after an error: offer to put the profile back (same path as the tray menu).
    connect(win_->health(), &HealthTab::curveReset, this, [this](const QString &group, const QString &profile, const QString &m) {
        const bool gpu = group == QLatin1String("gpu");
        const QString title = gpu ? tr("GPU curve guard") : tr("CPU curve guard");
        if (profile.isEmpty()) { gatedNotify(notifyprefs::CURVE, QString(), title, m); return; }
        gatedNotify(notifyprefs::CURVE, QString(), title, m + tr("\nWas: '%1'").arg(profile), {{tr("Undo"), [this, gpu, title, profile] {
            if (!claimCooldown()) return;
            if (gpu) {
                applyGpuProfile(title, profile);
                return;
            }
            win_->scenes()->applyCpuProfile(profile, false, [this, title, profile](bool ok, const QString &r) {
                notify(title, ok ? tr("Profile '%1' applied again.").arg(profile) : tr("Profile '%1': %2").arg(profile, r));
            });
        }}});
    });

    // Heroic / Bottles games noticed by the launcher watch.
    if (LauncherWatch *lw = win_->launchers()) {
        connect(lw, &LauncherWatch::gameStarted, this, [this](const QString &g, const QString &src) {
            notify(tr("%1 game detected").arg(src), tr("%1 — game mode started.").arg(g));
        });
        connect(lw, &LauncherWatch::gameEnded, this, [this](const QString &g, const QString &src) {
            notify(tr("%1 game closed").arg(src), tr("%1 — game mode ended.").arg(g));
            flushDeferred();
        });
    }

    if (DriftWatch *dw = win_->drift()) {
        connect(dw, &DriftWatch::drift, this, [this, dw](const QStringList &lines, const QString &culprits) {
            if (lines.isEmpty()) return;
            notify(tr("Settings changed outside Centurion"),
                   lines.mid(0, 3).join('\n') + (lines.size() > 3 ? QStringLiteral("\n…") : QString())
                       + (culprits.isEmpty() ? QString() : tr("\nRunning: %1").arg(culprits))
                       + tr("\nOptimizations tab → Re-apply."),
                   {{tr("Re-apply"), [dw] { dw->reapply(); }}});
        });
    }

    if (SmartWatch *sw = win_->smart()) {
        connect(sw, &SmartWatch::alert, this, [this](const QStringList &lines) {
            gatedNotify(notifyprefs::SMART, QString(), tr("Disk health"), lines.join(QLatin1Char('\n')) + tr("\nHealth → SMART for details."));
        });
    }

    // Lid shut for longer than the Sleep page's limit while the machine stays awake.
    if (LidWatch *lw = win_->lid()) {
        connect(lw, &LidWatch::warm, this, [this](const QString &m) { gatedNotify(notifyprefs::HEAT, QString(), tr("Laptop awake with the lid closed"), m); });
    }

    powerShown_ = pp::Watcher::instance().current().value_or(QString());
    powerNotice_.setSingleShot(true);
    powerNotice_.setInterval(POWER_SETTLE_MS);
    connect(&powerNotice_, &QTimer::timeout, this, &Tray::notifyPowerMode);
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &Tray::powerModeChanged);

    // Scene results reach the desktop even with the Scenes editor open.
    // External game hooks report the terminal receipt, not just a name change.
    SceneEngine *eng = win_->scenes();
    const auto appliedText = [](const QString &n) {
        const auto scene = scenes::load(n);
        const QString what = scene ? ScenesTab::summary(*scene) : QString();
        return what.isEmpty() ? tr("Scene apply finished.") : what;
    };
    connect(eng, &SceneEngine::finished, this, [this, appliedText](const QString &n, bool ok, const QStringList &log) {
        const auto outcome = win_->scenes()->lastOutcome();
        const bool partial = outcome == QLatin1String("partial") || outcome == QLatin1String("interrupted");
        if (n.isEmpty() && ok) return;
        const QList<NotifyAction> details{{tr("Details"), [this] { win_->showTab(QStringLiteral("Scenes")); }}};
        if (n.isEmpty()) { if (!ok && !log.isEmpty()) notify(tr("Scenes"), log.join('\n'), details); return; }
        QStringList bad;
        for (const QString &l : log) if (l.startsWith(QStringLiteral("✗"))) bad << l.mid(2);
        if (bad.isEmpty() && (!ok || partial)) bad = log;
        const bool success = ok && !partial;
        const QString successText = outcome == QLatin1String("deferred_pending")
            ? tr("Scene applied; GPU curve pending.") : appliedText(n);
        const int badge = success ? sceneicons::None : partial ? sceneicons::Partial : sceneicons::Failed;
        notifyScene(n, tr("Scene: %1").arg(n), success ? successText : (bad.isEmpty() ? tr("Scene incomplete.") : bad.join('\n')), success ? QList<NotifyAction>() : details, badge);
    });
    connect(eng, &SceneEngine::activeSceneChanged, this, [this](const QString &n, bool game) {
        setToolTip(tr("Centurion — scene: %1").arg(n));
        if (!game) flushDeferred();
    });
    connect(eng, &SceneEngine::externalSceneFinished, this, [this, appliedText](const QString &n, bool game, bool ok, const QString &detail) {
        const QList<NotifyAction> actions{{tr("Details"), [this] { win_->showTab(QStringLiteral("Scenes")); }}};
        notifyScene(n, game ? tr("Game scene: %1").arg(n) : tr("Scene: %1").arg(n),
               detail.isEmpty() ? (ok ? appliedText(n) : tr("Scene incomplete.")) : detail,
               ok ? QList<NotifyAction>() : actions, ok ? sceneicons::None : sceneicons::Partial);
    });
    connect(win_, &MainWindow::safeModeFinished, this, [this](bool ok, const QString &log) {
        notify(ok ? tr("Safe mode: done") : tr("Safe mode: some steps failed"), log);
    });
    connect(eng, &SceneEngine::started, this, [this](const QString &n) { setToolTip(tr("Centurion — applying scene '%1'…").arg(n)); });
    connect(eng, &SceneEngine::finished, this, [this](const QString &n, bool ok) {
        if (!n.isEmpty()) setToolTip(ok ? tr("Centurion — scene: %1").arg(n) : tr("Centurion — scene: %1 (partly applied)").arg(n));
    });

    // An overdue cooling test: checked once, a few minutes after start-up (as the backup reminder's first check); nothing repeats.
    QTimer::singleShot(COOLING_CHECK_MS, this, [this] { coolingReminder(); });
}

/// Plasma draws a menu it is given in its own style, and with Plasma's Qt integration a tray icon without a menu is not
/// told about a right click at all. So Plasma gets an empty menu: it asks that menu to get ready on every right click,
/// finds nothing to show, and Centurion opens its card.
void Tray::setUpMenu() {
    shell_ = menu_;
    if (theme::experimentalEnabled() && TrayPopup::supported()) {
        card_ = new TrayMenu(menu_);
        connect(this, &QObject::destroyed, card_, &QObject::deleteLater);
        // Closing this presentation cancels its watchdog and any queued refresh. A later
        // popup resets drawn(), so an old watchdog must not judge that new presentation.
        connect(card_, &TrayMenu::closed, this, [this] {
            cardCheck_.stop();
            cardRefresh_.stop();
        });
        if (auto *access = win_->lightingAccess())
            connect(card_, &TrayMenu::closed, this, [this, access] {
                if (adminFromTray_ && access->granted() && !(quick_ && quick_->isVisible())) adminRelease_.start();
            });
        // The menu stays open after a choice: what the choice changes is shown as it happens.
        cardRefresh_.setSingleShot(true);
        cardRefresh_.setInterval(CARD_REFRESH_MS);
        connect(&cardRefresh_, &QTimer::timeout, card_, [this] {
            if (!card_ || !card_->isVisible()) return;
            rebuild();
            if (card_) card_->reload();
        });
        const auto refresh = [this] { if (card_ && card_->isVisible()) cardRefresh_.start(); };
        connect(card_, &TrayMenu::acted, card_, refresh);
        connect(&operations::events(), &operations::Events::changed, card_, refresh);
        connect(win_->home(), &HomeTab::profileChanged, card_, refresh);
        connect(win_->scenes(), &SceneEngine::pausedChanged, card_, refresh);
        connect(win_->scenes(), &SceneEngine::started, card_, refresh);
        connect(win_->scenes(), &SceneEngine::finished, card_, refresh);
        connect(win_->scenes(), &SceneEngine::activeSceneChanged, card_, refresh);
        shell_ = new QMenu;
        connect(shell_, &QMenu::aboutToShow, this, &Tray::openCard);
        cardCheck_.setSingleShot(true);
        cardCheck_.setInterval(CARD_CHECK_MS);
        connect(&cardCheck_, &QTimer::timeout, this, [this] { if (card_ && !card_->drawn()) giveMenuToDesktop(); });
    }
    setContextMenu(shell_);
}

void Tray::followMenu(QMenu *menu) {
    auto *access = win_->lightingAccess();
    if (!access) return;
    connect(menu, &QMenu::aboutToShow, &adminRelease_, &QTimer::stop);
    connect(menu, &QMenu::aboutToHide, this, [this, access] {
        if (adminFromTray_ && access->granted()) adminRelease_.start();
    });
}

void Tray::openCard() {
    // Queued: the desktop waits for the answer to the call that brought us here.
    if (card_) QTimer::singleShot(0, card_, [this] {
        if (!card_ || card_->isVisible() || card_->justHidden()) return;
        quick_->hide();
        adminRelease_.stop();
        rebuild();
        const QRect icon = geometry();
        // Arm before popup: a synchronous close during show must cancel this check too.
        cardCheck_.start();
        card_->popup(icon.isValid() ? QPoint(icon.left() + TrayPopup::ICON_HALF, icon.center().y()) : QCursor::pos());
    });
}

void Tray::giveMenuToDesktop() {
    if (!card_) return;
    cardCheck_.stop();
    cardRefresh_.stop();
    qWarning("The tray menu could not be shown as a card; the desktop draws it from now on.");
    card_->hide();
    card_->deleteLater();
    card_ = nullptr;
    shell_->disconnect(this);
    connect(shell_, &QMenu::aboutToShow, this, &Tray::rebuild);
    menu_->deleteLater();
    menu_ = shell_;  // the desktop keeps the menu it has, now with the entries
    followMenu(menu_);
    rebuild();
}

bool Tray::menuOpen() const { return menu_->isVisible() || (card_ && card_->isVisible()); }

void Tray::coolingReminder() {
    const QSettings st(coolingreminder::settingsPath(), QSettings::IniFormat);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QFile store(coolingreminder::storePath());
    const qint64 lastClean = store.open(QIODevice::ReadOnly) ? coolingreminder::lastCleanRun(store.readAll()) : 0;
    const int days = st.value(QStringLiteral("cooling/remind_days"), 120).toInt();
    if (!coolingreminder::reminderDue(lastClean, st.value(QStringLiteral("cooling/last_reminder"), 0).toLongLong(), now, days)) return;
    QSettings(coolingreminder::settingsPath(), QSettings::IniFormat).setValue(QStringLiteral("cooling/last_reminder"), now);
    gatedNotify(notifyprefs::COOLING, QString(), tr("Cooling test overdue"),
                tr("The last clean cooling test was %1 days ago. Health → Cooling → Run cooling test.").arg((now - lastClean) / 86400));
}

// The helper replaces the file by rename: its directory reports that. Until the directory exists, /run reports it.
void Tray::watchCoVerify() {
    const QString dir = QFileInfo(CO_VERIFY_ALERT).absolutePath(), parent = QFileInfo(dir).absolutePath();
    if (coVerifyWatch_.directories().contains(dir)) return;
    if (QFileInfo(dir).isDir() && coVerifyWatch_.addPath(dir)) coVerifyWatch_.removePath(parent);
    else if (!coVerifyWatch_.directories().contains(parent)) coVerifyWatch_.addPath(parent);
}

void Tray::checkCoVerifyAlert() {
    watchCoVerify();
    const QFileInfo info(CO_VERIFY_ALERT);
    if (!info.exists() || info.ownerId() != 0 || info.size() > 16 * 1024) return;
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
    if (mtime == coVerifySeen_) return;
    coVerifySeen_ = mtime;
    QFile file(CO_VERIFY_ALERT);
    if (!file.open(QIODevice::ReadOnly)) return;
    const QJsonObject alert = QJsonDocument::fromJson(file.read(16 * 1024)).object();
    const QString verification = alert.value(QStringLiteral("verification")).toString();
    if (verification != QLatin1String("mismatch") && verification != QLatin1String("unavailable")) return;
    QStringList lines;
    const QString profile = alert.value(QStringLiteral("profile")).toString();
    const QString op = alert.value(QStringLiteral("op")).toString();
    lines << (profile.isEmpty() ? tr("Operation: %1").arg(op) : tr("Profile '%1' (%2)").arg(profile, op));
    lines << (verification == QLatin1String("mismatch") ? tr("The live offsets did not match the requested curve.")
                                                        : tr("The live offsets could not be read back."));
    const QString detail = alert.value(QStringLiteral("detail")).toString(alert.value(QStringLiteral("error")).toString());
    if (!detail.isEmpty()) lines << detail;
    const QString rollback = alert.value(QStringLiteral("rollback_verification")).toString();
    if (rollback == QLatin1String("verified")) lines << tr("The previous curve was restored and verified.");
    else if (alert.value(QStringLiteral("state")).toString() == QLatin1String("unknown"))
        lines << tr("The active Curve Optimizer state is unknown.");
    notify(tr("Curve Optimizer verification"), lines.join(QLatin1Char('\n')));
}

void Tray::checkTuneHistory() {
    // The helper replaces the file, which ends its watch. The directory is watched only until there is a file.
    const QString file = tunehistory::FILE, dir = QFileInfo(file).absolutePath();
    if (tuneWatch_.files().contains(file) || tuneWatch_.addPath(file)) tuneWatch_.removePath(dir);
    else { if (!tuneWatch_.directories().contains(dir)) tuneWatch_.addPath(dir); return; }

    const auto records = tunehistory::load();
    if (records.isEmpty()) return;
    QSettings st;
    const QString key = QStringLiteral("optimize/history_seen");
    const qint64 newest = records.first().when, seen = st.value(key, newest).toLongLong();
    if (!st.contains(key) || newest != seen) st.setValue(key, newest);
    if (newest <= seen) return;

    using Notice = tunehistory::Notice;
    const bool looking = win_->isVisible() && !win_->isMinimized();  // the page itself says it
    const auto notices = tunehistory::notices(records, seen, tuneTold_);
    QSet<int> told;  // the newest of each kind is enough: the history has the others
    for (const Notice &n : notices) {
        if ((looking && n.kind != Notice::Crash) || told.contains(n.kind)) continue;
        told.insert(n.kind);
        const auto &r = records.at(n.record);
        const tunerefusal::Words words;
        QStringList names;
        for (const QString &k : n.keys.mid(0, MAX_ALERT_PREVIEWS)) names << QStringLiteral("“%1”").arg(words.title(k));
        QString list = names.join(QStringLiteral(", "));
        if (n.keys.size() > names.size()) list += tr(" and %n more", nullptr, int(n.keys.size() - names.size()));
        QString title, text;
        switch (n.kind) {
        case Notice::Crash:
            title = tr("The computer stopped during a trial");
            text = tr("It did not shut down properly while %1 was being tried. The change may have been the reason, so it was not written again.").arg(list);
            break;
        case Notice::Expired:
            title = tr("The old values are back");
            text = tr("Nobody confirmed the trial of %1 in time.").arg(list);
            break;
        case Notice::Guard:
            title = tr("The guard took values back");
            text = tr("The computer began to stall, so %1 went back to the old value.").arg(list);
            break;
        case Notice::Skipped: {
            title = r.source == QLatin1String("boot") ? tr("At startup, %n setting(s) were not applied", nullptr, int(n.keys.size()))
                  : r.source == QLatin1String("game") ? tr("At the start of the game, %n setting(s) were not applied", nullptr, int(n.keys.size()))
                                                      : tr("The scene did not apply %n setting(s)", nullptr, int(n.keys.size()));
            QStringList lines;
            for (const auto &f : r.failed)
                if (const QString k = f.value("key").toString(); lines.size() < 3 && n.keys.contains(k)) lines << words.title(k) + QStringLiteral(": ") + tunerefusal::sentence(f, words);
            text = lines.join(QLatin1Char('\n'));
            if (n.keys.size() > lines.size()) text += tr(" and %n more", nullptr, int(n.keys.size() - lines.size()));
            break;
        }
        }
        gatedNotify(QStringLiteral("optimize"), n.kind == Notice::Crash ? notifyprefs::CRITICAL_LEVEL : QString(), title, text,
                    {{tr("Show the setting"), [this, k = n.keys.value(0)] { win_->openSetting(k); }}});
    }
}

void Tray::toggleWindow() {
    if (win_->isVisible() && !win_->isMinimized()) {
        if (win_->confirmStopMeasurements()) win_->hide();
        return;
    }
    win_->reveal();
}

void Tray::applyGpuProfile(const QString &title, const QString &name) {
    NvidiaTab *nv = win_->nvidia();
    if (!nv) return;
    if (nv->busy()) { notify(title, tr("Still applying the previous change — try again in a moment.")); return; }
    notify(title, tr("Applying profile '%1'…").arg(name));
    nv->applyNamedProfile(name, [this, nv, title, name](bool ok, const QString &error) {
        const QList<NotifyAction> open{{tr("Show"), [this] { win_->showTab(QStringLiteral("NVIDIA Curve")); }}};
        if (!ok) notify(title, tr("Profile '%1': %2").arg(name, error.isEmpty() ? tr("not applied") : error), open);
        else if (nv->trialActive()) notify(title, tr("Profile '%1' is on trial: it goes back to stock unless you press Keep.").arg(name), open);
        else notify(title, tr("Profile '%1' applied.").arg(name));
    });
}

void Tray::switchLights(Lights to) {
    auto *access = win_->lightingAccess();
    if (!access || access->pending()) return;
    lightsWanted_ = to;
    if (access->granted()) {
        if (win_->lighting()->ready()) runLightSwitch(); else readKeyboard();
        return;
    }
    adminFromTray_ = true;
    access->grant();
}

void Tray::readKeyboard() {
    LightingTab *lt = win_->lighting();
    if (!lt->hasUnappliedChanges()) { lt->reload(); return; }
    lightsWanted_ = Lights::Keep;
    notify(tr("Keyboard lighting"), tr("The Lighting tab has changes not applied yet — apply or revert them first."));
}

void Tray::runLightSwitch() {
    if (lightsWanted_ == Lights::Keep) return;
    auto *access = win_->lightingAccess();
    auto *lt = win_->lighting();
    if (access->pending() || (access->granted() && lt->busy())) return;  // called again after it
    const Lights to = std::exchange(lightsWanted_, Lights::Keep);
    if (!access->granted() || !lt->ready()) return;  // refused, or not readable: the menu says so
    lt->setLightsOn(to == Lights::Other ? lt->brightnessTarget() == 0 : to == Lights::On);
}

bool Tray::claimCooldown() {
    if (cooldown_) { notify(QStringLiteral("Centurion"), tr("Still applying the previous change — try again in a moment.")); return false; }
    cooldown_ = true;
    QTimer::singleShot(APPLY_COOLDOWN_MS, this, [this] { cooldown_ = false; });
    return true;
}

void Tray::notify(const QString &t, const QString &m, const QList<NotifyAction> &actions, const QImage &image, const QString &topic) {
    // A newer message on the topic replaces the older one.
    notifier_->notify(topic.isEmpty() ? t : topic, t, m, actions, 2500, [this, t, m, image] {
        if (supportsMessages()) showMessage(t, m, image.isNull() ? icon() : QIcon(QPixmap::fromImage(image)), 2500);
        else qWarning("Centurion notification: tray fallback unavailable");
    }, image);
}

void Tray::notifyScene(const QString &name, const QString &title, const QString &msg, const QList<NotifyAction> &actions, int badge) {
    pp::Watcher::instance().check();
    powerNotice_.stop();
    powerShown_ = pp::Watcher::instance().current().value_or(QString());
    notify(title, msg, actions, scenePicture(name, badge), SCENE_TOPIC);
}

void Tray::powerModeChanged(const QString &profile) {
    if (scenes::profileInUse()) {
        powerShown_ = profile;
        powerNotice_.stop();
        return;
    }
    powerNotice_.start();
}

void Tray::notifyPowerMode() {
    const QString now = pp::Watcher::instance().current().value_or(QString());
    if (now.isEmpty() || now == powerShown_) return;
    const QString before = std::exchange(powerShown_, now);
    // Not held for the summary after a game: by then it is old news.
    if (notifyprefs::decide(notifyprefs::load(), notifyprefs::POWER, QString(), scenes::gameSessions() > 0) != notifyprefs::Verdict::Show) return;
    notify(tr("Power mode: %1").arg(HomeTab::profileLabel(now)),
           before.isEmpty() ? QString() : tr("Previously: %1").arg(HomeTab::profileLabel(before)), {},
           sceneicons::power(pp::meaning(now), PICTURE_PX), POWER_TOPIC);
}

void Tray::gatedNotify(const QString &category, const QString &severity, const QString &t, const QString &m, const QList<NotifyAction> &actions) {
    switch (notifyprefs::decide(notifyprefs::load(), category, severity, scenes::gameSessions() > 0)) {
    case notifyprefs::Verdict::Show: notify(t, m, actions); break;
    case notifyprefs::Verdict::Hide: break;
    case notifyprefs::Verdict::Defer:
        ++deferredCount_;
        if (deferred_.size() < MAX_ALERT_PREVIEWS)
            deferred_ << t + QStringLiteral(" — ") + QString(m).replace(QLatin1Char('\n'), QLatin1Char(' '));
        break;
    }
}

void Tray::flushDeferred() {
    if (deferred_.isEmpty() || scenes::gameSessions() > 0) return;
    QStringList lines;
    lines.swap(deferred_);
    const auto count = deferredCount_;
    deferredCount_ = 0;
    if (count > MAX_ALERT_PREVIEWS) lines << QStringLiteral("…");
    notify(tr("While gaming: %1 alert(s)").arg(count), lines.join(QLatin1Char('\n')) + tr("\nHealth → Notifications… to change this."));
}

/// Where Qt draws the menu itself, an entry with a picture has no room for its check mark.
static void markCurrent(QAction *a) {
    QFont f = a->font();
    f.setBold(a->isChecked());
    a->setFont(f);
}

/// Small interface glyph: `body` is SVG content on a 24x24 grid, drawn with `color` as stroke ("@") and, where a
/// shape asks for it, fill ("@" too). A desktop that renders the tray menu itself (DBusMenu) takes icons as the one
/// styling it carries, so colours sit in the glyphs, not in the menu text.
static QIcon glyphIcon(const char *body, const char *color) {
    // Experimental: the lit tile of the pages (dials::tile).
    static constexpr const char *PLAIN = "<rect x='1' y='1' width='22' height='22' rx='6' fill='@' fill-opacity='.14' stroke='none'/>"
                                         "<g transform='translate(2 2) scale(.8333)'>";
    static constexpr const char *LIT = "<defs><linearGradient id='face' x1='0' y1='0' x2='0' y2='1'><stop offset='0' stop-color='@' stop-opacity='.40'/>"
                                       "<stop offset='1' stop-color='@' stop-opacity='.12'/></linearGradient></defs>"
                                       "<rect x='.5' y='.5' width='23' height='23' rx='7.4' fill='url(#face)' stroke='@' stroke-opacity='.45' stroke-width='.9'/>"
                                       "<g transform='translate(5 5) scale(.5833)' stroke-width='2.2'>";
    QByteArray svg = QByteArrayLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='@' "
                                       "stroke-width='1.65' stroke-linecap='round' stroke-linejoin='round'>")
                     + (theme::experimentalEnabled() && theme::richGraphics() ? LIT : PLAIN) + body + "</g></svg>";
    svg.replace('@', color).replace("%surface", theme::BG1);
    static QHash<QByteArray, QIcon> drawn;  // the menu is filled anew on every change
    QIcon &icon = drawn[svg];
    if (!icon.isNull()) return icon;
    QSvgRenderer r(svg);
    for (int px : {16, 22, 32, 44, 52}) {
        QPixmap pm(px, px);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        r.render(&p, QRectF(0, 0, px, px));
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

/// An entry's picture: one quiet colour in Classic, the hue of its area in Experimental.
static QIcon areaIcon(const char *body, const char *classic, const char *area) {
    return glyphIcon(body, theme::experimentalEnabled() ? glyphs::ink(QLatin1String(area)).name().toLatin1().constData() : classic);
}

namespace glyph {
// Drawn for Centurion: plain geometric shapes on the 24 grid.
static const char *LIVE = "<path d='M2 14h4l3-8 4 13 3-10 2 5h4'/><circle cx='19' cy='5' r='1.5' fill='@' stroke='none'/>";
static const char *SCENE = "<path d='m12 2 10 5-10 5L2 7z'/><path d='m2 12 10 5 10-5M2 17l10 5 10-5'/>";
static const char *POWER = "<path d='M13 2 5 14h6l-1 8 8-12h-6z'/>";
static const char *CPU = "<rect x='6' y='6' width='12' height='12' rx='2'/><rect x='10' y='10' width='4' height='4' fill='@'/>"
                         "<path d='M9 2v3M15 2v3M9 19v3M15 19v3M2 9h3M2 15h3M19 9h3M19 15h3'/>";
static const char *GPU = "<path d='M2 3v18'/><rect x='5' y='6' width='17' height='11' rx='2'/><circle cx='13.5' cy='11.5' r='3'/><path d='M8 17v3h8v-3'/>";
static const char *TUNE = "<path d='M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12'/><circle cx='16' cy='6' r='2'/>"
                          "<circle cx='10' cy='12' r='2'/><circle cx='18' cy='18' r='2'/>";
static const char *SAFE = "<path d='M12 2 4 5v6c0 5 3.5 9 8 11 4.5-2 8-6 8-11V5z' fill='@'/>"
                          "<path d='M12 7v6M12 17v0.5' stroke='#ffffff' stroke-width='2.5'/>";
static const char *KEYBOARD = "<rect x='2' y='6' width='20' height='12' rx='2'/><path d='M6 10h0M10 10h0M14 10h0M18 10h0M7 14h10'/>";
static const char *FAN = "<circle cx='12' cy='12' r='2'/><path d='M12 10c-1-4 0-7 3-7s3 4-1 7M14 12c4-1 7 0 7 3s-4 3-7-1"
                         "M12 14c1 4 0 7-3 7s-3-4 1-7M10 12c-4 1-7 0-7-3s4-3 7 1'/>";
static const char *WINDOW = "<rect x='3' y='4' width='18' height='16' rx='3'/><path d='M3 9h18M7 6.5h.1'/>";
static const char *QUIT = "<path d='M12 3v8'/><path d='M7 6a8 8 0 1 0 10 0'/>";
static const char *HEALTH = "<path d='M5 4h14a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2z'"
                            "/><path d='M5 12h3l2-4 3 8 2-4h4'/>";
static const char *RESET = "<path d='M4 10a8 8 0 1 1 2 8M4 4v6h6'/>";
static const char *SUN = "<circle cx='12' cy='12' r='4'/>"
                         "<path d='M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1.5 1.5m11 11L19 19M5 19l1.5-1.5m11-11L19 5'/>";
}

/// Classic has no pictures on the entries of its pages.
static QIcon entryIcon(const QByteArray &body, const QColor &color) {
    return theme::experimentalEnabled() ? glyphIcon(body.constData(), color.name().toLatin1().constData()) : QIcon();
}
static QIcon entryIcon(const QByteArray &body, const char *area) { return entryIcon(body, glyphs::ink(QLatin1String(area))); }

/// `hue` in the lightness of glyphs::ink(); -1: the quiet tone.
static QColor hueColor(int hue) {
    const bool light = QColor(QLatin1String(theme::BG0)).lightnessF() > 0.5;
    return hue < 0 ? QColor(QLatin1String(theme::FG_DIM)) : QColor::fromHsl(hue, light ? 150 : 165, light ? 82 : 170);
}
static QIcon entryIcon(const trayicons::Art &art) { return entryIcon(trayicons::body(art), hueColor(art.hue)); }

QIcon effectIcon(const QString &sceneMode) {
    const auto *art = trayicons::find(trayicons::EFFECTS, sceneMode);
    return art ? entryIcon(*art) : QIcon();
}

/// The pictures of the live effects, by the data ReactiveLighting gives its entries.
static void drawEffects(QMenu *menu) {
    if (!theme::experimentalEnabled()) return;
    for (QAction *a : menu->actions()) {
        if (const auto *art = trayicons::find(trayicons::EFFECTS, a->data().toString())) a->setIcon(entryIcon(*art));
        if (a->menu()) drawEffects(a->menu());
    }
}

static void disabledEntry(QMenu *m, const QString &t) { m->addAction(entryIcon(trayicons::NOTHING, "lens"), t)->setEnabled(false); }

static QIcon curveIcon(const char *body, const char *page, const char *area) {
    return theme::experimentalEnabled() ? areaIcon(body, theme::ACCENT, area) : experimentalui::navigationIcon(QLatin1String(page));
}

QIcon sceneMenuIcon() { return areaIcon(glyph::SCENE, theme::FG_DIM, "flask"); }

QIcon sessionLockIcon(bool unlocked) {
    QByteArray body = unlocked ? "<path d='M8 10V7a4 4 0 0 1 8 0'/>" : "<path d='M8 10V7a4 4 0 0 1 8 0v3'/>";
    body += "<rect x='4' y='10' width='16' height='12' rx='3' fill='@'/>"
            "<circle cx='12' cy='14.5' r='1.35' fill='%surface' stroke='none'/>"
            "<path d='M12 15.5V18' stroke='%surface' stroke-width='1.65'/>";
    return glyphIcon(body.constData(), unlocked ? theme::OK : theme::ACCENT);
}

void Tray::addLightingMenu() {
    auto *access = win_->lightingAccess();
    if (!access) return;

    auto *lights = menu_->addMenu(areaIcon(glyph::KEYBOARD, theme::ACCENT, "keyboard"), tr("Keyboard Lighting"));
    auto *toggle = lights->addAction(QString(), this, [this, access] {
        if (access->granted()) access->release();
        else if (!access->pending()) {
            adminFromTray_ = true;
            access->grant();
        }
    });
    const auto refreshToggle = [access, toggle] {
        const bool granted = access->granted();
        toggle->setText(access->pending() ? tr("Waiting for administrator authorization…")
                        : granted ? tr("Release administrator rights") : tr("Enable administrator rights"));
        toggle->setIcon(sessionLockIcon(granted));
        toggle->setEnabled(!access->pending());
    };
    connect(access, &LightingAccess::changed, toggle, refreshToggle);
    refreshToggle();
    lights->addSeparator();

    if (auto *lt = win_->lighting()) {
        // One entry that says what it does now. A ticked "Lights off" gave no hint that it also turns them on.
        auto *power = lights->addAction(QString(), this, [this, lt] {
            switchLights(!lt->ready() ? Lights::Other : lt->brightnessTarget() ? Lights::Off : Lights::On);
        });
        const auto refreshPower = [lt, power] {
            const bool off = lt->ready() && lt->brightnessTarget() == 0;
            power->setText(!lt->ready() ? tr("Lights on / off") : off ? tr("Turn lights on") : tr("Turn lights off"));
            power->setIcon(entryIcon(off || !lt->ready() ? trayicons::LIGHTS_ON : trayicons::LIGHTS_OFF, hueColor(off ? 45 : -1)));
            // Never grey: switchLights() waits for the keyboard, and the row keeps the focus.
        };
        connect(access, &LightingAccess::changed, power, refreshPower);
        connect(lt, &LightingTab::stateChanged, power, refreshPower);
        connect(lights, &QMenu::aboutToShow, power, refreshPower);
        refreshPower();
        auto *builtIn = lights->addMenu(areaIcon(glyph::SCENE, theme::FG_DIM, "flask"), tr("Built-in effects"));
        // Not a dead end: nothing else in this menu reads the keyboard again after one failed answer.
        auto *noKeyboard = builtIn->addAction(tr("Keyboard not read — try again"), this, &Tray::readKeyboard);
        noKeyboard->setIcon(glyphIcon(glyph::RESET, theme::WARN));
        const auto refreshStatus = [access, lt, noKeyboard] {
            noKeyboard->setVisible(access->granted() && !lt->ready() && !lt->busy());
        };
        connect(access, &LightingAccess::changed, noKeyboard, refreshStatus);
        connect(lt, &LightingTab::stateChanged, noKeyboard, refreshStatus);
        connect(builtIn, &QMenu::aboutToShow, noKeyboard, refreshStatus);
        refreshStatus();
        const auto addChoice = [this, access, lt](QMenu *menu, QActionGroup *group, const QIcon &icon, const QString &label,
                                                const auto &checked, const auto &apply) {
            auto *choice = menu->addAction(icon, label, this, apply);
            group->addAction(choice);
            choice->setCheckable(true);
            const auto refresh = [access, lt, choice, checked] {
                choice->setChecked(lt->ready() && checked());
                choice->setEnabled(access->granted() && lt->ready() && !lt->busy());
            };
            connect(access, &LightingAccess::changed, choice, refresh);
            connect(lt, &LightingTab::stateChanged, choice, refresh);
            connect(menu, &QMenu::aboutToShow, choice, refresh);
            refresh();
        };
        auto *profiles = new QActionGroup(builtIn);
        for (int p = lighting::MIN_PROFILE; p <= lighting::MAX_PROFILE; ++p) {
            static constexpr int HUES[] = {0, 32, 52, 130, 205, 285};
            addChoice(builtIn, profiles, entryIcon(trayicons::DISC, hueColor(HUES[(p - lighting::MIN_PROFILE) % std::size(HUES)])), tr("Profile %1").arg(p), [lt, p] { return p == lt->activeProfile(); },
                      [this, lt, p] {
                if (lt->hasUnappliedChanges()) {
                    notify(tr("Keyboard lighting"), tr("The Lighting tab has changes not applied yet — apply or revert them first."));
                    return;
                }
                lt->activateProfile(p);
            });
        }
        builtIn->addSeparator();
        auto *brightness = builtIn->addMenu(areaIcon(glyph::SUN, theme::ACCENT, "star"), tr("Brightness"));
        auto *levels = new QActionGroup(builtIn);
        for (int b = 1; b <= lighting::MAX_BRIGHTNESS; ++b) {
            addChoice(brightness, levels, entryIcon(trayicons::sun(b, lighting::MAX_BRIGHTNESS), "star"), QString::number(b), [lt, b] { return b == lt->brightnessTarget(); },
                      [lt, b] { lt->setBrightness(b); });
        }
    }

    if (auto *reactive = win_->reactiveLighting()) {
        auto *live = lights->addMenu(areaIcon(glyph::LIVE, theme::ACCENT, "overview"), tr("Live lighting"));
        reactive->addMenuActions(live);
        drawEffects(live);
    }

    if (lights->actions().size() > 2) lights->addSeparator();
    lights->addAction(areaIcon(glyph::TUNE, theme::FG_DIM, "disk"), tr("Open lighting settings"), this,
                      [this] { win_->showTab(QStringLiteral("Lighting")); })->setProperty(TrayMenu::CLOSES, true);
}

/// Only when the user asks: one GET of the latest GitHub release, nothing sent but the request itself.
[[maybe_unused]] static void checkForUpdates() {
    static const QString releases = QStringLiteral("https://github.com/arabcian/centurion/releases");
    auto *nam = new QNetworkAccessManager(qApp);
    QNetworkRequest rq(QUrl(QStringLiteral("https://api.github.com/repos/arabcian/centurion/releases/latest")));
    rq.setTransferTimeout(15000);
    QNetworkReply *reply = nam->get(rq);
    QObject::connect(reply, &QNetworkReply::finished, nam, [nam, reply] {
        nam->deleteLater();
        const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
        const QString tag = o.value(QStringLiteral("tag_name")).toString();
        QUrl page(o.value(QStringLiteral("html_url")).toString());
        if (page.scheme() != QLatin1String("https") || page.host() != QLatin1String("github.com")) page = QUrl(releases);
        const QVersionNumber latest = QVersionNumber::fromString(tag.startsWith(u'v') ? tag.mid(1) : tag);
        const QVersionNumber current = QVersionNumber::fromString(QStringLiteral(CENTURION_VERSION));
        if (reply->error() != QNetworkReply::NoError || latest.isNull()) {
            QMessageBox::warning(nullptr, Tray::tr("Check for updates"),
                                 Tray::tr("Could not read the latest release: %1").arg(reply->errorString()));
        } else if (latest > current) {
            if (QMessageBox::question(nullptr, Tray::tr("Check for updates"),
                                      Tray::tr("Centurion %1 is available (installed: %2). Open the release page?")
                                          .arg(latest.toString(), current.toString())) == QMessageBox::Yes)
                QDesktopServices::openUrl(page);
        } else {
            QMessageBox::information(nullptr, Tray::tr("Check for updates"),
                                     Tray::tr("Centurion %1 is the latest release.").arg(current.toString()));
        }
        reply->deleteLater();
    });
}

/// Classic marks a saved entry with a tick. Beside a drawn icon it reads as the current choice.
static QString savedName(const QString &name) { return theme::experimentalEnabled() ? name : presetstorage::label(name); }

void Tray::rebuild() {
    // clear() removes actions but leaves the submenu widgets parented to menu_.
    qDeleteAll(menu_->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly));
    menu_->clear();
    menu_->setProperty(TrayMenu::VALUE, QVariant());

    // Scenes: the whole machine in one click; the component menus below stay
    // for one-off changes.
    SceneEngine *eng = win_->scenes();
    const QStringList sceneNames = scenes::names();
    if (!sceneNames.isEmpty()) {
        const QString active = eng->active().isEmpty() ? QString() : savedName(eng->active());
        menu_->setProperty(TrayMenu::VALUE, active.isEmpty() ? tr("No active scene") : tr("Scene: %1").arg(active));
        QMenu *sm = menu_->addMenu(sceneMenuIcon(), tr("Scene"));
        sm->menuAction()->setProperty(TrayMenu::VALUE, active);
        for (const QString &n : sceneNames) {
            const auto studio = scenes::load(n).value_or(scenes::Scene{}).studio;
            QAction *a = sm->addAction(sceneicons::sceneIcon(studio.value("icon").toString(), sceneicons::color(studio)),
                                       savedName(n));
            a->setCheckable(true);
            a->setChecked(n == eng->active());
            markCurrent(a);
            connect(a, &QAction::triggered, this, [this, eng, n] {
                if (!claimCooldown()) return;
                // First: a scene that is refused answers inside apply(), and that answer must be the one that stays.
                notify(tr("Scene: %1").arg(n), tr("Applying…"), {}, scenePicture(n, sceneicons::Busy), SCENE_TOPIC);
                eng->apply(n, QStringLiteral("tray"));
            });
        }
        sm->addSeparator();
        QAction *au = sm->addAction(entryIcon(trayicons::SOURCE, "bell"), tr("Switch with power source"));
        au->setCheckable(true);
        const scenes::Auto cfg = eng->autoConfig();
        au->setChecked(cfg.enabled);
        au->setEnabled(!cfg.onAc.isEmpty() || !cfg.onBattery.isEmpty());
        if (!au->isEnabled()) au->setToolTip(tr("Choose the AC / battery scenes in the Scenes tab first"));
        connect(au, &QAction::toggled, this, [eng](bool on) {
            scenes::Auto c = eng->autoConfig();
            c.enabled = on;
            eng->setAuto(c);
        });
        QAction *pa = sm->addAction(entryIcon(trayicons::PAUSE, "wrench"), tr("Pause scenes"));
        pa->setCheckable(true);
        pa->setChecked(eng->paused());
        pa->setToolTip(tr("No automatic scene changes (power source, login, game) until unchecked"));
        connect(pa, &QAction::toggled, this, [eng](bool on) { eng->setPaused(on); });
        sm->setEnabled(!eng->busy() && !privileged::coSearchActive());
        menu_->addSeparator();
    }

    // Power profile
    QMenu *pm = menu_->addMenu(areaIcon(glyph::POWER, theme::ACCENT, "bell"), tr("Power Profile"));
    pm->setEnabled(!privileged::coSearchActive());
    HomeTab *home = win_->home();
    const QStringList profiles = home->offeredProfiles();
    if (profiles.isEmpty()) disabledEntry(pm, tr("(no platform-profile driver)"));
    const auto current = home->currentProfile();
    if (current) pm->menuAction()->setProperty(TrayMenu::VALUE, HomeTab::profileLabel(*current));
    for (const QString &name : profiles) {
        QAction *a = pm->addAction(sceneicons::powerIcon(pp::meaning(name)), HomeTab::profileLabel(name));
        a->setCheckable(true);
        a->setChecked(current == name);
        markCurrent(a);
        connect(a, &QAction::triggered, this, [this, home, name] {
            if (!claimCooldown()) return;
            home->applyProfile(name);  // async; Home emits profileChanged → Firmware tab relocks
        });
    }

    // Saved profiles and presets write to the hardware: like a fan speed, only from the unlocked window (unlock.rs).
    const bool canApply = unlock::Manager::instance().unlocked();
    const auto unlockEntry = [this, canApply](QMenu *menu, const QString &page) {
        if (canApply) return;
        QAction *locked = menu->addAction(sessionLockIcon(false), tr("Unlock in the window to apply"), this, [this, page] { win_->showTab(page); });
        locked->setProperty(TrayMenu::CLOSES, true);
    };

    // Ryzen (AMD only — the window has no Ryzen tab on Intel)
    if (RyzenTab *ryzen = win_->ryzen()) {
    QMenu *rm = menu_->addMenu(curveIcon(glyph::CPU, "Ryzen Curve", "wrench"), tr("CPU Curve"));
    rm->setEnabled(!privileged::coSearchActive());
    const QStringList rnames = ryzen->savedProfileNames();
    if (rnames.isEmpty()) disabledEntry(rm, tr("(no saved profiles)"));
    else unlockEntry(rm, QStringLiteral("Ryzen Curve"));
    for (const QString &n : rnames) {
        QAction *entry = rm->addAction(entryIcon(trayicons::CURVE, "wrench"), savedName(n));
        entry->setEnabled(canApply);
        connect(entry, &QAction::triggered, this, [this, n] {
            // Straight from the profile file, like a scene: loading it into the tab first replaced
            // unsaved values in the editor and could open a modal box behind the hidden window.
            if (!claimCooldown()) return;
            win_->scenes()->applyCpuProfile(n, false, [this, n](bool ok, const QString &m) {
                notify(tr("CPU Curve"), ok ? tr("Profile '%1' applied.").arg(n) : tr("Profile '%1': %2").arg(n, m));
            });
        });
    }
    rm->addSeparator();
    connect(rm->addAction(glyphIcon(glyph::RESET, theme::WARN), tr("Reset curve")), &QAction::triggered, this, [this, ryzen] {
        if (privileged::coSearchActive()) { notify(tr("CPU Curve"), privileged::coSearchUnavailable()); return; }
        if (ryzen->operationActive()) { notify(tr("CPU Curve"), tr("Still applying the previous change — try again in a moment.")); return; }
        if (!claimCooldown()) return;
        ryzen->applyReset();
        notify(tr("CPU Curve"), tr("Resetting Curve Optimizer (coall=0)…"));
    });
    }

    // Intel undervolt (Intel only)
    if (IntelTab *intel = win_->intel()) {
        QMenu *im = menu_->addMenu(areaIcon(glyph::CPU, theme::INFO, "lens"), tr("CPU Undervolt (Intel)"));
        const QStringList inames = intel->savedProfileNames();
        if (inames.isEmpty()) disabledEntry(im, tr("(no saved profiles)"));
        else unlockEntry(im, QStringLiteral("Intel Undervolt"));
        for (const QString &n : inames) {
            QAction *entry = im->addAction(entryIcon(trayicons::CURVE, "lens"), savedName(n));
            entry->setEnabled(canApply);
            connect(entry, &QAction::triggered, this, [this, n] {
                if (!claimCooldown()) return;
                win_->scenes()->applyCpuProfile(n, false, [this, n](bool ok, const QString &m) {
                    notify(tr("CPU undervolt"), ok ? tr("Profile '%1' applied.").arg(n) : tr("Profile '%1': %2").arg(n, m));
                });
            });
        }
        im->addSeparator();
        connect(im->addAction(glyphIcon(glyph::RESET, theme::WARN), tr("Reset voltages")), &QAction::triggered, this, [this, intel] {
            if (intel->operationActive()) { notify(tr("CPU undervolt"), tr("Still applying the previous change — try again in a moment.")); return; }
            if (!claimCooldown()) return;
            intel->applyReset();
            notify(tr("CPU undervolt"), tr("Putting voltage offsets and the other changed CPU settings back to stock…"));
        });
    }

    // NVIDIA
    if (NvidiaTab *nv = win_->nvidia()) {  // no NVIDIA GPU → no menu
    QMenu *nm = menu_->addMenu(curveIcon(glyph::GPU, "NVIDIA Curve", "card"), tr("GPU Curve"));
    const QStringList nnames = nv->profileNames();
    const QString def = nv->defaultProfileName();
    if (nnames.isEmpty()) disabledEntry(nm, tr("(no saved profiles)"));
    else unlockEntry(nm, QStringLiteral("NVIDIA Curve"));
    for (const QString &n : nnames) {
        QAction *entry = nm->addAction(entryIcon(trayicons::CURVE, "card"), savedName(n) + (n == def ? QStringLiteral("  ★") : QString()));
        entry->setEnabled(canApply);
        connect(entry, &QAction::triggered, this, [this, n] {
            if (claimCooldown()) applyGpuProfile(tr("GPU Curve"), n);
        });
    }
    nm->addSeparator();
    connect(nm->addAction(glyphIcon(glyph::RESET, theme::WARN), tr("Reset All")), &QAction::triggered, this, [this, nv] {
        if (!claimCooldown()) return;
        notify(tr("GPU Curve"), tr("Resetting the GPU…"));
        nv->resetAll([this](bool ok, const QString &error) {
            notify(tr("GPU Curve"), ok ? tr("The GPU is back to stock.") : tr("The GPU was not fully reset: %1").arg(error.isEmpty() ? tr("see the GPU Curve page") : error));
        });
    });
    nm->setEnabled(!nv->busy());  // greyed while an NVIDIA helper call is in flight
    }

    // Optimizations
    QMenu *om = menu_->addMenu(areaIcon(glyph::TUNE, theme::FG_DIM, "disk"), tr("Optimizations"));
    OptimizeTab *opt = win_->optimize();
    const QString game = opt->gamePreset();
    unlockEntry(om, QStringLiteral("Optimizations"));
    for (const QString &n : opt->presetNames()) {
        bool approved = false;
        QAction *action;
        if (theme::experimentalEnabled()) {  // the plain name, so that all names start in one line; the rest stands at the right
            QStringList notes{opt->presetNote(n, &approved)};
            if (n == game) notes << QStringLiteral("★");
            notes.removeAll(QString());
            action = om->addAction(entryIcon(trayicons::preset(n)), n);
            action->setProperty(TrayMenu::VALUE, notes.join(QStringLiteral("  ")));
        } else {
            QString label = opt->presetDisplayName(n, &approved);
            if (n == game) label += QStringLiteral("  ★");
            action = om->addAction(label);
        }
        action->setEnabled(approved && canApply);
        connect(action, &QAction::triggered, this, [this, opt, n] {
            if (!claimCooldown()) return;
            const auto applied = opt->applyNamedPreset(n);
            if (applied == OptimizeTab::NamedApply::Started) notify(tr("Optimizations"), tr("Applying preset '%1'…").arg(n));
            else if (applied == OptimizeTab::NamedApply::Unavailable) notify(tr("Optimizations"), tr("Preset '%1' has nothing applicable here.").arg(n));
        });
    }
    om->addSeparator();
    QAction *restore = om->addAction(glyphIcon(glyph::RESET, theme::WARN), tr("Restore originals"));
    restore->setEnabled(opt->tuningActive());
    connect(restore, &QAction::triggered, this, [this, opt] {
        if (!claimCooldown()) return;
        opt->restoreAll(false);
        notify(tr("Optimizations"), tr("Restoring original values…"));
    });
    om->setEnabled(!opt->busy());

    addLightingMenu();

    // Fans: all to max / Auto, or one fan at a fixed RPM (multiples of 100).
    const QList<HomeTab::FanInfo> fans = home->fanInfo(true);
    if (!fans.isEmpty()) {
        QMenu *fm = menu_->addMenu(areaIcon(glyph::FAN, theme::FG_DIM, "checklist"), tr("Fans"));
        const bool maxMode = home->fansMaxMode();
        fm->menuAction()->setProperty(TrayMenu::VALUE, maxMode ? tr("Max") : std::any_of(fans.begin(), fans.end(), [](const auto &f) { return f.target > 0; })
                                                                              ? QString() : std::any_of(fans.begin(), fans.end(), [](const auto &f) { return f.target < 0; }) ? tr("Unknown") : tr("Auto"));
        // A speed of the user's own needs the unlock PIN, and closing the window locks it. Auto always works.
        const bool unlocked = unlock::Manager::instance().unlocked();
        if (!unlocked) {
            QAction *locked = fm->addAction(sessionLockIcon(false), tr("Unlock in the window to set speeds"), this, [this] { win_->showTab(QStringLiteral("Home")); });
            locked->setProperty(TrayMenu::CLOSES, true);
        }
        QAction *mx = fm->addAction(entryIcon(trayicons::gauge(1), "temp"), tr("Max all fans"));
        mx->setCheckable(true);
        mx->setChecked(maxMode);
        mx->setEnabled(maxMode || (unlocked && !home->fanRecoveryPending() && std::all_of(fans.begin(), fans.end(), [](const auto &f) { return f.max > 0; })));
        connect(mx, &QAction::triggered, this, [this, home, maxMode] {
            if (!claimCooldown()) return;
            if (maxMode) { home->setAllFansAuto(); notify(tr("Fans"), tr("All fans back to Auto…")); }
            else if (home->setAllFansMax()) notify(tr("Fans"), tr("Maximum fan speed requested…"));
        });
        connect(fm->addAction(glyphIcon(glyph::RESET, theme::INFO), tr("All fans to Auto")), &QAction::triggered, this, [this, home] {
            if (!claimCooldown()) return;
            home->setAllFansAuto();
            notify(tr("Fans"), tr("All fans back to Auto…"));
        });
        fm->addSeparator();
        for (const HomeTab::FanInfo &f : fans) {
            const QString cur = f.target < 0 ? tr("Unknown") : f.target > 0 ? tr("%1 RPM").arg(f.target) : tr("Auto");
            QMenu *sub = fm->addMenu(entryIcon(glyph::FAN, "checklist"), f.name + "  (" + cur + ")");
            const int top = std::max(0, f.max);
            auto add = [this, home, sub, f, top, unlocked](const QString &text, int rpm) {
                QAction *a = sub->addAction(rpm > 0 ? entryIcon(trayicons::gauge(double(rpm) / top), "checklist") : entryIcon(glyph::RESET, QColor(QLatin1String(theme::INFO))), text);
                a->setCheckable(true);
                a->setChecked(f.target == rpm);
                a->setEnabled(rpm == 0 || (unlocked && !home->fanRecoveryPending() && top > 0));
                const QString key = f.key, name = f.name;
                connect(a, &QAction::triggered, this, [this, home, key, name, rpm] {
                    if (!claimCooldown()) return;
                    home->setFanTarget(key, rpm);
                    notify(tr("Fans"), rpm > 0 ? tr("%1: %2 RPM requested").arg(name).arg(rpm) : tr("%1: Auto requested").arg(name));
                });
            };
            add(tr("Auto"), 0);
            sub->addSeparator();
            const int start = std::max(100, (f.min + 99) / 100 * 100);
            // About ten steps, so the menu fits a small screen; Overview takes any speed. The one that is set is always among them.
            const int step = std::max(100, ((top - start) / 10 + 99) / 100 * 100);
            QList<int> speeds;
            for (int r = start; r < top; r += step) speeds.append(r);
            if (f.target > 0 && f.target < top && !speeds.contains(f.target)) speeds.insert(std::lower_bound(speeds.begin(), speeds.end(), f.target), f.target);
            for (int r : std::as_const(speeds)) add(tr("%1 RPM").arg(r), r);
            if (top > 0) add(top % 100 ? tr("%1 RPM (max)").arg(top) : tr("%1 RPM").arg(top), top);
        }
        fm->setEnabled(!home->fanBusy());
    }

    // Health: the worst Overview level, one click away. Shown only once the Overview has a reading.
    if (const int worst = win_->health()->worstLevel(); worst >= 0) {
        const char *color = worst >= 2 ? theme::DANGER : worst == 1 ? theme::WARN : theme::OK;
        const QString text = worst >= 2 ? tr("Health: problem found") : worst == 1 ? tr("Health: needs a look") : tr("Health: all clear");
        QAction *health = menu_->addAction(glyphIcon(glyph::HEALTH, color), text);
        health->setProperty(TrayMenu::CLOSES, true);
        connect(health, &QAction::triggered, this, [this] {
            win_->showTab(QStringLiteral("Health"));
        });
    }

    menu_->addSeparator();
    // "Check for updates…" (checkForUpdates) is hidden for now; safe mode takes its place, in red.
    QAction *safe = menu_->addAction(glyphIcon(glyph::SAFE, theme::DANGER), tr("Emergency safe mode…"));
    safe->setProperty(TrayMenu::CLOSES, true);
    connect(safe, &QAction::triggered, this, [this] {
        if (QMessageBox::question(nullptr, tr("Emergency safe mode"),
                                  tr("Reset the CPU and NVIDIA curves, restore the optimizations, set the fans to Auto and "
                                     "the power profile to Balanced?")) != QMessageBox::Yes) return;
        notify(tr("Safe mode"), tr("Resetting to safe defaults…"));
        win_->runSafeMode();
    });
    QAction *window = menu_->addAction(areaIcon(glyph::WINDOW, theme::FG_DIM, "globe"), win_->isVisible() && !win_->isMinimized() ? tr("Hide window") : tr("Show window"));
    window->setProperty(TrayMenu::FOOTER, true);
    window->setProperty(TrayMenu::CLOSES, true);
    connect(window, &QAction::triggered, this, &Tray::toggleWindow);
    QAction *quit = menu_->addAction(areaIcon(glyph::QUIT, theme::FG_DIM, "bug"), tr("Quit"));
    quit->setProperty(TrayMenu::FOOTER, true);
    quit->setProperty(TrayMenu::CLOSES, true);
    connect(quit, &QAction::triggered, this, [this] {
        if (!win_->canQuit()) return;
        win_->setForceQuit(true);
        hide();
        qApp->quit();
    });
}
