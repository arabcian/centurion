#include "pindialog.h"

#include "dials.h"
#include "pageparts.h"
#include "theme.h"
#include "unlock.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>
#include <algorithm>

namespace pindialog {

namespace {
constexpr int DIGITS = 12, BOX = 24, GAP = 3;

/// A variable-length PIN field, drawn as twelve boxes. Typing, pasting and accessibility are the line edit's own.
class PinField final : public QLineEdit {
public:
    explicit PinField(const QString &name) {
        setObjectName(QStringLiteral("pinField"));  // its height is the style sheet's
        setAccessibleName(name);
        setEchoMode(QLineEdit::Password);
        setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-9]{0,12}")), this));
        setInputMethodHints(Qt::ImhDigitsOnly | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
        setContextMenuPolicy(Qt::NoContextMenu);
        setFixedSize(DIGITS * BOX + (DIGITS - 1) * GAP + 8, BOX + 14);
        setCursor(Qt::ArrowCursor);
    }
    void setWrong(bool on) { if (wrong_ != on) { wrong_ = on; update(); } }
    bool valid(bool create) const {
        const auto n = text().size();
        return (!create && n == 4) || (n >= 6 && n <= DIGITS);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled()) p.setOpacity(0.55);
        const QColor ink = dials::token(wrong_ ? theme::DANGER : theme::ACCENT);
        const int filled = std::min(int(text().size()), DIGITS), at = std::min(filled, DIGITS - 1);
        for (int i = 0; i < DIGITS; ++i) {
            const QRectF box(4 + i * (BOX + GAP), 7, BOX, BOX);
            const bool here = hasFocus() && i == at;
            if (here) {
                p.setPen(Qt::NoPen);
                p.setBrush(dials::alpha(ink, 0.18));
                p.drawRoundedRect(box.adjusted(-3.5, -3.5, 3.5, 3.5), 18, 18);
            }
            p.setBrush(dials::pit());
            p.setPen(QPen(here || wrong_ ? ink : dials::alpha(dials::token(theme::FG), i < filled ? 0.45 : 0.22), here ? 2 : 1.4));
            p.drawRoundedRect(box, 15, 15);
            if (i >= filled) continue;
            p.setPen(Qt::NoPen);
            p.setBrush(dials::alpha(ink, 0.25));
            p.drawEllipse(box.center(), 11, 11);
            p.setBrush(ink);
            p.drawEllipse(box.center(), 6, 6);
        }
    }
private:
    bool wrong_ = false;
};

/// Digits a stranger tries first: all alike, or a run up or down.
bool easy(const QString &pin) {
    if (pin.size() < 4) return false;
    const int step = pin[1].digitValue() - pin[0].digitValue();
    if (std::abs(step) > 1) return false;
    for (int i = 2; i < pin.size(); ++i) if (pin[i].digitValue() - pin[i - 1].digitValue() != step) return false;
    return true;
}
}  // namespace

