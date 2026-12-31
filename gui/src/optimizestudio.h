#pragma once
// The Experimental face of Optimize: four views (Settings, Autotune, Presets, History) on one frame that never
// moves. OptimizeTab keeps the rows, the presets and every operation; this page shows them, collects what the user
// wants as a plan (tuneplan.h) and asks the tab to write it. Nothing is written before the one key at the bottom.
#include "calibrationplan.h"
#include "effectwords.h"
#include "optimizetab.h"
#include "tunehistory.h"
#include "tuneplan.h"
#include "weightgraph.h"

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>

class BootAdvisor;
class CalibrationReportPage;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QStackedWidget;
class QTabBar;
class QTabWidget;
class QVBoxLayout;
namespace dials { class Ring; class GlyphTile; }
namespace knobs { class ChangeRow; class EventRow; class Heads; class List; class Row; struct Known; }
namespace optimizeparts { class Balance; class Bar; class Segments; class ShortKey; class Trio; }
namespace tunerail { class Side; }

namespace optimizestudio {

enum class View { Settings, Autotune, Presets, History };

class Page final : public QWidget {
    Q_OBJECT
public:
    /// Controls of the tab that stand on this page.
    struct Loan { QPushButton *calibration, *inspect, *import, *weights, *back, *forward; };
    /// `pages`: the tab widget that holds what is no list of settings (game launch, boot options, calibration).
    Page(OptimizeTab *tab, QTabWidget *pages, const Loan &loan);
    ~Page() override;

    // Called by the tab.
    void rowsReplaced();                      ///< buildRows made new rows
    void buildEditors(int section);           ///< gives the rows of one section their editors
    void rowChanged(OptimizeTab::Row &r);     ///< its value, its editor or what covers it
    void edited(OptimizeTab::Row &r);         ///< the user turned its editor
    void stage(const QString &key, const QString &value);  ///< puts a value in the editor, to be applied later
    void refreshed();                         ///< a readback, the end of an operation, the lock
    void setTrial(const QJsonObject &trial);  ///< {"id", "deadline_ms"} of a running trial, or empty
    void bringTriedBack();                    ///< after a readback: the values of a trial that was taken back wait in the editors again
    void say(const QString &text, const char *tone, int ms);
    void showReport(const QJsonObject &report);
    void autotuneFailed(const QString &why);
    void optionsChanged() { updateSoon(); }   ///< the weights of a goal were edited
    bool reveal(const QString &key);          ///< shows a setting of this page and gives its editor the focus
    void openSettings(int page);              ///< development aid: the group or page with that number
    QJsonObject place() const;                ///< what is open here, for the way back to it; empty while there are no rows
    void openPlace(const QJsonObject &place);
    void openVerification();                  ///< the calibration page with the verification results
    tunerefusal::Words wording() const;
    void keepResults(const QJsonObject &request, const QJsonObject &reply);  ///< what did not stand after an operation, for the panel at the right
    void pointToResults(const QString &op, bool ok);  ///< adds the way to them to what the bar says
    void showChecked(const QJsonObject &reply);  ///< what the helper says of the waiting values before they are written
    /// Asks for the risky ones of these values in the panel at the right, as if they waited in the editors.
    void askToTry(const QList<tuneplan::Target> &targets, const QString &preset);
    void setDrift(const QStringList &keys, const QString &culprits);
    bool applyNamed(const QString &name, bool confirmRisk);    ///< writes a preset asked for elsewhere, such as in the tray
    void openPreset(const QString &name);
    void launchChanged();                     ///< the launch page's values were edited
    /// One row of the launch page: a control made by the tab. `state`: a label the tab keeps, shown beside the list.
    struct LaunchRow { QString section, title; QWidget *editor; QString help, brief; QLabel *state; };
    QWidget *launchList(const QList<LaunchRow> &rows);
    void setFieldSwitches(QWidget *compare, QWidget *record);  ///< the A/B switches, built with the launch page
    /// The page of one System tools home inside `holder`: its rows, its own bar.
    void fillHome(const QString &home, QWidget *holder);
    static QString goalName(const QString &id);
    /// A question whose answer names what it does. Closing the window is "no".
    static bool ask(QWidget *parent, const QString &title, const QString &text, const QString &yes, bool danger = false);

protected:
    void resizeEvent(QResizeEvent *e) override;
    void showEvent(QShowEvent *e) override;

private:
    using Row = OptimizeTab::Row;
    enum class Level { Essential, Changed, All };
    struct Shown { tuneplan::Plan plan; QList<tuneplan::Change> changes; tuneplan::System system; QStringList missing; };

