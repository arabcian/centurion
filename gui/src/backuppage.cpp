#include "pageparts.h"
#include "diagsources.h"
#include "guisettings.h"
#include "operationevents.h"
#include "glyphs.h"
#include "backuppage.h"
#include "consolelog.h"
#include "archiveidentity.h"
#include <QTimer>

#include "distroprofile.h"
#include "privileged.h"
#include "sysinfo.h"
#include "systools.h"
#include "theme.h"
#include "wraprow.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QRegularExpression>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QHash>
#include <QSet>
#include <QSaveFile>
#include <QScrollBar>
#include <QScrollArea>
#include <QTabWidget>
#include <QItemSelectionModel>
#include <QShowEvent>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QUrl>
#include <QVBoxLayout>

namespace {

enum { PathRole = Qt::UserRole, KindRole };

// Default excludes: distroprofile (mirrors distro::image_excludes). "/x/*" keeps the empty mount point in the
// archive; /home/* is the "Include /home" box.
QString defaultExcludes(const QString &family) { return distroprofile::imageExcludes(family).join(QLatin1Char('\n')); }

struct Comp { const char *id, *label; int lo, hi, def; };
const Comp COMPS[] = {
    {"pigz", "gzip (pigz, all cores) — .tar.gz", 1, 9, 6},
    {"zstd", "zstd (all cores, fastest) — .tar.zst", 1, 19, 3},
    {"xz", "xz (all cores, smallest, slow) — .tar.xz", 0, 9, 6},
};

QString helper() { return privileged::helperPath(QStringLiteral("backup-helper")); }
QString settingsPath() {
    return guisettings::file();
}
QString human(qint64 bytes) { return QLocale::c().formattedDataSize(bytes, 1, QLocale::DataSizeIecFormat); }
QString clock(qint64 s) {
    return QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'));
}
QString str(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toString(); }
qint64 num(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toInteger(); }

QJsonObject readJson(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > (1 << 20)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// $XDG_STATE_HOME/centurion/backup-verify.json: what this user's verifications found, per archive.
QString verifyStatePath() {
    return diagsrc::stateDir() + QStringLiteral("/backup-verify.json");
}

QString shortDate(const QString &iso) { return iso.left(16).replace(QLatin1Char('T'), QLatin1Char(' ')); }

// Mirrors backup::is_image_name (increments "-iN" are part of the name; encrypted images end in ".age").
bool isImageName(const QString &n) {
    return n.startsWith(QLatin1String("backup-")) &&
           (n.endsWith(QLatin1String(".tar.gz")) || n.endsWith(QLatin1String(".tar.zst")) || n.endsWith(QLatin1String(".tar.xz")) ||
            n.endsWith(QLatin1String(".tar.gz.age")) || n.endsWith(QLatin1String(".tar.zst.age")) || n.endsWith(QLatin1String(".tar.xz.age")));
}
bool isConfigName(const QString &n) { return n.startsWith(QLatin1String("centurion-config-")) && n.endsWith(QLatin1String(".tar.gz")); }

constexpr int FORM_LINES = 8;  // Experimental: both forms are this tall

QHBoxLayout *folderRow(const QString &label, QLineEdit *edit, QWidget *owner, const QString &title) {
    auto *h = new QHBoxLayout;
    if (!label.isEmpty()) h->addWidget(new QLabel(label));
    h->addWidget(edit, 1);
    auto *b = new QPushButton(BackupPage::tr("Browse…"));
    glyphs::button(b, "folder");
    QObject::connect(b, &QPushButton::clicked, owner, [edit, owner, title] {
        const QString d = QFileDialog::getExistingDirectory(owner, title, edit->text());
        if (!d.isEmpty()) { edit->setText(d); Q_EMIT edit->editingFinished(); }
    });
    h->addWidget(b);
    return h;
}

} // namespace

/// What the two boxes hand to the page: Experimental lays the same controls out again.
struct BackupPage::Boxes {
    QGroupBox *config = nullptr, *image = nullptr;
    QHBoxLayout *configFolder = nullptr, *imageFolder = nullptr, *restoreFolder = nullptr;
    QLabel *contents = nullptr;          // what a configuration backup holds
    QPushButton *systemConfig = nullptr; // Gentoo, Arch and NixOS only
    QPushButton *imageNow = nullptr, *defaults = nullptr, *verifyImage = nullptr, *previewImage = nullptr, *restoreImage = nullptr;
    QWidget *configBar = nullptr, *imageBar = nullptr;  // Experimental: the bar under the page, one for each form
};

BackupPage::BackupPage(QWidget *parent) : QWidget(parent) {
    QSettings st(settingsPath(), QSettings::IniFormat);
    st.beginGroup(QStringLiteral("backup"));
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(6);

    Boxes boxes;
    buildConfigBox(boxes, st);
    const bool experimental = theme::experimentalEnabled();
    if (!experimental) v->addWidget(boxes.config);
    buildImageBox(boxes, st);
    if (experimental) v->addWidget(buildForms(boxes));
    else v->addWidget(boxes.image, 3);

    buildArchiveList();
    v->addWidget(list_, 2);
    if (experimental) list_->setMinimumHeight(5 * (fontMetrics().height() + 10));  // its head and at least three archives
    addStatusRow(v);

    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(400);
    log_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    log_->setMinimumHeight(fontMetrics().lineSpacing() * 4 + 12);
    log_->setMaximumHeight(fontMetrics().lineSpacing() * 12 + 24);
    if (experimental)
        log_->setFixedHeight(fontMetrics().lineSpacing() * 3 + theme::GAP_S);
    v->addWidget(log_);
    {
        // In a low window everything over the bar scrolls; the bar stays.
        auto *body = new QWidget;
        auto *column = new QVBoxLayout(body);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(v->spacing());
        while (v->count()) {
            const int stretch = v->stretch(0);
            QLayoutItem *item = v->takeAt(0);
            if (QWidget *w = item->widget()) column->addWidget(w, stretch);
            else if (QLayout *row = item->layout()) { row->setParent(nullptr); column->addLayout(row, stretch); continue; }
            delete item;
        }
        v->addWidget(new pageparts::LowPage(body), 1);
        if (experimental) for (QWidget *bar : {boxes.configBar, boxes.imageBar}) v->addWidget(bar);
    }

    for (QLineEdit *e : {cfgDir_, sysDir_})
        connect(e, &QLineEdit::editingFinished, this, [this] { saveSettings(); refreshList(); updateFree(); });
    connect(target_, &QLineEdit::editingFinished, this, &BackupPage::saveSettings);
    for (QSpinBox *s : {autoDays_, autoKeep_, remindDays_})
        connect(s, &QSpinBox::valueChanged, this, [this] { saveSettings(); updateAutoNote(); });

    autoTimer_ = new QTimer(this);
    autoTimer_->setTimerType(Qt::VeryCoarseTimer);
    autoTimer_->setInterval(6 * 3600 * 1000);
    connect(autoTimer_, &QTimer::timeout, this, &BackupPage::autoTick);
    if (!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
        autoTimer_->start();
        QTimer::singleShot(3 * 60 * 1000, this, &BackupPage::autoTick);  // after login settles
    }
    updateAutoNote();
}

QPushButton *BackupPage::addAction(const QString &text, QBoxLayout *l, const char *objName) {
    auto *b = new QPushButton(text);
    if (objName) b->setObjectName(QLatin1String(objName));
    l->addWidget(b);
    actions_.append(b);
    return b;
}

void BackupPage::buildConfigBox(Boxes &boxes, const QSettings &st) {
    auto *cb = boxes.config = new QGroupBox(tr("Centurion Configuration"));
    auto *cv = new QGridLayout(cb);
    cv->setContentsMargins(8, 6, 8, 6);
    cv->setHorizontalSpacing(theme::GAP_S);
    cv->setVerticalSpacing(theme::GAP_XS);
    cv->setColumnStretch(1, 1);
    cv->setAlignment(Qt::AlignTop);
    int configRow = 0;
    auto addConfigRow = [&](QWidget *label, QLayout *controls) {
        cv->addWidget(label, configRow, 0);
        cv->addLayout(controls, configRow++, 1);
    };
    cfgDir_ = new QLineEdit(st.value(QStringLiteral("config_dir"), QDir::homePath() + QStringLiteral("/Backups/centurion")).toString());
    auto *folder = boxes.configFolder = folderRow({}, cfgDir_, this, tr("Folder for configuration backups"));
    auto *folderLabel = new QLabel(tr("Folder"));
    folderLabel->setBuddy(cfgDir_);
    openConfigFolder_ = new QPushButton(tr("Open folder"));
    glyphs::button(openConfigFolder_, "folder");
    openConfigFolder_->setEnabled(false);
    folder->addWidget(openConfigFolder_);
    addConfigRow(folderLabel, folder);
    connect(openConfigFolder_, &QPushButton::clicked, this, [this] {
        const QString path = cfgDir_->text().trimmed();
        if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir() ||
            !QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
            status_->setText(tr("Could not open the backup folder."));
        }
    });
    cfgFree_ = new QLabel;
    cfgFree_->setProperty("role", "muted");
    cv->addWidget(cfgFree_, configRow++, 1);
    auto *cr = new QHBoxLayout;
    cfgProfile_ = new QCheckBox(tr("System profile"));
    cfgProfile_->setChecked(st.value(QStringLiteral("config_profile"), true).toBool());
    cfgProfile_->setToolTip(distroprofile::profileAbout(distroprofile::family()));
    cfgLogs_ = new QCheckBox(tr("Logs"));
    cfgLogs_->setChecked(st.value(QStringLiteral("config_logs"), false).toBool());
    cfgLogs_->setToolTip(tr("Health / kernel-log history, the write log and the network-guard log."));
    cr->addWidget(cfgProfile_);
    cr->addWidget(cfgLogs_);
    auto *ci = boxes.contents = new QLabel(tr("Scenes, presets, CPU/GPU curves, lighting, boot profiles, network-guard rules, calibration — one dated .tar.gz."));
    ci->setProperty("role", "muted");
    ci->setWordWrap(true);
    cr->addWidget(ci, 1);
    auto *configNow = addAction(tr("Back up now"), cr, "btnAccent");
    glyphs::button(configNow, "archive");
    connect(configNow, &QPushButton::clicked, this, &BackupPage::configBackup);
    addConfigRow(new QLabel(tr("Backup contents")), cr);
    if (theme::experimentalEnabled()) {
        cr->addStretch(1);
        cv->addWidget(ci, configRow++, 1);
    }
    auto *archives = new QHBoxLayout;
    auto *restoreConfig = addAction(tr("Restore selected…"), archives);
    glyphs::button(restoreConfig, "history");
    connect(restoreConfig, &QPushButton::clicked, this, &BackupPage::configRestore);
    auto *verifyConfig = addAction(tr("Verify selected"), archives);
    glyphs::button(verifyConfig, "shield");
    verifyConfig->setToolTip(tr("Read the selected archives end to end and record the result in Notes."));
    connect(verifyConfig, &QPushButton::clicked, this, &BackupPage::verifySelected);
    auto *bCmp = new QPushButton(tr("Compare two…"));
    glyphs::button(bCmp, "compare");
    bCmp->setToolTip(tr("Select two \"Centurion configuration\" archives (Ctrl+click) to see what changed from the older to the newer: "
                        "files, keys in JSON / .ini / KEY=value files, lines in other text and, when both have a system profile, "
                        "the kernel configuration and installed packages. Reads only; restores nothing."));
    actions_.append(bCmp);
    archives->addWidget(bCmp);
    connect(bCmp, &QPushButton::clicked, this, &BackupPage::compareConfigs);
    auto *bNow = new QPushButton(tr("Compare with now…"));
    glyphs::button(bNow, "compare");
    bNow->setToolTip(tr("What changed since the selected \"Centurion configuration\" archive was made: it is compared with the "
                        "configuration as it is now. Reads only; restores nothing."));
    actions_.append(bNow);
    archives->addWidget(bNow);
    connect(bNow, &QPushButton::clicked, this, &BackupPage::compareWithCurrent);
    // Gentoo, Arch and NixOS: their configuration on its own, without Centurion's data (reference, never restored).
    const QString fam = distroprofile::family();
    if (fam == QLatin1String("gentoo") || fam == QLatin1String("arch") || fam == QLatin1String("nixos")) {
        auto *sr = new QHBoxLayout;
        auto *bSys = new QPushButton(tr("Back up %1 configuration").arg(distroprofile::familyLabel(fam).section(QLatin1Char(' '), 0, 0)));
        glyphs::button(bSys, "archive");
        bSys->setToolTip(tr("Saves only this system's own configuration, without Centurion's data, as centurion-config-…-system-%1.tar.gz "
                            "in the folder above:\n%2").arg(fam, distroprofile::profileAbout(fam)));
        actions_.append(bSys);
        boxes.systemConfig = bSys;
        sr->addWidget(bSys);
        auto *si = new QLabel(distroprofile::systemConfigSummary(fam));
        si->setProperty("role", "muted");
        si->setWordWrap(true);
        sr->addWidget(si, 1);
        connect(bSys, &QPushButton::clicked, this, &BackupPage::systemConfigBackup);
        addConfigRow(new QLabel(tr("Distribution")), sr);
    }
    // Automatic: made by the tray app itself (as you, no password), when the newest configuration backup is older than this.
    auto *ar = new QHBoxLayout;
    autoDays_ = new QSpinBox;
    autoDays_->setRange(0, 365);
    autoDays_->setSpecialValueText(QStringLiteral("off"));
    autoDays_->setSuffix(QStringLiteral(" days"));
    autoDays_->setValue(st.value(QStringLiteral("auto_days"), 7).toInt());
    autoDays_->setToolTip(tr("Centurion makes a configuration backup on its own when the newest one in the folder is this old\n"
                                         "(checked a few minutes after login and every 6 hours while it runs). Same options as Back up now."));
    autoKeep_ = new QSpinBox;
    autoKeep_->setRange(1, 99);
    autoKeep_->setValue(st.value(QStringLiteral("auto_keep"), 8).toInt());
    autoKeep_->setToolTip(tr("Only automatic backups (…-auto.tar.gz) are pruned; the ones you make by hand are never deleted."));
    ar->addWidget(new QLabel(tr("Every")));
    ar->addWidget(autoDays_);
    ar->addWidget(new QLabel(tr("keep newest")));
    ar->addWidget(autoKeep_);
    autoNote_ = new QLabel;
    autoNote_->setProperty("role", "muted");
    ar->addWidget(autoNote_, 1);
    addConfigRow(new QLabel(tr("Automatic backup")), ar);
    archives->addStretch(1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        delete archives;
        boxes.configBar = new ActionBar(strip({restoreConfig, verifyConfig}), primary(configNow), strip({bCmp, bNow}));
    } else addConfigRow(new QLabel(tr("Archive actions")), archives);
}

