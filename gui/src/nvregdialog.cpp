#include "nvregdialog.h"
#include "consolelog.h"

#include "privileged.h"
#include "theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileSystemWatcher>
#include <QGridLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QTimer>
#include <utility>

static QString helperPath() { return privileged::helperPath(QStringLiteral("tune-helper")); }

static QLabel *dim(const QString &t, const char *color = theme::MUTED) {
    auto *l = new QLabel(t);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    theme::setLiveSheet(l, [color] { return QStringLiteral("color:%1").arg(QString::fromLatin1(color)); });
    return l;
}

NvRegDialog::NvRegDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("NVIDIA Driver Options"));
    resize(900, 640);
    auto *root = new QVBoxLayout(this);

    info_ = dim(QString());
    info_->setTextFormat(Qt::RichText);
    root->addWidget(info_);

    unreviewed_ = new QCheckBox(tr("Allow editing unreviewed options"));
    unreviewed_->setToolTip(tr("Options found in the installed driver that Centurion has no reviewed limits for stay read-only "
                               "unless this is ticked. Unticking it discards their unsaved changes."));
    root->addWidget(unreviewed_);
    connect(unreviewed_, &QCheckBox::toggled, this, [this](bool on) {
        for (const Row &row : std::as_const(rows_)) {
            if (row.reviewed || row.kind == QLatin1String("readonly")) continue;
            if (!on && row.combo) row.combo->setCurrentIndex(row.combo->findData(row.original));
            if (!on && row.edit) row.edit->setText(row.original);
            if (row.combo) row.combo->setEnabled(on);
            if (row.edit) row.edit->setEnabled(on);
        }
        syncApply();
    });

    auto *area = new QScrollArea;
    area->setWidgetResizable(true);
    auto *inner = new QWidget;
    grid_ = new QGridLayout(inner);
    grid_->setHorizontalSpacing(12);
    grid_->setVerticalSpacing(2);
    area->setWidget(inner);
    root->addWidget(area, 1);

    status_ = dim(QString());
    root->addWidget(status_);

    auto *bb = new QDialogButtonBox;
    // No default button: Enter in a field (pressed to confirm a value) must not write the file,
    // reload the rows or close the dialog. The button box makes its first AcceptRole button the
    // default (hence ApplyRole), and the dialog the first autoDefault one.
    apply_ = bb->addButton(QStringLiteral("Apply (next boot)"), QDialogButtonBox::ApplyRole);
    apply_->setObjectName(QStringLiteral("btnAccent"));
    refresh_ = bb->addButton(tr("Refresh"), QDialogButtonBox::ActionRole);
    auto *close = bb->addButton(QDialogButtonBox::Close);
    for (QPushButton *b : {apply_, refresh_, close}) b->setAutoDefault(false);
    connect(refresh_, &QPushButton::clicked, this, [this] { load(); });
    connect(apply_, &QPushButton::clicked, this, &NvRegDialog::apply);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    root->addWidget(bb);

    watch_ = new QFileSystemWatcher(this);
    reload_ = new QTimer(this);
    reload_->setSingleShot(true);
    reload_->setInterval(250);
    connect(watch_, &QFileSystemWatcher::directoryChanged, reload_, qOverload<>(&QTimer::start));
    connect(watch_, &QFileSystemWatcher::fileChanged, reload_, qOverload<>(&QTimer::start));
    connect(reload_, &QTimer::timeout, this, [this] { load(); });
    load();
}

void NvRegDialog::watchConfig() {
    const QDir dir(QStringLiteral("/etc/modprobe.d"));
    const QString directory = dir.exists() ? dir.path() : QStringLiteral("/etc");
    const QStringList oldDirectories = watch_->directories();
    for (const QString &path : oldDirectories)
        if (path != directory) watch_->removePath(path);
    if (!oldDirectories.contains(directory)) watch_->addPath(directory);

    QStringList files;
    for (const QString &name : dir.entryList({QStringLiteral("*.conf")}, QDir::Files))
        files << dir.filePath(name);
    const QStringList watched = watch_->files();
    for (const QString &path : watched)
        if (!files.contains(path)) watch_->removePath(path);
    for (const QString &path : files)
        if (!watched.contains(path)) watch_->addPath(path);
}

