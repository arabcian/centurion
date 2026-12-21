#include "firstrunwizard.h"
#include "consolelog.h"
#include "backuppage.h"
#include "healthtab.h"
#include "uinavigator.h"
#include "lighting.h"
#include "mainwindow.h"
#include "mangohud.h"
#include "notifydialog.h"
#include "notifyprefs.h"
#include "optimizetab.h"
#include "platformprofile.h"
#include "smartwatch.h"
#include <QScrollArea>
#include <QSpinBox>
#include <QScreen>
#include <QLineEdit>
#include <memory>
#include "scenes.h"
#include "scenestab.h"
#include "shortcuts.h"
#include "sysinfo.h"
#include "theme.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>

static const QString DEFAULT_SCENE = QStringLiteral("Default");
static const QString HANDBOOK_URL = QStringLiteral("https://github.com/arabcian/centurion/blob/experimental/docs/HANDBOOK.md");

static QSettings guiSettings() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"),
                     QSettings::IniFormat);
}

static void markDone() { guiSettings().setValue(QStringLiteral("first_run/done"), true); }

namespace {
class Page : public QWizardPage {
public:
    Page(const QString &title, const QString &subtitle) {
        setTitle(title);
        setSubTitle(subtitle);
        scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *body = new QWidget;
        lay = new QVBoxLayout(body);
        lay->setSpacing(10);
        scroll->setWidget(body);
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->addWidget(scroll);
    }
    void initializePage() override { if (onShow) onShow(); }
    bool validatePage() override { return !onNext || onNext(); }
    QScrollArea *scroll;
    QVBoxLayout *lay;
    std::function<void()> onShow;
    std::function<bool()> onNext;
};

static QLabel *note(const QString &text, const char *color = nullptr) {
    auto *l = new QLabel(text);
    l->setWordWrap(true);
    l->setTextInteractionFlags(Qt::TextBrowserInteraction);
    l->setOpenExternalLinks(true);
    if (color) theme::setSheet(l, QStringLiteral("color:%1").arg(QLatin1String(color)));
    return l;
}

// ── 1. Hardware ──────────────────────────────────────────────────────────────
static Page *hardwarePage(MainWindow *win) {
    auto *p = new Page(FirstRunWizard::tr("Your machine"), FirstRunWizard::tr("Review detected features. Preferences are saved on Finish. Backup and capture buttons act immediately."));
    QString why;
    const bool supported = sysinfo::supportedMachine(&why);
    p->lay->addWidget(note(sysinfo::systemInfo().value_or(FirstRunWizard::tr("Unknown model"))));
    if (!supported) p->lay->addWidget(note(why.toHtmlEscaped(), theme::WARN));
    else if (!sysinfo::knownModel())
        p->lay->addWidget(note(FirstRunWizard::tr("Supported family, but this model was not tested yet — reports are welcome (Home → Device info…)."),
                               theme::WARN));
    else p->lay->addWidget(note(FirstRunWizard::tr("Supported model."), theme::OK));

    auto mod = [](const char *m) { return QFileInfo::exists(QStringLiteral("/sys/module/") + QLatin1String(m)); };
    const QList<QPair<QString, bool>> found{
        {FirstRunWizard::tr("lenovo-wmi-gamezone (power profiles, fans)"), mod("lenovo_wmi_gamezone")},
        {FirstRunWizard::tr("lenovo-wmi-other (firmware attributes)"), mod("lenovo_wmi_other")},
        {FirstRunWizard::tr("ideapad_laptop (battery, device toggles)"), mod("ideapad_laptop")},
        {FirstRunWizard::tr("Spectrum per-key keyboard"), lighting::present()},
        {FirstRunWizard::tr("4-zone RGB keyboard"), lighting::zone4Present()},
        {FirstRunWizard::tr("Reactive lighting (LampArray)"), lighting::lampArrayPresent()},
        {FirstRunWizard::tr("Firmware controls"), win->fwattr() != nullptr},
        {FirstRunWizard::tr("CPU tuning"), win->ryzen() || win->intel()},
        {FirstRunWizard::tr("NVIDIA GPU"), win->nvidia() != nullptr},
        {FirstRunWizard::tr("AMD GPU (amdgpu)"), win->amdgpu() != nullptr},
    };
    QString rows;
    for (const auto &[what, ok] : found)
        rows += QStringLiteral("<tr><td style='color:%1'>%2</td><td>%3</td></tr>")
                    .arg(QLatin1String(ok ? theme::OK : theme::MUTED), ok ? QStringLiteral("✓") : QStringLiteral("–"), what.toHtmlEscaped());
    p->lay->addWidget(note(QStringLiteral("<table cellspacing=4>") + rows + QStringLiteral("</table>")));
    p->lay->addStretch();
    return p;
}

// ── 2. Boot services ─────────────────────────────────────────────────────────
struct Service { QString name, runlevel, role; bool recommended; };

static Page *servicesPage(MainWindow *win) {
    auto *p = new Page(FirstRunWizard::tr("Boot services"),
                       FirstRunWizard::tr("These commands are for you to run. The wizard never enables services."));
    QList<Service> list{{QStringLiteral("centurion-boot-guard"), QStringLiteral("boot"),
                         FirstRunWizard::tr("records clean shutdowns; pauses the others after a crash"), true}};
    if (win->nvidia()) list.append({QStringLiteral("nvcurve-autoload"), QStringLiteral("default"), FirstRunWizard::tr("★ default GPU curve at boot"), false});
    list.append({QStringLiteral("centurion-tune"), QStringLiteral("boot"), FirstRunWizard::tr("⏻ Optimizations boot preset"), false});
    if (win->intel()) list.append({QStringLiteral("centurion-intel-uv"), QStringLiteral("boot"), FirstRunWizard::tr("Intel undervolt at boot / resume"), false});
    if (!QStandardPaths::findExecutable(QStringLiteral("nft"), {"/usr/sbin", "/sbin", "/usr/bin", "/bin"}).isEmpty())
        list.append({QStringLiteral("centurion-netguard"), QStringLiteral("default"), FirstRunWizard::tr("network guard (Health → Network)"), false});

    const bool systemd = QFileInfo::exists(QStringLiteral("/run/systemd/system"));
    const bool openrc = !systemd && (QFileInfo::exists(QStringLiteral("/sbin/rc-update")) || QFileInfo::exists(QStringLiteral("/usr/sbin/rc-update"))
                                     || QFileInfo::exists(QStringLiteral("/usr/bin/rc-update")));
    if (!systemd && !openrc) {
        p->lay->addWidget(note(FirstRunWizard::tr("Neither systemd nor OpenRC was found: see README → Boot services."), theme::WARN));
        p->lay->addStretch();
        return p;
    }
    // OpenRC keeps a link per runlevel. Query systemd asynchronously below.
    QSet<QString> enabled;
    if (openrc) {
        for (const QString &rl : QDir(QStringLiteral("/etc/runlevels")).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            for (const Service &s : list)
                if (QFileInfo::exists(QStringLiteral("/etc/runlevels/%1/%2").arg(rl, s.name))) enabled.insert(s.name);
    }
    p->lay->addWidget(note(FirstRunWizard::tr("Enabling a service needs root. Tick what you want, then run the command below in a terminal "
                                  "(%1).").arg(systemd ? QStringLiteral("systemd") : QStringLiteral("OpenRC"))));
    auto *cmd = new QPlainTextEdit;
    cmd->setReadOnly(true);
    cmd->setMaximumHeight(110);
    auto boxes = std::make_shared<QList<QPair<QCheckBox *, Service>>>();
    for (const Service &s : list) {
        const bool on = enabled.contains(s.name);
        auto *b = new QCheckBox(QStringLiteral("%1 — %2%3").arg(s.name, s.role, on ? FirstRunWizard::tr("  (already enabled)")
                                                                              : s.recommended ? FirstRunWizard::tr("  (recommended)") : QString()));
        b->setChecked(s.recommended && !on);
        b->setEnabled(!on && !systemd);
        boxes->append({b, s});
        p->lay->addWidget(b);
    }
    auto update = [cmd, boxes, systemd] {
        QStringList lines, units;
        bool netguard = false;
        for (const auto &[box, s] : *boxes) {
            if (!box->isChecked() || !box->isEnabled()) continue;
            if (!systemd) lines << QStringLiteral("sudo rc-update add %1 %2").arg(s.name, s.runlevel);
            else if (s.name == QLatin1String("centurion-netguard")) netguard = true;
            else units << s.name + QStringLiteral(".service");
        }
        if (!units.isEmpty()) lines.prepend(QStringLiteral("sudo systemctl enable ") + units.join(' '));
        if (netguard) lines << QStringLiteral("sudo systemctl enable --now centurion-netguard.service");
        cmd->setPlainText(lines.join('\n'));
    };
    for (const auto &[box, s] : *boxes) QObject::connect(box, &QCheckBox::toggled, cmd, update);
    if (systemd) {
        for (const auto &[box, service] : *boxes) {
            auto *proc = new QProcess(qApp);
            consolelog::watch(proc);
            const auto ready = [box, proc, update] {
                const bool on = proc->readAllStandardOutput().trimmed() == "enabled";
                box->setEnabled(!on);
                if (on) {
                    box->setChecked(false);
                    box->setText(box->text() + FirstRunWizard::tr("  (already enabled)"));
                }
                update();
            };
            QObject::connect(proc, &QProcess::finished, cmd, ready);
            QObject::connect(proc, &QProcess::finished, proc, &QObject::deleteLater);
            QObject::connect(proc, &QProcess::errorOccurred, cmd, [ready](QProcess::ProcessError e) {
                if (e == QProcess::FailedToStart) ready();
            });
            QObject::connect(proc, &QProcess::errorOccurred, proc, [proc](QProcess::ProcessError e) {
                if (e == QProcess::FailedToStart) proc->deleteLater();
            });
            QTimer::singleShot(2000, proc, &QProcess::kill);
            proc->start(QStringLiteral("systemctl"), {QStringLiteral("is-enabled"), service.name + QStringLiteral(".service")});
        }
    }
    update();
    p->lay->addWidget(cmd);
    auto *copy = new QPushButton(FirstRunWizard::tr("Copy command"));
    QObject::connect(copy, &QPushButton::clicked, cmd, [cmd] { QApplication::clipboard()->setText(cmd->toPlainText()); });
    QObject::connect(cmd, &QPlainTextEdit::textChanged, copy, [cmd, copy] { copy->setEnabled(!cmd->toPlainText().isEmpty()); });
    copy->setEnabled(!cmd->toPlainText().isEmpty());
    p->lay->addWidget(copy, 0, Qt::AlignLeft);
    p->lay->addStretch();
    return p;
}

// Each section contributes its own review and save functions. Only edited
// settings are written, including when setup is reopened on an existing install.
struct Section {
    std::function<QStringList()> changes;
    std::function<bool(QString *)> save;
};
using Sections = QList<Section>;

static QString choice(QCheckBox *box) {
    return FirstRunWizard::tr("%1 — %2").arg(box->text(), box->isChecked() ? FirstRunWizard::tr("On") : FirstRunWizard::tr("Off"));
}

static QSpinBox *daysBox(const QString &name, int value) {
    auto *box = new QSpinBox;
    box->setObjectName(name);
    box->setRange(0, 365);
    box->setSpecialValueText(FirstRunWizard::tr("Off"));
    box->setValue(value);
    return box;
}

static Page *backupPage(MainWindow *win, Sections &sections) {
    auto *p = new Page(FirstRunWizard::tr("Backups"),
                       FirstRunWizard::tr("Save a copy now or schedule configuration backups while Centurion is running."));
    BackupPage *bp = win->health()->backup();
    auto *path = note(FirstRunWizard::tr("Configuration folder — %1").arg(bp->configurationFolder()));
    path->setTextFormat(Qt::PlainText);
    p->lay->addWidget(path);
    auto *btn = new QPushButton(FirstRunWizard::tr("Back up the configuration now"));
    auto *status = note(QString());
    btn->setEnabled(!bp->operationActive());
    status->setTextFormat(Qt::PlainText);
    QObject::connect(btn, &QPushButton::clicked, p, [btn, status, bp] {
        if (bp->operationActive()) return;
        btn->setEnabled(false);
        status->setText(FirstRunWizard::tr("Saving…"));
        theme::setSheet(status, QString());
        bp->configBackup();
    });
    QObject::connect(bp, &BackupPage::jobFinished, p, [btn, status](const QString &summary, bool good) {
        if (btn->isEnabled()) return;
        btn->setEnabled(true);
        status->setText(summary);
        theme::setSheet(status, QStringLiteral("color:%1").arg(QLatin1String(good ? theme::OK : theme::DANGER)));
    });
    p->lay->addWidget(btn, 0, Qt::AlignLeft);
    p->lay->addWidget(status);
    const auto schedule = bp->schedule();
    auto *days = daysBox("setupBackupDays", schedule.days);
    auto *reminder = daysBox("setupReminder", schedule.reminder);
    auto *keep = new QSpinBox;
    keep->setObjectName("setupKeep");
    keep->setRange(1, 99);
    keep->setValue(schedule.keep);
    keep->setEnabled(schedule.days > 0);
    QObject::connect(days, &QSpinBox::valueChanged, keep, [keep](int n) { keep->setEnabled(n > 0); });
    auto *form = new QFormLayout;
    form->addRow(FirstRunWizard::tr("Configuration backup interval (days)"), days);
    form->addRow(FirstRunWizard::tr("Automatic copies to keep"), keep);
    form->addRow(FirstRunWizard::tr("System image reminder (days)"), reminder);
    p->lay->addLayout(form);
    p->lay->addWidget(note(FirstRunWizard::tr("Only older automatic copies are pruned. Image reminders never start a system backup."), theme::MUTED));
    p->lay->addStretch();
    sections.append({[=] {
        const auto old = bp->schedule();
        QStringList list;
        if (days->value() != old.days) list << FirstRunWizard::tr("Backup interval (days) — %1").arg(days->text());
        if (keep->isEnabled() && keep->value() != old.keep) list << FirstRunWizard::tr("Automatic copies to keep — %1").arg(keep->value());
        if (reminder->value() != old.reminder) list << FirstRunWizard::tr("Image reminder (days) — %1").arg(reminder->text());
        return list;
    }, [=](QString *) {
        bp->setSchedule({days->value(), keep->isEnabled() ? keep->value() : bp->schedule().keep, reminder->value()});
        return true;
    }});
    return p;
}

static void fillScenes(QComboBox *box, const QString &selected) {
    box->clear();
    box->addItem(FirstRunWizard::tr("(leave as is)"), QString());
    for (const auto &name : scenes::names()) box->addItem(name, name);
    if (box->findData(selected) < 0) box->addItem(FirstRunWizard::tr("%1 (missing)").arg(selected), selected);
    box->setCurrentIndex(box->findData(selected));
}

static Page *scenePage(MainWindow *win, Sections &sections) {
    auto *p = new Page(FirstRunWizard::tr("Power and scenes"),
                       FirstRunWizard::tr("Capture saves the current power profile and readable firmware limits now. Use Scenes to include fans."));
    auto *btn = new QPushButton(FirstRunWizard::tr("Capture current as '%1'").arg(DEFAULT_SCENE));
    btn->setObjectName("setupCapture");
    auto *status = note(QString());
    status->setTextFormat(Qt::PlainText);
    auto *autoBox = new QCheckBox(FirstRunWizard::tr("Switch scenes automatically with the power source"));
    auto *resume = new QCheckBox(FirstRunWizard::tr("Reapply the matching scene after waking from sleep"));
    auto *onAc = new QComboBox, *onBat = new QComboBox;
    autoBox->setObjectName("setupAuto");
    onAc->setObjectName("setupAc");
    onBat->setObjectName("setupBattery");
    resume->setObjectName("setupResume");
    const auto initial = win->scenes()->autoConfig();
    fillScenes(onAc, initial.onAc);
    fillScenes(onBat, initial.onBattery);
    autoBox->setChecked(initial.enabled);
    resume->setChecked(initial.onResume);
    auto syncAuto = [=] {
        autoBox->setEnabled(onAc->count() > 1 || onBat->count() > 1 || autoBox->isChecked());
        for (auto *box : {onAc, onBat}) box->setEnabled(autoBox->isChecked());
        resume->setEnabled(autoBox->isChecked());
    };
    auto *keys = new QKeySequenceEdit;
    auto *keyRow = new QWidget;
    auto *keyForm = new QFormLayout(keyRow);
    keyForm->setContentsMargins(0, 0, 0, 0);
    keyForm->addRow(FirstRunWizard::tr("Shortcut for '%1'").arg(DEFAULT_SCENE), keys);
    auto *hint = note(FirstRunWizard::tr("Every scene can have one: Scenes tab → Shortcut. It is registered with the desktop "
                                  "(global-shortcuts portal), which may ask you to confirm it."), theme::MUTED);
    keyForm->addRow(hint);
    auto original = std::make_shared<QString>();
    if (const auto saved = scenes::load(DEFAULT_SCENE)) {
        *original = saved->shortcut;
        keys->setKeySequence(QKeySequence::fromString(*original, QKeySequence::PortableText));
    } else keyRow->hide();
    QObject::connect(keys, &QKeySequenceEdit::editingFinished, keys, [keys] {
        if (const auto k = keys->keySequence(); k.count() > 1) keys->setKeySequence(QKeySequence(k[0]));
    });
    const auto sequence = [keys] {
        const auto k = keys->keySequence();
        return k.isEmpty() ? QString() : QKeySequence(k[0]).toString(QKeySequence::PortableText);
    };
    sections.append({[=] {
        if (sequence() == *original) return QStringList{};
        return QStringList{FirstRunWizard::tr("Shortcut for '%1'").arg(DEFAULT_SCENE) + " — " +
                           (sequence().isEmpty() ? FirstRunWizard::tr("Off") : sequence())};
    }, [=](QString *error) {
        auto scene = scenes::load(DEFAULT_SCENE);
        if (!scene || scene->shortcut != *original) {
            *error = FirstRunWizard::tr("The scene or shortcut changed. Reopen setup to reload it.");
            return false;
        }
        scene->shortcut = sequence();
        if (!scenes::save(*scene, error)) return false;
        *original = scene->shortcut;
        win->shortcuts()->sync();
        return true;
    }});
    const auto exists = [] { return QFileInfo::exists(scenes::dir() + "/" + DEFAULT_SCENE + ".json"); };
    if (exists()) {
        btn->setEnabled(false);
        status->setText(FirstRunWizard::tr("A scene named '%1' exists already.").arg(DEFAULT_SCENE));
    }
    QObject::connect(btn, &QPushButton::clicked, p, [=] {
        if (exists()) { btn->setEnabled(false); return; }
        // Same snapshot as Scenes → Capture current: power profile and the writable firmware limits
        // (those need Custom). The fan curve / fan boost need a helper call: Scenes tab, Capture current.
        scenes::Scene s;
        s.name = DEFAULT_SCENE;
        bool wmiUnread = false;
        s.firmware = ScenesTab::firmwareSnapshot(win, &wmiUnread);
        const auto h = pp::primaryHandler();
        if (!s.firmware.isEmpty() && h && h->supportsCustom()) s.platformProfile = QStringLiteral("custom");
        else s.platformProfile = pp::currentProfile(h).value_or(QString());
        QString err;
        if (!scenes::save(s, &err)) {
            status->setText(FirstRunWizard::tr("Could not save the scene: %1").arg(err));
            theme::setSheet(status, QStringLiteral("color:%1").arg(QLatin1String(theme::DANGER)));
            return;
        }
        btn->setEnabled(false);
        status->setText(FirstRunWizard::tr("Saved '%1': power profile %2, %3 firmware value(s).%4 Fan curve and fan boost: Scenes tab → Capture current.")
                            .arg(DEFAULT_SCENE, s.platformProfile.isEmpty() ? FirstRunWizard::tr("unchanged") : s.platformProfile)
                            .arg(s.firmware.size())
                            .arg(wmiUnread ? FirstRunWizard::tr(" GPU cTGP / boost were not read yet (open the Firmware tab once).") : QString()));
        theme::setSheet(status, QStringLiteral("color:%1").arg(QLatin1String(theme::OK)));
        keyRow->show();
        fillScenes(onAc, onAc->currentData().toString());
        fillScenes(onBat, onBat->currentData().toString());
        syncAuto();
    });
    QObject::connect(autoBox, &QCheckBox::toggled, p, syncAuto);
    syncAuto();
    p->lay->addWidget(btn, 0, Qt::AlignLeft);
    p->lay->addWidget(status);
    p->lay->addSpacing(8);
    p->lay->addWidget(autoBox);
    auto *form = new QFormLayout;
    form->addRow(FirstRunWizard::tr("On AC power"), onAc);
    form->addRow(FirstRunWizard::tr("On battery"), onBat);
    p->lay->addLayout(form);
    p->lay->addWidget(resume);
    p->lay->addWidget(keyRow);
    p->lay->addWidget(note(initial.paused
        ? FirstRunWizard::tr("Automatic scenes are paused. Resume them in Scenes when ready.")
        : FirstRunWizard::tr("Enabling switching can apply the matching scene as soon as you finish."), theme::WARN));
    auto *warning = note(QString(), theme::DANGER);
    p->lay->addWidget(warning);
    p->lay->addStretch();
    auto changes = [=] {
        const auto old = win->scenes()->autoConfig();
        QStringList list;
        if (autoBox->isChecked() != old.enabled) list << choice(autoBox);
        if (autoBox->isChecked()) {
            if (old.onAc != onAc->currentData().toString() || !old.enabled)
                list << FirstRunWizard::tr("On AC power — %1").arg(onAc->currentText());
            if (old.onBattery != onBat->currentData().toString() || !old.enabled)
                list << FirstRunWizard::tr("On battery — %1").arg(onBat->currentText());
            if (old.onResume != resume->isChecked() || !old.enabled) list << choice(resume);
        }
        return list;
    };
    auto valid = [=] {
        if (!autoBox->isChecked() || changes().isEmpty()) return true;
        const auto ac = onAc->currentData().toString(), battery = onBat->currentData().toString();
        return !(ac.isEmpty() && battery.isEmpty()) && (ac.isEmpty() || scenes::load(ac)) &&
               (battery.isEmpty() || scenes::load(battery));
    };
    const QString missing = FirstRunWizard::tr("Choose at least one available scene or turn off automatic switching.");
    p->onNext = [=] {
        const bool ok = valid();
        warning->setText(ok ? QString() : missing);
        if (!ok) p->scroll->ensureWidgetVisible(warning);
        return ok;
    };
    sections.append({changes, [=](QString *error) {
        if (!valid()) { *error = missing; return false; }
        auto a = win->scenes()->autoConfig(); // keep pause and process rules
        a.enabled = autoBox->isChecked();
        if (a.enabled) {
            a.onAc = onAc->currentData().toString();
            a.onBattery = onBat->currentData().toString();
            a.onResume = resume->isChecked();
        }
        return win->scenes()->setAuto(a, error);
    }});
    return p;
}

static Page *gamesPage(MainWindow *win, Sections &sections) {
    auto *p = new Page(FirstRunWizard::tr("Game launch"),
        FirstRunWizard::tr("Choose what happens when a game starts. Keep your current curve and preset settings."));
    auto *scene = new QComboBox;
    scene->setObjectName("setupGameScene");
    auto *detect = new QCheckBox(FirstRunWizard::tr("Detect games launched by Heroic and Bottles"));
    detect->setObjectName("setupDetect");
    auto before = std::make_shared<OptimizeTab::GameLaunch>(OptimizeTab::gameLaunch());
    detect->setChecked(before->detectLaunchers);
    p->onShow = [=] { fillScenes(scene, scene->count() ? scene->currentData().toString() : before->scene); };
    const QString preset = win->optimize()->gamePreset();
    if (preset.isEmpty())
        p->lay->addWidget(note(FirstRunWizard::tr("Choose a game preset in Optimizations → Use for games before using launch hooks."), theme::WARN));
    else
        p->lay->addWidget(note(FirstRunWizard::tr("Game preset — %1").arg(preset)));
    auto *form = new QFormLayout;
    form->addRow(FirstRunWizard::tr("Game scene"), scene);
    p->lay->addLayout(form);
    p->lay->addWidget(detect);
    p->lay->addWidget(note(FirstRunWizard::tr("Detection periodically checks your processes and runs the game hooks. Configure curve loading separately in Optimizations."), theme::MUTED));
    sections.append({[=] {
        QStringList list;
        if (before->scene != scene->currentData().toString()) list << FirstRunWizard::tr("Game scene — %1").arg(scene->currentText());
        if (before->detectLaunchers != detect->isChecked()) list << choice(detect);
        return list;
    }, [=](QString *error) {
        const OptimizeTab::GameLaunch after{scene->currentData().toString(), detect->isChecked()};
        if (after.scene != before->scene && !after.scene.isEmpty() && !scenes::load(after.scene)) {
            *error = FirstRunWizard::tr("The game scene is unavailable. Choose another scene.");
            return false;
        }
        if (!win->optimize()->saveGameLaunch(*before, after, error)) return false;
        *before = after;
        return true;
    }});
    if (mangohud::available()) {
        auto *mango = new QCheckBox(FirstRunWizard::tr("Show the active scene and power profile in games (MangoHud)"));
        mango->setChecked(mangohud::enabled());
        p->lay->addWidget(mango);
        sections.append({[=] { return mango->isChecked() == mangohud::enabled() ? QStringList{} : QStringList{choice(mango)}; },
                         [=](QString *error) {
            if (!mangohud::setEnabled(mango->isChecked(), error)) return false;
            win->updateOverlay();
            return true;
        }});
    }
    auto *commands = new QFormLayout;
    auto command = [commands](const QString &label, const QString &value) {
        auto *field = new QLineEdit(value);
        field->setReadOnly(true);
        commands->addRow(label, field);
    };
    command(FirstRunWizard::tr("Steam launch options"), QStringLiteral("centurion-gamemode WRAP -- %command%"));
    command(FirstRunWizard::tr("Lutris pre-launch"), QStringLiteral("/usr/bin/centurion-gamemode PRE"));
    command(FirstRunWizard::tr("Lutris post-exit"), QStringLiteral("/usr/bin/centurion-gamemode POST"));
    p->lay->addLayout(commands);
    p->lay->addWidget(note(FirstRunWizard::tr("Copy these into the launcher if needed. Setup does not edit Steam or Lutris."), theme::MUTED));
    p->lay->addStretch();
    return p;
}

static Page *healthPage(Sections &sections) {
    auto *p = new Page(FirstRunWizard::tr("Health and notifications"),
                       FirstRunWizard::tr("Choose which alerts reach the desktop. Hidden alerts remain in Centurion."));
    const auto prefs = notifyprefs::load();
    QList<QCheckBox *> boxes;
    const auto labels = NotifyDialog::categoryLabels();
    for (int i = 0; i < labels.size(); ++i) {
        const QString key = notifyprefs::ALL_CATEGORIES.at(i);
        auto *box = new QCheckBox(labels.at(i));
        box->setObjectName("setupAlert_" + key);
        box->setChecked(!prefs.off.contains(key));
        p->lay->addWidget(box);
        boxes.append(box);
    }
    auto *critical = new QCheckBox(FirstRunWizard::tr("Only critical hardware and driver alerts"));
    critical->setChecked(prefs.criticalOnly);
    auto *kernel = boxes.at(notifyprefs::ALL_CATEGORIES.indexOf(notifyprefs::KERNEL));
    critical->setEnabled(kernel->isChecked());
    QObject::connect(kernel, &QCheckBox::toggled, critical, &QWidget::setEnabled);
    auto *defer = new QCheckBox(FirstRunWizard::tr("Hold alerts during games and send a summary afterwards"));
    defer->setObjectName("setupDefer");
    defer->setChecked(prefs.deferGame);
    p->lay->addSpacing(4);
    p->lay->addWidget(critical);
    p->lay->addWidget(defer);
    auto *smartBox = new QCheckBox(FirstRunWizard::tr("Daily SMART drive checks"));
    smartBox->setObjectName("setupSmart");
    smartBox->setChecked(smart::automaticSamplingEnabled());
    p->lay->addWidget(smartBox);
    p->lay->addWidget(note(FirstRunWizard::tr("Daily checks require unattended administrator access and may wake drives. They do not start a self-test."), theme::MUTED));
    p->lay->addStretch();
    sections.append({[=] {
        const auto old = notifyprefs::load();
        QStringList list;
        for (int i = 0; i < boxes.size(); ++i)
            if (boxes[i]->isChecked() == old.off.contains(notifyprefs::ALL_CATEGORIES.at(i))) list << choice(boxes[i]);
        if (old.criticalOnly != critical->isChecked()) list << choice(critical);
        if (old.deferGame != defer->isChecked()) list << choice(defer);
        return list;
    }, [=](QString *error) {
        auto next = notifyprefs::load();
        for (int i = 0; i < boxes.size(); ++i) {
            const QString key = notifyprefs::ALL_CATEGORIES.at(i);
            if (boxes[i]->isChecked()) next.off.removeAll(key);
            else if (!next.off.contains(key)) next.off.append(key);
        }
        next.criticalOnly = critical->isChecked();
        next.deferGame = defer->isChecked();
        if (notifyprefs::save(next)) return true;
        *error = FirstRunWizard::tr("Could not save notification settings. Check the configuration file permissions or free disk space, then try again.");
        return false;
    }});
    sections.append({[=] { return smartBox->isChecked() == smart::automaticSamplingEnabled() ? QStringList{} : QStringList{choice(smartBox)}; },
                     [=](QString *) { SmartWatch::setAutomaticSampling(smartBox->isChecked()); return true; }});
    return p;
}

static Page *reviewPage(MainWindow *win, const Sections &sections) {
    auto *p = new Page(FirstRunWizard::tr("Review and finish"),
        FirstRunWizard::tr("Finish saves the changes below. Use Back to edit them. Service commands still require a terminal."));
    auto *summary = note(QString());
    summary->setObjectName("setupSummary");
    summary->setTextFormat(Qt::PlainText);
    p->lay->addWidget(summary);
    auto *error = note(QString(), theme::DANGER);
    error->setObjectName("setupError");
    error->setTextFormat(Qt::PlainText);
    p->lay->insertWidget(0, error);
    error->hide();
    auto *next = new QComboBox;
    next->setObjectName("setupDestination");
    next->addItem(FirstRunWizard::tr("Stay on the current page"), QString());
    auto tab = [next](const char *id) { next->addItem(MainWindow::tr(id), QString::fromLatin1(id)); };
    tab("Scenes");
    tab("Optimizations");
    if (win->lightingAccess()) tab("Lighting");
    if (win->fwattr()) tab("Firmware");
    if (win->ryzen()) tab("Ryzen Curve");
    if (win->intel()) tab("Intel Undervolt");
    if (win->nvidia()) tab("NVIDIA Curve");
    if (win->amdgpu()) tab("AMD GPU");
    const QStringList targets{"page:overview", "page:diagnostics", "page:capabilities", "page:battery",
                              "page:cooling", "page:sleep", "page:backup", "page:network", "page:dgpu"};
    for (const auto &entry : win->health()->navigationEntries())
        if (targets.contains(entry.target) && next->findData(entry.target) < 0)
            next->addItem(MainWindow::tr("Health Center") + " → " + entry.label, entry.target);
    auto *form = new QFormLayout;
    form->addRow(FirstRunWizard::tr("Open after setup"), next);
    p->lay->addLayout(form);
    p->lay->addWidget(note(FirstRunWizard::tr("Scripts, KDE Connect, Home Assistant or a Stream Deck can switch scenes and power profiles "
                                  "and read the sensors over D-Bus: <code>com.centurion.Centurion</code> (README → D-Bus API).")));
    p->lay->addWidget(note(FirstRunWizard::tr("Next: the <a href='%1'>Handbook</a>, task by task. This wizard again: Home → Setup wizard…").arg(HANDBOOK_URL)));
    p->lay->addStretch();
    auto refresh = [=] {
        QStringList lines;
        for (const auto &section : sections) lines += section.changes();
        summary->setText(lines.isEmpty() ? FirstRunWizard::tr("No pending changes.") : QStringLiteral("• ") + lines.join("\n• "));
    };
    p->onShow = [=] { error->hide(); refresh(); };
    p->onNext = [=] {
        for (const auto &section : sections) {
            if (section.changes().isEmpty()) continue;
            QString reason;
            if (!section.save(&reason)) {
                refresh();
                error->setText(FirstRunWizard::tr("Could not finish. Earlier changes may have been saved. Remaining changes are listed below. %1").arg(reason));
                error->show();
                p->scroll->ensureWidgetVisible(error);
                return false;
            }
        }
        const auto id = next->currentData().toString();
        if (!id.isEmpty()) QTimer::singleShot(0, win, [win, id] {
            if (id.startsWith("page:")) {
                win->showTab("Health");
                if (!win->health()->isVisible() || !win->health()->openNavigationTarget(id)) uinavigator::showUnavailable(win);
            } else win->showTab(id);
        });
        return true;
    };
    return p;
}
} // namespace

FirstRunWizard::FirstRunWizard(MainWindow *win) : QWizard(win) {
    setWindowTitle(tr("Centurion Setup"));
    setWindowModality(Qt::WindowModal);
    setAttribute(Qt::WA_DeleteOnClose);
    setOption(QWizard::NoBackButtonOnStartPage);
    setButtonText(QWizard::CancelButton, tr("Skip setup"));
    setButtonText(QWizard::BackButton, tr("Back"));
    setButtonText(QWizard::NextButton, tr("Next"));
    setButtonText(QWizard::FinishButton, tr("Finish"));
    Sections sections;
    addPage(hardwarePage(win));
    addPage(servicesPage(win));
    addPage(backupPage(win, sections));
    Sections sceneEdits;
    addPage(scenePage(win, sceneEdits));
    addPage(gamesPage(win, sections));
    addPage(healthPage(sections));
    // Enabling automatic switching may apply a scene. Do this last, after
    // the other settings (especially tune.json) have been saved.
    sections += sceneEdits;
    addPage(reviewPage(win, sections));
    const auto ids = pageIds();
    for (int i = 0; i < ids.size(); ++i) {
        auto *step = page(ids.at(i));
        step->setTitle(QStringLiteral("%1 / %2   ·   %3").arg(i + 1).arg(ids.size()).arg(step->title()));
    }
    connect(this, &QDialog::finished, this, [] { markDone(); });
    resize(QSize(740, 560).boundedTo(win->screen()->availableGeometry().size()));
}

void FirstRunWizard::maybeShow(MainWindow *win) {
    if (qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT")) return;
    if (guiSettings().value(QStringLiteral("first_run/done")).toBool()) return;
    // An install from before the wizard (it already has scenes): nothing to set up.
    if (!scenes::names().isEmpty()) { markDone(); return; }
    showFor(win);
}

void FirstRunWizard::showFor(MainWindow *win) {
    if (FirstRunWizard *open = win->findChild<FirstRunWizard *>()) { open->raise(); open->activateWindow(); return; }
    (new FirstRunWizard(win))->show();
}