void BackupPage::buildImageBox(Boxes &boxes, const QSettings &st) {
    auto *sb = boxes.image = new QGroupBox(tr("System Image (tar of /)"));
    auto *sv = new QVBoxLayout(sb);
    sv->setContentsMargins(8, 6, 8, 6);
    sv->setSpacing(4);
    sysDir_ = new QLineEdit(st.value(QStringLiteral("system_dir"), QStringLiteral("/")).toString());
    auto *fr = boxes.imageFolder = folderRow(tr("Folder"), sysDir_, this, tr("Folder for system images"));
    free_ = new QLabel;
    free_->setProperty("role", "muted");
    fr->addWidget(free_);
    sv->addLayout(fr);
    sv->addLayout(buildImageOptions(st));
    sv->addLayout(buildEncryptionRow(st));
    plainNote_ = new QLabel(tr("Not encrypted: whoever gets hold of the image can read /etc/shadow and every private key on this system."));
    plainNote_->setWordWrap(true);
    theme::setSheet(plainNote_, QStringLiteral("color:%1").arg(QLatin1String(theme::WARN)));
    sv->addWidget(plainNote_);
    connect(encMode_, &QComboBox::currentIndexChanged, this, [this] { updateEncryptionUi(); saveSettings(); });
    updateEncryptionUi();
    sv->addLayout(buildExcludes(boxes, st), 1);
    distroNote_ = new QLabel;
    distroNote_->setWordWrap(true);
    distroNote_->setProperty("role", "muted");
    distroNote_->setTextFormat(Qt::RichText);
    sv->addWidget(distroNote_);
    connect(excludes_, &QPlainTextEdit::textChanged, this, &BackupPage::updateDistroNote);
    swaps_ = distroprofile::swapFiles();
    caveat_ = distroprofile::imageCaveat();
    updateDistroNote();

    target_ = new QLineEdit(st.value(QStringLiteral("restore_target")).toString());
    target_->setPlaceholderText(distroprofile::restoreHint(distroprofile::family()));
    auto *rr = boxes.restoreFolder = folderRow(tr("Restore to"), target_, this, tr("Directory to restore the image into"));
    auto *verifyImage = boxes.verifyImage = addAction(tr("Verify selected"), rr);
    glyphs::button(verifyImage, "shield");
    connect(verifyImage, &QPushButton::clicked, this, &BackupPage::verifySelected);
    auto *previewRestoreButton = boxes.previewImage = addAction(tr("Preview restore…"), rr);
    glyphs::button(previewRestoreButton, "lens");
    connect(previewRestoreButton, &QPushButton::clicked, this, &BackupPage::previewRestore);
    auto *restoreImage = boxes.restoreImage = addAction(tr("Restore selected…"), rr, "btnDanger");
    glyphs::button(restoreImage, "history");
    connect(restoreImage, &QPushButton::clicked, this, &BackupPage::systemRestore);
    sv->addLayout(rr);
    // A system image needs the password and minutes of I/O: Centurion only reminds, at the interval you set.
    auto *rm = new QHBoxLayout;
    remindDays_ = new QSpinBox;
    remindDays_->setRange(0, 365);
    remindDays_->setSpecialValueText(QStringLiteral("off"));
    remindDays_->setSuffix(QStringLiteral(" days"));
    remindDays_->setValue(st.value(QStringLiteral("remind_days"), 30).toInt());
    remindDays_->setToolTip(tr("A notification when the newest system image in the folder is older than this (at most once a day)."));
    rm->addWidget(new QLabel(tr("Remind me when the newest image is older than")));
    rm->addWidget(remindDays_);
    remindNote_ = new QLabel;
    remindNote_->setProperty("role", "muted");
    rm->addWidget(remindNote_, 1);
    sv->addLayout(rm);
}

/// Compression, priority, verification, /home and how many images stay.
QLayout *BackupPage::buildImageOptions(const QSettings &st) {
    auto *o = pageparts::wrapRow();
    comp_ = new QComboBox;
    for (const Comp &c : COMPS) comp_->addItem(QString::fromUtf8(c.label), QLatin1String(c.id));
    comp_->setCurrentIndex(std::max(0, comp_->findData(st.value(QStringLiteral("compressor"), QStringLiteral("pigz")))));
    level_ = new QSpinBox;
    auto levelRange = [this](bool reset) {
        const Comp &c = COMPS[comp_->currentIndex()];
        level_->setRange(c.lo, c.hi);
        if (reset) level_->setValue(c.def);
    };
    levelRange(true);
    if (st.contains(QStringLiteral("level"))) level_->setValue(st.value(QStringLiteral("level")).toInt());
    connect(comp_, &QComboBox::currentIndexChanged, this, [levelRange] { levelRange(true); });
    low_ = new QCheckBox(tr("Low priority"));
    low_->setChecked(st.value(QStringLiteral("low_priority"), true).toBool());
    low_->setToolTip(tr("tar and the compressor run at nice 19 and the lowest I/O priority: the desktop stays responsive."));
    verify_ = new QCheckBox(tr("Verify"));
    verify_->setChecked(st.value(QStringLiteral("verify"), true).toBool());
    verify_->setToolTip(tr("Reads the finished archive back (decompress + tar listing) and compares the entry count."));
    home_ = new QCheckBox(tr("Include /home"));
    home_->setChecked(st.value(QStringLiteral("include_home"), false).toBool());
    keep_ = new QSpinBox;
    keep_->setRange(0, 99);
    keep_->setSpecialValueText(QStringLiteral("all"));
    keep_->setValue(st.value(QStringLiteral("keep"), 0).toInt());
    keep_->setToolTip(tr("After a successful image, older image sets in this folder beyond this count are deleted. A set is a full image with its increments, removed whole."));
    o->addWidget(new QLabel(tr("Compression")));
    o->addWidget(comp_);
    o->addWidget(new QLabel(tr("Level")));
    o->addWidget(level_);
    o->addWidget(low_);
    o->addWidget(verify_);
    o->addWidget(home_);
    o->addWidget(new QLabel(tr("Keep newest")));
    o->addWidget(keep_);
    o->addStretch(1);
    return o;
}

QLayout *BackupPage::buildEncryptionRow(const QSettings &st) {
    auto *ir = pageparts::wrapRow();
    incr_ = new QCheckBox(tr("Incremental"));
    incr_->setChecked(st.value(QStringLiteral("incremental"), false).toBool());
    incr_->setToolTip(tr("Only what changed since the newest image in the folder. The first image is a full one; up to 6 increments follow it. "
                         "A chain is only ever pruned whole, and a restore applies the full image and then each increment in order."));
    encMode_ = new QComboBox;
    encMode_->addItem(tr("Not encrypted"), QStringLiteral("none"));
    encMode_->addItem(tr("Passphrase"), QStringLiteral("passphrase"));
    encMode_->addItem(tr("Public key (age)"), QStringLiteral("recipient"));
    const QString savedRecipient = st.value(QStringLiteral("recipient")).toString().trimmed();
    const QString savedMode = st.value(QStringLiteral("encryption"), savedRecipient.isEmpty() ? QStringLiteral("none") : QStringLiteral("recipient")).toString();
    encMode_->setCurrentIndex(std::max(0, encMode_->findData(savedMode)));
    encMode_->setToolTip(tr("The image holds /etc/shadow and every private key on the system: encrypt it when it leaves this computer.\n"
                            "Passphrase: asked when the image is made and when it is read back; never stored.\n"
                            "Public key: anyone can make images with it, only the matching secret key reads them — the key can stay off this computer.\n"
                            "Uses age (%1). An increment keeps the encryption of its chain.").arg(systools::installCommand(QStringLiteral("age"))));
    recipient_ = new QLineEdit(savedRecipient);
    recipient_->setPlaceholderText(tr("age1… public key"));
    recipient_->setToolTip(tr("Encrypts the image with age to this public key (a public key is not a secret). Reading the image back needs the "
                              "matching AGE-SECRET-KEY line, which Centurion asks for when needed and never stores. Keep that key somewhere other "
                              "than this computer: without it the image cannot be read."));
    keyGen_ = new QPushButton(tr("New key pair…"));
    glyphs::button(keyGen_, "lock");
    keyGen_->setToolTip(tr("Makes a new age key pair with age-keygen: the secret key goes into a file you choose (keep it off this computer, "
                           "e.g. on a USB stick or in a password manager), the public key is filled in here."));
    connect(keyGen_, &QPushButton::clicked, this, &BackupPage::newKeyPair);
    actions_.append(keyGen_);
    ir->addWidget(incr_);
    ir->addSpacing(12);
    ir->addWidget(new QLabel(tr("Encryption")));
    ir->addWidget(encMode_);
    ir->addWidget(recipient_, 1);
    ir->addWidget(keyGen_);
    ir->addStretch(0);
    return ir;
}

QLayout *BackupPage::buildExcludes(Boxes &boxes, const QSettings &st) {
    auto *er = new QHBoxLayout;
    auto *el = new QLabel(tr("Exclude"));
    el->setAlignment(Qt::AlignTop);
    er->addWidget(el);
    // A saved list equal to the old built-in default was never edited: it follows this distribution's defaults.
    QString savedExcludes = st.value(QStringLiteral("excludes")).toString();
    if (distroprofile::lines(savedExcludes).isEmpty() || distroprofile::lines(savedExcludes) == distroprofile::lines(distroprofile::legacyDefaults()))
        savedExcludes = defaultExcludes(distroprofile::family());
    excludes_ = new QPlainTextEdit(savedExcludes);
    excludes_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    excludes_->setMinimumHeight(fontMetrics().lineSpacing() * 4 + 12);   // grows with the page; the archive list gives up the room
    excludes_->setToolTip(tr("One tar --exclude pattern per line. \"/proc/*\" (not \"/proc\") keeps the empty mount point,\n"
        "so a restore onto a fresh disk can still mount /proc, /sys, /dev and /run.\n"
        "The archive being written, older backup-* images in the folder and swap files in use are always excluded."));
    er->addWidget(excludes_, 1);
    auto *ec = new QVBoxLayout;
    auto *bDef = boxes.defaults = new QPushButton(tr("Defaults ▾"));
    glyphs::button(bDef, "sliders");
    bDef->setToolTip(tr("Fill the list with the standard layout of this distribution (or another one), or add optional exclusions."));
    auto *defMenu = new QMenu(bDef);
    connect(defMenu, &QMenu::aboutToShow, this, [this, defMenu] { fillDefaultsMenu(defMenu); });
    bDef->setMenu(defMenu);
    ec->addWidget(bDef);
    auto *imageNow = boxes.imageNow = addAction(tr("Create image"), ec, "btnAccent");
    glyphs::button(imageNow, "disk");
    connect(imageNow, &QPushButton::clicked, this, &BackupPage::systemBackup);
    ec->addStretch(1);
    er->addLayout(ec);
    return er;
}

/// One line of a form: its name, its controls and the one that takes the spare width.
struct BackupPage::FormLine { QString name; QList<QWidget *> parts; QWidget *wide = nullptr; };

/// One layout for both forms: the same lines at the same height, the names in one column, a list at the right and a
/// note under it. Nothing but the words changes with the tab. `names`: the width of the longest name.
QWidget *BackupPage::buildForm(const QList<FormLine> &lines, int names, const QString &listName, QPlainTextEdit *box, QLabel *note) {
    using namespace pageparts;
    const int tall = fontMetrics().height() + 16;
    auto *page = new QFrame;
    page->setObjectName(QStringLiteral("healthCard"));
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(theme::GAP_L);
    grid->setVerticalSpacing(theme::GAP_XS);
    grid->setColumnMinimumWidth(0, names + 4);
    grid->setColumnStretch(1, 1);
    for (int i = 0; i < lines.size(); ++i) {
        const FormLine &line = lines.at(i);
        if (!line.name.isEmpty()) {
            auto *name = new QLabel(line.name);
            name->setBuddy(line.parts.first());
            grid->addWidget(name, i, 0);
            grid->setRowMinimumHeight(i, tall);
        }
        auto *row = new QHBoxLayout;
        row->setSpacing(theme::GAP_S);
        for (QWidget *part : line.parts) row->addWidget(part, part == line.wide ? 1 : 0);
        if (!line.wide || line.wide == recipient_) row->addStretch(line.wide ? 0 : 1);
        grid->addLayout(row, i, 1);
    }
    auto *fields = new QWidget, *beside = new QWidget;
    auto *left = new QVBoxLayout(fields);
    left->setContentsMargins(0, 0, 0, 0);
    left->addLayout(grid);
    left->addStretch(1);
    auto *right = new QVBoxLayout(beside);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(theme::GAP_XS);
    right->addWidget(new QLabel(listName));
    box->setMinimumHeight(5 * fontMetrics().lineSpacing());
    right->addWidget(box, 1);
    // The list goes under the lines where it would be only a few letters wide.
    auto *both = new Halves(fields, 3, beside, 2, grid->minimumSize().width() * 5 / 3 + theme::GAP_XL, theme::GAP_XL);
    auto *all = new QVBoxLayout(page);
    all->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    all->setSpacing(theme::GAP_S);
    all->addWidget(both, 1);
    note->setAlignment(Qt::AlignCenter);
    note->setMinimumHeight(2 * fontMetrics().lineSpacing());
    all->addWidget(note);
    return page;
}

