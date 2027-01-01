#include "unlock.h"

#include "privileged.h"

#include <QApplication>
#include <QEvent>
#include <QInputDialog>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QWidget>

#include <sys/prctl.h>
#include <utility>

namespace unlock {

void sealProcess() {
    static const bool sealed = [] { ::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0); return true; }();
    (void)sealed;
}

bool validCredential(const QString &p, bool create) {
    const auto pattern = create ? QStringLiteral("\\A[0-9]{6,12}\\z") : QStringLiteral("\\A(?:[0-9]{4}|[0-9]{6,12})\\z");
    if (QRegularExpression(pattern).match(p).hasMatch()) return true;
    if (p.size() < 12 || p.size() > 64 || p.startsWith(QLatin1Char(' ')) || p.endsWith(QLatin1Char(' '))) return false;
    bool nonDigit = false;
    for (const QChar c : p) {
        if (c.unicode() < 32 || c.unicode() > 126) return false;
        nonDigit |= c < QLatin1Char('0') || c > QLatin1Char('9');
    }
    return nonDigit;
}

namespace {
/// One PIN entry; empty when cancelled.
QString readPin(QWidget *parent, const QString &title, const QString &label) {
    bool ok = false;
    const QString pin = QInputDialog::getText(parent, title, label, QLineEdit::Password, QString(), &ok);
    return ok ? pin : QString();
}
Manager::Prompt &prompt() { static Manager::Prompt p; return p; }
}  // namespace

void Manager::setPrompt(Prompt p) { prompt() = std::move(p); }

Manager::Manager() : idleTimer_(this) {
    idleTimer_.setSingleShot(true);
    idleTimer_.setTimerType(Qt::PreciseTimer);
    idleTimer_.setInterval(10 * 60 * 1000);
    connect(&idleTimer_, &QTimer::timeout, this, [this] {
        if (privileged::coSearchActive()) idleTimer_.start();
        else lock(true);
    });
    qApp->installEventFilter(this);
}

bool Manager::eventFilter(QObject *receiver, QEvent *event) {
    if (!unlocked_ || !event->spontaneous() || !receiver->isWidgetType()) return false;
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::TabletPress:
        idleTimer_.start();
        break;
    default:
        break;
    }
    return false;
}

Manager &Manager::instance() { static Manager m; return m; }

void Manager::setUnlocked(bool on) {
    if (unlocked_ == on) return;
    unlocked_ = on;
    if (on) ++session_;
    if (on) idleTimer_.start(); else idleTimer_.stop();
    Q_EMIT changed(on);
}

bool Manager::requestUnlockFor(QWidget *parent, std::function<void()> then) {
    if (busy_ || revoking_) return false;
    if (unlocked_) { then(); return true; }
    continuation_ = std::move(then);
    requestUnlock(parent);
    return true;
}

void Manager::requestUnlock(QWidget *parent) {
    if (busy_ || revoking_) return;
    sealProcess();
    busy_ = true;
    hiddenDuringUnlock_ = false;
    QPointer<QWidget> guard(parent);
    privileged::run(privileged::helperPath(QStringLiteral("tune-profile-helper")), QJsonObject{{QStringLiteral("op"), QStringLiteral("pin_status")}}, this,
                    [this, guard](const privileged::Result &r) {
        if (hiddenDuringUnlock_ || !guard) { finishPrompt(); return; }
        if (!r.ok()) { QMessageBox::warning(guard, tr("Unlock"), r.message()); finishPrompt(); return; }
        const QJsonObject s = r.json;
        if (!s.value(QStringLiteral("pin_set")).toBool()) {
            // The prompt explains itself and can be cancelled: no question before it.
            if (prompt()) {
                setNewPin(guard, tr("Writing new values (undervolt, curves, power limits, kernel tunables) needs an unlock PIN. "
                                    "The administrator password is asked once to store it."));
                return;
            }
            if (QMessageBox::question(guard, tr("Set an unlock PIN"),
                    tr("Writing new values (undervolt, curves, power limits, kernel tunables) needs an unlock PIN.\n\n"
                       "Set a PIN or passphrase now? The administrator password is asked once to store it.")) == QMessageBox::Yes
                && guard && !hiddenDuringUnlock_) { setNewPin(guard); return; }
            finishPrompt();
            return;
        }
        if (s.value(QStringLiteral("disabled")).toBool()) {
            if (QMessageBox::warning(guard, tr("Unlock"), tr("Too many wrong PINs: the PIN is disabled. Set a new one (administrator password)?"),
                                     QMessageBox::Yes | QMessageBox::Cancel) == QMessageBox::Yes
                && guard && !hiddenDuringUnlock_) { setNewPin(guard); return; }
            finishPrompt();
            return;
        }
        const int wait = s.value(QStringLiteral("wait_seconds")).toInt();
        if (wait > 0) {
            QMessageBox::warning(guard, tr("Unlock"), tr("Too many wrong PINs: try again in %1 s.").arg(wait));
            finishPrompt();
            return;
        }
        askPin(guard, QString());
    });
}

