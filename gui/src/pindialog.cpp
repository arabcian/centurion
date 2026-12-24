#include "pindialog.h"

#include "dials.h"
#include "pageparts.h"
#include "theme.h"
#include "unlock.h"

#include <QCoreApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>

namespace pindialog {

namespace {
constexpr int DIGITS = 4, BOX = 54, GAP = 12;

/// A password field of four digits, drawn as four boxes. Typing, pasting and accessibility are the line edit's own.
class PinField final : public QLineEdit {
public:
    explicit PinField(const QString &name) {
        setObjectName(QStringLiteral("pinField"));  // its height is the style sheet's
        setAccessibleName(name);
        setEchoMode(QLineEdit::Password);
        setMaxLength(DIGITS);
        setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-9]{0,4}")), this));
        setInputMethodHints(Qt::ImhDigitsOnly | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
        setContextMenuPolicy(Qt::NoContextMenu);
        setFixedSize(DIGITS * BOX + (DIGITS - 1) * GAP + 8, BOX + 14);
        setCursor(Qt::ArrowCursor);
    }
    void setWrong(bool on) { if (wrong_ != on) { wrong_ = on; update(); } }
    bool full() const { return text().size() == DIGITS; }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled()) p.setOpacity(0.55);
        const QColor ink = dials::token(wrong_ ? theme::DANGER : theme::ACCENT);
        const int filled = int(text().size()), at = std::min(filled, DIGITS - 1);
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
    if (pin.size() != DIGITS) return false;
    const int step = pin[1].digitValue() - pin[0].digitValue();
    if (std::abs(step) > 1) return false;
    for (int i = 2; i < DIGITS; ++i) if (pin[i].digitValue() - pin[i - 1].digitValue() != step) return false;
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
    words(create ? tr("Choose a 4-Digit PIN") : tr("Enter Your PIN"), "cardTitle");
    // A note that comes back with the prompt says what went wrong; for a new PIN it says why one is needed.
    QLabel *said = words(!note.isEmpty() ? note : create ? tr("The administrator password is asked once to store it.")
                                                         : tr("Unlocks writing until you lock Centurion or leave it idle."), "muted");
    const auto say = [said](const QString &text, const char *color) {
        said->setText(text);
        said->setStyleSheet(color ? QStringLiteral("color:%1").arg(QLatin1String(color)) : QString());
    };
    if (!note.isEmpty() && !create) say(note, theme::DANGER);
    auto *first = new PinField(create ? tr("New PIN (4 digits):") : tr("PIN (4 digits):"));
    v->addWidget(first, 0, Qt::AlignHCenter);
    PinField *second = nullptr;
    if (create) {
        words(tr("The same PIN again"), "muted");
        second = new PinField(tr("The same PIN again:"));
        v->addWidget(second, 0, Qt::AlignHCenter);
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
    if (!create) {
        QObject::connect(first, &QLineEdit::textChanged, &dialog, [&, first, confirm] {
            first->setWrong(false);
            confirm->setEnabled(first->full());
            if (first->full()) dialog.accept();  // the fourth digit is the answer
        });
    } else {
        const auto check = [=] {
            const bool both = first->full() && second->full(), same = first->text() == second->text();
            second->setWrong(both && !same);
            confirm->setEnabled(both && same);
            if (both && !same) say(tr("The two PINs differ. Type the second one again."), theme::DANGER);
            else if (first->full() && easy(first->text())) say(tr("This PIN is easy to guess. You can use it, but another one is safer."), theme::WARN);
            else say(calm, nullptr);
        };
        QObject::connect(first, &QLineEdit::textChanged, &dialog, [=] {
            check();
            if (first->full() && !second->full()) second->setFocus();
        });
        QObject::connect(second, &QLineEdit::textChanged, &dialog, [=] {
            check();
            if (second->text().isEmpty()) return;
            if (second->full() && first->text() != second->text()) second->selectAll();  // the next digit starts it over
        });
    }
    first->setFocus();
    return dialog.exec() == QDialog::Accepted ? first->text() : QString();
}

void install() { unlock::Manager::setPrompt(ask); }

}  // namespace pindialog