void NvRegDialog::finishLoad() {
    busy_ = false;
    refresh_->setEnabled(true);
    syncApply();
    if (reloadPending_) reload_->start();
}

// Apply is offered only while some option differs from what Centurion's file holds.
void NvRegDialog::syncApply() {
    bool changed = false;
    for (const Row &row : std::as_const(rows_)) changed |= row.changed();
    apply_->setEnabled(canApply_ && !busy_ && changed);
}

void NvRegDialog::load(bool keepEdits) {
    if (busy_) { reloadPending_ = true; return; }
    busy_ = true;
    reloadPending_ = false;
    watchConfig();
    refresh_->setEnabled(false);
    apply_->setEnabled(false);
    auto *p = new QProcess(this);
    consolelog::watch(p);
    QTimer::singleShot(12000,p,[p]{ if(p->state()!=QProcess::NotRunning)p->kill(); });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        status_->setText(tr("Driver option discovery failed."));
        p->deleteLater();
        finishLoad();
    });
    connect(p, &QProcess::finished, this, [this, p, keepEdits](int code, QProcess::ExitStatus exit) {
        const QByteArray out = p->readAllStandardOutput().trimmed();
        p->deleteLater();
        const QJsonObject d = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
        if (exit == QProcess::NormalExit && code == 0 && d.value(QStringLiteral("ok")).toBool()) {
            if (!keepEdits) rows_.clear();
            else status_->clear();
            build(d);
        } else {
            status_->setText(tr("Cannot read driver options: %1").arg(d.value(QStringLiteral("error")).toString()));
            // The last external entry may have been removed on a system without modinfo data.
            if (exit == QProcess::NormalExit && code == 0 && d.contains(QStringLiteral("params"))) {
                rows_.clear();
                build(d);
            }
        }
        finishLoad();
    });
    p->start(helperPath(), {});
    p->write(R"({"op":"nvreg_describe"})");
    p->closeWriteChannel();
}

QString NvRegDialog::Row::value() const {
    return combo ? combo->currentData().toString() : edit->text().trimmed();
}