/// Experimental: the controls of both boxes as two forms, one tab each.
QWidget *BackupPage::buildForms(Boxes &boxes) {
    using namespace pageparts;
    boxes.imageBar = new ActionBar(strip({boxes.restoreImage, boxes.verifyImage}), primary(boxes.imageNow), strip({boxes.previewImage, boxes.defaults}));
    const auto words = [](const QString &text) { auto *l = new QLabel(text); l->setProperty("role", "muted"); return l; };
    const auto browse = [](QHBoxLayout *row, QWidget *edit) { return row->itemAt(row->indexOf(edit) + 1)->widget(); };
    auto *openImages = new QPushButton(tr("Open folder"));
    glyphs::button(openImages, "folder");
    connect(openImages, &QPushButton::clicked, this, [this] {
        const QString path = sysDir_->text().trimmed();
        if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir() || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            status_->setText(tr("Could not open the backup folder."));
    });
    auto *origin = words(tr("The places it came from. The system profile is kept for reference only."));
    QList<FormLine> config{
        {tr("Folder"), {cfgDir_, browse(boxes.configFolder, cfgDir_), openConfigFolder_}, cfgDir_},
        {{}, {cfgFree_}, cfgFree_},
        {tr("Backup contents"), {cfgProfile_, cfgLogs_}},
        {tr("Automatic backup"), {new QLabel(tr("Every")), autoDays_, new QLabel(tr("keep newest")), autoKeep_, autoNote_}, autoNote_},
        {tr("Restore to"), {origin}, origin}};
    if (boxes.systemConfig) config << FormLine{tr("Distribution"), {boxes.systemConfig}};
    const QList<FormLine> image{
        {tr("Folder"), {sysDir_, browse(boxes.imageFolder, sysDir_), openImages}, sysDir_},
        {{}, {free_}, free_},
        {tr("Backup contents"), {home_, incr_, low_, verify_}},
        {tr("Reminder"), {new QLabel(tr("After")), remindDays_, new QLabel(tr("keep newest")), keep_, remindNote_}, remindNote_},
        {tr("Restore to"), {target_, browse(boxes.restoreFolder, target_)}, target_},
        {tr("Compression"), {comp_, new QLabel(tr("Level")), level_}},
        {tr("Encryption"), {encMode_, recipient_, keyGen_}, recipient_}};
    int names = 0;
    for (const auto &lines : {config, image}) for (const FormLine &line : lines) names = std::max(names, fontMetrics().horizontalAdvance(line.name));
    auto *included = new QPlainTextEdit;
    included->setReadOnly(true);
    included->setFont(excludes_->font());
    const auto listContents = [this, included] {
        QStringList lines{tr("Scenes and presets"), tr("CPU and GPU curves"), tr("Lighting"), tr("Boot profiles"), tr("Network-guard rules"), tr("Calibration")};
        if (cfgLogs_->isChecked()) lines << QString() << cfgLogs_->toolTip();
        if (cfgProfile_->isChecked()) lines << QString() << cfgProfile_->toolTip();
        included->setPlainText(lines.join(QLatin1Char('\n')));
    };
    for (auto *box : {cfgProfile_, cfgLogs_}) connect(box, &QCheckBox::toggled, this, listContents);
    listContents();
    auto *forms = new QTabWidget;
    const auto add = [forms](QWidget *page, const char *icon, const QString &title) {
        auto *scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        forms->addTab(scroll, glyphs::icon(QLatin1String(icon)), title);
    };
    add(buildForm(config, names, tr("Included"), included, boxes.contents), "sliders", boxes.config->title());
    add(buildForm(image, names, tr("Exclude"), excludes_, distroNote_), "disk", boxes.image->title());
    updateEncryptionUi();
    // What is left in the two old boxes are names that the new lines have already.
    delete boxes.config;
    delete boxes.image;
    forms->setFixedHeight(FORM_LINES * (fontMetrics().height() + 20) + 56);
    connect(forms, &QTabWidget::currentChanged, this, [configBar = boxes.configBar, imageBar = boxes.imageBar](int index) {
        configBar->setVisible(index == 0);
        imageBar->setVisible(index == 1);
    });
    boxes.imageBar->hide();
    return forms;
}

void BackupPage::buildArchiveList() {
    list_ = new QTreeWidget;
    list_->setColumnCount(5);
    list_->setHeaderLabels({tr("Archive"), tr("Kind"), tr("Size"), tr("Written"), tr("Notes")});
    list_->setRootIsDecorated(true);
    list_->setAlternatingRowColors(true);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setUniformRowHeights(true);
    for (int i = 0; i < 4; ++i) list_->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    list_->header()->setStretchLastSection(true);
}

/// The progress, what is going on, "Add file…" and Cancel.
void BackupPage::addStatusRow(QVBoxLayout *v) {
    auto *pr = new QHBoxLayout;
    bar_ = new QProgressBar;
    bar_->setMinimumWidth(fontMetrics().horizontalAdvance(QStringLiteral("100%")) + 24);
    bar_->setMaximumWidth(220);
    bar_->setTextVisible(false);
    bar_->hide();
    pr->addWidget(bar_);
    status_ = new QLabel(tr("Idle."));
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->setWordWrap(true);
    pr->addWidget(status_, 1);
    auto *bAdd = addAction(tr("Add file…"), pr);
    glyphs::button(bAdd, "plus");
    bAdd->setToolTip(tr("List an archive that lives somewhere else (to verify or restore it)."));
    connect(bAdd, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Backup archive"), sysDir_->text(),
                                                       tr("tar archives (*.tar *.tar.gz *.tgz *.tar.zst *.tar.xz *.tar.bz2 *.age);;All files (*)"));
        if (f.isEmpty()) return;
        if (!extra_.contains(f)) extra_.append(f);
        refreshList();
        select(f);
    });
    cancel_ = new QPushButton(tr("Cancel"));
    glyphs::button(cancel_, "stop");
    cancel_->setEnabled(false);
    connect(cancel_, &QPushButton::clicked, this, &BackupPage::cancel);
    pr->addWidget(cancel_);
    if (theme::experimentalEnabled()) {
        delete pr;
        status_->setAlignment(Qt::AlignCenter);
        status_->setWordWrap(false);
        v->addWidget((new pageparts::ActionBar(bAdd, pageparts::strip({bar_, status_}), cancel_))->bare(pageparts::HEAD_ROW));
    } else
    v->addLayout(pr);
}

QDateTime BackupPage::newest(const QString &dir, bool image) const {
    QDateTime t;
    if (dir.isEmpty()) return t;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::Files | QDir::System, QDir::NoSort)) {
        if (image ? !isImageName(fi.fileName()) : !isConfigName(fi.fileName())) continue;
        if (!t.isValid() || fi.lastModified() > t) t = fi.lastModified();
    }
    return t;
}

void BackupPage::updateAutoNote() {
    auto age = [](const QDateTime &t) {
        if (!t.isValid()) return QStringLiteral("none yet");
        const qint64 d = t.daysTo(QDateTime::currentDateTime());
        return d == 0 ? QStringLiteral("newest: today") : QStringLiteral("newest: %1 day(s) ago").arg(d);
    };
    if (autoNote_) autoNote_->setText(age(newest(cfgDir_->text().trimmed(), false)));
    if (remindNote_) remindNote_->setText(age(newest(sysDir_->text().trimmed(), true)));
}

/// Only "-auto" archives are pruned, oldest first, beyond `keep`.
void BackupPage::pruneAuto(const QString &dir, int keep) {
    QFileInfoList autos;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::Files, QDir::Time))
        if (isConfigName(fi.fileName()) && fi.fileName().endsWith(QLatin1String("-auto.tar.gz"))) autos << fi;
    for (int i = keep; i < autos.size(); ++i)
        if (QFile::remove(autos.at(i).absoluteFilePath())) {
            QFile::remove(autos.at(i).absoluteFilePath() + QStringLiteral(".RESTORE.txt"));  // its hand-restore guide
            log(tr("removed old automatic backup ") + autos.at(i).fileName(), theme::MUTED);
        }
}

void BackupPage::autoTick() {
    if (privileged::coSearchActive()) return;
    QSettings st(settingsPath(), QSettings::IniFormat);
    st.beginGroup(QStringLiteral("backup"));
    const QDateTime now = QDateTime::currentDateTime();
    // System image reminder: at most once a day.
    if (const int rd = remindDays_->value(); rd > 0) {
        const QDateTime img = newest(sysDir_->text().trimmed(), true);
        const QDateTime last = st.value(QStringLiteral("last_reminder")).toDateTime();
        if ((!img.isValid() || img.daysTo(now) >= rd) && (!last.isValid() || last.secsTo(now) >= 20 * 3600)) {
            st.setValue(QStringLiteral("last_reminder"), now);
            Q_EMIT alert(QStringLiteral("Backup reminder"),
                         img.isValid() ? tr("The newest system image is %1 days old. Health → Backup → Create image.").arg(img.daysTo(now))
                                       : tr("No system image yet. Health → Backup → Create image."));
        }
    }
    // Automatic configuration backup.
    const int days = autoDays_->value();
    const QString dir = cfgDir_->text().trimmed();
    if (days <= 0 || proc_ || !QDir::isAbsolutePath(dir)) { updateAutoNote(); return; }
    const QDateTime cfg = newest(dir, false);
    if (cfg.isValid() && cfg.secsTo(now) < qint64(days) * 86400 - 3600) { updateAutoNote(); return; }
    const int keep = autoKeep_->value();
    run({{"op", "config_backup"}, {"dest_dir", dir}, {"include_profile", cfgProfile_->isChecked()}, {"include_logs", cfgLogs_->isChecked()},
         {"tag", "auto"}, {"centurion_version", QStringLiteral(CENTURION_VERSION)}},
        false, tr("Automatic configuration backup…"), [this, dir, keep](const QJsonObject &r) {
            if (!r.value("ok").toBool()) { finished(tr("Automatic configuration backup failed: ") + str(r, "error"), false); return; }
            pruneAuto(dir, keep);
            finished(tr("Automatic configuration backup saved: %1 (%2).").arg(QFileInfo(str(r, "archive")).fileName(), human(num(r, "bytes"))), true);
            updateAutoNote();
        });
}

BackupPage::~BackupPage() {
    saveSettings();
    if (proc_) proc_->closeWriteChannel();  // the helper cancels on EOF
}

void BackupPage::saveSettings() {
    QSettings st(settingsPath(), QSettings::IniFormat);
    st.beginGroup(QStringLiteral("backup"));
    st.setValue(QStringLiteral("config_dir"), cfgDir_->text());
    st.setValue(QStringLiteral("config_profile"), cfgProfile_->isChecked());
    st.setValue(QStringLiteral("config_logs"), cfgLogs_->isChecked());
    st.setValue(QStringLiteral("system_dir"), sysDir_->text());
    st.setValue(QStringLiteral("compressor"), comp_->currentData());
    st.setValue(QStringLiteral("level"), level_->value());
    st.setValue(QStringLiteral("low_priority"), low_->isChecked());
    st.setValue(QStringLiteral("verify"), verify_->isChecked());
    st.setValue(QStringLiteral("include_home"), home_->isChecked());
    st.setValue(QStringLiteral("keep"), keep_->value());
    st.setValue(QStringLiteral("incremental"), incr_->isChecked());
    st.setValue(QStringLiteral("recipient"), recipient_->text().trimmed());
    if (encMode_) st.setValue(QStringLiteral("encryption"), encMode_->currentData());
    st.setValue(QStringLiteral("excludes"), excludes_->toPlainText());
    st.setValue(QStringLiteral("restore_target"), target_->text());
    if (autoDays_) {
        st.setValue(QStringLiteral("auto_days"), autoDays_->value());
        st.setValue(QStringLiteral("auto_keep"), autoKeep_->value());
        st.setValue(QStringLiteral("remind_days"), remindDays_->value());
    }
}

void BackupPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    refreshList();
    updateFree();
    updateAutoNote();
    swaps_ = distroprofile::swapFiles();   // swap can be switched on or off while the app runs
    caveat_ = distroprofile::imageCaveat();
    updateDistroNote();
}

void BackupPage::updateFree() {
    const QStorageInfo si(sysDir_->text());
    free_->setText(si.isValid() ? tr("%1 free on %2").arg(human(si.bytesAvailable()), si.rootPath()) : QString());
    const QString path = cfgDir_->text().trimmed();
    const bool absolute = QDir::isAbsolutePath(path);
    const bool exists = absolute && QFileInfo(path).isDir();
    openConfigFolder_->setEnabled(exists);
    const QStorageInfo configStorage(exists ? path : QString());
    if (exists && configStorage.isValid() && configStorage.isReady() && configStorage.bytesAvailable() >= 0)
        cfgFree_->setText(tr("%1 free in the backup destination").arg(human(configStorage.bytesAvailable())));
    else if (exists) cfgFree_->setText(tr("Free space unavailable"));
    else cfgFree_->setText(absolute ? tr("Backup folder not found") : tr("Choose an absolute backup folder path"));
}

