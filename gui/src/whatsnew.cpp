#include "whatsnew.h"
#include "i18n.h"
#include "scenes.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace whatsnew {
namespace {
bool freshStart = false;  // takeVersionChange() found a first start with nothing set up yet
QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}
QString page() {
    QFile f(QStringLiteral(":/whatsnew/whatsnew-%1.html").arg(i18n::effective()));
    if (!f.exists()) f.setFileName(QStringLiteral(":/whatsnew/whatsnew-en.html"));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
}  // namespace

bool takeVersionChange() {
    auto settings = guiSettings();
    const QString last = settings.value(QStringLiteral("app/last_version")).toString();
    if (last == QLatin1String(CENTURION_VERSION)) return false;
    settings.setValue(QStringLiteral("app/last_version"), QStringLiteral(CENTURION_VERSION));
    // Versions before this one did not record themselves: an install that is already in use counts as an update.
    const bool update = !last.isEmpty() || settings.value(QStringLiteral("first_run/done")).toBool() || !scenes::names().isEmpty();
    freshStart = !update;
    return update;
}

bool pending() {
    return !freshStart && guiSettings().value(QStringLiteral("whats_new/hidden_version")).toString() != QLatin1String(CENTURION_VERSION);
}

void show(QWidget *parent, bool offerHide) {
    if (auto *open = parent->findChild<QDialog *>(QStringLiteral("whatsNewDialog"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("whatsNewDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("WhatsNew", "What's new in Centurion %1").arg(QStringLiteral(CENTURION_VERSION)));
    dialog->resize(860, 680);
    auto *layout = new QVBoxLayout(dialog);
    auto *text = new QTextBrowser;
    text->setOpenExternalLinks(false);
    text->setHtml(page());
    layout->addWidget(text, 1);
    if (offerHide) {
        auto *hide = new QCheckBox(QCoreApplication::translate("WhatsNew", "Don't show again"));
        layout->addWidget(hide);
        QObject::connect(dialog, &QDialog::finished, dialog, [hide] {
            if (hide->isChecked()) guiSettings().setValue(QStringLiteral("whats_new/hidden_version"), QStringLiteral(CENTURION_VERSION));
        });
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->show();
}
}  // namespace whatsnew