    // Frame
    QWidget *buildBand();
    QWidget *buildTabRow();
    QWidget *panel(QWidget *content, int margin = 8);
    void setView(View view);
    void arrange();
    void fitSub();                      ///< the line under the name of what is active, as long as there is room
    void showSide(QWidget *from);
    void update_();                      ///< everything that depends on rows, plans or the state
    void updateSoon();
    void updateBand();
    void updateBars();
    void updateBalance(const Shown &shown);

    // Rows and values
    QString title(const Row &r) const;
    QString brief(const Row &r) const;
    QString titleOf(const QString &key) const;
    QString shown(const Row &r, const QString &raw) const;
    QString shownOf(const QString &key, const QJsonValue &value) const;
    static QString text(const QJsonValue &v);
    QJsonValue typed(const Row &r, const QString &raw) const;
    QString stockOf(const Row &r) const;
    bool pending(const Row &r) const;
    bool away(const Row &r) const;       ///< not at its stock value, or held by Centurion
    knobs::Known known(const QString &key, const QString &value, const QString &stock) const;
    bool strong(const QString &key) const;
    void unstage(const QString &key);
    void undoRow(const QString &key);
    QList<tuneplan::Shadow> families() const { return tuneplan::families(tab_->shadows_, tab_->refines_); }

    // Plans
    tuneplan::System system(bool whole) const;
    tuneplan::Plan rowsPlan(const QString &home) const;
    /// The values from before record `index` of the history, with what "mixed" stood for: each device's own value.
    tuneplan::Plan planBefore(int index) const;
    tuneplan::Plan viewPlan() const;
    Shown resolve(const tuneplan::Plan &plan) const;
    Shown resolve(const tuneplan::Plan &plan, const tuneplan::Plan &deciding) const;  ///< `deciding`: the plan whose settings cover others
    void act();                          ///< the primary key
    void actSide(int which);
    /// What the right panel shows instead of the subject of the view.
    enum class Panel { View, Results, Risk };
    struct Risk { Shown shown; QSet<QString> ticked; std::function<void()> go; bool ownPlan = false; } risk_;
    void setPanel(Panel panel);
    void showResults(const QString &title, const QString &note, const QList<QJsonObject> &rows);
    void fillResults();
    void failures(QVBoxLayout *to, const QList<QJsonObject> &rows);
    void askRisk(const Shown &shown, bool ownPlan, std::function<void()> go);  ///< `go`: once every critical one is ticked
    void fillRisk();
    QString riskText(const Row &r) const;
    int level(const QString &key) const;
    void openSetting(const QString &key);
    void take(const tunerefusal::Way &way);
    void checkNow();
    int presetMissing() const;           ///< settings the running preset has and this computer did not take
    QWidget *panelHost() const;          ///< what the panel stands beside: this page or a page of System tools
    void write(const Shown &shown, bool trial, const QString &home = {});
    void written(const QJsonObject &reply, const Shown &shown, bool tried);
    void whenUnlocked(std::function<void()> then);
    void decideTrial(bool keep);
    void undoLast();
    /// `origin`: what the proposal the values come from says of itself.
    void stagePlan(const tuneplan::Plan &plan, const QString &from, const QJsonObject &origin = {});
    void discard(const QString &home = {});
    QJsonObject leftOut(const QString &key, const QJsonValue &value) const;
    void save(const Shown &shown);
    void saveDraft();
    QHash<QString, QString> draftValues() const;
    void bringDraftBack();
    void saveLaunch();
    void editInSettings();
    QJsonObject question(const Shown &shown) const;
    bool calibrating() const;
    int pendingCount(const QString &home = {}) const;
    void link(const QString &to);
    static QByteArray identity(const Shown &shown);
    static QString ago(qint64 when);
    QString blocked(const Shown &shown, bool trial) const;  ///< why the primary key is off, in words

    void buildShownHomes();
    void arrangeHome(const QString &home);

    // Forecast
    bool seen() const;
    void forecastSoon();
    void forecastNow();