void BackupPage::refreshList() {
    const QString keepSel = selected();
    const QStringList keepPaths = selectedPaths();
    const int scroll = list_->verticalScrollBar()->value();
    list_->clear();
    struct Entry { QFileInfo fi; bool image; QJsonObject info; };
    QList<Entry> found;
    QSet<QString> seen;
    auto add = [&](const QFileInfo &fi, bool img) {
        if (seen.contains(fi.absoluteFilePath())) return;
        seen.insert(fi.absoluteFilePath());
        found.append({fi, img, img ? readJson(fi.absoluteFilePath() + QStringLiteral(".info.json")) : QJsonObject()});
    };
    auto scan = [&](const QString &dir) {
        const QDir d(dir);
        if (dir.isEmpty() || !d.exists()) return;
        for (const QFileInfo &fi : d.entryInfoList(QDir::Files | QDir::Hidden | QDir::System, QDir::NoSort)) {
            const bool img = isImageName(fi.fileName()), cfg = isConfigName(fi.fileName());
            if (img || cfg) add(fi, img);
        }
    };
    scan(cfgDir_->text());
    scan(sysDir_->text());
    for (const QString &f : std::as_const(extra_)) {
        const QFileInfo fi(f);
        if (fi.isFile()) add(fi, !isConfigName(fi.fileName()));
    }
    std::sort(found.begin(), found.end(), [](const Entry &a, const Entry &b) { return a.fi.lastModified() > b.fi.lastModified(); });

    // An increment hangs under the full image of its chain (when that is listed); the chain row sums the set.
    QHash<QString, QTreeWidgetItem *> chainHead;   // full image's file name → its row
    QHash<QString, int> chainCount;
    QHash<QString, qint64> chainBytes;
    for (const Entry &e : std::as_const(found))
        if (e.image && num(e.info, "level") > 0) {
            chainCount[str(e.info, "chain")] += 1;
            chainBytes[str(e.info, "chain")] += e.fi.size();
        }
    QTreeWidgetItem *current = nullptr;
    auto makeItem = [&](const Entry &e) {
        QStringList notes;
        bool bad = false;
        if (e.image) {
            const QJsonObject &info = e.info;
            if (!info.isEmpty()) {
                notes << tr("%L1 entries").arg(num(info, "files"));
                if (num(info, "level") > 0) notes << tr("increment %1").arg(num(info, "level"));
                if (str(info, "encryption") == QLatin1String("passphrase")) notes << tr("encrypted (passphrase)");
                else if (info.value(QLatin1String("encrypted")).toBool()) notes << tr("encrypted (key)");
                if (!str(info, "verified").isEmpty()) notes << tr("Sidecar reports verification %1 (identity not established)").arg(shortDate(str(info, "verified")));
                if (info.value(QLatin1String("include_home")).toBool()) notes << tr("with /home");
                if (info.value(QLatin1String("bad")).toBool()) { notes.prepend(tr("FAILED verification: do not rely on this image")); bad = true; }
                if (num(info, "tar_status") == 2) notes << tr("tar reported errors");
                if (!str(info, "kernel").isEmpty()) notes << tr("kernel %1").arg(str(info, "kernel"));
            }
        } else if (e.fi.fileName().contains(QLatin1String("pre-restore"))) {
            notes << tr("saved automatically before a restore");
        } else if (e.fi.fileName().contains(QLatin1String("-pre-"))) {
            notes << tr("saved automatically before a firmware write");
        }
        // This user's own verification runs (a root run also stamps the sidecar above).
        const QJsonObject v = verifyRecord(e.fi);
        if (!v.isEmpty()) {
            if (v.value(QLatin1String("ok")).toBool()) notes << tr("readable %1").arg(shortDate(str(v, "when")));
            else { notes.prepend(tr("FAILED verification %1: %2").arg(shortDate(str(v, "when")), str(v, "error"))); bad = true; }
        }
        auto *it = new QTreeWidgetItem({e.fi.fileName(), e.image ? tr("System Image") : tr("Centurion Configuration"),
                                        human(e.fi.size()), e.fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm")),
                                        notes.join(QStringLiteral(" · "))});
        it->setData(0, PathRole, e.fi.absoluteFilePath());
        glyphs::cell(it, 0, e.image ? QStringLiteral("disk") : QStringLiteral("sliders"));
        it->setData(0, KindRole, e.image ? QStringLiteral("system") : QStringLiteral("config"));
        it->setToolTip(0, e.fi.absoluteFilePath());
        it->setToolTip(4, notes.join(QLatin1Char('\n')));
        it->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        if (!notes.isEmpty()) glyphs::cell(it, 4, bad ? QStringLiteral("missing") : QStringLiteral("note"));
        if (bad) for (int c = 0; c < 5; ++c) it->setForeground(c, QColor(QLatin1String(theme::DANGER)));
        if (e.fi.absoluteFilePath() == keepSel) current = it;
        return it;
    };
    // Full images (and everything else) first, so increments find their head.
    for (const Entry &e : std::as_const(found)) {
        if (e.image && num(e.info, "level") > 0) continue;
        QTreeWidgetItem *it = makeItem(e);
        list_->addTopLevelItem(it);
        if (e.image && chainCount.contains(e.fi.fileName())) chainHead.insert(e.fi.fileName(), it);
    }
    for (const Entry &e : std::as_const(found)) {
        if (!(e.image && num(e.info, "level") > 0)) continue;
        QTreeWidgetItem *it = makeItem(e);
        if (QTreeWidgetItem *head = chainHead.value(str(e.info, "chain"))) head->insertChild(0, it);  // in chain order, under the head
        else { it->setText(4, tr("its full image is not listed — it cannot be restored alone") + QStringLiteral(" · ") + it->text(4));
               it->setForeground(4, QColor(QLatin1String(theme::WARN))); list_->addTopLevelItem(it); }
    }
    for (auto i = chainHead.cbegin(); i != chainHead.cend(); ++i) {
        QTreeWidgetItem *head = i.value();
        head->setText(4, tr("full image + %n increment(s), %1 in all", nullptr, chainCount.value(i.key()))
                              .arg(human(QFileInfo(head->data(0, PathRole).toString()).size() + chainBytes.value(i.key())))
                         + QStringLiteral(" · ") + head->text(4));
        head->setExpanded(true);
    }
    if (current) list_->setCurrentItem(current, 0, QItemSelectionModel::NoUpdate);
    for (QTreeWidgetItemIterator it(list_); *it; ++it)
        (*it)->setSelected(keepPaths.contains((*it)->data(0, PathRole).toString()));
    list_->verticalScrollBar()->setValue(scroll);
}

static QString archiveIdentity(const QString &path) {
    const auto id = archiveidentity::read(QFile::encodeName(path).constData());
    return id ? QString::fromStdString(*id) : QString();
}

QJsonObject BackupPage::verifyRecord(const QFileInfo &fi) const {
    const QJsonObject all = readJson(verifyStatePath());
    const QJsonObject r = all.value(fi.absoluteFilePath()).toObject();
    // Legacy second-resolution records lack inode/ctime identity. Do not promote them to current verification.
    const auto identity = archiveIdentity(fi.absoluteFilePath());
    if (identity.isEmpty() || str(r, "identity") != identity) return {};
    return r;
}

void BackupPage::rememberVerify(const QString &path, bool ok, const QString &error, const QString &expectedIdentity) {
    const QFileInfo fi(path);
    const auto identity = archiveIdentity(fi.absoluteFilePath());
    if (identity.isEmpty() || (!expectedIdentity.isEmpty() && expectedIdentity != identity)) return;
    QJsonObject all = readJson(verifyStatePath());
    all.insert(fi.absoluteFilePath(), QJsonObject{{"ok", ok}, {"when", QDateTime::currentDateTime().toString(Qt::ISODate)},
                                                  {"error", error.left(200)}, {"identity", identity}, {"size", fi.size()},
                                                  {"mtime", fi.lastModified().toSecsSinceEpoch()}});
    // Bounded: forget files that are gone, then the oldest beyond 300.
    for (const QString &k : all.keys()) if (!QFileInfo::exists(k)) all.remove(k);
    while (all.size() > 300) {
        QString oldest;
        for (auto i = all.constBegin(); i != all.constEnd(); ++i)
            if (oldest.isEmpty() || str(i.value().toObject(), "when") < str(all.value(oldest).toObject(), "when")) oldest = i.key();
        all.remove(oldest);
    }
    QDir().mkpath(QFileInfo(verifyStatePath()).absolutePath());
    QSaveFile f(verifyStatePath());
    const QByteArray data = QJsonDocument(all).toJson(QJsonDocument::Compact);
    if (f.open(QIODevice::WriteOnly) && f.write(data) == data.size()) f.commit();
}

void BackupPage::select(const QString &path) {
    for (QTreeWidgetItemIterator it(list_); *it; ++it)
        if ((*it)->data(0, PathRole).toString() == path) { list_->setCurrentItem(*it); return; }
}

QString BackupPage::selected(QString *kind) const {
    const QTreeWidgetItem *it = list_->currentItem();
    if (!it || !it->isSelected()) return {};
    if (kind) *kind = it->data(0, KindRole).toString();
    return it->data(0, PathRole).toString();
}

QStringList BackupPage::selectedPaths() const {
    QStringList out;
    for (const QTreeWidgetItem *it : list_->selectedItems()) out << it->data(0, PathRole).toString();
    return out;
}

// ── job plumbing ────────────────────────────────────────────────────────────

void BackupPage::log(const QString &line, const char *color) {
    if (color) log_->appendHtml(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(color), line.toHtmlEscaped()));
    else log_->appendPlainText(line);
}

void BackupPage::setBusy(bool busy, const QString &what) {
    for (QWidget *w : std::as_const(actions_)) w->setEnabled(!busy);
    cancel_->setEnabled(busy);
    bar_->setVisible(busy);
    if (busy) {
        bar_->setRange(0, 0);
        status_->setText(what);
        lastBytes_ = lastElapsed_ = 0;
        rate_ = 0;
        cancelling_ = false;
    }
}

void BackupPage::finished(const QString &summary, bool good) {
    status_->setText(summary);
    theme::setSheet(status_, QStringLiteral("color:%1").arg(QLatin1String(good ? theme::OK : theme::DANGER)));
    log(summary, good ? theme::OK : theme::DANGER);
    refreshList();
    updateFree();
    if (!isVisible()) Q_EMIT alert(QStringLiteral("Backup"), summary);
    Q_EMIT jobFinished(summary, good);
}

void BackupPage::run(const QJsonObject &req, bool root, const QString &what, Done done) {
    auto failNow = [&](const QString &msg) { done(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), msg}}); };
    if (privileged::coSearchActive()) return failNow(privileged::coSearchUnavailable());
    if (proc_) return failNow(QStringLiteral("another backup job is running"));
    if (qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return failNow(QStringLiteral("disabled during the PGO training run"));
    if (!QFileInfo(helper()).isExecutable()) return failNow(QStringLiteral("backup-helper is not installed (") + helper() + QLatin1Char(')'));
    const QString pkexec = privileged::pkexecPath();
    if (root && pkexec.isEmpty()) return failNow(tr("pkexec was not found. Install polkit (%1).").arg(systools::installCommand(QStringLiteral("pkexec"))));

    // Parented to the app: a root child cannot be killed from here, and a
    // QProcess destructor would block on it. It ends when its stdin closes.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p, QJsonDocument(req).toJson(QJsonDocument::Compact));
    proc_ = p;
    operations::notifyChanged();
    procRoot_ = root;
    final_ = {};
    theme::setSheet(status_, QString());
    setBusy(true, what);
    QPointer<BackupPage> self(this);
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] { while (p->canReadLine()) onLine(p->readLine()); });
    auto end = [self, p, done](const QJsonObject &fallback, bool normalSuccess) {
        p->deleteLater();
        if (!self) return;
        while (p->canReadLine()) self->onLine(p->readLine());
        self->proc_ = nullptr;
        operations::notifyChanged();
        self->setBusy(false);
        const auto reply=self->final_;
        done(reply.isEmpty() || (reply.value("ok").toBool() && !normalSuccess) ? fallback : reply);
    };
    connect(p, &QProcess::finished, p, [end, p](int code, QProcess::ExitStatus status) {
        const QString err = QString::fromUtf8(p->readAllStandardError().left(2048)).trimmed();
        QString msg = code == 126 ? QStringLiteral("the authorization request was dismissed.")
                    : code == 127 ? QStringLiteral("polkit did not authorize this action.")
                    : err.isEmpty() ? QStringLiteral("the helper exited with code %1.").arg(code) : err;
        end(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), msg}}, status==QProcess::NormalExit && code==0);
    });
    connect(p, &QProcess::errorOccurred, p, [end, p](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("could not start: ") + p->errorString()}}, false);
    });
    if (root) { p->setProgram(pkexec); p->setArguments({helper()}); }
    else p->setProgram(helper());
    p->start();
    p->write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');  // stdin stays open: EOF = cancel
}

void BackupPage::cancel() {
    if (!proc_ || cancelling_) return;
    cancelling_ = true;
    status_->setText(tr("Cancelling…"));
    proc_->closeWriteChannel();
    // Still waiting for the password: the helper is not running yet, pkexec can be stopped.
    if (procRoot_ && final_.isEmpty() && lastElapsed_ == 0 && bar_->maximum() == 0) proc_->terminate();
}

void BackupPage::onLine(const QByteArray &line) {
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    if (o.isEmpty()) return;
    if (o.contains(QLatin1String("ok"))) { final_ = o; return; }
    const QString ev = str(o, "event"), phase = str(o, "phase");
    if (ev == QLatin1String("start")) {
        if (!str(o, "command").isEmpty()) log(QStringLiteral("$ ") + str(o, "command"), theme::MUTED);
        for (const QJsonValue &n : o.value(QLatin1String("notes")).toArray()) log(n.toString(), theme::MUTED);
        const QString name = QFileInfo(str(o, "archive")).fileName();
        step_.clear();
        if (num(o, "step") > 0 && num(o, "steps") > 1) {
            step_ = tr("step %1 of %2").arg(num(o, "step")).arg(num(o, "steps"));
            log(tr("%1: %2").arg(step_, name), theme::MUTED);
        }
        status_->setText((phase == QLatin1String("backup") ? tr("Writing ") : phase == QLatin1String("restore")
                          ? tr("Restoring ") : tr("Verifying ")) + name
                         + (step_.isEmpty() ? QString() : QStringLiteral(" (") + step_ + QLatin1Char(')')) + QStringLiteral("…"));
        lastBytes_ = lastElapsed_ = 0;
        rate_ = 0;
        return;
    }
    if (ev != QLatin1String("progress") || cancelling_) return;
    const qint64 bytes = num(o, "bytes"), total = num(o, "total"), el = num(o, "elapsed");
    if (el > lastElapsed_ && bytes >= lastBytes_) {
        const double r = double(bytes - lastBytes_) / double(el - lastElapsed_);
        rate_ = rate_ > 0 ? rate_ * 0.7 + r * 0.3 : r;
    }
    lastBytes_ = bytes;
    lastElapsed_ = el;
    QString t;
    if (total > 0) {
        bar_->setRange(0, 1000);
        bar_->setValue(int(bytes * 1000 / total));
        t = tr("%1 %2 of %3").arg(phase == QLatin1String("restore") ? tr("Restoring:") : tr("Verifying:"),
                                               human(bytes), human(total));
        if (rate_ > 0 && bytes < total) t += tr(" · about %1 left").arg(clock(qint64(double(total - bytes) / rate_)));
    } else {
        bar_->setRange(0, 0);
        t = tr("Writing: %1").arg(human(bytes));
    }
    if (!step_.isEmpty()) t += QStringLiteral(" · ") + step_;
    t += tr(" · %1/s · %L2 entries · %3").arg(human(qint64(rate_))).arg(num(o, "files")).arg(clock(el));
    const QString cur = str(o, "current");
    if (!cur.isEmpty()) t += QStringLiteral(" · ") + status_->fontMetrics().elidedText(cur, Qt::ElideLeft, 320);
    status_->setText(t);
}

