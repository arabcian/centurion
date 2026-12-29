#pragma once
// Unlock PIN (crates/centurion-helpers/src/unlock.rs). The helpers that write new values to the hardware or
// the kernel refuse unless this window was unlocked with the user's PIN. The PIN is checked by root
// (tune-profile-helper "unlock"); this object only keeps what the window shows and asks for it.
//
//   locked   -> the lock button asks for the PIN; no PIN yet: set one first
//               (tune-admin-helper "pin_set", the administrator password).
//   unlocked -> closing / hiding the window or leaving it idle locks the UI; previously approved scenes can still run.
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>

class QWidget;

namespace unlock {

/// Shared shape validation for PINs and optional ASCII passphrases. Root revalidates independently.
bool validCredential(const QString &value, bool create);

/// Other programs of the same user can no longer attach to this process (ptrace) or read its memory, and no
/// core dump keeps what was typed: the unlocked window holds the PIN grant (unlock.rs). Idempotent. main()
/// calls it once the desktop portal has identified the process (ScreenPortal::registerEarly), which the
/// portal cannot do afterwards; the PIN prompts call it too, so it is in force before any PIN is typed.
void sealProcess();

class Manager : public QObject {
    Q_OBJECT
public:
    static Manager &instance();
    bool unlocked() const { return unlocked_; }
    /// Capture before showing a confirmation. A lock followed by a new unlock invalidates it.
    quint64 writeSession() const { return unlocked_ ? session_ : 0; }
    bool canWrite(quint64 session) const { return session && session == writeSession(); }
    /// Asks for the PIN (or for a new one when none is set) and unlocks.
    void requestUnlock(QWidget *parent);
    // Continue only after this prompt succeeds, never after a later, unrelated unlock.
    bool requestUnlockFor(QWidget *parent, std::function<void()> then);
    /// Locks the UI. `keepScenes`: scene steps keep the grant (window closed, app still in the tray).
    void lock(bool keepScenes);
    /// Revokes whatever grant root may still hold for this process, although this window is locked.
    void revokeLeftover() { revokeGrant(true); }
    /// Sets a new PIN (administrator password), then unlocks with it.
    void changePin(QWidget *parent);
    /// Replaces the plain input dialogs. Gets the note to show and whether a new PIN is wanted (it then asks for it
    /// twice itself); answers with the PIN, or nothing when cancelled.
    using Prompt = std::function<QString(QWidget *parent, const QString &note, bool create)>;
    static void setPrompt(Prompt prompt);

Q_SIGNALS:
    void changed(bool unlocked);

private:
    Manager();
    bool eventFilter(QObject *receiver, QEvent *event) override;
    void askPin(QWidget *parent, const QString &note);
    void setNewPin(QWidget *parent, const QString &why = {});
    void submitPin(QWidget *parent, const QString &pin, bool retryWrongPin);
    void revokeGrant(bool keepScenes);
    void setUnlocked(bool on);
    QTimer idleTimer_;
    quint64 session_ = 0;
    bool unlocked_ = false;
    std::function<void()> continuation_;
    void finishPrompt() { continuation_ = {}; busy_ = false; }
    bool busy_ = false;
    bool revoking_ = false;
    bool hiddenDuringUnlock_ = false;
};

}  // namespace unlock
