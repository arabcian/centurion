#pragma once
// Custom-mode fan table editor (Legion 16AFR10H): one row of 10 levels (1..10) shared
// by every fan; each fan maps a level to its own RPM at its own sensor's temperature
// steps. Reads/writes through legion-profile-helper {"fan_table": ...}.
#include <QDialog>
#include <QMap>
#include <QVector>
#include <optional>

class QFrame;
class QHBoxLayout;
class QLabel;
class QMenu;
class QPushButton;
class QTableWidget;
class QTimer;
namespace dials { class Ring; class Rotor; }
namespace pageparts { class ReadingTiles; }

/// LENOVO_FAN_METHOD WMI block present (unprivileged); the helper probes the firmware.
bool fanCurveSupported();

struct FanCurveFan { int id = 0, sensor = 0; QVector<int> rpm, temp; };

namespace fancurve {
/// The least level the helper accepts for a step: 3 / 5 / 7 for the three hottest (fan_table.rs TAIL_FLOORS), else 1.
int floorOf(int step);
/// Ten levels 1..10, never going down, at or above every step's floor.
bool valid(const QVector<int> &levels);
/// The nearest curve that is valid.
QVector<int> legal(QVector<int> levels);
/// Ten numbers from a text such as "1 2 3 …", "1,2,3,…" or "[1, 2, …]"; empty when it is no valid curve.
QVector<int> fromText(const QString &text);
/// The fan whose temperature steps reach the hottest (127 = never), or -1.
int hottestFan(const QVector<FanCurveFan> &fans);
}

/// The curve as a chart. Mouse: press and drag a point. Keyboard: ← → choose a step, ↑ ↓ its level.
class FanCurveWidget : public QWidget {
    Q_OBJECT
public:
    explicit FanCurveWidget(QWidget *parent = nullptr);
    /// What the EC holds: a new starting point, so nothing before it can be undone.
    void setLevels(const QVector<int> &l);
    /// A draft from somewhere else (preset, assistant): one step that undo() takes back.
    void setDraft(const QVector<int> &l);
    void setHardwareLevels(const QVector<int> &l) { hardware_ = l; update(); }
    QVector<int> levels() const { return levels_; }
    /// The whole curve one level up or down, as far as the floors and the range allow.
    QVector<int> shifted(int by) const;
    bool canUndo() const { return !undo_.isEmpty(); }
    bool canRedo() const { return !redo_.isEmpty(); }
    void undo();
    void redo();
    /// The fan whose temperatures stand under the steps and whose speeds stand at the right.
    void setAxis(const std::optional<FanCurveFan> &fan) { axis_ = fan; update(); }
    void setLive(std::optional<double> celsius);
    void setReadOnly(bool on);
    /// Room at each side of the ten columns; the table under the chart uses the same.
    void setGutter(int px) { gutter_ = px; update(); }
    /// Pixel borders of the ten columns, in `width` pixels: eleven values.
    static QVector<int> columns(int width, int gutter);
    int currentStep() const { return hover_ >= 0 ? hover_ : hasFocus() ? step_ : -1; }
    QSize sizeHint() const override { return {560, 280}; }
Q_SIGNALS:
    void changed();
    void stepChanged(int step);  ///< the step under the mouse or the keyboard, -1 = none
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *e) override;
    void focusInEvent(QFocusEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;
    void leaveEvent(QEvent *e) override;
private:
    QRectF plot() const;
    QPointF pos(int step, int level) const;
    int levelAt(double y) const;
    int stepAt(double x) const;
    void setPoint(int step, int level);
    void hover(int step);
    void remember(const QVector<int> &before);
    void paintClassic(QPainter &p);
    void paintStudio(QPainter &p);
    QVector<int> levels_ = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    QVector<int> hardware_, dragStart_;
    QVector<QVector<int>> undo_, redo_;
    std::optional<FanCurveFan> axis_;
    std::optional<double> live_;
    int drag_ = -1, hover_ = -1, step_ = 0, gutter_ = 44;
    bool readOnly_ = false;
};

class FanCurveDialog : public QDialog {
    Q_OBJECT
public:
    FanCurveDialog(const QString &helper, const QString &profile, QWidget *parent = nullptr);
    void reject() override;  ///< asks first when the draft was not written
Q_SIGNALS:
    void customRequested();  ///< the user wants the Custom profile, in which the EC follows the curve
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *e) override;
private:
    void buildClassic();
    void buildStudio();
    void measureResponse(const QMap<QString, int> &baseline);
    void load();
    void apply();
    void refreshTable();
    void refreshColumns();
    void refreshLive();
    void refreshPresets();
    void refreshSaved();
    void showProfile(const QString &profile);
    void draft(const QVector<int> &levels, const QString &note);
    void draftChanged();
    void setBusy(bool b);
    void status(const QString &msg, const char *color = nullptr);
    void takeReply(const QJsonObject &j);
    void openAssistant();
    bool dirty() const { return hw_.size() == 10 && curve_->levels() != hw_; }

    QString helper_, profile_;
    FanCurveWidget *curve_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr, *response_ = nullptr, *profileNote_ = nullptr;
    QPushButton *reload_ = nullptr, *stock_ = nullptr, *apply_ = nullptr, *assist_ = nullptr;
    QPushButton *undo_ = nullptr, *redo_ = nullptr, *revert_ = nullptr, *lower_ = nullptr, *raise_ = nullptr, *saved_ = nullptr;
    QPushButton *toCustom_ = nullptr;
    QMenu *savedMenu_ = nullptr;
    QWidget *profileRow_ = nullptr;
    QHBoxLayout *cells_ = nullptr;  ///< the measured response, one equal cell per sensor; Experimental only
    QMap<QString, QPair<QLabel *, QLabel *>> cell_;
    void setCells(const QStringList &keys);
    pageparts::ReadingTiles *tiles_ = nullptr;
    QLabel *cpuNow_ = nullptr;
    dials::Ring *cpuRing_ = nullptr;
    QMap<int, QPair<QLabel *, dials::Rotor *>> fanNow_;
    QList<QPair<QPushButton *, QVector<int>>> presets_;
    QTimer *responseTimer_ = nullptr, *liveTimer_ = nullptr;
    QVector<FanCurveFan> fans_;
    QMap<int, QPair<int, int>> limits_;  // fan id -> firmware {min, max} RPM (WQAB)
    QVector<int> hw_;  // what the EC holds
    int axisFan_ = -1;
    bool busy_ = false, unsupported_ = false, closeAfterApply_ = false;
};