// ── Centurion configuration ───────────────────────────────────────────────────────

BackupPage::Schedule BackupPage::schedule() const {
    return {autoDays_->value(), autoKeep_->value(), remindDays_->value()};
}

void BackupPage::setSchedule(Schedule schedule) {
    const QSignalBlocker days(autoDays_), keep(autoKeep_), reminder(remindDays_);
    autoDays_->setValue(schedule.days);
    autoKeep_->setValue(schedule.keep);
    remindDays_->setValue(schedule.reminder);
    saveSettings();
    updateAutoNote();
}

QString BackupPage::configurationFolder() const { return cfgDir_->text().trimmed(); }

void BackupPage::configBackup() {
    saveSettings();
    const QString dir = cfgDir_->text().trimmed();
    if (!QDir::isAbsolutePath(dir)) { finished(tr("Choose a folder for the configuration backups first."), false); return; }
    run({{"op", "config_backup"}, {"dest_dir", dir}, {"include_profile", cfgProfile_->isChecked()},
         {"include_logs", cfgLogs_->isChecked()}, {"centurion_version", QStringLiteral(CENTURION_VERSION)}},
        false, tr("Saving the configuration…"), [this](const QJsonObject &r) {
            if (!r.value("ok").toBool()) { finished(tr("Configuration backup failed: ") + str(r, "error"), false); return; }
            const QJsonObject c = r.value("contents").toObject();
            const QJsonArray skipped = r.value("skipped").toArray();
            for (const QJsonValue &s : skipped) log(tr("not saved: ") + s.toString(), theme::WARN);
            finished(tr("Saved %1 (%2): %3 user, %4 system, %5 system-profile file(s)%6.")
                         .arg(QFileInfo(str(r, "archive")).fileName(), human(num(r, "bytes")))
                         .arg(num(c, "user_config") + num(c, "user_state")).arg(num(c, "system")).arg(num(c, "system_profile"))
                         .arg(skipped.isEmpty() ? QString() : tr(", %1 unreadable (see below)").arg(skipped.size())), true);
            select(str(r, "archive"));
        });
}

void BackupPage::systemConfigBackup() {
    saveSettings();
    const QString dir = cfgDir_->text().trimmed();
    if (!QDir::isAbsolutePath(dir)) { finished(tr("Choose a folder for the configuration backups first."), false); return; }
    run({{"op", "config_backup"}, {"dest_dir", dir}, {"profile_only", true}, {"centurion_version", QStringLiteral(CENTURION_VERSION)}},
        false, tr("Saving the system configuration…"), [this](const QJsonObject &r) {
            if (!r.value("ok").toBool()) { finished(tr("System configuration backup failed: ") + str(r, "error"), false); return; }
            const QJsonArray skipped = r.value("skipped").toArray();
            for (const QJsonValue &s : skipped) log(tr("not saved: ") + s.toString(), theme::WARN);
            finished(tr("Saved %1 (%2): %3 file(s) of the system configuration%4.")
                         .arg(QFileInfo(str(r, "archive")).fileName(), human(num(r, "bytes")))
                         .arg(num(r.value("contents").toObject(), "system_profile"))
                         .arg(skipped.isEmpty() ? QString() : tr(", %1 unreadable (root-only; see below)").arg(skipped.size())), true);
            select(str(r, "archive"));
        });
}

void BackupPage::configRestore() {
    QString kind;
    const QString archive = selected(&kind);
    if (archive.isEmpty() || kind != QLatin1String("config")) {
        finished(tr("Select an \"Centurion configuration\" archive in the list first."), false);
        return;
    }
    run({{"op", "config_inspect"}, {"archive", archive}}, false, tr("Reading the backup…"), [this, archive](const QJsonObject &r) {
        if (!r.value("ok").toBool()) { finished(tr("Cannot restore: ") + str(r, "error"), false); return; }
        const QJsonObject m = r.value("manifest").toObject(), c = m.value("contents").toObject(), mach = m.value("machine").toObject();
        if (m.value("profile_only").toBool()) {
            finished(tr("%1 holds only the system configuration, kept as reference: there is nothing for Centurion to restore. "
                        "Open it with an archive manager (system-profile/root/ mirrors /), or compare it with another one.")
                         .arg(QFileInfo(archive).fileName()), false);
            return;
        }
        const QString here = sysinfo::dmiClean(QStringLiteral("product_version")).value_or(QString());
        QString text = tr("<b>%1</b><br>made %2 on %3 (%4, BIOS %5)<br><br>%6 user file(s) → ~/.config/centurion, ~/.config/ryzen-curve-optimizer<br>"
                                      "%7 system file(s) → presets, boot profiles, network-guard rules, NVIDIA profiles, calibration<br><br>"
                                      "Files in the backup replace the current ones; anything that is not in the backup stays. "
                                      "The current configuration is saved first (…-pre-restore.tar.gz). The system profile is not restored.")
                           .arg(QFileInfo(archive).fileName().toHtmlEscaped(), str(m, "created").left(16).replace(QLatin1Char('T'), QLatin1Char(' ')),
                                str(m, "host").toHtmlEscaped(), str(mach, "product").toHtmlEscaped(), str(mach, "bios").toHtmlEscaped())
                           .arg(num(c, "user_config")).arg(num(c, "system"));
        if (!str(mach, "product").isEmpty() && !here.isEmpty() && str(mach, "product") != here)
            text += tr("<br><br><span style='color:%1'><b>This backup comes from another model (%2).</b> Firmware limits, "
                                   "curves and calibration from it may not suit this machine.</span>").arg(QLatin1String(theme::WARN), str(mach, "product").toHtmlEscaped());
        QMessageBox box(QMessageBox::Question, tr("Restore configuration"), text, QMessageBox::Cancel, this);
        box.setTextFormat(Qt::RichText);
        box.addButton(tr("Restore"), QMessageBox::AcceptRole);
        if (box.exec() == QMessageBox::Cancel) { status_->setText(tr("Idle.")); return; }
        const bool hasRoot = num(c, "system") > 0;
        // 1. safety copy of what is here now, 2. root part (password; nothing changed if dismissed), 3. user part.
        run({{"op", "config_backup"}, {"dest_dir", QFileInfo(archive).absolutePath()}, {"include_profile", false},
             {"tag", "pre-restore"}, {"centurion_version", QStringLiteral(CENTURION_VERSION)}},
            false, tr("Saving the current configuration…"), [this, archive, hasRoot](const QJsonObject &pre) {
                if (pre.value("ok").toBool()) log(tr("current configuration saved as ") + QFileInfo(str(pre, "archive")).fileName());
                else if (str(pre, "error") != QLatin1String("nothing to back up yet")) {
                    finished(tr("Restore stopped — the current configuration could not be saved first: ") + str(pre, "error"), false);
                    return;
                }
                auto userPart = [this, archive](qint64 rootFiles) {
                    run({{"op", "config_restore_user"}, {"archive", archive}}, false, tr("Restoring user files…"),
                        [this, rootFiles](const QJsonObject &u) {
                            if (!u.value("ok").toBool()) { finished(tr("Restoring the user files failed: ") + str(u, "error"), false); return; }
                            for (const QJsonValue &d : u.value("commands_dropped").toArray())
                                log(tr("scene \"%1\": its Command step and Studio actions were not restored (re-enter them in the scene editor)").arg(d.toString()));
                            for (const QJsonValue &d : u.value("scenes_dropped").toArray())
                                log(tr("scene \"%1\" was not restored: its file is damaged").arg(d.toString()), theme::WARN);
                            const QJsonArray skipped = u.value("skipped").toArray();
                            for (const QJsonValue &s : skipped) log(tr("not restored: ") + s.toString(), theme::WARN);
                            const QString restored = tr("Restored %1 user and %2 system file(s).").arg(num(u, "files")).arg(rootFiles);
                            if (skipped.isEmpty()) finished(restored, true);
                            else finished(restored + QLatin1Char(' ') + tr("%1 file(s) could not be restored; they are listed below.").arg(skipped.size()), false);
                            QMessageBox ask(QMessageBox::Information, tr("Configuration restored"),
                                            tr("Centurion has to restart to load the restored configuration."),
                                            QMessageBox::NoButton, this);
                            ask.addButton(tr("Later"), QMessageBox::RejectRole);
                            auto *now = ask.addButton(tr("Restart now"), QMessageBox::AcceptRole);
                            ask.exec();
                            if (ask.clickedButton() == now) theme::requestRestart();
                        });
                };
                if (!hasRoot) { userPart(0); return; }
                run({{"op", "config_restore_root"}, {"archive", archive}}, true, tr("Restoring system files (waiting for the password)…"),
                    [this, userPart](const QJsonObject &s) {
                        if (!s.value("ok").toBool()) {
                            const QJsonArray changed = s.value("restored").toArray();
                            for (const QJsonValue &p : changed) log(tr("already replaced: ") + p.toString(), theme::WARN);
                            finished((changed.isEmpty() ? tr("Nothing was restored: ")
                                      : tr("The restore stopped halfway; %1 system file(s) were already replaced (listed below): ").arg(changed.size()))
                                         + str(s, "error"), false);
                            return;
                        }
                        for (const QJsonValue &r : s.value("refused").toArray())
                            log(tr("not restored (fails the check its save would run): ") + r.toString());
                        userPart(num(s, "files"));
                    });
            });
    });
}

// ── system image ────────────────────────────────────────────────────────────

void BackupPage::updateEncryptionUi() {
    const bool key = encMode_->currentData().toString() == QLatin1String("recipient");
    recipient_->setVisible(key);
    keyGen_->setVisible(key);
    plainNote_->setVisible(encMode_->currentData().toString() == QLatin1String("none"));
}

void BackupPage::fillDefaultsMenu(QMenu *menu) {
    // QMenu::clear() drops the actions but retains the submenus it created.
    qDeleteAll(menu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly));
    menu->clear();
    const QString here = distroprofile::family();
    auto setList = [this](const QString &family) {
        // Only default lines (of any distribution, or the old built-in list) are replaced; every other line —
        // an optional exclusion or one the user typed — stays, in its order, after the new defaults.
        QStringList out = distroprofile::imageExcludes(family);
        for (const QString &l : distroprofile::lines(excludes_->toPlainText()))
            if (!distroprofile::isDefaultLine(l) && !out.contains(l)) out << l;
        excludes_->setPlainText(out.join(QLatin1Char('\n')));
        saveSettings();
    };
    QAction *mine = menu->addAction(tr("This system: %1").arg(distroprofile::prettyName()), this, [setList, here] { setList(here); });
    mine->setToolTip(distroprofile::excludeSummary(here));
    auto *other = menu->addMenu(tr("Standard layout of another distribution"));
    for (const QString &f : distroprofile::families()) {
        QAction *a = other->addAction(distroprofile::familyLabel(f), this, [setList, f] { setList(f); });
        a->setToolTip(distroprofile::excludeSummary(f));
    }
    other->setToolTipsVisible(true);
    menu->addSeparator();
    auto *opt = menu->addMenu(tr("Also leave out"));
    opt->setToolTipsVisible(true);
    const QStringList now = distroprofile::lines(excludes_->toPlainText());
    for (const distroprofile::Optional &o : distroprofile::optionalExcludes()) {
        QAction *a = opt->addAction(QStringLiteral("%1   %2").arg(o.label, o.pattern));
        a->setCheckable(true);
        a->setChecked(now.contains(o.pattern));
        a->setToolTip(o.about);
        connect(a, &QAction::toggled, this, [this, p = o.pattern](bool on) {
            QStringList lines = distroprofile::lines(excludes_->toPlainText());
            lines.removeAll(p);
            if (on) lines << p;
            excludes_->setPlainText(lines.join(QLatin1Char('\n')));
            saveSettings();
        });
    }
    menu->setToolTipsVisible(true);
}

void BackupPage::updateDistroNote() {
    if (!distroNote_) return;
    const QString here = distroprofile::family();
    const QStringList now = distroprofile::lines(excludes_->toPlainText());
    const QStringList defaults = distroprofile::imageExcludes(here);
    QStringList parts;
    QString state;
    int missing = 0;
    for (const QString &e : defaults) if (!now.contains(e)) ++missing;
    if (missing) state = tr("%n default line(s) of this distribution are not in the list (Defaults ▾ restores them)", nullptr, missing);
    else if (now.size() == defaults.size()) state = tr("the list is this distribution's default");
    else state = tr("the defaults plus your own lines");
    parts << tr("Detected: <b>%1</b> — %2. Its defaults leave out %3.")
                 .arg(distroprofile::prettyName().toHtmlEscaped(), state, distroprofile::excludeSummary(here).toHtmlEscaped());
    if (!swaps_.isEmpty()) parts << tr("Swap file(s) in use, always left out: %1.").arg(swaps_.join(QStringLiteral(", ")).toHtmlEscaped());
    if (now.size() > 128)
        parts << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER),
                     tr("%1 lines: the helper accepts at most 128 exclude patterns.").arg(now.size()).toHtmlEscaped());
    if (!caveat_.isEmpty()) parts << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), caveat_.toHtmlEscaped());
    distroNote_->setText(parts.join(QStringLiteral("<br>")));
}