    // Settings
    QWidget *buildSettings();
    void fillGroups();
    void listRows(bool keep);
    /// What the list shows: a caption and its keys, and how many settings stay out of it, by reason.
    struct Listing { QList<std::pair<QString, QStringList>> parts; int left = 0, absent = 0, elsewhere = 0; };
    Listing searched(const QString &query) const;
    Listing changedSettings() const;
    Listing groupSettings() const;
    QList<QWidget *> remarks(const QString &query, const Listing &listing);
    static QString driftedCaption();
    void setLevel(Level level);
    void choose(const QString &key, bool pressed);
    void about();
    struct Tally { bool searching = false, all = false; int there = 0, changed = 0, waiting = 0; };  ///< `all`: no group is open
    Tally tally() const;
    QString aboutPrint(const Row *r, const Tally &t, const Shown &shownPlan, const QStringList &proposal) const;
    void aboutGroup(const Tally &t, const Shown &shownPlan);
    void aboutHelp(const Row &r, const QString &wanted);
    void aboutMeasured(const Row &r, const QString &wanted, const QString &stock);
    void aboutAdvice(const Row &r, const QString &wanted);
    void aboutOrigin(const Row &r, const QString &wanted, const QString &stock);
    void aboutParts(const QStringList &parts);
    void aboutPresets(const Row &r);
    void aboutFiles(const Row &r);
    void aboutBack(const Row &r, const QString &wanted, const QString &stock);
    void aboutWeights(const Row &r);     ///< the bars of one setting, and what they come to under the weights of the goal
    void aboutWaiting(QVBoxLayout *to, const Shown &waiting, const QString &title);  ///< the same for all waiting changes, each effect by the name of its setting
    weightgraph::Estimate guess(const Row &r, const QString &value) const;
    void readAgain();                    ///< the link that reads every value again
    void openPage(int index);
    int pageCount() const;
    void buildPages();                   ///< game launch, boot options and the calibration report, and the panel beside them
    bool launchOpen() const;             ///< the game launch page is the open one
    BootAdvisor *bootPage();             ///< built when it is first looked at
    void showPage();                     ///< what the panel says about the open page

    // Autotune
    QWidget *buildAutotune();
    void fillGoals();
    void fillReport();
    /// The report, weighed against what this computer has now.
    struct Proposal {
        Shown all;
        QJsonObject values;
        QJsonArray excluded;
        QHash<QString, QString> source;  ///< by key: what decided it
        QStringList placed;              ///< right already
        int byMeasurement = 0, byEstimate = 0, proposed = 0;
        QHash<QString, QJsonObject> decided, unneeded;
        bool measured(const QString &key) const { const QString s = source.value(key); return s == QLatin1String("measured") || s == QLatin1String("joint"); }
        bool estimated(const QString &key) const { return source.value(key) == QLatin1String("researched"); }
    };
    Proposal proposal() const;
    QString proposalPrint(const Proposal &p) const;
    void tellWeights();
    void tellProposal(const Proposal &p);
    void reportTouched();
    knobs::ChangeRow *changeRow(const Proposal &p, const tuneplan::Change &c);
    knobs::ChangeRow *offered(const Proposal &p, const Row &r, const QString &to, const QString &why, const QJsonObject &effects);
    QWidget *passage(const QString &id, const QStringList &lines);
    bool part(QList<QWidget *> &order, const QString &id, const QString &name, int count, bool Page::*flag);
    QString settingLine(const QString &key, const QString &value, const QString &why) const;
    void addDetails(QList<QWidget *> &order, const Proposal &p);
    QSet<QString> addByHand(QList<QWidget *> &order, const Proposal &p);
    QSet<QString> addUnneeded(QList<QWidget *> &order, const Proposal &p, const QSet<QString> &advised);
    void addWeighed(QList<QWidget *> &order, const Proposal &p, const QSet<QString> &told);
    void aboutReport();
    QString flip(const QString &key, const QString &said) const;
    QString launchBoost() const;
    tuneplan::Plan reportPlan(bool everything = false, QJsonArray *excluded = nullptr) const;
    void chooseGoal(const QString &goal);
    void keepChoices();                  ///< what was switched on and off stays with its goal
    bool working() const { return tab_->autoRunning_ && tab_->autoWorking_ == goal_; }
    void openEvidence(int which);
    bool isTaken(const tuneplan::Change &c) const;
    QJsonObject reportValues() const;    ///< of the chosen balance
    QString reason(const QString &key) const;
    QStringList proposalWords(const QString &key) const;
    void fillMeasurements();
    void aboutMeasurements();
    void showCalibration();              ///< what the panel says beside the calibration report
    const QJsonObject &signature() const;
    void askNeed();                      ///< which groups lack data: asks the calibration, once per state of its data
    QString needNote() const;

