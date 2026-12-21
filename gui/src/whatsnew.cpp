#include "whatsnew.h"
#include "i18n.h"
#include "scenes.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace whatsnew {
namespace {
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
    return !last.isEmpty() || settings.value(QStringLiteral("first_run/done")).toBool() || !scenes::names().isEmpty();
}

void show(QWidget *parent) {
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
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->show();
}
}  // namespace whatsnew
