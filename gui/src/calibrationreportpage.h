#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QPointer>
#include <QWidget>
#include <functional>
#include <optional>
#include <utility>
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QTableWidget;
class QTabWidget;
class ForestChart;
class BarChart;
class LineChart;
namespace calibrationcharts { class ScoreChart; }

/// Fits run in the unprivileged CLI. The page never starts calibration or applies settings. The one thing it changes is
/// the list of settings left out of calibration, through `takeBack`.
class CalibrationReportPage final : public QWidget {
    Q_OBJECT
public:
    /// Asks root to measure these settings again; `done` gets the error, empty when it worked.
    using TakeBack=std::function<void(const QStringList &keys,QObject *context,std::function<void(const QString &error)> done)>;
    explicit CalibrationReportPage(QWidget *parent=nullptr,QString program=QStringLiteral("/usr/bin/centurion-calibrate"),TakeBack takeBack={});
    /// Experimental: the page fits the window; neither a wrapped hint nor the tables ask for their full height.
    bool hasHeightForWidth() const override;
    QSize sizeHint() const override;
    ~CalibrationReportPage() override;
    void showVerifyHistory(const QString &runId={});
    /// The question the open tab answers, and how to read it.
    std::pair<QString,QString> part() const;
    /// The state of the model and the key that works it out again, for a panel beside the page. They leave this page.
    QList<QWidget*> lendFoot();
Q_SIGNALS:
    void partChanged();
private:
    /// Runs the CLI in the background. `done` gets its output, or nothing when it failed or (`timedOut`) took too long.
    QProcess *read(const QStringList &args,std::function<void(const std::optional<QByteArray> &bytes,bool timedOut)> done);
    void request(bool plan,bool history=false);
    void requestParked();
    void takeBackSelected();
    void displayParked(const QJsonObject &list);
    void displayVerifyHistory(const QJsonObject &history);
    void displayVerifyResult(const QJsonObject &record);
    void displayReport(const QJsonObject &report);
    void displayPlan(const QJsonObject &report);
    void displayEffects();
    void displayBaselines();
    QString number(const QJsonValue &v,bool percent=false) const;
    QString value(const QJsonValue &v) const;
    QString state(const QJsonValue &v) const;
    QString signatureState(const QJsonObject &r) const;
    QString program_,modelState_,planState_,historyState_,requestedRun_;
    void setStatus(bool plan,const QString &status,bool history=false);
    TakeBack takeBack_;
    QPointer<QProcess> process_,parkedProcess_;
    QLabel *status_=nullptr,*pageLabel_=nullptr;
    QPushButton *refresh_=nullptr,*planButton_=nullptr,*previous_=nullptr,*next_=nullptr,*verifyRefresh_=nullptr;
    QPushButton *parkedBack_=nullptr;
    QLabel *parkedNote_=nullptr,*parkedState_=nullptr;
    QTableWidget *parked_=nullptr;
    QTabWidget *tabs_=nullptr;
    QWidget *verifyPage_=nullptr,*foot_=nullptr;
    QTableWidget *verifyObjectives_=nullptr;
    QJsonArray verifyRecords_;
    bool pendingHistory_=false, pendingModel_=false;  // asked for while another request runs
    bool historyFresh_=false;
    QTableWidget *models_=nullptr,*effects_=nullptr,*interactions_=nullptr,*quality_=nullptr,*verify_=nullptr,*pred_=nullptr,*planRows_=nullptr;
    QPlainTextEdit *overview_=nullptr,*qualityDetail_=nullptr,*verifyDetail_=nullptr,*predDetail_=nullptr,*planSummary_=nullptr;
    QComboBox *phase_=nullptr,*objective_=nullptr,*baselinePhase_=nullptr,*baselineMetric_=nullptr,*noiseObjective_=nullptr;
    QTableWidget *baselines_=nullptr;
    LineChart *baselineChart_=nullptr,*noiseChart_=nullptr;
    QLineEdit *filter_=nullptr;
    ForestChart *forest_=nullptr;
    BarChart *coverage_=nullptr;
    // Experimental: five tabs whose first view is a drawing; tables and records are the next views.
    void arrangeStudio();
    calibrationcharts::ScoreChart *scores_=nullptr;
    ForestChart *pairs_=nullptr,*objectiveChart_=nullptr,*predictions_=nullptr;
    QJsonObject report_;
    qsizetype page_=0;
};
