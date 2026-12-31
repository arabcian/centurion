#pragma once
// Scenes tab: edit scenes (which saved profile each component uses), apply
// one, and pick the scenes for automatic AC / battery switching.
#include "scenes.h"
#include <QJsonObject>
#include <QWidget>

class MainWindow;
class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QTreeWidget;
class QLineEdit;
class QListWidget;
class QPushButton;

// Retains the session's scene activity whether the editor has been opened or not.
class SceneTabState : public QObject {
public:
    explicit SceneTabState(SceneEngine *engine);

private:
    friend class ScenesTab;
    struct StepEvent { QString time, id, scene, step, state, detail; };
    void updateLastApply(const QString &scene);
    SceneEngine *engine_;
    QList<StepEvent> history_;
    QString status_, lastApply_;
    QString rejected_;  // why nothing of the last apply ran
    const char *statusColor_ = nullptr;
    bool applying_ = false;
    // The last apply step by step, for the ring and its lists (Experimental). Empty: only lastApply_ says something.
    struct Step { QString name, state, outcome, detail; };  // detail: in full
    QList<Step> steps_;
    QString stepsHead_;
};

class QListWidgetItem;
class ScenesTab : public QWidget {
    Q_OBJECT
public:
    ScenesTab(MainWindow *win, SceneTabState *state);
    bool hasUnappliedChanges() const;
    void openScene(const QString &name);  ///< puts it in the editor, asking about unsaved edits first
    /// What a scene sets, in a few words ("Custom · RGB"); empty when nothing of note.
    static QString summary(const scenes::Scene &scene);
    /// What *Capture current* stores: the writable firmware attributes as they read now. `wmiUnread`: the
    /// GPU cTGP / boost values (WMI) were not read back this session, so they are missing. `unread`: every writable
    /// attribute without a usable value; 0 is none, the helpers refuse to write it.
    static QMap<QString, int> firmwareSnapshot(MainWindow *win, bool *wmiUnread = nullptr, QStringList *unread = nullptr);

protected:
    void showEvent(QShowEvent *e) override;

private:
    void colorList();
    void filterList();
    QLineEdit *sceneSearch_ = nullptr;
    quint64 editorRevision_ = 0;
    // One count per field that a capture fills later: a newer capture or an edit of the field makes the reading stale.
    quint64 fanBoostEdit_ = 0, fanTableEdit_ = 0, screenBrightEdit_ = 0;
    void reloadList(const QString &select = {});
    void select(const QString &name);
    void setEditor(const scenes::Scene &s);
    scenes::Scene fromEditor() const;
    void refreshTuningOptions(const scenes::Choice &keep);
    void fillOptions();          // option lists come from the other tabs' saved profiles
    void updateDirty();
    void updateFirmwareLabel();
    void updatePowerLabel();
    void reloadAuto();
    void storeAuto();
    void editRules();
    bool storeRules(scenes::Auto a, bool applyAc, QString *err);
    void rulesSaved();
    bool saveCurrent();
    void applyCurrent();
    void showPreview();
    void showExecutionLog();
    bool matchesDisk();
    void importSettings(const QString &path);
    void newScene(bool duplicate);
    void deleteScene();
    void captureFirmware();
    void captureDiscarded();
    void noteDeletedScene();
    void captureFanTable(const QString &note);
    void setStatus(const QString &msg, const char *color = nullptr);
    void syncActivity();
    void syncLastApply();

    MainWindow *win_;
    SceneEngine *eng_;
    SceneTabState *state_;
    QListWidget *list_;
    QWidget *editor_;
    QGroupBox *editorBox_ = nullptr;  // Classic: the framed editor with the scene's name
    QComboBox *profile_, *cpu_ = nullptr, *gpu_, *tuning_;
    QComboBox *fan_ = nullptr;
    QComboBox *lightProfile_ = nullptr, *lightBright_ = nullptr;  // only with a Spectrum keyboard
    QPushButton *fwSummary_;
    QLabel *fwLabel_;
    QLabel *gpuLabel_ = nullptr;
    QPushButton *fwCapture_, *fwClear_, *fanClear_ = nullptr;
    QLabel *fanTableLabel_ = nullptr;
    QVector<int> fanTable_;          // editor copy of the captured Custom-mode fan table
    void updateFanTableLabel();
    // Display / keyboard extras: each row only where the machine has the thing behind it.
    QComboBox *panelOd_ = nullptr, *kbdLevel_ = nullptr, *refresh_ = nullptr;
    QWidget *panelOdLabel_ = nullptr, *refreshLabel_ = nullptr;
    QLabel *zone4Label_ = nullptr;
    QPushButton *zone4Capture_ = nullptr, *zone4Clear_ = nullptr;
    QJsonObject zone4_;              // editor copy of the captured 4-zone state
    QList<double> rates_;            // refresh rates the panel offers now (centurion-display list)
    QJsonObject display_;            // the whole reply, for Scene options
    bool ratesAsked_ = false;  // a display query is in flight
    bool ratesRefreshPending_ = false;
    void updateZone4Label();
    void fillRefresh(double keep);
    void queryRates();
    void syncExtraRows();
    QLineEdit *command_;
    class QSpinBox *screenBright_ = nullptr;   // 0 = Unchanged, 1-100 %
    QWidget *screenBrightRow_ = nullptr, *screenBrightLabel_ = nullptr;
    void captureScreenBrightness();
    class QKeySequenceEdit *shortcut_;
    QLabel *shortcutNote_;
    QPushButton *shortcutConfigure_;
    void updateShortcutNote();
    QPushButton *save_, *preview_, *apply_, *dup_, *del_;
    QCheckBox *auto_;
    QCheckBox *resume_ = nullptr;
    QCheckBox *mangohud_ = nullptr;  // only where MangoHud is installed
    class QPushButton *pause_ = nullptr;
    QComboBox *onAc_, *onBattery_;
    QLabel *power_, *status_, *empty_;
    QLabel *rulesNote_ = nullptr;
    QPushButton *rules_ = nullptr;
    QWidget *shelf_ = nullptr;  // Experimental: the row of scene cards with its two arrows
    QLabel *lastApply_ = nullptr, *noApply_ = nullptr;
    // Experimental: the last apply as a ring with its counts, what went wrong, and what went through.
    class ApplyCard;
    ApplyCard *applyCard_ = nullptr;

    QJsonObject studio_;
    void editStudio();
    void healthReport();
    void decorateCard(QListWidgetItem *item, const scenes::Scene &scene);
    scenes::Scene loaded_;           // as last saved / loaded
    QMap<QString, int> firmware_;    // editor copy of the firmware snapshot
    bool filling_ = false;
};