void Manager::askPin(QWidget *parent, const QString &note) {
    QPointer<QWidget> guard(parent);
    const QString pin = prompt() ? prompt()(parent, note, false)
                                 : readPin(parent, tr("Unlock Centurion"), (note.isEmpty() ? QString() : note + QStringLiteral("\n\n")) + tr("PIN or passphrase:"));
    if (pin.isEmpty() || !guard || hiddenDuringUnlock_) { finishPrompt(); return; }
    if (!validCredential(pin, false)) { askPin(guard, tr("Enter a valid PIN or passphrase.")); return; }
    submitPin(guard, pin, true);
}

void Manager::submitPin(QWidget *parent, const QString &pin, bool retryWrongPin) {
    QPointer<QWidget> guard(parent);
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-profile-helper")),
                    QJsonObject{{QStringLiteral("op"), QStringLiteral("unlock")}, {QStringLiteral("pin"), pin}}, this,
                    [this, guard, retryWrongPin](const privileged::Result &r) {
        if (hiddenDuringUnlock_ || !guard) {
            finishPrompt();
            revokeGrant(true);
            return;
        }
        if (r.ok()) {
            auto then = std::move(continuation_);
            finishPrompt();
            setUnlocked(true);
            if (then && guard) {
                const auto session = writeSession();
                QTimer::singleShot(0, guard, [this, session, then = std::move(then)] {
                    if (canWrite(session)) then();
                });
            }
            return;
        }
        if (retryWrongPin && r.reached && r.json.value(QStringLiteral("wrong_pin")).toBool()
            && !r.json.value(QStringLiteral("disabled")).toBool()
            && r.json.value(QStringLiteral("wait_seconds")).toInt() == 0) {
            askPin(guard, r.message());
            return;
        }
        QMessageBox::warning(guard, tr("Unlock"), r.message());
        finishPrompt();
    });
}

void Manager::lock(bool keepScenes) {
    hiddenDuringUnlock_ = true;
    privileged::dropKeptPassword();
    if (!unlocked_) return;
    setUnlocked(false);
    revokeGrant(keepScenes);
}

void Manager::revokeGrant(bool keepScenes) {
    if (revoking_) return;
    revoking_ = true;
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-profile-helper")),
                    QJsonObject{{QStringLiteral("op"), QStringLiteral("lock")}, {QStringLiteral("scenes"), keepScenes}}, this,
                    [this](const privileged::Result &) { revoking_ = false; });
}

void Manager::changePin(QWidget *parent) {
    if (busy_ || revoking_) return;
    sealProcess();
    busy_ = true;
    hiddenDuringUnlock_ = false;
    setNewPin(parent);
}

void Manager::setNewPin(QWidget *parent, const QString &why) {
    QPointer<QWidget> guard(parent);
    const QString a = prompt() ? prompt()(parent, why, true) : readPin(parent, tr("Set unlock PIN"), tr("New PIN (6–12 digits) or passphrase (12–64 ASCII characters):"));
    if (a.isEmpty() || !guard || hiddenDuringUnlock_) { finishPrompt(); return; }
    if (!validCredential(a, true)) { QMessageBox::warning(parent, tr("Set unlock PIN"), tr("Use 6–12 digits or a 12–64 character ASCII passphrase.")); finishPrompt(); return; }
    const QString b = prompt() ? a : readPin(parent, tr("Set unlock PIN"), tr("The same PIN again:"));
    if (hiddenDuringUnlock_ || !guard || b != a) {
        if (guard && !hiddenDuringUnlock_ && !b.isEmpty()) QMessageBox::warning(guard, tr("Set unlock PIN"), tr("The two PINs differ."));
        finishPrompt();
        return;
    }
    privileged::run(privileged::helperPath(QStringLiteral("tune-admin-helper")),
                    QJsonObject{{QStringLiteral("op"), QStringLiteral("pin_set")}, {QStringLiteral("pin"), a}}, this,
                    [this, guard, a](const privileged::Result &r) {
        if (r.ok()) setUnlocked(false);  // pin_set drops every grant
        if (hiddenDuringUnlock_ || !guard) { finishPrompt(); return; }
        if (!r.ok()) { QMessageBox::warning(guard, tr("Set unlock PIN"), r.message()); finishPrompt(); return; }
        submitPin(guard, a, false);
    });
}

}  // namespace unlock