void BackupPage::systemBackup() {
    saveSettings();
    const QString dir = sysDir_->text().trimmed();
    if (!QDir::isAbsolutePath(dir) || !QFileInfo(dir).isDir()) { finished(tr("The image folder does not exist: ") + dir, false); return; }
    QJsonArray ex;
    for (const QString &l : distroprofile::lines(excludes_->toPlainText())) ex.append(l);
    if (ex.size() > 128) { finished(tr("The exclude list has %1 lines; the helper accepts at most 128.").arg(ex.size()), false); return; }
    const QString mode = encMode_->currentData().toString();
    const QString recipient = recipient_->text().trimmed();
    if (mode == QLatin1String("recipient") && !(recipient.startsWith(QLatin1String("age1")) && recipient.size() == 62)) {
        finished(tr("\"Public key\" needs an age public key (age1…, 62 characters): paste one, or make one with \"New key pair…\"."), false);
        return;
    }
    QJsonObject req{{"op", "system_backup"}, {"dest_dir", dir}, {"compressor", comp_->currentData().toString()}, {"level", level_->value()},
                    {"include_home", home_->isChecked()}, {"excludes", ex}, {"low_priority", low_->isChecked()},
                    {"verify", verify_->isChecked()}, {"keep", keep_->value()}, {"incremental", incr_->isChecked()}};
    if (mode == QLatin1String("passphrase")) {
        QString pass;
        if (!askNewPassphrase(&pass)) { status_->setText(tr("Image cancelled.")); return; }
        req["passphrase"] = pass;
    } else if (mode == QLatin1String("recipient")) {
        req["recipient"] = recipient;
    }
    log_->clear();
    if (mode == QLatin1String("recipient"))
        log(tr("Encrypted: keep the AGE-SECRET-KEY that goes with this key somewhere other than this computer. Without it the image cannot be read."), theme::WARN);
    else if (mode == QLatin1String("passphrase"))
        log(tr("Encrypted with a passphrase: without it the image cannot be read. Centurion does not keep it."), theme::WARN);
    runSystemBackup(req, mode);
}

void BackupPage::runSystemBackup(QJsonObject req, const QString &mode) {
    run(req, true, tr("Waiting for the administrator password…"), [this, req, mode](const QJsonObject &r) mutable {
            if (r.value("needs_confirm").toBool()) {
                if (QMessageBox::warning(this, tr("Image readable by others"),
                        tr("The filesystem of this folder does not keep file permissions, so other users of this computer may be able to read the image. "
                           "It is not encrypted and holds /etc/shadow and every private key.\n\nMake it anyway?"),
                        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
                    status_->setText(tr("Image cancelled."));
                    return;
                }
                req["confirm_readable"] = true;
                runSystemBackup(req, mode);
                return;
            }
            for (const QJsonValue &m : r.value("messages").toArray()) log(m.toString(), theme::WARN);
            // The same notes came with the start line; only ones not shown yet (a job that failed early).
            for (const QJsonValue &n : r.value("notes").toArray())
                if (!log_->toPlainText().contains(n.toString())) log(n.toString(), theme::MUTED);
            if (!r.value("ok").toBool()) { finished(tr("System image failed: ") + str(r, "error"), false); return; }
            for (const QJsonValue &d : r.value("removed").toArray()) log(tr("removed old image ") + d.toString());
            QString s = tr("%1 written: %2, %L3 entries, %4").arg(QFileInfo(str(r, "archive")).fileName(), human(num(r, "bytes")))
                            .arg(num(r, "files")).arg(clock(num(r, "elapsed")));
            if (r.value("verified").toBool()) s += tr(", verified");
            if (r.value("encrypted").toBool())
                s += mode == QLatin1String("recipient") && !r.value("verified").toBool() ? tr(", encrypted: verify it with its key") : tr(", encrypted");
            if (num(r, "level") > 0) s += tr(", increment %1").arg(num(r, "level"));
            if (r.value("degraded").toBool()) s += tr(" — tar reported errors on some files (%1 message(s) below)").arg(num(r, "message_count"));
            else if (num(r, "message_count") > 0) s += tr(" — %1 tar note(s), e.g. files that changed while being read").arg(num(r, "message_count"));
            if (r.value("verified").toBool()) rememberVerify(str(r, "archive"), true, QString());
            finished(s, !r.value("degraded").toBool());
            select(str(r, "archive"));
        });
}

bool BackupPage::askNewPassphrase(QString *pass) {
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("backupPassphrase"));
    dlg.setWindowTitle(tr("Passphrase for the Image"));
    auto *v = new QVBoxLayout(&dlg);
    auto *info = new QLabel(tr("The image is encrypted with this passphrase (age, scrypt). It is needed to verify or restore the image "
                               "and is not stored anywhere: <b>if it is lost, the image is lost</b>. An increment must use the "
                               "passphrase of its chain."));
    info->setWordWrap(true);
    v->addWidget(info);
    auto *a = new QLineEdit, *b = new QLineEdit;
    for (QLineEdit *e : {a, b}) { e->setEchoMode(QLineEdit::Password); e->setMinimumWidth(320); }
    a->setPlaceholderText(tr("passphrase"));
    b->setPlaceholderText(tr("again"));
    v->addWidget(a);
    v->addWidget(b);
    auto *show = new QCheckBox(tr("Show"));
    v->addWidget(show);
    auto *hint = new QLabel;
    hint->setProperty("role", "muted");
    v->addWidget(hint);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    v->addWidget(bb);
    connect(show, &QCheckBox::toggled, &dlg, [a, b](bool on) { for (QLineEdit *e : {a, b}) e->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
    auto check = [a, b, hint, bb] {
        const QString p = a->text();
        QString h;
        bool ok = !p.isEmpty() && p == b->text() && !p.contains(QLatin1Char('\n'));
        if (p.isEmpty()) h = tr("Type it twice.");
        else if (p != b->text()) h = tr("The two do not match yet.");
        else if (p.size() < 12) h = tr("Short: anyone holding the file can try passphrases offline. Several words are better.");
        else h = tr("Matches.");
        hint->setText(h);
        bb->button(QDialogButtonBox::Ok)->setEnabled(ok);
    };
    connect(a, &QLineEdit::textChanged, &dlg, check);
    connect(b, &QLineEdit::textChanged, &dlg, check);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    check();
    const bool ok = dlg.exec() == QDialog::Accepted;
    if (ok) *pass = a->text();
    a->clear();
    b->clear();
    return ok;
}

// age-keygen as the user: the secret key into a file of the user's choice (0600), the public key into the field.
void BackupPage::newKeyPair() {
    QString keygen;
    for (const char *c : {"/usr/bin/age-keygen", "/bin/age-keygen"})
        if (QFileInfo(QString::fromLatin1(c)).isExecutable()) { keygen = QString::fromLatin1(c); break; }
    if (keygen.isEmpty()) { finished(tr("age-keygen was not found. Install age (%1).").arg(systools::installCommand(QStringLiteral("age"))), false); return; }
    const QString file = QFileDialog::getSaveFileName(this, tr("Save the secret key — keep it off this computer"),
                                                      QDir::homePath() + QStringLiteral("/centurion-backup.agekey"),
                                                      tr("age key (*.agekey *.txt);;All files (*)"));
    if (file.isEmpty()) return;
    if (QFileInfo::exists(file)) { finished(tr("%1 exists; choose a new file name (an existing key is never overwritten).").arg(file), false); return; }
    // Asynchronous, so a hung age-keygen cannot freeze the window; a 15 s watchdog kills it.
    auto *p = new QProcess(this);
    consolelog::watch(p);
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;  // every other error is followed by finished()
        finished(tr("age-keygen failed: %1").arg(p->errorString()), false);
        p->deleteLater();
    });
    auto *watchdog = new QTimer(p);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    connect(p, &QProcess::finished, this, [this, p, file](int code, QProcess::ExitStatus status) {
        const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
        p->deleteLater();
        if (status != QProcess::NormalExit || code != 0) { finished(tr("age-keygen failed: %1").arg(err), false); return; }
        QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QFile f(file);
        QString pub;
        if (f.open(QIODevice::ReadOnly))
            for (const QByteArray &l : f.readAll().split('\n'))
                if (l.startsWith("# public key: ")) pub = QString::fromLatin1(l.mid(14)).trimmed();
        if (pub.isEmpty()) { finished(tr("age-keygen wrote no public key."), false); return; }
        recipient_->setText(pub);
        saveSettings();
        log(tr("New key pair: the public key is filled in; the secret key is in %1 (only you can read it).").arg(file), theme::OK);
        QMessageBox::information(this, tr("New key pair"),
            tr("The secret key was saved to\n%1\n\nMove it (or a copy) somewhere other than this computer — a USB stick, a password manager. "
               "Restoring or verifying an encrypted image asks for it; without it the images cannot be read.").arg(file));
    });
    p->start(keygen, {QStringLiteral("-o"), file});
    watchdog->start(15000);
}

