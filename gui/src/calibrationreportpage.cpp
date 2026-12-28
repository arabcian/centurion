#include "decisionmargins.h"
#include "calibrationreportpage.h"
#include "abcoverage.h"
#include "consolelog.h"
#include "calibrationreportmodel.h"
#include "calibrationcharts.h"
#include "charts.h"
#include "pageparts.h"
#include "simulationguard.h"
#include "theme.h"
#include <QDateTime>
#include <QComboBox>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace {
/// Experimental: the cells begin where the names over them do, selected or not.
const auto CELLS=QStringLiteral("QAbstractItemView::item, QAbstractItemView::item:selected { border: 0px solid transparent; padding: 1px 5px; }");
QTableWidget *table(const QStringList &columns,QWidget *parent=nullptr) {
    auto *t=new QTableWidget(0,columns.size(),parent);
    t->setHorizontalHeaderLabels(columns);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->verticalHeader()->hide();
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    t->horizontalHeader()->setStretchLastSection(true);
    if(theme::experimentalEnabled()) {
        t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);  // whole column names
        t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
        t->setStyleSheet(CELLS);
        t->setShowGrid(false);t->setAlternatingRowColors(true);
    }
    return t;
}
void append(QTableWidget *table,const QStringList &cells) {
    const int row=table->rowCount();table->insertRow(row);
    for(int c=0;c<cells.size();++c)table->setItem(row,c,new QTableWidgetItem(cells[c]));
}
QPlainTextEdit *readOnly(QWidget *p=nullptr) {
    auto *edit=new QPlainTextEdit(p);edit->setReadOnly(true);return edit;
}
QWidget *page(QTabWidget *tabs,const QString &title,QVBoxLayout *&layout) {
    auto *p=new QWidget(tabs);layout=new QVBoxLayout(p);tabs->addTab(p,title);return p;
}
/// Equal columns over the whole width; the ones in `whole` keep their content's width.
void spread(QTableWidget *t,const QList<int> &whole={}) {
    auto *header=t->horizontalHeader();
    header->setStretchLastSection(false);
    header->ensurePolished();
    header->setMinimumSectionSize(header->fontMetrics().horizontalAdvance(QStringLiteral("-0.81917, 0.027232"))+2*theme::GAP_S);  // an interval fits
    for(int c=0;c<t->columnCount();++c)header->setSectionResizeMode(c,whole.contains(c)?QHeaderView::ResizeToContents:QHeaderView::Stretch);
}
/// Experimental: a value as words, without the brackets and quotes of its file.
QString words(const QJsonValue &v) {
    QStringList parts;
    if(v.isObject()){const auto o=v.toObject();for(auto it=o.begin();it!=o.end();++it)parts<<it.key()+QLatin1Char(' ')+words(it.value());return parts.join(QStringLiteral(" · "));}
    if(v.isArray()){for(const auto &x:v.toArray())parts<<words(x);return parts.isEmpty()?QStringLiteral("—"):parts.join(QStringLiteral(", "));}
    return v.isDouble()?QString::number(v.toDouble(),'g',5):v.isNull()?QStringLiteral("—"):v.toVariant().toString();
}
QString compact(const QJsonValue &v) {
    if(theme::experimentalEnabled())return words(v);
    if(v.isObject())return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Indented)).trimmed();
    if(v.isArray())return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return v.toVariant().toString();
}
}
bool CalibrationReportPage::hasHeightForWidth() const { return !theme::experimentalEnabled() && QWidget::hasHeightForWidth(); }
QSize CalibrationReportPage::sizeHint() const {
    const QSize full=QWidget::sizeHint();
    return theme::experimentalEnabled()?QSize(full.width(),minimumHeight()):full;
}
static QString phaseName(const QString &key) {
    if(!theme::experimentalEnabled())return key;
    if(key=="idle")return CalibrationReportPage::tr("Idle");
    if(key=="load")return CalibrationReportPage::tr("Load");
    if(key=="io")return CalibrationReportPage::tr("Storage");
    if(key=="dev")return CalibrationReportPage::tr("Devices");
    return key;
}
static QString objectiveName(const QString &key) {
    if(key=="latency")return CalibrationReportPage::tr("Latency");
    if(key=="throughput")return CalibrationReportPage::tr("Throughput");
    if(key=="power")return CalibrationReportPage::tr("Power");
    if(key=="memory")return CalibrationReportPage::tr("Memory");
    return key;
}
static QString goalName(const QString &key) {
    if(key=="gaming")return CalibrationReportPage::tr("Gaming");
    if(key=="desktop")return CalibrationReportPage::tr("Desktop");
    if(key=="throughput")return CalibrationReportPage::tr("Throughput");
    if(key=="powersave")return CalibrationReportPage::tr("Power saving");
    return CalibrationReportPage::tr("Your weights");
}
static void addPhases(QComboBox *box) {
    for(const auto &s:{QStringLiteral("idle"),QStringLiteral("load"),QStringLiteral("io"),QStringLiteral("dev")})box->addItem(phaseName(s),s);
}
CalibrationReportPage::CalibrationReportPage(QWidget *parent,QString program,TakeBack takeBack):QWidget(parent),program_(std::move(program)),takeBack_(std::move(takeBack)) {
    auto *root=new QVBoxLayout(this);
    auto *bar=new QHBoxLayout;root->addLayout(bar);
    refresh_=new QPushButton(tr("Refresh model"));bar->addWidget(refresh_);
    planButton_=new QPushButton(tr("Inspect current plan"));bar->addWidget(planButton_);
    status_=new QLabel;
    status_->setText(tr("Preparing read-only report…"));status_->setObjectName("calibrationReportStatus");status_->setWordWrap(true);bar->addWidget(status_,1);
    auto *tabs=new QTabWidget;tabs_=tabs;root->addWidget(tabs,1);
    QVBoxLayout *layout=nullptr;
    page(tabs,tr("Model quality"),layout);
    auto *hint=new QLabel(tr("Historical calibration, phase reference context; LOO leaves out a run, LOSO leaves out an entire session. Missing values are not zero."));hint->setWordWrap(true);layout->addWidget(hint);
    models_=table({tr("Phase"),tr("Objective"),tr("Fitted rows"),tr("LOO R²"),tr("LOO 90% coverage"),tr("LOSO R²"),tr("LOSO 90% coverage"),tr("Uncertainty ×")});
    models_->setObjectName("calibrationModelTable");
    layout->addWidget(models_,2);overview_=readOnly();layout->addWidget(overview_,1);

    page(tabs,tr("LOSO coverage"),layout);
    hint=new QLabel(tr("Observed LOO and LOSO 90% interval coverage; nominal coverage is 90%. Unavailable results are omitted."));hint->setWordWrap(true);layout->addWidget(hint);
    coverage_=new BarChart;auto *coverageScroll=new QScrollArea;coverageScroll->setWidgetResizable(true);coverageScroll->setWidget(coverage_);layout->addWidget(coverageScroll,1);

    page(tabs,tr("Effects"),layout);
    hint=new QLabel(tr("Posterior 90% intervals in model log-ratio units (+ is better); not ABBA confidence intervals. Seen is a phase-reference diagnostic without goal-specific hysteresis."));hint->setWordWrap(true);layout->addWidget(hint);
    auto *filters=new QHBoxLayout;layout->addLayout(filters);
    phase_=new QComboBox;addPhases(phase_);
    objective_=new QComboBox;objective_->addItems({tr("Latency"),tr("Throughput"),tr("Power"),tr("Memory")});
    filter_=new QLineEdit;filter_->setPlaceholderText(tr("Filter setting or value"));filter_->setClearButtonEnabled(true);
    filters->addWidget(phase_);filters->addWidget(objective_);filters->addWidget(filter_,1);
    previous_=new QPushButton(tr("Previous"));next_=new QPushButton(tr("Next"));pageLabel_=new QLabel;filters->addWidget(previous_);filters->addWidget(pageLabel_);filters->addWidget(next_);
    forest_=new ForestChart;forest_->setAccessibleName(tr("Effects"));auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setWidget(forest_);layout->addWidget(scroll,2);
    effects_=table({tr("Setting"),tr("Reference"),tr("Value"),tr("Mean"),tr("90% lower"),tr("90% upper"),tr("Seen"),tr("Seen z / threshold"),tr("Safety")});
    effects_->setObjectName("calibrationEffectsTable");layout->addWidget(effects_,1);
    const auto reset=[this]{page_=0;displayEffects();};
    connect(phase_,&QComboBox::currentIndexChanged,this,reset);connect(objective_,&QComboBox::currentIndexChanged,this,reset);connect(filter_,&QLineEdit::textChanged,this,reset);
    connect(previous_,&QPushButton::clicked,this,[this]{if(page_>0)--page_;displayEffects();});
    connect(next_,&QPushButton::clicked,this,[this]{++page_;displayEffects();});

    page(tabs,tr("Interactions"),layout);
    hint=new QLabel(tr("Strongest modelled pair and triple effects; equal objective weights at the phase reference."));hint->setWordWrap(true);layout->addWidget(hint);
    interactions_=table({tr("Phase"),tr("Combination"),tr("Type"),tr("Mean"),tr("90% lower"),tr("90% upper")});layout->addWidget(interactions_,1);

    page(tabs,tr("Quality history"),layout);
    quality_=table({tr("Session"),tr("Phase"),tr("Runs"),tr("Reference runs"),tr("Weak"),tr("Dropped"),tr("Refused"),tr("Ended early")});layout->addWidget(quality_,2);
    qualityDetail_=readOnly();layout->addWidget(qualityDetail_,1);

    page(tabs,tr("Baseline drift"),layout);
    hint=new QLabel(tr("Reference-run median per session in the metric's own unit, with its robust SD; and each session's relative run noise. Historical sessions only; a gap is a session without that value."));hint->setWordWrap(true);layout->addWidget(hint);
    auto *drift=new QHBoxLayout;layout->addLayout(drift);
    baselinePhase_=new QComboBox;baselinePhase_->setObjectName("calibrationBaselinePhase");
    addPhases(baselinePhase_);
    baselineMetric_=new QComboBox;baselineMetric_->setObjectName("calibrationBaselineMetric");
    noiseObjective_=new QComboBox;noiseObjective_->addItems({tr("Latency"),tr("Throughput"),tr("Power"),tr("Memory")});
    for(QComboBox *box:{baselinePhase_,baselineMetric_,noiseObjective_}){box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);box->setMinimumContentsLength(12);}  // side by side in 900 px too
    drift->addWidget(baselinePhase_);drift->addWidget(baselineMetric_,1);drift->addWidget(noiseObjective_,1);
    auto *charts=new QHBoxLayout;layout->addLayout(charts,2);
    baselineChart_=new LineChart;baselineChart_->setObjectName("calibrationBaselineChart");baselineChart_->setAccessibleName(tr("Reference median"));
    noiseChart_=new LineChart;noiseChart_->setObjectName("calibrationNoiseChart");noiseChart_->setAccessibleName(tr("Run noise"));
    charts->addWidget(baselineChart_,1);charts->addWidget(noiseChart_,1);
    baselines_=table({tr("Time"),tr("Session"),tr("Median"),tr("Robust SD"),tr("Power source"),tr("Context"),tr("Shift recorded")});
    baselines_->setObjectName("calibrationBaselineTable");layout->addWidget(baselines_,1);
    connect(baselinePhase_,&QComboBox::currentIndexChanged,this,[this]{baselineMetric_->clear();displayBaselines();});
    connect(baselineMetric_,&QComboBox::currentIndexChanged,this,[this]{displayBaselines();});
    connect(noiseObjective_,&QComboBox::currentIndexChanged,this,[this]{displayBaselines();});
    verifyPage_=page(tabs,tr("Verify history"),layout);
    hint=new QLabel(tr("Historical measurements only: a completed test is not an Apply authorization. Intervals are in model utility units, not FPS."));hint->setWordWrap(true);layout->addWidget(hint);
    verifyRefresh_=new QPushButton(tr("Refresh verification history"));layout->addWidget(verifyRefresh_,0,Qt::AlignLeft);
    verify_=table({tr("Time"),tr("Preset"),tr("Goal"),tr("Phase"),tr("Rounds"),tr("Gain / SE"),tr("Decision interval"),tr("Complete"),tr("Restored"),tr("Passed")});
    verify_->setObjectName("calibrationVerifyTable");layout->addWidget(verify_,2);
    verifyDetail_=readOnly();verifyDetail_->setObjectName("calibrationVerifyResult");layout->addWidget(verifyDetail_,1);
    verifyObjectives_=table({tr("Objective"),tr("Mean"),tr("Standard error"),tr("CI lower"),tr("CI upper"),tr("Confidence level"),tr("Complete blocks")});
    verifyObjectives_->setObjectName("calibrationVerifyObjectives");layout->addWidget(verifyObjectives_,1);
    connect(verifyRefresh_,&QPushButton::clicked,this,[this]{request(false,true);});
    connect(verify_,&QTableWidget::itemSelectionChanged,this,[this]{
        const auto row=verify_->currentRow();
        displayVerifyResult(row>=0 && row<verifyRecords_.size()?verifyRecords_.at(row).toObject():QJsonObject{});
    });
    page(tabs,tr("Prediction checks"),layout);
    pred_=table({tr("Session"),tr("Source"),tr("Phase"),tr("Goal"),tr("Predicted"),tr("SD"),tr("Observed")});layout->addWidget(pred_,2);
    predDetail_=readOnly();layout->addWidget(predDetail_,1);
    for(const auto &[t,detail]:{std::pair{quality_,qualityDetail_},std::pair{pred_,predDetail_}}){
        connect(t,&QTableWidget::itemSelectionChanged,this,[t,detail]{
            if(const auto *item=t->item(t->currentRow(),0))detail->setPlainText(item->data(Qt::UserRole).toString());
        });
    }
    page(tabs,tr("Left out"),layout);
    parked_=table({tr("Setting"),tr("Reason"),tr("Values tried"),tr("Data"),tr("Largest effect seen"),tr("Since")});
    parked_->setObjectName("calibrationParkedTable");parked_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    parkedNote_=new QLabel;parkedNote_->setObjectName("calibrationParkedNote");
    parkedState_=new QLabel;parkedState_->setObjectName("calibrationParkedState");
    for(auto *l:{parkedNote_,parkedState_}){l->setWordWrap(true);l->setTextFormat(Qt::PlainText);}
    parkedState_->hide();
    parkedBack_=new QPushButton(tr("Measure again"));parkedBack_->setObjectName("calibrationParkedBack");parkedBack_->setEnabled(false);
    parkedBack_->setToolTip(tr("The selected settings are measured again from the next calibration on. Nothing is applied and no measurement starts now."));
    layout->addWidget(parkedNote_);layout->addWidget(parked_,1);layout->addWidget(parkedState_);layout->addWidget(parkedBack_,0,Qt::AlignLeft);
    connect(parked_,&QTableWidget::itemSelectionChanged,this,[this]{parkedBack_->setEnabled(takeBack_&&!parked_->selectedItems().isEmpty());});
    connect(parkedBack_,&QPushButton::clicked,this,[this]{takeBackSelected();});
    page(tabs,tr("Current plan"),layout);
    planSummary_=readOnly();layout->addWidget(planSummary_,1);
    planRows_=table({tr("Phase"),tr("Setting"),tr("Reference"),tr("Values"),tr("Estimated seconds"),tr("Coverage / reason")});layout->addWidget(planRows_,2);
    connect(refresh_,&QPushButton::clicked,this,[this]{request(false);requestParked();});
    connect(planButton_,&QPushButton::clicked,this,[this]{tabs_->setCurrentIndex(tabs_->count()-1);request(true);});
    if(theme::experimentalEnabled())arrangeStudio();
    displayEffects();
    QTimer::singleShot(0,this,[this]{request(false);requestParked();});
}
// The widgets the constructor made, in a new order. Every tab starts with a drawing that answers its question; the
// numbers behind it are one key away and the records behind those come last.
void CalibrationReportPage::arrangeStudio() {
    using namespace pageparts;
    auto *root=qobject_cast<QVBoxLayout*>(layout());
    delete root->takeAt(0);  // only the row: its widgets move
    QTabWidget *before=tabs_;
    tabs_=new QTabWidget;
    root->setContentsMargins(0,0,0,0);
    root->setSpacing(theme::GAP_S);
    root->insertWidget(0,tabs_,1);
    setMinimumHeight(360);  // the tables give way before the page scrolls

    const auto scrolled=[](QWidget *chart){
        for(QWidget *w=chart->parentWidget();w;w=w->parentWidget())if(auto *old=qobject_cast<QScrollArea*>(w)){if(old->widget()==chart)old->takeWidget();break;}
        auto *area=new QScrollArea;area->setFrameShape(QFrame::NoFrame);area->setWidgetResizable(true);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);area->setWidget(chart);
        return area;
    };
    // A record as "name: value" rows instead of a page of text. The text stays the source.
    const auto facts=[this](QPlainTextEdit *text){
        auto *rows=new Facts({tr("Name"),tr("Value")});
        rows->setStyleSheet(CELLS);
        const auto fill=[rows,text]{rows->setLines(text->toPlainText().toHtmlEscaped().replace(QLatin1Char('\n'),QStringLiteral("<br>")));};
        connect(text,&QPlainTextEdit::textChanged,rows,fill);
        text->setParent(this);text->hide();fill();
        return rows;
    };
    const auto column=[](std::initializer_list<std::pair<QWidget*,int>> parts){
        auto *host=new QWidget;auto *v=new QVBoxLayout(host);v->setContentsMargins(0,0,0,0);v->setSpacing(theme::GAP_S);
        for(const auto &[w,stretch]:parts)v->addWidget(w,stretch);
        return host;
    };
    struct View { QString name,says; QWidget *body; };
    const auto tab=[this](const QString &title,const QString &about,QWidget *left,const QList<View> &views,QWidget *right,std::function<void(int)> changed=nullptr){
        auto *page=new QWidget;auto *v=new QVBoxLayout(page);
        v->setContentsMargins(0,theme::GAP_XS,0,0);v->setSpacing(theme::GAP_XS);
        page->setProperty("aboutTitle",title);page->setProperty("aboutText",about);
        auto *stack=new QStackedWidget;auto *says=new Line;says->setProperty("role","muted");
        QTabBar *keys=nullptr;
        if(views.size()>1){
            keys=new QTabBar;keys->setDrawBase(false);keys->setExpanding(false);
            for(const auto &view:views)keys->addTab(view.name);
        }
        for(const auto &view:views)stack->addWidget(view.body);
        QStringList lines;for(const auto &view:views)lines<<view.says;
        says->setText(lines.first());
        if(keys)connect(keys,&QTabBar::currentChanged,stack,[stack,says,lines,changed](int i){stack->setCurrentIndex(i);says->setText(lines.at(i));if(changed)changed(i);});
        v->addWidget((new ActionBar(left,keys,right))->bare(HEAD_ROW+6));
        v->addWidget(says);v->addWidget(stack,1);
        tabs_->addTab(page,title);
        return page;
    };

    scores_=new calibrationcharts::ScoreChart;
    tab(tr("Model quality"),tr("Can the predictions be trusted?\n"
        "Bar: how much of the difference in a session the model never saw it can explain. Longer is better. The white mark is the easier test, a single run it never saw.\n"
        "Dot: how often the measured value was inside the range the model gave. The green zone around 90 % is right. Left of it the model is too sure of itself.\n"
        "Measure again: another session is predicted no better than by its average. More sessions of this phase help."),nullptr,
        {{tr("Chart"),tr("How well the calibration predicts a session it has not seen, by phase and objective."),scrolled(scores_)},
         {tr("Table"),tr("LOO leaves out one run, LOSO an entire session. Missing values are not zero."),models_},
         {tr("Details"),tr("What the report is made of."),facts(overview_)}},nullptr);

    pairs_=new ForestChart;pairs_->setLogRatio(true);pairs_->setAccessibleName(tr("Combinations"));
    forest_->setLogRatio(true);
    phase_->setAccessibleName(tr("Phase"));objective_->setAccessibleName(tr("Objective"));
    filter_->setMinimumWidth(170);
    glyphs::button(refresh_,"history");
    auto *choices=strip({phase_,objective_,filter_}),*pager=strip({previous_,pageLabel_,next_});
    tab(tr("Effects"),tr("What does a setting change?\n"
        "Every row is one value of a setting, compared with the reference value before the arrow.\n"
        "Dot: the most likely change. Bar: the true change is inside it with 90 % probability.\n"
        "Green is better, red is worse. Grey reaches both sides of zero: not decided yet, so more measurements are needed.\n"
        "The clearest effects come first. Percentages are the model's estimate for the chosen objective, not FPS."),choices,
        {{tr("Chart"),tr("Change against the reference value. Green helps, red hurts, grey is not decided."),scrolled(forest_)},
         {tr("Table"),tr("The same values as model log ratios (+ is better), with the check against noise and known unsafe values."),effects_},
         {tr("Combinations"),tr("Settings that act differently together than alone: the strongest pairs and triples of all phases."),column({{scrolled(pairs_),3},{interactions_,2}})}},pager,
        [choices,pager](int i){choices->setEnabled(i<2);pager->setEnabled(i<2);});

    baselineChart_->setAccent(&theme::INFO);noiseChart_->setAccent(&theme::WARN);
    const auto card=[](const QString &title,QWidget *choice,QWidget *chart){
        auto *box=new QFrame;box->setObjectName(QStringLiteral("healthCard"));
        auto *v=new QVBoxLayout(box);v->setContentsMargins(14,10,14,10);v->setSpacing(theme::GAP_S);
        auto *head=new QHBoxLayout;auto *name=new QLabel(title);name->setProperty("role","cardTitle");
        head->addWidget(name);head->addStretch(1);head->addWidget(choice);v->addLayout(head);v->addWidget(chart,1);
        return box;
    };
    auto *drift=new QWidget;auto *both=new QHBoxLayout(drift);both->setContentsMargins(0,0,0,0);both->setSpacing(theme::GAP_M);
    both->addWidget(card(tr("Reference result"),baselineMetric_,baselineChart_),1);
    both->addWidget(card(tr("Run noise"),noiseObjective_,noiseChart_),1);
    baselineMetric_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    baselinePhase_->setAccessibleName(tr("Phase"));
    tab(tr("Session history"),tr("Did the machine stay the same between sessions?\n"
        "Reference result: the same unchanged settings measured in every session. A flat line is good. A step means that something else changed, such as a kernel, a driver or the temperature. The soft band is the usual spread.\n"
        "Run noise: how much repeated runs differ. Lower is better. A noisy session counts less."),baselinePhase_,
        {{tr("Chart"),tr("Reference runs by session: a flat line and little noise are good."),drift},
         {tr("Table"),tr("Reference-run median per session in the metric's own unit, with its robust SD."),baselines_},
         {tr("Sessions"),tr("Every calibration session and how many of its runs count. Select one for its record."),column({{quality_,3},{facts(qualityDetail_),2}})}},nullptr,
        [this](int i){baselinePhase_->setEnabled(i<2);});

    objectiveChart_=new ForestChart;objectiveChart_->setAccessibleName(tr("Objective"));
    predictions_=new ForestChart;predictions_->setAccessibleName(tr("Prediction checks"));
    // The runs, then the selected one: its record and its drawing as two equal boxes, their numbers under both.
    spread(verify_,{0,1});spread(verifyObjectives_);
    auto *result=new QWidget;auto *halves=new QHBoxLayout(result);halves->setContentsMargins(0,0,0,0);halves->setSpacing(theme::GAP_S);
    auto *drawing=new QFrame;drawing->setObjectName(QStringLiteral("healthCard"));
    auto *inside=new QVBoxLayout(drawing);inside->setContentsMargins(theme::GAP_S,theme::GAP_S,theme::GAP_S,theme::GAP_S);
    inside->addWidget(scrolled(objectiveChart_));
    halves->addWidget(facts(verifyDetail_),1);
    halves->addWidget(drawing,1);
    verifyPage_=tab(tr("Verification"),tr("Did a preset really help?\n"
        "Verification runs a preset and the reference in turns and compares them. Select a run in the table: its result stands below, one bar per objective.\n"
        "A bar that stays right of zero is a measured gain. A bar over zero is no proof in either direction.\n"
        "A passed test is a record of the past. It does not allow or apply anything."),nullptr,
        {{tr("Preset tests"),tr("Historical measurements only. Intervals are in model utility units, not FPS."),column({{verify_,3},{result,4},{verifyObjectives_,3}})},
         {tr("Prediction checks"),tr("Bar: what the model expected, with its 90% range. Diamond: what was measured. The newest checks come first."),
          column({{scrolled(predictions_),3},{pred_,2},{facts(predDetail_),1}})}},verifyRefresh_);

    spread(parked_,{0,1,2,3,5});
    parkedNote_->setProperty("role","muted");parkedNote_->setAlignment(Qt::AlignCenter);
    tab(tr("Left out"),tr("Which settings are no longer measured?\n"
        "A setting that showed no effect in enough sessions is left out, so that calibration spends its time on the others. Too little data is never a reason.\n"
        "Largest effect seen: the widest result over all goals and phases, with its 80 % range. + is better.\n"
        "Measure again brings the selected settings back. The data can leave them out again only after new sessions.\n"
        "Autotune keeps its rule for these settings. What is excluded for safety is not on this list and cannot be brought back here."),nullptr,
        {{QString(),tr("Settings that calibration skips, and why. Select one or more to measure them again."),column({{parkedNote_,0},{parked_,1},{parkedState_,0}})}},parkedBack_);

    tab(tr("Current plan"),tr("What would the next calibration measure?\n"
        "One row per setting, with the values it would try and the time that takes. Reading the plan starts nothing."),nullptr,
        {{QString(),tr("What the next calibration would measure and how long it takes."),column({{facts(planSummary_),1},{planRows_,2}})}},planButton_);

    coverage_->hide();
    for(QWidget *w=coverage_->parentWidget();w;w=w->parentWidget())if(auto *old=qobject_cast<QScrollArea*>(w)){old->takeWidget();break;}
    coverage_->setParent(this);
    delete before;
    status_->setProperty("role","muted");
    status_->setAlignment(Qt::AlignCenter);
    foot_=(new ActionBar(nullptr,refresh_,nullptr))->bare();
    root->addWidget(foot_);
    root->addWidget(status_);
    connect(tabs_,&QTabWidget::currentChanged,this,[this]{Q_EMIT partChanged();});
}
std::pair<QString,QString> CalibrationReportPage::part() const {
    const QWidget *page=tabs_->currentWidget();
    const QString about=page?page->property("aboutText").toString():QString();
    return {about.section(QLatin1Char('\n'),0,0),about.section(QLatin1Char('\n'),1).replace(QLatin1Char('\n'),QStringLiteral("\n\n"))};
}
QList<QWidget*> CalibrationReportPage::lendFoot() {
    if(!foot_)return {};
    layout()->removeWidget(status_);
    refresh_->setParent(nullptr);
    refresh_->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    delete std::exchange(foot_,nullptr);
    return {status_,refresh_};
}
CalibrationReportPage::~CalibrationReportPage(){
    if(process_&&process_->state()!=QProcess::NotRunning)process_->kill();
}
QString CalibrationReportPage::number(const QJsonValue &v,bool percent)const{
    if(!v.isDouble()||!std::isfinite(v.toDouble()))return tr("Unknown");
    return QString::number(v.toDouble()*(percent?100.0:1.0),'g',5)+(percent?QStringLiteral("%"):QString());
}
QString CalibrationReportPage::value(const QJsonValue &v)const{
    return v.isUndefined()||v.isNull()?tr("Unknown"):v.isBool()?state(v):v.isDouble()?number(v):compact(v);
}
QString CalibrationReportPage::state(const QJsonValue &v)const{
    return v.isBool()?(v.toBool()?tr("Yes"):tr("No")):tr("Unknown");
}
QString CalibrationReportPage::signatureState(const QJsonObject &r)const{
    const auto s=r.value("signature_status").toString();
    if(s=="current")return tr("Current machine signature");
    if(s=="backup")return tr("Recovered backup — primary signature damaged");
    if(s=="missing")return tr("No signature yet");
    if(s=="other_hardware")return tr("Signature belongs to different hardware");
    if(s=="damaged")return tr("Signature damaged or unreadable");
    return tr("Unknown signature status");
}
void CalibrationReportPage::setStatus(bool plan,const QString &s,bool history){
    (history?historyState_:(plan?planState_:modelState_))=s;
    QStringList parts;
    if(!modelState_.isEmpty())parts<<tr("Model: %1").arg(modelState_);
    if(!planState_.isEmpty())parts<<tr("Plan: %1").arg(planState_);
    if(!historyState_.isEmpty())parts<<tr("Verification: %1").arg(historyState_);
    status_->setText(parts.join(QStringLiteral(" · ")));
}
static QStringList measuredMargin(){return decisionmargins::calibrationArgs(decisionmargins::settings().value("measured").toDouble());}
void CalibrationReportPage::showVerifyHistory(const QString &runId){
    requestedRun_=runId;
    tabs_->setCurrentWidget(verifyPage_);
    request(false,true);
}
void CalibrationReportPage::request(bool plan,bool history){
    if(process_){if(history)pendingHistory_=true;else if(!plan)pendingModel_=true;return;}
    if(simulationguard::active.load()){setStatus(plan,tr("Live calibration reports are disabled in simulation."),history);return;}
    if(!QFileInfo(program_).isExecutable()){setStatus(plan,tr("Calibration helper not installed or executable."),history);return;}
    refresh_->setEnabled(false);planButton_->setEnabled(false);verifyRefresh_->setEnabled(false);
    setStatus(plan,history?tr("Reading verification history…"):plan?tr("Reading plan…"):tr("Fitting calibration models in background…"),history);
    process_=read(QStringList{history?QStringLiteral("--verify-history"):plan?QStringLiteral("--list"):QStringLiteral("--show"),QStringLiteral("--json")}
                  +(plan?measuredMargin():QStringList{}),
                  [this,plan,history](const std::optional<QByteArray> &bytes,bool timedOut){
        process_.clear();
        refresh_->setEnabled(true);planButton_->setEnabled(true);verifyRefresh_->setEnabled(true);
        if(pendingHistory_){pendingHistory_=false;QTimer::singleShot(0,this,[this]{request(false,true);});}
        else if(pendingModel_){pendingModel_=false;QTimer::singleShot(0,this,[this]{request(false);});}
        const auto r=bytes?(history?calibrationreport::parseHistory(*bytes):calibrationreport::parse(*bytes,plan)):std::nullopt;
        if(!r){setStatus(plan,timedOut?tr("Report timed out; previous results, if any, are stale."):tr("Report unavailable or invalid; previous results, if any, are stale."),history);return;}
        setStatus(plan,signatureState(*r),history);
        if(history){historyFresh_=true;displayVerifyHistory(r->value("verify").toObject());}
        else if(plan)displayPlan(*r);else displayReport(*r);
    });
}
QProcess *CalibrationReportPage::read(const QStringList &args,std::function<void(const std::optional<QByteArray> &,bool)> answer){
    // The process outlives the widget if it is being destroyed. Its connections
    // to this page are automatically disconnected and its finished handler reaps it.
    auto *p=new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    auto bytes=std::make_shared<QByteArray>();
    auto oversized=std::make_shared<bool>(false), timedOut=std::make_shared<bool>(false), finished=std::make_shared<bool>(false);
    const auto drain=[=]{
        auto chunk=p->readAllStandardOutput();
        if(*oversized)return;
        if(chunk.size()>calibrationreport::maxBytes-bytes->size()){*oversized=true;bytes->clear();p->kill();return;}
        bytes->append(chunk);
    };
    connect(p,&QProcess::readyReadStandardOutput,p,drain);
    connect(p,&QProcess::readyReadStandardError,p,[p]{p->readAllStandardError();});
    const auto done=[=](bool ok){
        if(*finished)return;
        *finished=true;drain();
        answer(ok&&!*oversized&&!*timedOut?std::optional(*bytes):std::nullopt,*timedOut);
    };
    connect(p,&QProcess::finished,this,[done](int code,QProcess::ExitStatus st){done(code==0&&st==QProcess::NormalExit);});
    connect(p,&QProcess::errorOccurred,this,[done](QProcess::ProcessError e){if(e==QProcess::FailedToStart)done(false);});
    connect(p,&QProcess::finished,p,&QObject::deleteLater);
    connect(p,&QProcess::errorOccurred,p,[p](QProcess::ProcessError e){if(e==QProcess::FailedToStart)p->deleteLater();});
    QTimer::singleShot(180000,p,[p,timedOut]{if(p->state()!=QProcess::NotRunning){*timedOut=true;p->kill();}});
    p->start(program_,args);
    return p;
}
void CalibrationReportPage::requestParked(){
    if(parkedProcess_)return;
    if(simulationguard::active.load()){parkedNote_->setText(tr("Live calibration reports are disabled in simulation."));return;}
    if(!QFileInfo(program_).isExecutable()){parkedNote_->setText(tr("Calibration helper not installed or executable."));return;}
    parkedProcess_=read(QStringList{QStringLiteral("--parked"),QStringLiteral("--json")}+measuredMargin(),[this](const std::optional<QByteArray> &bytes,bool){
        parkedProcess_.clear();
        const auto r=bytes?calibrationreport::parseParked(*bytes):std::nullopt;
        if(r)displayParked(*r);
        else {parked_->setRowCount(0);parkedNote_->setText(tr("The list of settings left out could not be read."));}
    });
}
void CalibrationReportPage::displayParked(const QJsonObject &r){
    const auto name=[](const QJsonObject &o){
        const auto label=o.value("label").toString();
        return label.isEmpty()?o.value("key").toString():QCoreApplication::translate("OptimizationLabels",label.toUtf8().constData());
    };
    const auto percent=[this](double utility){return QString(utility>=0?QStringLiteral("+"):QStringLiteral("−"))+locale().toString(std::abs(100.0*utility),'f',1);};
    parked_->setRowCount(0);
    for(const auto &v:r.value("parked").toArray()){
        const auto o=v.toObject();const auto e=o.value("effect").toObject();
        const bool byData=o.value("by").toString()==QLatin1String("data");
        const auto since=QDateTime::fromSecsSinceEpoch(o.value("t").toInteger()).toString(QStringLiteral("yyyy-MM-dd"));
        append(parked_,{name(o),
            !o.value("active").toBool()?tr("Measured again: the benchmarks changed"):byData?tr("No effect seen"):tr("Left out by you"),
            byData?QStringLiteral("%1 → %2").arg(value(o.value("reference")),words(o.value("values"))):QStringLiteral("—"),
            byData?tr("%1 sessions, %2 runs").arg(value(o.value("sessions")),value(o.value("runs"))):QStringLiteral("—"),
            e.isEmpty()?QStringLiteral("—"):tr("%1 % (%2 to %3 %) · %4 · %5").arg(percent(e.value("mean").toDouble()),percent(e.value("lo").toDouble()),
                percent(e.value("hi").toDouble()),goalName(e.value("goal").toString()),phaseName(e.value("phase").toString())),
            o.value("other_kernel").toBool()?tr("%1, kernel %2").arg(since,o.value("kernel").toString()):since});
        const int row=parked_->rowCount()-1;
        parked_->item(row,0)->setData(Qt::UserRole,o.value("key"));
        for(int c=0;c<parked_->columnCount();++c)parked_->item(row,c)->setToolTip(c==0?o.value("key").toString():parked_->item(row,c)->text());
    }
    if(!theme::experimentalEnabled())parked_->resizeColumnsToContents();
    QStringList note;
    if(r.value("signature_status").toString()!=QLatin1String("current"))note<<signatureState(r);
    note<<(parked_->rowCount()?tr("%n setting(s) left out.",nullptr,parked_->rowCount())
        :tr("No setting is left out. One appears here once every value was measured in at least %1 sessions without an effect.").arg(value(r.value("min_sessions"))));
    QStringList back;
    for(const auto &v:r.value("taken_back").toArray())back<<name(v.toObject());
    if(!back.isEmpty())note<<tr("Measured again because you asked: %1").arg(back.join(QStringLiteral(", ")));
    parkedNote_->setText(note.join(QLatin1Char('\n')));
}
void CalibrationReportPage::takeBackSelected(){
    QStringList keys;
    for(const auto &i:parked_->selectionModel()->selectedRows())keys<<parked_->item(i.row(),0)->data(Qt::UserRole).toString();
    if(keys.isEmpty()||!takeBack_)return;
    parked_->setEnabled(false);parkedBack_->setEnabled(false);
    parkedState_->setText(tr("Saving…"));parkedState_->show();
    takeBack_(keys,this,[this](const QString &error){
        parked_->setEnabled(true);
        parkedBack_->setEnabled(!parked_->selectedItems().isEmpty());
        parkedState_->setText(tr("Not changed: %1").arg(error));parkedState_->setVisible(!error.isEmpty());
        if(error.isEmpty())requestParked();
    });
}
void CalibrationReportPage::displayReport(const QJsonObject &r){
    report_=r;models_->setRowCount(0);interactions_->setRowCount(0);
    QStringList lines{signatureState(r),tr("Design rows: %1").arg(value(r.value("rows")))};
    QVector<BarChart::Bar> bars;
    QVector<calibrationcharts::Score> scores;
    QVector<ForestChart::Estimate> pairs;
    if(r.value("generated_at").isDouble())lines<<tr("Report generated: %1").arg(QDateTime::fromSecsSinceEpoch(r.value("generated_at").toInteger()).toString(Qt::ISODate));
    if(r.value("reason").isString())lines<<r.value("reason").toString();
    if(r.value("migrated").toBool())lines<<tr("Some older benchmark evidence was discarded during migration.");
    if(r.value("masked_battery_power_rows").toDouble()>0)lines<<tr("Legacy battery power rows excluded: %1").arg(value(r.value("masked_battery_power_rows")));
    for(const auto &v:r.value("phases").toArray()){
        const auto p=v.toObject();const auto name=phaseName(p.value("phase").toString()),src=value(p.value("power_source"));
        const auto pr=p.value("progress").toObject();
        lines<<tr("%1: %2 rows, %3 sessions; power source: %4").arg(name,value(p.value("rows")),value(p.value("sessions")),src);
        if(!pr.isEmpty())lines<<tr("Historical observed factors: %1 — %2").arg(value(pr.value("stage")),value(pr.value("line")));
        QStringList weak;
        for(const auto &w:p.value("weakened").toArray()){
            const auto o=w.toObject();const auto cause=o.value("cause").toString();
            weak<<tr("%1 run(s) %2 (×%3)").arg(value(o.value("rows")),cause=="unknown"?tr("unknown cause"):cause,number(o.value("mean_factor")));
        }
        if(!weak.isEmpty())lines<<tr("%1: runs that count less: %2").arg(name,weak.join(", "));
        if(p.value("recovered").toInt()>0)lines<<tr("%1: %2 earlier run(s) count in full again: the brightness on AC and a full power budget no longer weaken a run.").arg(name,value(p.value("recovered")));
        QStringList poor;
        for(const auto &o:p.value("remeasure").toArray())poor<<value(o);
        if(!poor.isEmpty())lines<<tr("%1: %2 — another session is predicted no better than by its average. Too few or too noisy runs: measure this phase again.").arg(name,poor.join(", "));
        const auto m=p.value("model").toObject();
        if(m.isEmpty())append(models_,{name,tr("No fitted model"),tr("Unknown"),tr("Unknown"),tr("Unknown"),tr("Unknown"),tr("Unknown"),tr("Unknown")});
        for(const auto &o:m.value("objectives").toArray()){
            const auto f=o.toObject();
            const auto share=[&f](const char *key){const auto x=f.value(key);return x.isDouble()&&std::isfinite(x.toDouble())?std::optional(x.toDouble()):std::nullopt;};
            scores.push_back({name,objectiveName(f.value("objective").toString()),share("loso_r2"),share("loo_r2"),share("loso_cover90"),share("cover90")});
            append(models_,{name,value(f.value("objective")),number(f.value("nobs")),number(f.value("loo_r2")),
              number(f.value("cover90"),true),number(f.value("loso_r2")),number(f.value("loso_cover90"),true),number(f.value("sd_multiplier"))});
            for(const auto &[k,label]:{std::pair{"cover90",QStringLiteral("LOO")},std::pair{"loso_cover90",QStringLiteral("LOSO")}}){
                const auto cv=f.value(k);if(cv.isDouble()&&cv.toDouble()>=0&&cv.toDouble()<=1)bars.push_back({QStringLiteral("%1 · %2 · %3").arg(name,value(f.value("objective")),label),100.0*cv.toDouble(),number(cv,true)});
            }
        }
        for(const auto &v:p.value("interactions").toArray()){
            const auto i=v.toObject();const auto e=calibrationreport::interval(i.value("estimate"));if(!e)continue;
            pairs.push_back({QStringLiteral("%1 · %2").arg(name,value(i.value("label"))),e->mean,e->lo,e->hi});
            append(interactions_,{name,value(i.value("label")),value(i.value("kind")),QString::number(e->mean,'g',5),QString::number(e->lo,'g',5),QString::number(e->hi,'g',5)});
        }
        const auto shown=p.value("effects").toArray().size();
        if(p.value("effect_total").toDouble()>shown)lines<<tr("%1: showing %2 of %3 effect values.").arg(name,QString::number(shown),value(p.value("effect_total")));
    }
    coverage_->setBars(bars);
    if(scores_){
        scores_->setScores(scores);
        std::stable_sort(pairs.begin(),pairs.end(),[](const auto &a,const auto &b){return std::abs(a.mean)>std::abs(b.mean);});
        pairs.resize(std::min<qsizetype>(pairs.size(),calibrationreport::pageSize));
        pairs_->setEstimates(pairs,ForestChart::readableScale(pairs));
    }
    lines<<tr("Environment distribution: %1").arg(value(r.value("environment")));
    lines<<tr("Unsafe combinations: %1").arg(value(r.value("unsafe_sets")));
    lines<<tr("Soft-unsafe combinations: %1").arg(value(r.value("soft_unsafe")));
    if(!r.value("legacy_effects").toArray().isEmpty())lines<<tr("Weighted historical effects (without posterior intervals): %1").arg(r.value("legacy_effects").toArray().size());
    overview_->setPlainText(lines.join('\n'));
    auto fillHistory=[this](QTableWidget *t,QPlainTextEdit *detail,const QJsonObject &data,const QStringList &keys){
        t->setRowCount(0);detail->clear();
        const auto records=data.value("records").toArray();
        for(const auto &v:records){
            const auto o=v.toObject();QStringList cells;for(const auto &key:keys)cells<<value(o.value(key));append(t,cells);
            QString record=compact(v);
            if(theme::experimentalEnabled()){
                QStringList fields;for(auto it=o.begin();it!=o.end();++it)fields<<it.key()+QStringLiteral(": ")+words(it.value());
                record=fields.join(QLatin1Char('\n'));
            }
            if(auto *item=t->item(t->rowCount()-1,0))item->setData(Qt::UserRole,record);
        }
        // Every refill uses items' immutable detail data; no stale capture.
        detail->setPlainText(tr("Showing %1 of %2 recorded entries.").arg(records.size()).arg(value(data.value("total"))));
    };
    fillHistory(quality_,qualityDetail_,r.value("quality").toObject(),{"sess","phase","runs","refs","weak","dropped","refused","ended_early"});
    baselineMetric_->clear();displayBaselines();
    if(r.value("verify").isObject()){
        displayVerifyHistory(r.value("verify").toObject());
        setStatus(false,signatureState(r),true);
    } else if(!historyFresh_)displayVerifyHistory({});
    fillHistory(pred_,predDetail_,r.value("predcheck").toObject(),{"sess","src","phase","goal","mu","sd","obs"});
    if(predictions_){
        const auto checks=r.value("predcheck").toObject().value("records").toArray();
        QVector<ForestChart::Estimate> rows;
        for(qsizetype i=checks.size();i-->0&&rows.size()<calibrationreport::pageSize;){
            const auto o=checks.at(i).toObject();const auto mu=o.value("mu"),sd=o.value("sd"),seen=o.value("obs");
            if(!mu.isDouble()||!sd.isDouble()||!seen.isDouble()||sd.toDouble()<0)continue;
            const double half=1.645*sd.toDouble();  // the 90% range of a normal estimate
            rows.push_back({QStringLiteral("%1 · %2 · %3").arg(value(o.value("sess")),phaseName(o.value("phase").toString()),value(o.value("goal"))),
                            mu.toDouble(),mu.toDouble()-half,mu.toDouble()+half,seen.toDouble()});
        }
        predictions_->setEstimates(rows,ForestChart::readableScale(rows));
    }
    predDetail_->appendPlainText(tr("Recent prediction summary: %1").arg(value(r.value("predcheck_summary"))));
    page_=0;displayEffects();
}
void CalibrationReportPage::displayVerifyHistory(const QJsonObject &data){
    verify_->clearSelection();verify_->setRowCount(0);verifyRecords_=data.value("records").toArray();
    for(const auto &v:verifyRecords_){
        const auto o=v.toObject();
        const auto time=o.value("t");
        const auto date=time.isDouble()&&time.toDouble()>0&&time.toDouble()<253402300800.0
            ?QDateTime::fromSecsSinceEpoch(time.toInteger()).toString(Qt::ISODate):tr("Unknown");
        QStringList cells{date};
        for(const char *key:{"preset","goal","phase","rounds","gain","decision_ci","complete","restore_confirmed","passed"})cells<<value(o.value(key));
        append(verify_,cells);
    }
    int selected=-1;
    if(requestedRun_.isEmpty()) selected=verify_->rowCount()-1;
    else for(int i=verify_->rowCount()-1;i>=0;--i)if(verifyRecords_.at(i).toObject().value("run_id").toString()==requestedRun_){selected=i;break;}
    if(selected>=0){verify_->selectRow(selected);displayVerifyResult(verifyRecords_.at(selected).toObject());}
    else {
        displayVerifyResult({});
        verifyDetail_->setPlainText(requestedRun_.isEmpty()?tr("No verification measurements recorded."):
            tr("No measurement record for run %1 yet. Older records are historical; refresh after the run ends.").arg(requestedRun_));
    }
}
void CalibrationReportPage::displayVerifyResult(const QJsonObject &r){
    verifyObjectives_->setRowCount(0);verifyDetail_->clear();
    if(objectiveChart_)objectiveChart_->setEstimates({});
    if(r.isEmpty())return;
    const bool complete=r.value("complete").toBool() && r.value("restore_confirmed").toBool() &&
        r.value("coverage_confirmed").toBool() && r.value("context_confirmed").toBool();
    QStringList lines{tr("Recorded result: %1").arg(complete && r.value("passed").isBool()?
        (r.value("passed").toBool()?tr("Reported pass (historical)"):tr("Not passed")):tr("Incomplete or unknown")),
        tr("Coverage: %1 · Context: %2 · Restored: %3").arg(state(r.value("coverage_confirmed")),state(r.value("context_confirmed")),state(r.value("restore_confirmed"))),
        tr("Decision interval: %1 (weighted objective; separate from per-objective intervals)").arg(value(r.value("decision_ci"))),
        tr("Run ID: %1").arg(value(r.value("run_id"))),
        tr("Skipped settings: %1 · OOM counts: %2").arg(value(r.value("skipped")),value(r.value("oom_kills"))),
        tr("Early termination: %1").arg(value(r.value("ended_early")))};
    const auto cover=abcoverage::of(r);
    lines<<tr("Benchmark phases run: %1").arg(cover.phases.isEmpty()?tr("Unknown"):cover.phases.join(", "));
    if(!cover.elsewhere.isEmpty())lines<<tr("Changed settings that also act in a phase that was not run (no claim about that part): %1").arg(cover.elsewhere.join(", "));
    const auto prediction=r.value("prediction_check").toObject();
    const auto status=prediction.value("state").toString();
    QString predictionText=tr("Unavailable or not comparable");
    if(status=="as_predicted")predictionText=tr("As predicted");
    else if(status=="surprise")predictionText=tr("SURPRISE — outside predicted interval");
    lines<<tr("Model comparison: %1").arg(predictionText);
    if(!prediction.isEmpty())lines<<tr("Modelled: %1/%2 settings · Predicted: %3 · Measured: %4 · Combined SD: %5")
        .arg(value(prediction.value("modelled")),value(prediction.value("changes")),value(prediction.value("predicted")),
             value(prediction.value("measured")),value(prediction.value("combined_sd")));
    verifyDetail_->setPlainText(lines.join('\n'));
    const auto intervals=r.value("objective_intervals").toObject(),legacy=r.value("objectives").toObject();
    QStringList keys=intervals.keys();keys.append(legacy.keys());keys.removeDuplicates();keys.sort();
    QVector<ForestChart::Estimate> measured;
    for(const auto &key:keys){
        const auto x=calibrationreport::pairedInterval(intervals.value(key));
        QStringList cells{theme::experimentalEnabled()?objectiveName(key):key};
        if(x)cells<<QString::number(x->mean,'g',6)<<QString::number(x->se,'g',6)
            <<QString::number(x->lo,'g',6)<<QString::number(x->hi,'g',6)<<QString::number(x->level*100,'g',5)+"%"<<QString::number(x->blocks);
        else {
            // Old signatures carry mean / SE only, not sufficient to reconstruct a CI.
            const auto old=legacy.value(key).toArray();
            const bool valid=old.size()==2&&old[0].isDouble()&&old[1].isDouble()&&old[1].toDouble()>=0;
            cells<<(valid?number(old[0]):tr("Unknown"))<<(valid?number(old[1]):tr("Unknown"));
            for(int i=0;i<4;++i)cells<<tr("Unknown");
        }
        append(verifyObjectives_,cells);
        if(x)measured.push_back({objectiveName(key),x->mean,x->lo,x->hi});
    }
    if(objectiveChart_){
        objectiveChart_->setEmptyText(keys.isEmpty()?QString():tr("This record holds averages only, without the ranges a drawing needs. They stand in the table below."));
        objectiveChart_->setEstimates(measured,ForestChart::readableScale(measured));
    }
}
void CalibrationReportPage::displayEffects(){
    effects_->setRowCount(0);
    QJsonObject phase;
    for(const auto &v:report_.value("phases").toArray())if(v.toObject().value("phase").toString()==phase_->currentData().toString()){phase=v.toObject();break;}
    auto rows=calibrationreport::effects(phase.value("effects").toArray(),objective_->currentIndex(),filter_->text().trimmed());
    if(theme::experimentalEnabled())  // what is decided first, and the largest of it on top
        std::stable_sort(rows.begin(),rows.end(),[](const auto &a,const auto &b){
            const auto clear=[](const auto &e){return e.estimate.lo>0||e.estimate.hi<0;};
            return clear(a)!=clear(b)?clear(a):std::abs(a.estimate.mean)>std::abs(b.estimate.mean);
        });
    QJsonArray legacy;
    if(rows.isEmpty())for(const auto &v:report_.value("legacy_effects").toArray()){
        const auto o=v.toObject();const auto a=o.value("objectives").toArray();
        if(o.value("phase").toString()!=phase_->currentData().toString()||objective_->currentIndex()>=a.size()||objective_->currentIndex()<0||!a.at(objective_->currentIndex()).isDouble())continue;
        if(!QStringLiteral("%1 %2 %3").arg(value(o.value("key")),value(o.value("reference")),value(o.value("value"))).contains(filter_->text().trimmed(),Qt::CaseInsensitive))continue;
        legacy.append(o);
    }
    const auto count=rows.isEmpty()?legacy.size():rows.size();
    const qsizetype pages=std::max(qsizetype(1),(count+calibrationreport::pageSize-1)/calibrationreport::pageSize);
    page_=std::clamp(page_,qsizetype(0),pages-1);
    previous_->setEnabled(page_>0);next_->setEnabled(page_+1<pages);
    pageLabel_->setText(tr("%1 / %2 (%3 values)").arg(page_+1).arg(pages).arg(count));
    if(!legacy.isEmpty()){
        pageLabel_->setText(pageLabel_->text()+QStringLiteral(" · ")+tr("Historical estimates only"));
        for(qsizetype i=page_*calibrationreport::pageSize;i<std::min(count,(page_+1)*calibrationreport::pageSize);++i){
            const auto o=legacy.at(i).toObject();
            append(effects_,{value(o.value("key")),value(o.value("reference")),value(o.value("value")),number(o.value("objectives").toArray().at(objective_->currentIndex())),
                tr("Unknown"),tr("Unknown"),tr("Unknown"),tr("Unknown"),o.value("unsafe").toBool()?tr("Unsafe"):tr("Unknown")});
        }
    }
    QVector<ForestChart::Estimate> estimates;
    for(qsizetype i=page_*calibrationreport::pageSize;i<std::min(rows.size(),(page_+1)*calibrationreport::pageSize);++i){
        const auto &r=rows.at(i);const auto &e=r.estimate;
        estimates.push_back({QStringLiteral("%1: %2 → %3").arg(r.key,r.reference,r.value),e.mean,e.lo,e.hi});
        append(effects_,{r.key,r.reference,r.value,QString::number(e.mean,'g',5),QString::number(e.lo,'g',5),QString::number(e.hi,'g',5),state(r.seen),
          QStringLiteral("%1 / %2").arg(number(r.z),number(r.threshold)),r.unsafe.toBool()?tr("Unsafe"):r.softUnsafe.toBool()?tr("Soft-unsafe"):r.unsafe.isBool()&&r.softUnsafe.isBool()?tr("No known unsafe combination"):tr("Unknown")});
    }
    double scale=0.0;
    for(const auto &r:rows)scale=std::max({scale,std::abs(r.estimate.lo),std::abs(r.estimate.hi)});
    if(theme::experimentalEnabled())scale=ForestChart::readableScale(estimates);
    forest_->setEstimates(estimates,scale);
}
void CalibrationReportPage::displayBaselines(){
    const auto records=report_.value("baselines").toObject().value("records").toArray();
    const auto quality=report_.value("quality").toObject().value("records").toArray();
    const auto phase=baselinePhase_->currentData().toString();
    if(baselineMetric_->count()==0){
        const QSignalBlocker block(baselineMetric_);
        baselineMetric_->addItems(calibrationreport::baselineMetrics(records,phase));
    }
    const auto metric=baselineMetric_->currentText();
    const auto date=[](qint64 t){return QDateTime::fromSecsSinceEpoch(t).toString(Qt::ISODate);};
    const auto day=[this](qint64 t){return locale().toString(QDateTime::fromSecsSinceEpoch(t),QStringLiteral("d MMM HH:mm"));};
    baselines_->setRowCount(0);
    QVector<LineChart::Point> medians,noise;
    for(const auto &p:calibrationreport::baselineSeries(records,phase,metric)){
        const auto sd=p.sd?QString::number(*p.sd,'g',5):tr("Unknown");
        if(theme::experimentalEnabled())
            medians.push_back({double(p.t),p.median,day(p.t),false,tr("session %1").arg(value(p.session))+(p.sd?QStringLiteral(" · ± ")+sd:QString()),p.sd.value_or(0)});
        else medians.push_back({double(p.t),p.median,tr("%1 · session %2 · median %3 ± %4").arg(date(p.t),value(p.session),QString::number(p.median,'g',5),sd)});
        const auto shift=calibrationreport::shiftRecorded(quality,p.session,phase);
        append(baselines_,{date(p.t),value(p.session),QString::number(p.median,'g',5),sd,value(p.src),value(p.cx),shift?state(*shift):tr("Unknown")});
    }
    for(const auto &p:calibrationreport::noiseSeries(quality,phase,noiseObjective_->currentIndex()))
        if(theme::experimentalEnabled())noise.push_back({double(p.t),100.0*p.noise,day(p.t),false,tr("session %1").arg(value(p.session))});
        else noise.push_back({double(p.t),100.0*p.noise,tr("%1 · session %2 · noise %3%").arg(date(p.t),value(p.session),QString::number(100.0*p.noise,'g',3))});
    baselines_->resizeColumnsToContents();
    baselineChart_->setPoints(medians,QString(),QStringLiteral("median"));
    noiseChart_->setPoints(noise,QStringLiteral("%"),QStringLiteral("noise_percent"));
}
void CalibrationReportPage::displayPlan(const QJsonObject &r){
    QStringList lines{signatureState(r),tr("Depth: %1; budget (seconds): %2").arg(value(r.value("depth")),value(r.value("budget_seconds")))};
    for(const auto &p:r.value("phases").toArray()){
        const auto phase=p.toObject();lines<<tr("%1: %2 — %3").arg(value(phase.value("phase")),value(phase.value("strategy")),value(phase.value("progress").toObject().value("line")));
    }
    lines<<tr("Storage: %1").arg(value(r.value("storage")));
    planSummary_->setPlainText(lines.join('\n'));planRows_->setRowCount(0);
    for(const auto &v:r.value("items").toArray()){
        const auto i=v.toObject();append(planRows_,{value(i.value("phase")),value(i.value("key")),value(i.value("reference")),value(i.value("values")),number(i.value("estimated_seconds")),value(i.value("coverage"))});
    }
    for(const auto &v:r.value("skipped").toArray()){
        const auto i=v.toObject();append(planRows_,{tr("Skipped"),value(i.value("key")),QString(),QString(),QString(),value(i.value("reason"))});
    }
}