    // Presets
    QWidget *buildPresets();
    void fillPresets();
    void fillPreset();
    void aboutPreset();
    tuneplan::Plan presetPlan(const QString &name, bool editing = false) const;
    QString proof(const QString &name, const QJsonObject &preset, QString *title, const char **tone) const;
    void withPreset(const std::function<void()> &then);
    void copyPreset();
    void setBoot(bool on);
    void removePreset();
    QStringList scenesUsing(const QString &name) const;

    // History
    QWidget *buildHistory();
    void loadHistory();
    void fillHistory(bool force = false);
    void aboutRecord();
    void bringBack();
    QString recordTitle(const tunehistory::Record &r) const;
    QString recordTag(const tunehistory::Record &r) const;

    OptimizeTab *tab_;
    QTabWidget *pages_;
    View view_ = View::Settings;
    QTimer updateTimer_, forecastTimer_, sayTimer_, trialTimer_, draftTimer_;

    dials::Ring *ring_ = nullptr;
    QLabel *head_ = nullptr, *sub_ = nullptr;
    QString subTip_;                    ///< who changed it, where another program did
    QString subText_;                   ///< all of the line, before it is made to fit
    optimizeparts::Balance *balance_ = nullptr;
    optimizeparts::ShortKey *undo_ = nullptr, *stock_ = nullptr, *details_ = nullptr;
    optimizeparts::Trio *band_ = nullptr;
    QLineEdit *search_ = nullptr;
    QTabBar *tabs_ = nullptr;
    QStackedWidget *slot_ = nullptr;     ///< at the right of the tabs, one part per view
    optimizeparts::Segments *levels_ = nullptr;
    QWidget *leftPanel_ = nullptr, *middlePanel_ = nullptr, *rightPanel_ = nullptr;
    QStackedWidget *left_ = nullptr, *middle_ = nullptr, *right_ = nullptr;
    QVBoxLayout *rightLayout_ = nullptr;
    optimizeparts::Bar *bar_ = nullptr;
    QHash<QString, optimizeparts::Bar *> homeBars_;
    QHash<QString, knobs::List *> homeLists_;
    QHash<QString, knobs::Heads *> homeHeads_;
    QPointer<QWidget> popup_;

    // Settings
    tunerail::Side *groups_ = nullptr;
    knobs::Heads *heads_ = nullptr;
    knobs::List *list_ = nullptr;
    QWidget *settings_ = nullptr;
    QVBoxLayout *about_ = nullptr;
    QWidget *wireless_ = nullptr;        ///< the master switch of Wi-Fi and Bluetooth power management
    bool longHelp_ = false;
    bool absentShown_ = false;           ///< the settings this computer does not have stand in the list too
    QString group_, chosen_, aboutSignature_;
    int page_ = -1;                      ///< of pages_, instead of the list
    Level level_ = Level::Essential, plainLevel_ = Level::Essential;
    QSet<QString> listed_;
    QHash<QString, knobs::Row *> rows_;
    QHash<QString, QString> refused_;    ///< key -> why the last write did not take it
    // The panel at the right, when it does not show the subject of the view
    Panel panel_ = Panel::View;
    QWidget *resultSide_ = nullptr, *riskSide_ = nullptr;
    QVBoxLayout *resultAbout_ = nullptr, *riskAbout_ = nullptr;
    QList<QJsonObject> results_;         ///< of the last operation that left something out
    QString resultTitle_, resultNote_, resultPreset_;
    std::pair<QString, std::function<void()>> resultGo_;  ///< another way to end it, with its name
    // What the helper says of the waiting values
    QHash<QString, QJsonObject> checked_;
    QTimer checkTimer_;
    QPointer<QProcess> checking_;
    QByteArray checkedFor_;
    bool askAfter_ = false;              ///< the running write was asked for elsewhere: ask here for what it left out
    QStringList drift_;
    QString culprits_;
    QString editing_;                    ///< the preset whose values were put in the editors
    QString said_;
    const char *saidTone_ = nullptr;
    int draft_ = -1;                     ///< changes waiting since the last run of the program; -1: not looked yet

    // Forecast
    struct Forecast {
        enum State { Idle, Working, Ready, NotCalibrated, Failed } state = Idle;
        effectwords::Effects now, then, change;
        QStringList unknown;
        QByteArray key;                  ///< the question these numbers answer
    } forecast_;
    QHash<QString, QHash<QString, effectwords::Effects>> table_;
    QHash<QString, QString> owner_;      ///< setting -> the model row that stands for several of them
    QByteArray tableKey_, failedKey_;
    int measuredRows_ = 0;
    QString measuredKernel_;
    QPointer<QProcess> asking_;

