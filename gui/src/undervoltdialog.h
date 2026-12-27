#pragma once
// The undervolt planner of the NVIDIA GPU Curve page: a goal or a clock, every voltage of this GPU's own curve that
// could hold it, what tests and use have shown about each, and the next one to try. It reads and writes nothing itself:
// the page hands it the curve and the evidence and turns the accepted plan into a draft.
#include "uvplan.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;
class VfCurveWidget;
namespace verdict { class Strip; }

class UndervoltDialog final : public QDialog {
    Q_OBJECT
public:
    struct Input {
        QVector<QPointF> base;       ///< (mV, MHz) without offsets
        QVector<qint64> volts;       ///< µV of the same points
        QVector<QPointF> readback;   ///< the curve the GPU returned last
        int start = 0;               ///< first point an offset applies to
        int maxOffset = 0;           ///< MHz the helper accepts
        int clock = 0;               ///< to open with
        int draftPoint = -1;         ///< the flat top the draft already has, -1 = none
        uvplan::Top top = uvplan::Top::Stop;
        QVector<uvplan::Evidence> evidence;
        QVector<QPointF> applied;    ///< the curve written last in this boot; empty at stock or when its values are unknown
        bool canTest = false;        ///< the GPU test can be opened from here
    };
    explicit UndervoltDialog(const Input &in, QWidget *parent = nullptr);

    /// The accepted plan.
    const QVector<QPointF> &curve() const { return curve_; }
    vfshape::UndervoltStep step() const;
    int clock() const;
    uvplan::Top top() const;
    /// Closed with "Open GPU test".
    bool testWanted() const { return testWanted_; }

private:
    void fill();
    void preview();
    void advise();
    QStringList evidenceText(int row, QString *tip, const char **ink) const;
    QString mv(int row) const;

    const Input in_;
    QVector<vfshape::UndervoltStep> steps_;
    QVector<uvplan::Verdict> verdicts_;
    QVector<QVector<QPointF>> plans_;
    uvplan::Advice advice_;
    QVector<QPointF> curve_;
    int applied_ = -1;      ///< the row of the curve in effect
    qint64 wanted_ = -1;    ///< the saving the user chose, kept for another clock; -1: follow the advice
    bool testWanted_ = false, testFirst_ = false;
    QPushButton *goals_[3]{};
    QSpinBox *clock_;
    QComboBox *top_;
    verdict::Strip *strip_;
    QPushButton *next_, *accept_;
    QTableWidget *table_;
    VfCurveWidget *plot_;
    QLabel *voltage_, *power_, *limited_;
};
