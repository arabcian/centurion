#include "whatsnew.h"
#include "glyphs.h"
#include "i18n.h"
#include "presetapprovals.h"
#include "scenes.h"
#include "theme.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace whatsnew {
namespace {
class WhatsNew { Q_DECLARE_TR_FUNCTIONS(WhatsNew) };
QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}
QString page() {
    QFile f(QStringLiteral(":/whatsnew/whatsnew-%1.html").arg(i18n::effective()));
    if (!f.exists()) f.setFileName(QStringLiteral(":/whatsnew/whatsnew-en.html"));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
/// The page marks what the user has to do with class="important".
QString sheet() {
    return QStringLiteral("h2 { color: %1; } h3 { color: %2; } h3.important, b.important { color: %3; } a { color: %2; }")
        .arg(QLatin1String(theme::FG), QLatin1String(theme::ACCENT), QLatin1String(theme::WARN));
}

/// One thing to do: a picture, what and why, and the key that leads there.
struct Row { QLabel *text; QPushButton *key; };
Row addRow(QGridLayout *grid, const QString &glyph, const QString &title, const QString &why, const QString &key) {
    const int row = grid->rowCount();
    auto *picture = new QLabel;
    picture->setPixmap(glyphs::icon(glyph).pixmap(20, 20));
    grid->addWidget(picture, row, 0, Qt::AlignTop);
    auto *text = new QLabel(QStringLiteral("<b>%1</b><br>%2").arg(title, why));
    text->setTextFormat(Qt::RichText);
    text->setWordWrap(true);
    grid->addWidget(text, row, 1);
    auto *button = new QPushButton(key);
    grid->addWidget(button, row, 2, Qt::AlignVCenter);
    return {text, button};
}
QString approvalText(const QString &state) {
    return QStringLiteral("<b>%1</b><br>%2").arg(state.toHtmlEscaped(),
        WhatsNew::tr("Scenes, game launches and startup write only values you have approved. What is not approved is skipped, so a scene is applied only in part."));
}
}  // namespace

bool pending() {
    auto settings = guiSettings();
    const QString version = QStringLiteral(CENTURION_VERSION);
    const bool recorded = settings.contains(QStringLiteral("app/last_version"));
    // Versions before 0.9.0 did not record themselves: an install that is already in use counts as an update.
    const bool inUse = recorded || settings.value(QStringLiteral("first_run/done")).toBool() || !scenes::names().isEmpty();
    settings.setValue(QStringLiteral("app/last_version"), version);
    return inUse && settings.value(QStringLiteral("whats_new/hidden_version")).toString() != version;
}

void show(QWidget *parent, const Actions &actions, bool offerHide) {
    if (auto *open = parent->findChild<QDialog *>(QStringLiteral("whatsNewDialog"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("whatsNewDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(WhatsNew::tr("What's new in Centurion %1").arg(QStringLiteral(CENTURION_VERSION)));
    dialog->resize(900, 760);
    auto *layout = new QVBoxLayout(dialog);

    auto *important = new QFrame;
    important->setObjectName(QStringLiteral("whatsNewImportant"));
    theme::setLiveSheet(important, [] { return theme::banner(theme::WARN, QStringLiteral("QFrame#whatsNewImportant")); });
    auto *grid = new QGridLayout(important);
    grid->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
    grid->setHorizontalSpacing(theme::GAP_M);
    grid->setVerticalSpacing(theme::GAP_M);
    grid->setColumnStretch(1, 1);
    auto *title = new QLabel(WhatsNew::tr("Important: to do after this update"));
    theme::setLiveSheet(title, [] { return QStringLiteral("font-weight: 600; font-size: %1pt; color: %2;").arg(theme::SECTION_PT + 1).arg(QLatin1String(theme::WARN)); });
    grid->addWidget(title, 0, 0, 1, 3);
    const auto approvals = addRow(grid, QStringLiteral("shield"), {}, {}, WhatsNew::tr("Review and approve…"));
    approvals.text->setObjectName(QStringLiteral("whatsNewApprovalState"));
    approvals.text->setText(approvalText(WhatsNew::tr("Checking what waits for approval…")));
    approvals.key->setObjectName(QStringLiteral("btnAccent"));
    QObject::connect(approvals.key, &QPushButton::clicked, dialog, actions.openApprovals);
    const auto pin = addRow(grid, QStringLiteral("lock"), WhatsNew::tr("Is your PIN still four digits long?"),
                            WhatsNew::tr("Choose a new one with 6 to 12 digits, or a passphrase. The old one keeps working, but it is far easier to guess."), WhatsNew::tr("Change PIN…"));
    QObject::connect(pin.key, &QPushButton::clicked, dialog, actions.changePin);
    QList<QPushButton *> keys{approvals.key, pin.key};
    if (const QString why = scenes::bootGuardReason(); !why.isEmpty()) {
        const auto paused = addRow(grid, QStringLiteral("notice"), WhatsNew::tr("Boot presets are paused"),
                                   WhatsNew::tr("Reason: %1. Nothing is applied at startup until you press “Resume boot presets” on Home.").arg(why.toHtmlEscaped()), WhatsNew::tr("Open Home"));
        QObject::connect(paused.key, &QPushButton::clicked, dialog, [openPage = actions.openPage] { openPage(QStringLiteral("Home")); });
        keys << paused.key;
    }
    int widest = 0;
    for (auto *key : keys) { key->ensurePolished(); widest = std::max(widest, key->sizeHint().width()); }
    for (auto *key : keys) key->setMinimumWidth(widest);
    layout->addWidget(important);

    auto *text = new QTextBrowser;
    text->setOpenExternalLinks(false);
    text->document()->setDefaultStyleSheet(sheet());
    text->setHtml(page());
    layout->addWidget(text, 1);
    if (offerHide) {
        auto *hide = new QCheckBox(WhatsNew::tr("Don't show again"));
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

void setApprovals(QWidget *parent, const presetapprovals::Report &report) {
    auto *dialog = parent->findChild<QDialog *>(QStringLiteral("whatsNewDialog"));
    auto *state = dialog ? dialog->findChild<QLabel *>(QStringLiteral("whatsNewApprovalState")) : nullptr;
    if (!state) return;
    using presetapprovals::Waiting;
    int presets = 0, scenes = 0, others = 0;
    for (const auto &w : report.waiting) ++(w.kind == Waiting::Preset ? presets : w.kind == Waiting::Scene ? scenes : others);
    QStringList parts;
    if (presets) parts << WhatsNew::tr("Presets: %1").arg(presets);
    if (scenes) parts << WhatsNew::tr("Scenes: %1").arg(scenes);
    if (others) parts << WhatsNew::tr("Startup, CPU and GPU settings: %1").arg(others);
    state->setText(approvalText(!parts.isEmpty() ? WhatsNew::tr("Waiting for your approval. %1").arg(parts.join(QStringLiteral(" · ")))
                                : report.notes.isEmpty() ? WhatsNew::tr("Everything is approved. Nothing to do here.")
                                : WhatsNew::tr("Not everything could be checked. Open the list to see why.")));
}
}  // namespace whatsnew