    // Autotune
    tunerail::Side *goals_ = nullptr;
    dials::GlyphTile *reportTile_ = nullptr;
    QLabel *reportTitle_ = nullptr, *reportCount_ = nullptr, *reportLine_ = nullptr;
    optimizeparts::ShortKey *again_ = nullptr;
    knobs::Heads *reportHeads_ = nullptr;
    knobs::List *reportList_ = nullptr;
    QVBoxLayout *reportAbout_ = nullptr;
    QLabel *reportNote_ = nullptr;
    QWidget *options_ = nullptr, *measurements_ = nullptr, *pagesHost_ = nullptr;
    QWidget *reportSide_ = nullptr, *gamesSide_ = nullptr, *pageSide_ = nullptr;  // beside the calibration, the games, the other pages
    QLabel *calibrationRuns_ = nullptr, *calibrationAsk_ = nullptr, *calibrationTells_ = nullptr, *gamesCount_ = nullptr;
    QVBoxLayout *calibrationFoot_ = nullptr;
    QPointer<CalibrationReportPage> calibrationReport_;
    knobs::List *gamesList_ = nullptr;
    QVBoxLayout *fieldSlot_ = nullptr;
    // Game launch and boot options
    struct Launch { QPointer<knobs::Row> row; QString title, help; QPointer<QLabel> state; };
    QList<Launch> launch_;
    int launchChosen_ = -1;
    QVBoxLayout *pageAbout_ = nullptr;
    QString pageSignature_;
    QPointer<BootAdvisor> bootSeen_;
    Loan loan_;
    mutable QJsonObject signature_;
    mutable qint64 signatureStamp_ = -1;
    /// `request`: what Explore… asks again, after a quick search. `options`: what the search was told. Then what the user chose.
    /// `offers`: the values it names beside its own plan; `picked`: those the user added to it.
    struct Report { QJsonObject d; qint64 when = 0; QJsonObject request, options; QHash<QString, bool> taken; int balance = -1;
                    QHash<QString, QString> offers, picked; };
    QHash<QString, Report> reports_;     ///< by goal
    Report report_;
    int reportIssues_ = 0;               ///< values of the proposal this computer cannot take
    calibrationplan::Plan need_;         ///< invalid: not known (yet)
    qint64 needStamp_ = -1;
    QString goal_, reportSignature_, reportSideSignature_;
    int evidence_ = 0;                   ///< 1: the calibration, 2: the game measurements, instead of the proposal
    int balanceIndex_ = -1;              ///< -1: the proposal itself, else an index of its alternatives
    QHash<QString, bool> taken_;
    QHash<QString, QString> picked_;     ///< setting -> the value added to the proposal
    QLabel *weightsNote_ = nullptr, *optionsNote_ = nullptr;
    QHash<QString, knobs::ChangeRow *> reportRows_;
    QString reportChosen_;
    bool openPlaced_ = false, openLeft_ = false, openClose_ = false, openByHand_ = false, openUnneeded_ = false, openWeighed_ = false;

    // Presets
    tunerail::Side *presetKeys_ = nullptr;
    QString presetLine_;
    optimizeparts::Segments *against_ = nullptr;
    knobs::Heads *presetHeads_ = nullptr;
    knobs::List *presetList_ = nullptr;
    QVBoxLayout *presetAbout_ = nullptr;
    QString preset_, presetSignature_, presetSideSignature_, presetKeysSignature_;

    // History
    tunerail::Side *authors_ = nullptr;
    optimizeparts::ShortKey *technical_ = nullptr;
    knobs::Heads *historyHeads_ = nullptr;
    knobs::List *historyList_ = nullptr;
    QVBoxLayout *recordAbout_ = nullptr;
    QList<tunehistory::Record> history_;
    qint64 historyStamp_ = -1, verifyStamp_ = -1;
    tunehistory::Who author_ = tunehistory::Who::All;
    int record_ = -1;                    ///< of history_
    QString historySignature_, recordSignature_;

    // A running trial
    QString trial_;
    qint64 trialDeadline_ = 0;
    int trialCount_ = 0;
    QList<tuneplan::Change> trialChanges_;  ///< what goes back when it ends without an answer
    int trialStays_ = 0;                 ///< written with it and not part of it
    bool deciding_ = false;
    std::optional<tuneplan::Plan> takenBack_;  ///< waits for the readback: until then the rows hold the tried values
    std::optional<tuneplan::Plan> trialPlan_;  ///< what goes back into the editors when it is taken back

};

}  // namespace optimizestudio