// Asks for what opens encrypted images: the sidecar says whether they were made with a passphrase or a key.
bool BackupPage::askSecret(const QStringList &archives, QJsonObject *req) {
    QString kind;  // "passphrase", "recipient" or empty (not recorded)
    for (const QString &a : archives) {
        const QJsonObject info = readJson(a + QStringLiteral(".info.json"));
        const QString k = str(info, "encryption").isEmpty() && !str(info, "recipient").isEmpty() ? QStringLiteral("recipient") : str(info, "encryption");
        if (!k.isEmpty()) { kind = k; break; }
    }
    const QString name = archives.size() == 1 ? QFileInfo(archives.first()).fileName() : tr("%n encrypted archive(s)", nullptr, int(archives.size()));
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("backupEncryptedImage"));
    dlg.setWindowTitle(tr("Encrypted Image"));
    auto *v = new QVBoxLayout(&dlg);
    auto *info = new QLabel(kind == QLatin1String("passphrase") ? tr("%1 is encrypted with a passphrase. Type it:").arg(name)
                          : kind == QLatin1String("recipient") ? tr("%1 is encrypted to an age key. Paste its AGE-SECRET-KEY-1… line or load the key file:").arg(name)
                                                               : tr("%1 is encrypted. Type its passphrase, or paste / load its age secret key:").arg(name));
    info->setWordWrap(true);
    v->addWidget(info);
    auto *edit = new QLineEdit;
    edit->setEchoMode(QLineEdit::Password);
    edit->setMinimumWidth(380);
    v->addWidget(edit);
    auto *row = new QHBoxLayout;
    auto *show = new QCheckBox(tr("Show"));
    row->addWidget(show);
    row->addStretch(1);
    auto *load = new QPushButton(tr("Load key file…"));
    glyphs::button(load, "folder");
    load->setVisible(kind != QLatin1String("passphrase"));
    row->addWidget(load);
    v->addLayout(row);
    auto *note = new QLabel(tr("Used for this run only; Centurion does not store it."));
    note->setProperty("role", "muted");
    v->addWidget(note);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    v->addWidget(bb);
    QString keyFile;  // contents of a loaded key file
    connect(show, &QCheckBox::toggled, &dlg, [edit](bool on) { edit->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
    connect(load, &QPushButton::clicked, &dlg, [&] {
        const QString f = QFileDialog::getOpenFileName(&dlg, tr("age secret key"), QDir::homePath(), tr("age key (*.agekey *.txt *.key);;All files (*)"));
        if (f.isEmpty()) return;
        QFile kf(f);
        const QByteArray body = kf.open(QIODevice::ReadOnly) && kf.size() < 65536 ? kf.readAll() : QByteArray();
        if (!body.contains("AGE-SECRET-KEY-1")) { note->setText(tr("%1 holds no AGE-SECRET-KEY line.").arg(QFileInfo(f).fileName())); return; }
        keyFile = QString::fromLatin1(body);
        edit->setText(tr("(key file %1)").arg(QFileInfo(f).fileName()));
        edit->setEnabled(false);
        show->setEnabled(false);
        note->setText(tr("Key loaded from %1.").arg(QFileInfo(f).fileName()));
    });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return false;
    const QString typed = keyFile.isEmpty() ? edit->text() : keyFile;
    edit->clear();
    if (typed.trimmed().isEmpty()) return false;
    if (typed.contains(QLatin1String("AGE-SECRET-KEY-1"))) (*req)["identity"] = typed;
    else (*req)["passphrase"] = typed;
    return true;
}

// Two configuration archives → what changed from the older to the newer (backup::config_diff).
void BackupPage::compareConfigs() {
    QStringList two;
    for (const QString &p : selectedPaths()) if (isConfigName(QFileInfo(p).fileName())) two << p;
    if (two.size() != 2) {
        finished(tr("Select exactly two \"Centurion configuration\" archives (Ctrl+click) to compare."), false);
        return;
    }
    runDiff({{"op", "config_diff"}, {"a", two[0]}, {"b", two[1]}, {"profile", true}});
}

void BackupPage::compareWithCurrent() {
    QStringList one;
    for (const QString &p : selectedPaths()) if (isConfigName(QFileInfo(p).fileName())) one << p;
    if (one.size() != 1) {
        finished(tr("Select one \"Centurion configuration\" archive to compare with the configuration as it is now."), false);
        return;
    }
    runDiff({{"op", "config_diff"}, {"a", one[0]}, {"b", QStringLiteral("current")}, {"profile", true}});
}

void BackupPage::runDiff(const QJsonObject &req) {
    run(req, false, tr("Comparing the configurations…"), [this](const QJsonObject &r) {
        if (!r.value("ok").toBool()) { finished(tr("Comparison failed: ") + str(r, "error"), false); return; }
        const QJsonObject c = r.value("counts").toObject(), pk = r.value("packages").toObject().value("counts").toObject();
        QString summary = tr("%1 added, %2 removed, %3 changed, %4 unchanged.")
            .arg(num(c, "added")).arg(num(c, "removed")).arg(num(c, "changed")).arg(num(r, "same"));
        if (!pk.isEmpty())
            summary += tr(" Packages: %1 new, %2 removed, %3 other version.").arg(num(pk, "added")).arg(num(pk, "removed")).arg(num(pk, "changed"));
        finished(summary, true);
        showDiff(r);
    });
}

// The comparison as a tree: one branch per kind of change, files under it, keys / lines / packages under a file.
void BackupPage::showDiff(const QJsonObject &r) {
    const QJsonObject a = r.value("a").toObject(), b = r.value("b").toObject();
    const bool now = b.value(QLatin1String("current")).toBool();
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("backupConfigurationDiff"));
    dlg.setWindowTitle(now ? tr("Configuration: Backup → Now") : tr("Configuration: Older → Newer Backup"));
    dlg.resize(980, 640);
    auto *v = new QVBoxLayout(&dlg);
    auto *head = new QLabel(tr("<b>Before</b>: %1 (made %2)<br><b>After</b>: %3")
                                .arg(str(a, "name").toHtmlEscaped(), shortDate(str(a, "created")),
                                     now ? tr("the configuration as it is now") : tr("%1 (made %2)").arg(str(b, "name").toHtmlEscaped(), shortDate(str(b, "created")))));
    head->setTextFormat(Qt::RichText);
    v->addWidget(head);
    QStringList facts;
    if (r.value("swapped").toBool()) facts << tr("The archives were put in time order.");
    if (!r.value("profile_compared").toBool()) facts << tr("System profile not compared (not in both).");
    if (num(r, "ignored") > 0) facts << tr("%n log or per-boot file(s) not compared.", nullptr, int(num(r, "ignored")));
    if (r.value("truncated").toBool()) facts << tr("Long lists were cut short.");
    if (!facts.isEmpty()) {
        auto *f = new QLabel(facts.join(QLatin1Char(' ')));
        f->setProperty("role", "muted");
        f->setWordWrap(true);
        v->addWidget(f);
    }
    auto *filter = new QLineEdit;
    filter->setPlaceholderText(tr("Filter (file, key or package)…"));
    filter->setClearButtonEnabled(true);
    v->addWidget(filter);
    auto *tree = new QTreeWidget;
    tree->setColumnCount(3);
    tree->setHeaderLabels({tr("What"), tr("Before"), tr("After")});
    tree->setAlternatingRowColors(true);
    tree->setUniformRowHeights(true);
    tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    tree->header()->resizeSection(0, 460);
    tree->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    v->addWidget(tree, 1);
    const QColor ok{QLatin1String(theme::OK)}, bad{QLatin1String(theme::DANGER)}, warn{QLatin1String(theme::WARN)}, muted{QLatin1String(theme::MUTED)};
    auto branch = [&](const QString &title, int n) {
        auto *it = new QTreeWidgetItem(tree, {QStringLiteral("%1 (%2)").arg(title).arg(n)});
        QFont f = it->font(0);
        f.setBold(true);
        it->setFont(0, f);
        it->setExpanded(true);
        return it;
    };
    auto leaf = [](QTreeWidgetItem *parent, const QStringList &cols, const QColor &c) {
        auto *it = new QTreeWidgetItem(parent, cols);
        if (c.isValid()) for (int i = 0; i < cols.size(); ++i) it->setForeground(i, c);
        it->setToolTip(0, cols.value(0));
        it->setToolTip(1, cols.value(1));
        it->setToolTip(2, cols.value(2));
        return it;
    };
    const QJsonArray changed = r.value("changed").toArray(), added = r.value("added").toArray(), removed = r.value("removed").toArray(),
                     unread = r.value("unreadable").toArray();
    const QJsonObject c = r.value("counts").toObject();
    if (!changed.isEmpty()) {
        QTreeWidgetItem *br = branch(tr("Changed"), int(num(c, "changed")));
        for (const QJsonValue &cv : changed) {
            const QJsonObject o = cv.toObject();
            const QString kind = str(o, "kind");
            auto *file = leaf(br, {str(o, "path")}, warn);
            const QJsonArray keys = o.value(QLatin1String("keys")).toArray();
            for (const QJsonValue &k : keys) {
                const QJsonObject x = k.toObject();
                auto val = [](const QJsonValue &v) { return v.isNull() ? tr("(none)") : v.toString(); };
                // Secrets and scene programs: the helper reports only that they changed (config_diff.rs).
                if (x.value(QLatin1String("redacted")).toBool()) {
                    const QString hidden = tr("(hidden)");
                    leaf(file, {str(x, "key"), x.value(QLatin1String("added")).toBool() ? tr("(none)") : hidden,
                                x.value(QLatin1String("removed")).toBool() ? tr("(none)") : hidden}, QColor());
                    continue;
                }
                leaf(file, {str(x, "key"), val(x.value(QLatin1String("old"))), val(x.value(QLatin1String("new")))}, QColor());
            }
            const QJsonObject lines = o.value(QLatin1String("lines")).toObject();
            auto line = [](const QJsonValue &l) {
                return l.toString() == QStringLiteral("\u2039redacted\u203a") ? tr("(hidden: may contain a secret)") : l.toString();
            };
            for (const QJsonValue &l : lines.value(QLatin1String("removed")).toArray()) leaf(file, {QStringLiteral("− ") + line(l)}, bad);
            for (const QJsonValue &l : lines.value(QLatin1String("added")).toArray()) leaf(file, {QStringLiteral("+ ") + line(l)}, ok);
            if (num(lines, "more") > 0) leaf(file, {tr("… %n more line(s)", nullptr, int(num(lines, "more")))}, muted);
            if (o.value(QLatin1String("reordered")).toBool()) leaf(file, {tr("same lines, another order")}, muted);
            if (kind == QLatin1String("binary")) leaf(file, {tr("binary file: contents differ")}, muted);
            if (kind == QLatin1String("redacted")) leaf(file, {tr("contents differ (hidden: may contain a secret)")}, muted);
            if (kind == QLatin1String("packages")) leaf(file, {tr("see \"Packages\" below")}, muted);
            if (!keys.isEmpty()) file->setText(0, file->text(0) + QStringLiteral("  ·  ") + tr("%n key(s)", nullptr, int(keys.size())));
            file->setExpanded(changed.size() <= 40);
        }
    }
    if (!added.isEmpty()) {
        QTreeWidgetItem *br = branch(tr("Added"), int(num(c, "added")));
        for (const QJsonValue &x : added) leaf(br, {x.toString()}, ok);
    }
    if (!removed.isEmpty()) {
        QTreeWidgetItem *br = branch(tr("Removed"), int(num(c, "removed")));
        for (const QJsonValue &x : removed) leaf(br, {x.toString()}, bad);
    }
    if (!unread.isEmpty()) {
        QTreeWidgetItem *br = branch(tr("Not readable now (not compared)"), c.value("unreadable").toInt(int(unread.size())));
        for (const QJsonValue &x : unread) leaf(br, {x.toString()}, muted);
    }
    const QJsonObject pk = r.value("packages").toObject();
    if (!pk.isEmpty()) {
        const QJsonObject pc = pk.value("counts").toObject();
        QTreeWidgetItem *br = branch(tr("Packages"), int(num(pc, "added") + num(pc, "removed") + num(pc, "changed")));
        for (const QJsonValue &x : pk.value("changed").toArray()) {
            const QJsonObject o = x.toObject();
            leaf(br, {str(o, "name"), str(o, "old"), str(o, "new")}, warn);
        }
        for (const QJsonValue &x : pk.value("added").toArray()) leaf(br, {QStringLiteral("+ ") + x.toString()}, ok);
        for (const QJsonValue &x : pk.value("removed").toArray()) leaf(br, {QStringLiteral("− ") + x.toString()}, bad);
    }
    if (tree->topLevelItemCount() == 0) new QTreeWidgetItem(tree, {tr("No differences.")});
    // Filter: a row stays when it or anything below it matches; its branch stays open.
    connect(filter, &QLineEdit::textChanged, &dlg, [tree](const QString &t) {
        std::function<bool(QTreeWidgetItem *)> apply = [&](QTreeWidgetItem *it) {
            bool any = t.isEmpty() || it->text(0).contains(t, Qt::CaseInsensitive) || it->text(1).contains(t, Qt::CaseInsensitive)
                       || it->text(2).contains(t, Qt::CaseInsensitive);
            const bool self = any;
            for (int i = 0; i < it->childCount(); ++i) any |= apply(it->child(i));
            if (self && !t.isEmpty()) for (int i = 0; i < it->childCount(); ++i) it->child(i)->setHidden(false);
            it->setHidden(!any);
            return any;
        };
        for (int i = 0; i < tree->topLevelItemCount(); ++i) { apply(tree->topLevelItem(i)); tree->topLevelItem(i)->setHidden(false); }
    });
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *copy = bb->addButton(tr("Copy as text"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, &dlg, [tree, head] {
        QString out = head->text().replace(QStringLiteral("<br>"), QStringLiteral("\n")).remove(QRegularExpression(QStringLiteral("<[^>]*>"))) + QLatin1Char('\n');
        std::function<void(QTreeWidgetItem *, int)> walk = [&](QTreeWidgetItem *it, int depth) {
            if (it->isHidden()) return;
            QString line = QString(depth * 2, QLatin1Char(' ')) + it->text(0);
            if (!it->text(1).isEmpty() || !it->text(2).isEmpty()) line += QStringLiteral(": %1 → %2").arg(it->text(1), it->text(2));
            out += line + QLatin1Char('\n');
            for (int i = 0; i < it->childCount(); ++i) walk(it->child(i), depth + 1);
        };
        for (int i = 0; i < tree->topLevelItemCount(); ++i) walk(tree->topLevelItem(i), 0);
        QApplication::clipboard()->setText(out);
    });
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(bb);
    dlg.exec();
}

// {"op":"verify"} — one archive, or several (each read back on its own; one line per archive). Every result is
// remembered for the list (this user's state), failures in red.
void BackupPage::verifySelected() {
    const QStringList paths = selectedPaths();
    if (paths.isEmpty()) { finished(tr("Select an archive in the list first."), false); return; }
    // A system image is 0600 root: reading it back needs the password too. Encrypted ones need their secret, asked once.
    bool root = false;
    QStringList encrypted;
    for (const QString &p : paths) {
        if (!QFileInfo(p).isReadable()) root = true;
        if (p.endsWith(QLatin1String(".age"))) encrypted << p;
    }
    QJsonObject req{{"op", "verify"}};
    if (!encrypted.isEmpty() && !askSecret(encrypted, &req)) { status_->setText(tr("Verify cancelled.")); return; }
    if (paths.size() == 1) {
        req["archive"] = paths.first();
    } else {
        QJsonArray list;
        for (const QString &p : paths) list.append(p);
        req["archives"] = list;
    }
    QHash<QString, QString> identities, resultPaths;
    for (const auto &p : paths) {
        const auto identity = archiveIdentity(p);
        const auto canonical = QFileInfo(p).canonicalFilePath();
        if (identity.isEmpty() || canonical.isEmpty() || resultPaths.contains(canonical)) { finished(tr("Archive identity unavailable: %1").arg(p), false); return; }
        identities.insert(p, identity); resultPaths.insert(canonical, p);
    }
    log_->clear();
    run(req, root, tr("Verifying…"), [this, paths, identities, resultPaths](const QJsonObject &r) {
        const auto unchanged = [&identities](const QString &p) {
            const auto before = identities.value(p);
            return !before.isEmpty() && archiveIdentity(p) == before;
        };
        auto chainNote = [this](const QJsonObject &o) {
            if (!str(o, "chain_error").isEmpty())
                log(tr("%1: readable, but its image set is incomplete — %2").arg(QFileInfo(str(o, "archive")).fileName(), str(o, "chain_error")), theme::WARN);
        };
        // A run that never reached the archives (password dismissed, helper missing) says nothing about them.
        const bool reached = r.contains(QLatin1String("results")) || r.contains(QLatin1String("archive"));
        if (paths.size() > 1) {
            if (!r.contains(QLatin1String("results"))) { finished(tr("Verification failed: ") + str(r, "error"), false); return; }
            int good = 0;
            QHash<QString, int> occurrences;
            const auto results = r.value("results").toArray();
            for (const auto &v : results) ++occurrences[str(v.toObject(), "archive")];
            bool valid = results.size() == paths.size();
            for (const QJsonValue &v : results) {
                const QJsonObject o = v.toObject();
                const auto returned = str(o, "archive");
                const auto path = resultPaths.value(returned);
                const QString name = QFileInfo(returned).fileName();
                if (occurrences.value(returned) != 1 || !unchanged(path) || QFileInfo(path).canonicalFilePath() != returned) {
                    valid = false;
                    log(tr("Archive changed or result identity unmatched: %1").arg(returned), theme::WARN); continue;
                }
                if (o.value("ok").toBool()) {
                    ++good;
                    log(tr("%1: readable end to end, %L2 entries").arg(name).arg(num(o, "files")), theme::OK);
                    chainNote(o);
                } else {
                    log(QStringLiteral("%1: %2").arg(name, str(o, "error")), theme::DANGER);
                }
                if (!str(o, "archive").isEmpty() && !o.value("needs_key").toBool()) rememberVerify(path, o.value("ok").toBool(), str(o, "error"), identities.value(path));
            }
            finished(tr("%1 of %2 archive(s) verified.").arg(good).arg(paths.size()), valid && good == paths.size());
            return;
        }
        const QString archive = paths.first();
        if (!unchanged(archive) || ((reached || r.value("ok").toBool()) && (resultPaths.value(str(r, "archive")) != archive || QFileInfo(archive).canonicalFilePath() != str(r, "archive")))) {
            finished(tr("Archive changed or result identity unmatched: %1").arg(archive), false); return;
        }
        if (!r.value("ok").toBool()) {
            if (reached && !r.value("needs_key").toBool() && !r.value("cancelled").toBool()) rememberVerify(archive, false, str(r, "error"), identities.value(archive));
            finished(tr("%1 did NOT verify: %2").arg(QFileInfo(archive).fileName(), str(r, "error")), false);
            return;
        }
        rememberVerify(archive, true, QString(), identities.value(archive));
        chainNote(r);
        finished(tr("%1 is readable end to end: %L2 entries%3.").arg(QFileInfo(archive).fileName()).arg(num(r, "files"))
                     .arg(r.value("compared").toBool() ? tr(", same count as when it was written") : QString()), true);
    });
}

void BackupPage::previewRestore() {
    QString kind;
    const QString archive = selected(&kind);
    if (archive.isEmpty()) {
        QMessageBox::information(this, tr("Restore Preview"), tr("Select an archive first.")); return;
    }
    if (kind == QLatin1String("config")) {
        const auto identity = archiveIdentity(archive);
        if (identity.isEmpty()) { finished(tr("Archive identity unavailable: %1").arg(archive), false); return; }
        const auto show=[this, archive, identity](const QJsonObject &r) {
            if (archiveIdentity(archive) != identity) { finished(tr("Archive changed or result identity unmatched: %1").arg(archive), false); return; }
            if (!r.value("ok").toBool()) { finished(tr("Manifest unavailable: %1").arg(str(r,"error")),false); return; }
            const auto manifest = r.value("manifest").toObject();
            const auto contents = manifest.value("contents").toObject();
            finished(tr("Manifest read; archive contents not verified."),true);
            QDialog dlg(this); dlg.setObjectName(QStringLiteral("backupConfigurationRestore")); dlg.setWindowTitle(tr("Configuration Restore Preview")); dlg.resize(960,620);
            auto *layout = new QVBoxLayout(&dlg);
            const bool listed=r.value("advisory").toBool() && r.value("members").isArray();
            auto *hint = new QLabel(listed?tr("Archive members only; candidates are not verified restore actions. Archive modes are not target permissions. No target access or extraction was performed. Existing files absent from the archive are not deleted by configuration restore."):tr("Read-only manifest. File-level replacement and permissions are not established by this manifest. Existing files not present in the archive are not deleted by configuration restore."));
            hint->setWordWrap(true); layout->addWidget(hint);
            auto *tree = new QTreeWidget; tree->setHeaderLabels({tr("Scope"),tr("Declared entries"),tr("Restore target")});
            auto *root = new QTreeWidgetItem(tree,{QFileInfo(archive).fileName()});
            const auto add = [&](const char *key, const QString &scope, const QString &target) {
                const auto count = contents.value(QLatin1String(key));
                new QTreeWidgetItem(root,{scope,count.isDouble() ? QString::number(count.toInteger()) : tr("Unknown"),target});
            };
            add("user_config",tr("User configuration"),QStringLiteral("~/.config"));
            add("user_state",tr("User state"),tr("Not restored"));
            add("system",tr("System configuration"),tr("System configuration directories"));
            add("system_profile",tr("System profile"),tr("Not restored"));
            root->setExpanded(true); tree->header()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(tree);
            if(listed){
                auto *search=new QLineEdit;search->setPlaceholderText(tr("Filter archive members…"));layout->addWidget(search);
                auto *members=new QTreeWidget;members->setHeaderLabels({tr("Archive path"),tr("Type"),tr("Bytes"),tr("Archive mode"),tr("Restore scope")});
                members->setAlternatingRowColors(true);members->setUniformRowHeights(true);members->header()->setSectionResizeMode(0,QHeaderView::Stretch);
                const auto rows=r.value("members").toArray();
                for(const auto &v:rows){const auto m=v.toObject();const auto scope=str(m,"scope"),kind=str(m,"kind");
                    const auto label=scope==QLatin1String("user_candidate")?tr("User candidate"):scope==QLatin1String("system_candidate")?tr("System candidate"):tr("Not restored");
                    const auto type=kind==QLatin1String("file")?tr("File"):kind==QLatin1String("directory")?tr("Directory"):tr("Link (not followed)");
                    auto *row=new QTreeWidgetItem(members,{str(m,"path"),type,QString::number(m.value("bytes").toInteger()),str(m,"archive_mode"),label});row->setToolTip(0,str(m,"path"));
                }
                connect(search,&QLineEdit::textChanged,members,[members](const QString &q){for(int i=0;i<members->topLevelItemCount();++i){auto *row=members->topLevelItem(i);row->setHidden(!row->text(0).contains(q,Qt::CaseInsensitive)&&!row->text(4).contains(q,Qt::CaseInsensitive));}});
                layout->addWidget(members,3);
            }
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
            connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
        };
        run({{"op","config_preview"},{"archive",archive}},false,tr("Reading archive members…"),[this,archive,identity,show](const QJsonObject &r){
            if(r.value("ok").toBool()){show(r);return;}
            if(archiveIdentity(archive)!=identity){show(r);return;}
            // Preserve compatibility with the old helper, not a fallback for
            // unsafe archives, cancelled jobs or a failed integrity check.
            const QString error=str(r,"error");
            const bool legacy=error==QLatin1String("unknown op: config_preview")||error==QLatin1String("configuration preview supports gzip or uncompressed tar");
            if(legacy && QMessageBox::question(this,tr("File-level preview unavailable"),tr("%1\nRead the declared manifest only instead?").arg(error))==QMessageBox::Yes)
                run({{"op","config_inspect"},{"archive",archive}},false,tr("Reading configuration manifest…"),show);
            else finished(tr("Manifest unavailable: %1").arg(str(r,"error")),false);
        });
        return;
    }
    if (kind != QLatin1String("system")) return;
    // Metadata is advisory only; the privileged restore helper validates the actual chain again.
    QHash<QString,QString> capturedIdentities;
    const auto safeInfo = [&capturedIdentities](const QString &path) -> QJsonObject {
        const QFileInfo fi(path + QStringLiteral(".info.json"));
        if (!fi.isFile() || fi.isSymLink() || fi.size() > (1 << 20)) return {};
        const auto before=archiveIdentity(fi.absoluteFilePath());if(before.isEmpty())return {};
        QFile f(fi.absoluteFilePath()); if (!f.open(QIODevice::ReadOnly)) return {};
        const auto bytes = f.read((1 << 20) + 1); if (bytes.size() > (1 << 20)||archiveIdentity(fi.absoluteFilePath())!=before) return {};
        capturedIdentities.insert(fi.absoluteFilePath(),before);
        const auto info = QJsonDocument::fromJson(bytes).object();
        if (info.value("format").toString() != QLatin1String("centurion-system-backup") || info.value("version").toInt(-1) != 1) return {};
        return info;
    };
    QStringList warnings;
    QList<QStringList> chain;
    const QDir dir(QFileInfo(archive).absolutePath());
    const auto first = safeInfo(archive);
    const auto levelOf = [](const QJsonObject &info) { return info.value("level").toInt(-1); };
    const int level = levelOf(first);
    const QString chainName = str(first, "chain");
    auto current = archive; auto info = first;
    QSet<QString> visitedArchives;
    if (level < 0 || level > 6) warnings << tr("Archive metadata is missing or its increment level is unsupported. The sequence cannot be established.");
    else for (int expected=level; expected>=0; --expected) {
        const QFileInfo fi(current);
        const auto identity = archiveIdentity(current);
        if (identity.isEmpty() || visitedArchives.contains(identity)) {
            warnings << tr("Archive identity missing or repeated in the chain at level %1.").arg(expected); break;
        }
        visitedArchives.insert(identity);
        capturedIdentities.insert(current,identity);
        const auto sidecarIdentity=archiveIdentity(current+QStringLiteral(".info.json"));
        if(sidecarIdentity.isEmpty()||capturedIdentities.value(QFileInfo(current+QStringLiteral(".info.json")).absoluteFilePath())!=sidecarIdentity){warnings<<tr("Archive metadata identity is unavailable or changed.");break;}
        if (!fi.isFile() || fi.isSymLink() || levelOf(info)!=expected || (level>0 && str(info,"chain")!=chainName)) {
            warnings << tr("Missing or inconsistent archive at level %1.").arg(expected); break;
        }
        const auto record = verifyRecord(fi);
        QString checked = record.isEmpty() ? tr("No matching local verification record") : record.value("ok").toBool() ? tr("Last local verification passed") : tr("Last local verification failed");
        if (!record.isEmpty()) checked += QStringLiteral(" · ") + str(record, "when");
        chain.prepend(QStringList{QString::number(expected),fi.fileName(),human(fi.size()),checked});
        if (!expected) {
            if (level>0 && fi.fileName()!=chainName) warnings << tr("The full archive name does not match the declared chain.");
            break;
        }
        const QString parent = str(info,"parent");
        if (parent.isEmpty() || QFileInfo(parent).fileName()!=parent || !isImageName(parent) || parent.contains(QLatin1Char('\\'))) {
            warnings << tr("No unambiguous parent name in the metadata. Legacy chains require helper verification."); break;
        }
        current=dir.filePath(parent); info=safeInfo(current);
    }
    const QString target = QFileInfo(target_->text().trimmed()).canonicalFilePath();
    if (target.isEmpty() || !QFileInfo(target).isDir()) warnings << tr("The target directory is not available.");
    else if (target==QLatin1String("/")) warnings << tr("Target is the running root filesystem. Restore will overwrite existing files.");
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("backupRestore")); dlg.setWindowTitle(tr("Restore Preview")); dlg.resize(760,420);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Read-only sidecar preview. File-level preview is unsupported for system images here. It does not inspect archive contents, validate ownership or authorize a restore. The restore helper and existing confirmations remain authoritative."));
    hint->setWordWrap(true); layout->addWidget(hint);
    auto *selectedLabel=new QLabel(tr("Selected archive: %1\nTarget: %2").arg(archive,target.isEmpty()?tr("Unavailable"):target));selectedLabel->setTextFormat(Qt::PlainText);selectedLabel->setWordWrap(true);layout->addWidget(selectedLabel);
    auto *tree=new QTreeWidget;tree->setHeaderLabels({tr("Level"),tr("Archive"),tr("Size"),tr("Verification record")});tree->header()->setSectionResizeMode(1,QHeaderView::Stretch);
    QTreeWidgetItem *parent=nullptr;
    for(const auto &row:chain){auto *item=parent?new QTreeWidgetItem(parent,row):new QTreeWidgetItem(tree,row);parent=item;}
    tree->expandAll();layout->addWidget(tree,1);
    for(auto it=capturedIdentities.cbegin();it!=capturedIdentities.cend();++it)if(archiveIdentity(it.key())!=it.value()){warnings<<tr("An archive or metadata file changed during preview.");break;}
    auto *review=new QLabel(warnings.isEmpty()?tr("No obvious metadata mismatch; archive contents are not verified."):warnings.join(QLatin1Char('\n')));review->setTextFormat(Qt::PlainText);review->setWordWrap(true);layout->addWidget(review);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}

