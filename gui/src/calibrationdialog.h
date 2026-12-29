#pragma once
// The calibration menu: what to measure (automatic, or groups of settings picked from a list that shows where data
// is missing), how to measure it, and when. It starts nothing itself: request() is what the helper gets.
#include "calibrationplan.h"
#include "decisionmargins.h"

#include <QDialog>
#include <QLocale>
#include <QStringList>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class CalibrationGroupRow;

class CalibrationDialog final : public QDialog {
    Q_OBJECT
public:
    struct Setup {
        bool atBoot = false;          ///< opened for the next boot
        bool scheduled = false;       ///< one is scheduled already
        bool canStart = true;         ///< false while a calibration runs
        QString goal, goalName;       ///< the goal whose own weights are offered
        double measuredMargin = decisionmargins::DEFAULT;
        QJsonObject ownWeights;       ///< empty: none
        QList<QPair<QString, QString>> scenes;  ///< (shown name, name)
        int changed = 0;              ///< settings that differ from the boot defaults
        QString preset;               ///< the active preset, if any
        int writeLimit = calibrationplan::WRITE_LIMIT;  ///< GiB per day, as chosen last time
        calibrationplan::Rest rest;   ///< an interrupted calibration that can go on; not valid: none
        QLocale locale;               ///< for numbers and times
        QString program = QStringLiteral("/usr/bin/centurion-calibrate");
    };
    explicit CalibrationDialog(const Setup &setup, QWidget *parent = nullptr);

    /// The helper request; the caller adds what the starting point needs (restore, recover, reapply).
    QJsonObject request() const;
    bool atBoot() const;
    int writeLimit() const;
    static QString groupName(const QString &id);  ///< of calibrationplan::ids(), as the dialog shows it
    /// The scheduled calibration is to be cancelled instead.
    bool cancelScheduled() const { return cancelScheduled_; }
    /// The interrupted calibration goes on: request() is what was left of it.
    bool resumed() const { return resumed_; }
    /// The interrupted calibration is not to be offered again, also when the window was closed afterwards.
    bool restDiscarded() const { return restDiscarded_; }
    void showPlan(const calibrationplan::Plan &plan);

protected:
    void showEvent(QShowEvent *e) override;

private:
    QWidget *restCard();
    QWidget *groupsCard();
    QWidget *optionsCard();
    void load(bool need);
    void choose(const QStringList &ids);
    void refresh();
    QStringList chosen() const;
    calibrationplan::Options options() const;
    QString length(double minutes) const;

    Setup setup_;
    calibrationplan::Plan plan_;
    QList<CalibrationGroupRow *> rows_;
    QButtonGroup *mode_ = nullptr, *when_ = nullptr;
    QPushButton *neediest_ = nullptr, *all_ = nullptr, *fit_ = nullptr, *start_ = nullptr, *cancelBoot_ = nullptr;
    QLabel *about_ = nullptr, *state_ = nullptr, *baselineMark_ = nullptr, *baseline_ = nullptr, *summary_ = nullptr, *written_ = nullptr;
    QSpinBox *sessions_ = nullptr, *minutes_ = nullptr, *ioBudget_ = nullptr;
    QComboBox *scene_ = nullptr, *depth_ = nullptr, *heat_ = nullptr;
    QCheckBox *fan_ = nullptr, *confirm_ = nullptr, *own_ = nullptr, *thorough_ = nullptr, *strict_ = nullptr;
    QList<QCheckBox *> phases_;
    bool cancelScheduled_ = false, resumed_ = false, restDiscarded_ = false;
};
