#include "notifydialog.h"

#include "notifyprefs.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMessageBox>
#include <QVBoxLayout>

NotifyDialog::NotifyDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Notifications"));
    auto *v = new QVBoxLayout(this);

    auto *about = new QLabel(tr("Choose which alerts reach the desktop. Hidden alerts are still listed where they came from "
                                "(Health, Network, Curve, Backup)."));
    about->setWordWrap(true);
    v->addWidget(about);

    const QStringList labels = categoryLabels();
    const notifyprefs::Prefs p = notifyprefs::load();
    for (int i = 0; i < 8; ++i) {
        categories_[i] = new QCheckBox(labels.at(i));
        categories_[i]->setChecked(!p.off.contains(notifyprefs::ALL_CATEGORIES.at(i)));
        v->addWidget(categories_[i]);
    }

    criticalOnly_ = new QCheckBox(tr("Hardware and driver alerts: critical only (hide plain errors)"));
    criticalOnly_->setChecked(p.criticalOnly);
    v->addWidget(criticalOnly_);
    deferGame_ = new QCheckBox(tr("While a game runs, hold these alerts and send one summary when it ends"));
    deferGame_->setChecked(p.deferGame);
    v->addWidget(deferGame_);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &NotifyDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(buttons);
}

void NotifyDialog::save() {
    auto p = notifyprefs::load();
    for (int i = 0; i < 8; ++i) {
        const auto &key = notifyprefs::ALL_CATEGORIES.at(i);
        p.off.removeAll(key);
        if (!categories_[i]->isChecked()) p.off << key;
    }
    p.criticalOnly = criticalOnly_->isChecked();
    p.deferGame = deferGame_->isChecked();
    if (notifyprefs::save(p)) accept();
    else QMessageBox::warning(this, tr("Notifications"),
        tr("Could not save notification settings. Check the configuration file permissions or free disk space, then try again."));
}

QStringList NotifyDialog::categoryLabels() {
    return {
        tr("Hardware and driver errors (Health)"),
        tr("Blocked connections (Network guard)"),
        tr("Backup reminders and finished backups"),
        tr("Curve guard (suspect or reset curves)"),
        tr("Disk health (SMART)"),
        tr("Lid closed while the machine stays awake"),
        tr("Cooling test reminders"),
        tr("Power mode changes"),
    };
}