void BackupPage::systemRestore() {
    saveSettings();
    QString kind;
    const QString archive = selected(&kind);
    if (archive.isEmpty() || kind != QLatin1String("system")) {
        finished(tr("Select a \"System image\" in the list first (\"Add file…\" lists one from elsewhere)."), false);
        return;
    }
    const QString target = QFileInfo(target_->text().trimmed()).canonicalFilePath();
    if (target.isEmpty() || !QFileInfo(target).isDir()) {
        finished(tr("\"Restore to\" must be an existing directory (the mounted new root, or /)."), false);
        return;
    }
    const QString name = QFileInfo(archive).fileName();
    const qint64 level = num(readJson(archive + QStringLiteral(".info.json")), "level");
    const QString chainText = level > 0
        ? tr("\n\nThis is increment %1: its full image and increments 1–%1 are unpacked in that order. What was deleted or renamed "
             "between them is deleted or renamed again — only among the files these images restored. Nothing else on the target "
             "is removed, and nothing across a mount point.").arg(level)
        : QString();
    if (target == QLatin1String("/")) {
        bool ok = false;
        const QString typed = QInputDialog::getText(this, tr("Restore over the running system"),
            tr("%1 will be unpacked over / — every file in the image replaces the one on this system, while it is running.\n"
                           "Files created after the image was made stay. Close other programs first and reboot afterwards.").arg(name)
                + chainText + tr("\n\nType RESTORE to continue:"), QLineEdit::Normal, QString(), &ok);
        if (!ok || typed != QLatin1String("RESTORE")) { status_->setText(tr("Restore cancelled.")); return; }
    } else {
        const int n = QDir(target).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).size();
        if (QMessageBox::warning(this, tr("Restore system image"),
                tr("Unpack %1 into %2?\n\n%3").arg(name, target, n ? tr("The directory is not empty (%1 entries): files in the image replace existing ones.").arg(n)
                                                                                 : tr("The directory is empty.")) + chainText,
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) { status_->setText(tr("Restore cancelled.")); return; }
    }
    QJsonObject req{{"op", "system_restore"}, {"archive", archive}, {"target", target}, {"confirm", target}, {"low_priority", false}};
    if (archive.endsWith(QLatin1String(".age")) && !askSecret({archive}, &req)) { status_->setText(tr("Restore cancelled.")); return; }
    log_->clear();
    runSystemRestore(req, target, name);
}

void BackupPage::runSystemRestore(QJsonObject req, const QString &target, const QString &name) {
    run(req, true, tr("Waiting for the administrator password…"), [this, req, target, name](const QJsonObject &r) mutable {
            if (r.value("needs_confirm").toBool()) {
                QStringList files;
                for (const QJsonValue &f : r.value("foreign").toArray()) files << f.toString();
                if (QMessageBox::warning(this, tr("Image not owned by root"),
                        tr("Another program or user could have changed this image since it was made: it does not belong to root. That is also the case "
                           "for a copy you made yourself, and on disks that do not keep file owners.\n\n%1\n\nRestore it only if you know where it comes from. Restore it?")
                            .arg(files.join(QLatin1Char('\n'))), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
                    status_->setText(tr("Restore cancelled."));
                    return;
                }
                req["confirm_owner"] = true;
                runSystemRestore(req, target, name);
                return;
            }
            for (const QJsonValue &m : r.value("messages").toArray()) log(m.toString(), theme::WARN);
            if (!r.value("ok").toBool()) {
                if (r.value("needs_key").toBool()) {
                    finished(tr("Restore stopped before anything was written: an image of this set is encrypted. Select the newest "
                                "image again and restore; Centurion asks for its passphrase or key."), false);
                    return;
                }
                finished(tr("Restore failed: ") + str(r, "error"), false);
                return;
            }
            if (num(r, "steps") > 1) {
                log(tr("restored the full image and %1 increment(s), in order").arg(num(r, "steps") - 1));
                log(tr("as recorded between the images: %1 deleted, %2 directory(ies) renamed").arg(num(r, "deleted")).arg(num(r, "renamed")));
            }
            for (const QJsonValue &n : r.value("notes").toArray()) log(n.toString(), theme::WARN);
            QStringList made;
            for (const QJsonValue &d : r.value("created_dirs").toArray()) made << d.toString();
            if (!made.isEmpty()) log(tr("created missing mount points: ") + made.join(QLatin1Char(' ')));
            if (target != QLatin1String("/"))
                log(tr("new disk? check the UUIDs in %1/etc/fstab and reinstall the boot loader before rebooting.").arg(target));
            QString s = tr("%1 restored into %2: %L3 entries, %4").arg(name, target).arg(num(r, "files")).arg(clock(num(r, "elapsed")));
            if (r.value("degraded").toBool()) s += QStringLiteral(" — tar reported errors on some files (%1 message(s) below)").arg(num(r, "message_count"));
            finished(s, !r.value("degraded").toBool());
        });
}
