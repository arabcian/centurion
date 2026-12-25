#pragma once
// Health → Problems → Investigations: on-demand H01–H18 reports (advanceddiagnostics), the incident notebook
// (H17) and guided triage (H18). Nothing runs until a button is pressed; every source is read-only.
#include "advanceddiagnostics.h"
#include "diagreport.h"
#include "healthcenter.h"

#include <QHash>
#include <QJsonObject>
#include <QWidget>

#include <functional>

class DiagReportView;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTextBrowser;
class QTreeWidget;

namespace healthboard { class Deck; }

namespace investigations {
/// The health-reader operations a report needs ("boots", "diagnostics", "nvme_deep").
QStringList opsFor(const QString &code);
/// Builds report `code` from the fetched operations (op → reply).
diag::Report reportFor(const QString &code, const QHash<QString, QJsonObject> &data);
/// Runs `ops` one after the other through health-reader; replies that failed are left out.
void fetch(QObject *ctx, const QStringList &ops, std::function<void(QHash<QString, QJsonObject>, QStringList failed)> done);
}

class AdvancedHealthPage : public QWidget {
    Q_OBJECT
public:
    explicit AdvancedHealthPage(QWidget *parent = nullptr);
    /// Guided triage for a category ("gpu", "storage" …): selects it and runs it (read-only).
    void startTriage(const QString &category);
    /// Selects one Health Center check by its code; the user runs it.
    void showCheck(healthcenter::Section section, const QString &code);
    /// Names the "Look next" links ("page:sleep", "tool:USB"); empty hides a link this system lacks.
    void setTargetLabel(std::function<QString(const QString &)> label) { targetLabel_ = std::move(label); }

Q_SIGNALS:
    /// A "Look next" link: a Health page or System tool (toolcatalog::relatedFor).
    void openTarget(const QString &target);
    /// A finding about boots was clicked (see DiagReportView::showBoots).
    void showBoots(const QStringList &bootIds, const QString &why);

private:
    void showRelated(const QStringList &targets);
    void updateMode();
    void markSymptom(int index);
    void run();
    void present(const QString &code, const QString &category, const QHash<QString, QJsonObject> &data,
                 const QStringList &failed, const diag::Report &report);
    void activeGpuQuery();
    void refreshIncidents();
    void selectIncident();
    void filterIncidents();
    void stashIncidentDraft();
    void updateDraftInfo();
    struct IncidentDraft { QString note, status; };
    QHash<QString, IncidentDraft> drafts_;
    QString loadedIncident_;
    IncidentDraft originalIncident_;
    QLineEdit *incidentSearch_;
    QLabel *incidentCount_, *draftInfo_;
    void saveNote();
    /// Health Center (features 45, 47, 54): the action of the selected check, and saved presets.
    void hcAction();
    QString presetSeed_;
    void refreshPresets();
    void newPreset();
    /// Features 46 / 50: the selected incident as a report in the report view (with preview and masking on export).
    void openIncidentReport();
    void setBusy(bool busy);
    void populateChecks(const QString &preferred = {});
    QComboBox *section_;
    QWidget *symptoms_ = nullptr;         // Classic: the page of symptoms, which a report replaces
    healthboard::Deck *deck_ = nullptr;  // Experimental: the symptoms over the report
    int symptom_ = -1;
    bool incidentReport_ = false;
    QPushButton *hcAction_, *newPreset_, *deletePreset_, *incidentReportButton_;
    void updateStoreInfo(int used = -1);
    void populateIncidents(const QList<advanceddiagnostics::Incident> &list, int storedNotes);
    quint64 incidentGeneration_ = 0, incidentReportGeneration_ = 0;
    /// Marks the selected incidents (or the current incident's whole family) reviewed.
    void markReviewed(bool family);
    QLabel *storeInfo_;
    bool busy_ = false;
    QComboBox *feature_, *category_, *incidentStatus_, *incidentFilter_;
    QPushButton *scan_, *gpuQuery_, *save_;
    QLabel *message_;
    QStackedWidget *stack_;
    DiagReportView *view_;
    QWidget *incidentPage_;
    QTreeWidget *incidents_;
    QTextBrowser *incidentInfo_;
    QPlainTextEdit *note_;
    QJsonObject lastEvidence_;
    QPushButton *related_ = nullptr;
    QPushButton *allSymptoms_ = nullptr;
    std::function<QString(const QString &)> targetLabel_;
};
