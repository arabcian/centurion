#pragma once
// Trial controls for Intel and NVIDIA stock resets and for the Ryzen helper deadline.
#include <QFrame>
#include <functional>

class QCheckBox;
class QLabel;
class QPushButton;
class QTimer;

class TrialBar : public QFrame {
    Q_OBJECT
public:
    /// `key`: gui.ini key for the "Trial apply" tick (e.g. "nvidia/trial").
    enum class Mode { Stock, Helper };
    enum class Decision { Keep, Revert, Expired };
    explicit TrialBar(const QString &key, Mode mode = Mode::Stock, QWidget *parent = nullptr);
    bool wanted() const;
    bool running() const;
    /// The last stock trial ended with Keep.
    bool kept() const { return kept_; }
    /// For a place in an action bar, which must keep its height and its one row: while a trial or its result is
    /// shown the words are short, the tick and `beside` make room, and a result goes away after a few seconds.
    void fitBar(QWidget *beside = nullptr);
    /// Starts the countdown if trial apply is ticked; `revert` runs on time-out or "Revert now".
    void offer(std::function<void()> revert);
    /// Starts the countdown whether or not the tick is set (a revert that failed is tried again).
    void arm(std::function<void()> revert);
    /// Displays a helper-owned deadline. Expiry requests its result.
    void offerManaged(qint64 deadlineMs, std::function<void(Decision)> decide);
    void showManagedResult(const QString &text, bool ok);
    /// The tab applied or reset something else meanwhile: the trial is over (no revert).
    void cancel();
    /// Asked before Keep counts, with what to do then: a locked window asks for the PIN first. The countdown goes on meanwhile.
    static void setKeepGate(std::function<void(QWidget *, std::function<void()>)> gate);
    /// Monotonic milliseconds including suspend (CLOCK_BOOTTIME). Tests replace it with a fake clock.
    static void setClockForTest(std::function<qint64()> clock);
    static qint64 nowMs();

private:
    void finish(bool keep);
    void updateCountdown();
    void endCountdown();
    void say(const QString &text, const QString &shorter = {}, const QString &widest = {});
    void countdown(const QString &full, const QString &shorter, qint64 seconds);
    void makeRoom();
    void fadeResult();
    bool inBar_ = false, kept_ = false;
    QWidget *beside_ = nullptr;
    int said_ = 0;  // counts texts, so an old result's timer leaves a newer one alone
    QString key_;
    QCheckBox *on_;
    QLabel *text_;
    QPushButton *keep_, *revert_;
    QTimer *timer_;
    int left_ = 0;  // fallback countdown when CLOCK_BOOTTIME is unavailable
    qint64 deadlineMs_ = 0;  // both modes: CLOCK_BOOTTIME, so a stalled GUI or a suspend cannot stretch the trial
    std::function<void(Decision)> decide_;
    std::function<void()> revertFn_;
};
