#pragma once
#include <QJsonObject>
#include <QPointer>
#include <QWidget>
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QTableWidget;
class ForestChart;
class BarChart;

/// Fits run in the unprivileged CLI. The page never starts calibration or applies settings.
class CalibrationReportPage final : public QWidget {
    Q_OBJECT
public:
    explicit CalibrationReportPage(QWidget *parent=nullptr,QString program=QStringLiteral("/usr/bin/centurion-calibrate"));
    ~CalibrationReportPage() override;
private:
    void request(bool plan);
    void displayReport(const QJsonObject &report);
    void displayPlan(const QJsonObject &report);
    void displayEffects();
    QString number(const QJsonValue &v,bool percent=false) const;
    QString value(const QJsonValue &v) const;
    QString state(const QJsonValue &v) const;
    QString signatureState(const QJsonObject &r) const;
    QString program_,modelState_,planState_;
    void setStatus(bool plan,const QString &status);
    QPointer<QProcess> process_;
    QLabel *status_=nullptr,*pageLabel_=nullptr;
    QPushButton *refresh_=nullptr,*planButton_=nullptr,*previous_=nullptr,*next_=nullptr;
    QTableWidget *models_=nullptr,*effects_=nullptr,*interactions_=nullptr,*quality_=nullptr,*verify_=nullptr,*pred_=nullptr,*planRows_=nullptr;
    QPlainTextEdit *overview_=nullptr,*qualityDetail_=nullptr,*verifyDetail_=nullptr,*predDetail_=nullptr,*planSummary_=nullptr;
    QComboBox *phase_=nullptr,*objective_=nullptr;
    QLineEdit *filter_=nullptr;
    ForestChart *forest_=nullptr;
    BarChart *coverage_=nullptr;
    QJsonObject report_;
    qsizetype page_=0;
};