QString ask(QWidget *parent, const QString &note, bool create) {
    const auto tr = [](const char *text) { return QCoreApplication::translate("pindialog", text); };
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("pinPrompt"));
    dialog.setWindowTitle(create ? tr("Set unlock PIN") : tr("Unlock Centurion"));
    auto *v = new QVBoxLayout(&dialog);
    v->setContentsMargins(theme::GAP_XL * 2, theme::GAP_XL, theme::GAP_XL * 2, theme::GAP_XL);
    v->setSpacing(theme::GAP_M);
    v->setSizeConstraint(QLayout::SetFixedSize);
    v->addWidget(new dials::GlyphTile(QStringLiteral("lock"), 56), 0, Qt::AlignHCenter);
    const auto words = [&](const QString &text, const char *role) {
        auto *label = new QLabel(text);
        label->setProperty("role", role);
        label->setAlignment(Qt::AlignCenter);
        label->setWordWrap(true);
        label->setFixedWidth(320);
        v->addWidget(label, 0, Qt::AlignHCenter);
        return label;
    };
    words(create ? tr("Choose a PIN or passphrase") : tr("Enter Your PIN or passphrase"), "cardTitle");
    // A note that comes back with the prompt says what went wrong; for a new PIN it says why one is needed.
    QLabel *said = words(!note.isEmpty() ? note : create ? tr("The administrator password is asked once to store it.")
                                                         : tr("Unlocks writing until you lock Centurion or leave it idle."), "muted");
    const auto say = [said](const QString &text, const char *color) {
        said->setText(text);
        said->setStyleSheet(color ? QStringLiteral("color:%1").arg(QLatin1String(color)) : QString());
    };
    if (!note.isEmpty() && !create) say(note, theme::DANGER);
    auto *passwordMode = new QCheckBox(tr("Use a passphrase"));
    v->addWidget(passwordMode, 0, Qt::AlignHCenter);
    auto *hint = words(create ? tr("New PIN (6–12 digits):") : tr("PIN (4 or 6–12 digits):"), "muted");
    auto *first = new PinField(create ? tr("New PIN (6–12 digits):") : tr("PIN (4 or 6–12 digits):"));
    const auto passwordField = [&](const QString &name) {
        auto *field = new QLineEdit;
        field->setAccessibleName(name);
        field->setEchoMode(QLineEdit::Password);
        field->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
        field->setContextMenuPolicy(Qt::NoContextMenu);
        field->setFixedWidth(320);
        field->hide();
        return field;
    };
    auto *password = passwordField(tr("Passphrase (12–64 ASCII characters):"));
    v->addWidget(first, 0, Qt::AlignHCenter);
    v->addWidget(password, 0, Qt::AlignHCenter);
    PinField *second = nullptr;
    QLineEdit *passwordAgain = nullptr;
    if (create) {
        words(tr("Enter the same value again"), "muted");
        second = new PinField(tr("The same PIN again:"));
        passwordAgain = passwordField(tr("The same passphrase again:"));
        v->addWidget(second, 0, Qt::AlignHCenter);
        v->addWidget(passwordAgain, 0, Qt::AlignHCenter);
    } else first->setWrong(!note.isEmpty());

    auto *confirm = pageparts::primary(new QPushButton(create ? tr("Save PIN") : tr("Unlock")));
    auto *cancel = new QPushButton(tr("Cancel"));
    confirm->setDefault(true);
    confirm->setEnabled(false);
    cancel->setAutoDefault(false);
    v->addSpacing(theme::GAP_XS);
    v->addWidget(confirm, 0, Qt::AlignHCenter);
    v->addWidget(cancel, 0, Qt::AlignHCenter);
    cancel->setFixedWidth(std::max(confirm->minimumWidth(), cancel->sizeHint().width()));

    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(confirm, &QPushButton::clicked, &dialog, &QDialog::accept);
    const QString calm = said->text();
    const auto selected = [=] { return passwordMode->isChecked() ? password->text() : first->text(); };
    const auto valid = [=] {
        if (!passwordMode->isChecked()) return first->valid(create);
        const QString value = password->text();
        // The passphrase mode requires at least one non-digit, even at a legal PIN length.
        return unlock::validCredential(value, create)
            && value.size() >= 12
            && std::any_of(value.cbegin(), value.cend(), [](QChar c) { return c < QLatin1Char('0') || c > QLatin1Char('9'); });
    };
    const auto matches = [=] {
        return !create || selected() == (passwordMode->isChecked() ? passwordAgain->text() : second->text());
    };
    const auto check = [=] {
        first->setWrong(false);
        confirm->setEnabled(valid() && matches());
        if (!create) return;
        const bool same = matches();
        if (second) second->setWrong(!passwordMode->isChecked() && second->valid(true) && !same);
        const QString repeat = passwordMode->isChecked() ? passwordAgain->text() : second->text();
        if (valid() && !repeat.isEmpty() && !same) say(tr("The two values differ."), theme::DANGER);
        else if (!passwordMode->isChecked() && valid() && easy(first->text())) say(tr("This PIN is easy to guess. You can use it, but another one is safer."), theme::WARN);
        else say(calm, nullptr);
    };
    const auto switchMode = [=](bool usePassword) {
        first->clear();
        password->clear();
        first->setVisible(!usePassword);
        password->setVisible(usePassword);
        if (create) {
            second->clear();
            passwordAgain->clear();
            second->setVisible(!usePassword);
            passwordAgain->setVisible(usePassword);
        }
        hint->setText(usePassword ? tr("Passphrase (12–64 ASCII characters):") : create ? tr("New PIN (6–12 digits):") : tr("PIN (4 or 6–12 digits):"));
        (usePassword ? password : static_cast<QLineEdit *>(first))->setFocus();
        check();
    };
    QObject::connect(passwordMode, &QCheckBox::toggled, &dialog, switchMode);
    QObject::connect(first, &QLineEdit::textChanged, &dialog, check);
    QObject::connect(password, &QLineEdit::textChanged, &dialog, check);
    if (create) {
        QObject::connect(second, &QLineEdit::textChanged, &dialog, check);
        QObject::connect(passwordAgain, &QLineEdit::textChanged, &dialog, check);
    }
    first->setFocus();
    return dialog.exec() == QDialog::Accepted && valid() && matches() ? selected() : QString();
}

void install() { unlock::Manager::setPrompt(ask); }

}  // namespace pindialog
