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
    /// Starts the countdown if trial apply is ticked; `revert` runs on time-out or "Revert now".
    void offer(std::function<void()> revert);
    /// Displays a helper-owned deadline. Expiry requests its result.
    void offerManaged(qint64 deadlineMs, std::function<void(Decision)> decide);
    void showManagedResult(const QString &text, bool ok);
    /// The tab applied or reset something else meanwhile: the trial is over (no revert).
    void cancel();

private:
    void finish(bool keep);
    void updateCountdown();
    void endCountdown();
    QString key_;
    QCheckBox *on_;
    QLabel *text_;
    QPushButton *keep_, *revert_;
    QTimer *timer_;
    int left_ = 0;
    qint64 deadlineMs_ = 0;
    std::function<void(Decision)> decide_;
    std::function<void()> revertFn_;
};