void NvRegDialog::build(const QJsonObject &d) {
    QHash<QString, QString> edits;
    for (const Row &row : std::as_const(rows_)) {
        if (row.kind != QLatin1String("readonly") && row.value() != row.original)
            edits.insert(row.module + '/' + row.name, row.value());
    }
    while (QLayoutItem *it = grid_->takeAt(0)) { delete it->widget(); delete it; }
    rows_.clear();
    const QString file = d.value(QStringLiteral("file")).toString();
    info_->setText(tr(
        "Centurion writes only <b>%1</b>. Modprobe combines options in filename order. "
        "For repeated options, a later file or the kernel command line can override this file. "
        "Leave a field on <i>Use external setting</i> or <i>Not set</i> to omit it from Centurion’s file. "
        "Changes apply the next time the module loads. Rebuild the initramfs if it includes NVIDIA modules.%2")
        .arg(file.toHtmlEscaped(), d.value(QStringLiteral("loaded")).toBool() ? QString()
                                   : tr("<br><b>The nvidia module is not loaded.</b>")));

    const bool writable = d.value(QStringLiteral("can_write")).toBool(true);
    canApply_ = writable && d.value(QStringLiteral("unavailable_saved")).toArray().isEmpty();
    if (!writable) status_->setText(tr("Installed driver options could not be verified. Configured values are shown read-only."));
    else if (!canApply_) status_->setText(tr("Saved options are unavailable in the installed driver. Apply is disabled to avoid deleting them."));
    int r = 0;
    const char *heads[] = {"Option", "Running", "Also set in", "Centurion value"};
    for (int c = 0; c < 4; ++c) grid_->addWidget(new QLabel(QStringLiteral("<b>%1</b>").arg(QString::fromLatin1(heads[c]))), r, c);
    ++r;
    for (const QJsonValue &v : d.value(QStringLiteral("params")).toArray()) {
        const QJsonObject o = v.toObject();
        Row row;
        row.name = o.value(QStringLiteral("name")).toString();
        row.kind = o.value(QStringLiteral("kind")).toString();
        row.module = o.value(QStringLiteral("module")).toString();
        const QString centurion = o.value(QStringLiteral("centurion")).toString();
        row.original = centurion;
        row.reviewed = o.value(QStringLiteral("reviewed")).toBool();
        const QString editValue = edits.value(row.module + '/' + row.name, centurion);

        auto *name = new QLabel(QStringLiteral("%1 <span style='color:%2'>(%3)</span>")
                                    .arg(row.name.toHtmlEscaped(), QString::fromLatin1(theme::MUTED), row.module.toHtmlEscaped()));
        name->setToolTip(o.value(QStringLiteral("desc")).toString());
        grid_->addWidget(name, r, 0);
        row.running = new QLabel(o.value(QStringLiteral("running")).isString() ? o.value(QStringLiteral("running")).toString()
                                                                                 : QStringLiteral("—"));
        row.running->setTextFormat(Qt::PlainText);
        grid_->addWidget(row.running, r, 1);
        QStringList others, sourcePaths;
        QString inherited;
        QJsonObject last;
        for (const QJsonValue &s : o.value(QStringLiteral("sources")).toArray()) {
            const QJsonObject so = s.toObject();
            last = so;
            const QString src = so.value(QStringLiteral("source")).toString();
            if (src == file) continue;
            inherited = so.value(QStringLiteral("value")).toString();
            others << QStringLiteral("%1 = %2").arg(src.section(QLatin1Char('/'), -1), inherited);
            sourcePaths << QStringLiteral("%1 = %2").arg(src, inherited);
        }
        row.others = dim(others.join(QStringLiteral("\n")), others.isEmpty() ? theme::MUTED : theme::WARN);
        if (!last.isEmpty())
            sourcePaths << tr("Last configured value: %1 (%2)")
                .arg(last.value(QStringLiteral("value")).toString(), last.value(QStringLiteral("source")).toString());
        if (!sourcePaths.isEmpty())
            row.others->setToolTip(QStringLiteral("<qt>%1</qt>")
                .arg(sourcePaths.join(QLatin1Char('\n')).toHtmlEscaped()
                     .replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
        grid_->addWidget(row.others, r, 2);
        const QString unset = others.isEmpty() ? tr("Not set") : tr("Use external setting (%1)").arg(inherited);

        if (row.kind == QLatin1String("bool") || row.kind == QLatin1String("choice")) {
            row.combo = new QComboBox;
            row.combo->addItem(unset, QString());
            if (row.kind == QLatin1String("bool")) {
                row.combo->addItem(QStringLiteral("0 (off)"), QStringLiteral("0"));
                row.combo->addItem(QStringLiteral("1 (on)"), QStringLiteral("1"));
            } else {
                for (const QJsonValue &c : o.value(QStringLiteral("options")).toArray()) {
                    const QJsonArray a = c.toArray();
                    row.combo->addItem(a.at(0).toString() + QStringLiteral(" — ") + a.at(1).toString(), a.at(0).toString());
                }
            }
            if (row.combo->findData(editValue) < 0) row.combo->addItem(editValue, editValue);
            row.combo->setCurrentIndex(row.combo->findData(editValue));
            row.combo->setEnabled(row.reviewed || unreviewed_->isChecked());
            connect(row.combo, &QComboBox::currentIndexChanged, this, &NvRegDialog::syncApply);
            grid_->addWidget(row.combo, r, 3);
        } else {
            row.edit = new QLineEdit(row.kind == QLatin1String("readonly") ? centurion : editValue);
            row.edit->setPlaceholderText(unset);
            if (row.kind == QLatin1String("readonly")) {
                row.edit->setReadOnly(true);
                if (!centurion.isEmpty()) canApply_ = false;
                if (others.isEmpty()) row.edit->setPlaceholderText(tr("Read-only (unsupported type)"));
            }
            if (row.kind == QLatin1String("int") && others.isEmpty()) {
                const QJsonArray mm = o.value(QStringLiteral("options")).toArray();
                row.edit->setPlaceholderText(tr("not set (%1–%2)").arg(mm.at(0).toInteger()).arg(mm.at(1).toInteger()));
            }
            if (row.kind != QLatin1String("readonly")) {
                row.edit->setEnabled(row.reviewed || unreviewed_->isChecked());
                connect(row.edit, &QLineEdit::textChanged, this, &NvRegDialog::syncApply);
            }
            grid_->addWidget(row.edit, r, 3);
        }
        ++r;
        grid_->addWidget(dim(o.value(QStringLiteral("desc")).toString()), r, 0, 1, 4);
        ++r;
        rows_ << row;
    }
    grid_->setColumnStretch(0, 3);
    grid_->setColumnStretch(2, 2);
    grid_->setColumnStretch(3, 2);
    grid_->setRowStretch(r, 1);
}

void NvRegDialog::apply() {
    if (busy_ || !apply_->isEnabled()) return;
    // Only the options the user changed are sent, each with the value read from Centurion's file:
    // the helper keeps every other option as it is and refuses if the file changed meanwhile.
    QJsonObject changes;
    QStringList lines;
    bool advanced = false, gspOff = false;
    const auto shown = [this](const QString &v) { return v.isEmpty() ? tr("not set") : v; };
    for (const Row &row : std::as_const(rows_)) {
        if (!row.changed()) continue;
        const QString v = row.value();
        advanced |= !row.reviewed;
        gspOff |= row.name == QLatin1String("NVreg_EnableGpuFirmware") && v == QLatin1String("0");
        changes.insert(row.name, QJsonObject{{QStringLiteral("from"), row.original}, {QStringLiteral("to"), v}});
        lines << QStringLiteral("%1 (%2): %3 → %4").arg(row.name, row.module, shown(row.original), shown(v));
    }
    if (changes.isEmpty()) return;
    busy_ = true;
    apply_->setEnabled(false);
    refresh_->setEnabled(false);
    // No is the default button: Enter alone never confirms a write.
    const auto confirm = [this](const QString &text) {
        QMessageBox box(QMessageBox::Question, windowTitle(), text, QMessageBox::Yes | QMessageBox::No, this);
        box.setTextFormat(Qt::PlainText);
        box.setDefaultButton(QMessageBox::No);
        return box.exec() == QMessageBox::Yes;
    };
    const QString question = advanced
        ? tr("Discovered options have type checks only, not reviewed driver-specific safety limits. "
             "Incorrect values can prevent the GPU driver from starting. Write these changes for the next boot?")
        : tr("Write these changes for the next boot?");
    if (!confirm(tr("Only these options change in Centurion’s file; every other option stays as it is:")
                 + QStringLiteral("\n\n") + lines.join(QLatin1Char('\n')) + QStringLiteral("\n\n") + question)
        || (gspOff && !confirm(QStringLiteral("GSP firmware off has no effect on RTX 50 / the open kernel modules, and on other GPUs "
                                              "changes how the whole driver runs. Write it anyway?")))) {
        finishLoad();
        return;
    }
    status_->setText(QStringLiteral("Writing…"));
    privileged::run(privileged::helperPath(QStringLiteral("sysadmin-config-helper")), QJsonObject{{QStringLiteral("op"), QStringLiteral("nvreg_set")}, {QStringLiteral("changes"), changes}},
                    this, [this](const privileged::Result &r) {
        finishLoad();
        if (!r.ok()) {
            status_->setText(QStringLiteral("Not written: ") + r.message());
            return;
        }
        const int n = r.json.value(QStringLiteral("written")).toInt();
        status_->setText(n ? tr("Changed %1 option(s); Centurion’s file now sets %2. Reboot (and rebuild the initramfs if it carries nvidia) to apply.")
                                 .arg(r.json.value(QStringLiteral("changed")).toInt()).arg(n)
                           : tr("Centurion’s file was removed. External settings and driver defaults apply on the next load."));
        reload_->stop();
        load(false);
    });
}
