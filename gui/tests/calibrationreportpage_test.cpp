#include "../src/calibrationreportpage.h"
#include "../src/calibrationreportmodel.h"
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include <functional>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"Failed: %s\n",#x);return 1;}}while(false)
static bool write(const QString &path,const QByteArray &bytes){
    QFile f(path);return f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size();
}
static bool until(const std::function<bool()> &check,int ms=5000){
    QElapsedTimer t;t.start();
    while(t.elapsed()<ms){QCoreApplication::processEvents();if(check())return true;QThread::msleep(5);}
    return false;
}
int main(int argc,char **argv){
    QApplication app(argc,argv);
    CHECK(!calibrationreport::parse("{}",false));
    CHECK(!calibrationreport::parse(QByteArray(calibrationreport::maxBytes+1,' '),false));
    CHECK(!calibrationreport::interval(QJsonObject{{"mean",0.3},{"lo90",0.4},{"hi90",0.8},{"sd",0.1}}));
    CHECK(!calibrationreport::interval(QJsonObject{{"mean",0.3},{"lo90",0.1},{"hi90",0.8},{"sd",-0.1}}));
    QJsonArray effects;
    const auto estimate=QJsonObject{{"mean",0.05},{"lo90",-0.01},{"hi90",0.11},{"sd",0.036}};
    for(int i=0;i<1500;++i)effects.append(QJsonObject{{"key",QString("knob_%1").arg(i)},{"reference","60"},{"value","10"},
        {"objectives",QJsonArray{estimate,QJsonValue(),QJsonValue(),QJsonValue()}},{"seen",true},{"seen_z",2.8},{"seen_threshold",2.4},{"unsafe",false},{"soft_unsafe",false}});
    QJsonObject phase{{"phase","idle"},{"rows",3500},{"sessions",12},{"effect_total",effects.size()},{"effects",effects},
        {"model",QJsonObject{{"objectives",QJsonArray{QJsonObject{{"objective","latency"},{"available",true},{"nobs",1100},{"loo_r2",0.7},{"cover90",0.9},{"loso_r2",0.4},{"loso_cover90",0.8},{"sd_multiplier",1.2}}}}}}};
    QJsonObject report{{"schema",1},{"kind","calibration_report"},{"signature_status","current"},{"rows",3500},{"phases",QJsonArray{phase}}};
    // C6 baseline drift: out-of-order sessions, a missing robust SD, an invalid time and another phase.
    const QJsonArray baselines{
        QJsonObject{{"t",1767300000},{"sess",2},{"phase","idle"},{"src","rapl"},{"m",QJsonObject{{"wake_p99",QJsonArray{42.0,QJsonValue()}},{"idle_w",QJsonArray{3.1,0.2}}}}},
        QJsonObject{{"t",1767200000},{"sess",1},{"phase","idle"},{"src","rapl"},{"m",QJsonObject{{"wake_p99",QJsonArray{40.0,1.5}}}}},
        QJsonObject{{"t",0},{"sess",3},{"phase","idle"},{"m",QJsonObject{{"wake_p99",QJsonArray{99.0,1.0}}}}},
        QJsonObject{{"t",1767400000},{"sess",4},{"phase","load"},{"m",QJsonObject{{"pkg_w",QJsonArray{25.0,1.0}}}}}};
    const QJsonArray quality{
        QJsonObject{{"t",1767200000},{"sess",1},{"phase","idle"},{"runs",49},{"weak",40},{"weak_now",1},{"kept",28},{"noise",QJsonArray{0.012,QJsonValue(),0.03,QJsonValue()}}},
        QJsonObject{{"t",1767300000},{"sess",2},{"phase","idle"},{"noise",QJsonArray{0.02}},{"baseline_shift",QJsonArray{QJsonObject{{"rel",0.1}}}}}};
    CHECK((calibrationreport::baselineMetrics(baselines,"idle")==QStringList{"idle_w","wake_p99"}));
    const auto series=calibrationreport::baselineSeries(baselines,"idle","wake_p99");
    CHECK(series.size()==2&&series[0].session==1&&series[1].median==42.0&&series[0].sd==1.5&&!series[1].sd);
    CHECK(calibrationreport::shiftRecorded(quality,2,"idle")==true&&calibrationreport::shiftRecorded(quality,1,"idle")==false);
    CHECK(!calibrationreport::shiftRecorded(quality,4,"load"));
    CHECK(calibrationreport::noiseSeries(quality,"idle",0).size()==2&&calibrationreport::noiseSeries(quality,"idle",2).size()==1);
    CHECK(calibrationreport::noiseSeries(quality,"idle",4).isEmpty());
    report["baselines"]=QJsonObject{{"total",4},{"records",baselines}};
    report["quality"]=QJsonObject{{"total",2},{"records",quality}};
    const auto blob=QJsonDocument(report).toJson(QJsonDocument::Compact);
    CHECK(calibrationreport::parse(blob,false));CHECK(!calibrationreport::parse(blob,true));
    CHECK(calibrationreport::effects(effects,0,"knob_1499").size()==1);
    CHECK(calibrationreport::effects(effects,1,{}).isEmpty());
    QTemporaryDir tmp;CHECK(tmp.isValid());
    const auto json=tmp.filePath("report.json"),program=tmp.filePath("helper");
    CHECK(write(json,blob));
    CHECK(write(program,"#!/bin/sh\n[ \"$1 $2\" = '--show --json' ] || exit 2\nexec cat '"+json.toUtf8()+"'\n"));
    CHECK(QFile::setPermissions(program,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
    QElapsedTimer timer;timer.start();
    auto *page=new CalibrationReportPage(nullptr,program);page->resize(1050,700);page->show();
    CHECK(timer.elapsed()<1000); // asynchronous initial display, not the fitter's CPU duration
    auto *models=page->findChild<QTableWidget*>("calibrationModelTable");
    auto *rows=page->findChild<QTableWidget*>("calibrationEffectsTable");CHECK(models&&rows);
    CHECK(until([&]{return models->rowCount()==1;}));
    CHECK(rows->rowCount()==16);CHECK(models->item(0,5)->text()=="0.4");
    CHECK(models->item(0,6)->text()=="80%");
    auto *sessions=page->findChild<QTableWidget*>("calibrationQualityTable");
    CHECK(sessions&&sessions->rowCount()==2&&sessions->item(0,4)->text()=="40"&&sessions->item(0,5)->text()=="1 of 28");
    CHECK(sessions->item(1,5)->text()=="Unknown"); // from a helper that does not say it
    auto *drift=page->findChild<QTableWidget*>("calibrationBaselineTable");
    auto *metric=page->findChild<QComboBox*>("calibrationBaselineMetric");
    auto *driftPhase=page->findChild<QComboBox*>("calibrationBaselinePhase");
    CHECK(drift&&metric&&driftPhase);
    CHECK(metric->count()==2&&metric->currentText()=="idle_w"&&drift->rowCount()==1);
    metric->setCurrentText("wake_p99");
    CHECK(drift->rowCount()==2&&drift->item(0,1)->text()=="1"&&drift->item(0,3)->text()=="1.5");
    CHECK(drift->item(1,3)->text()=="Unknown"&&drift->item(1,6)->text()=="Yes"&&drift->item(0,6)->text()=="No");
    driftPhase->setCurrentIndex(driftPhase->findData("load"));
    CHECK(metric->count()==1&&drift->rowCount()==1&&drift->item(0,6)->text()=="Unknown");
    // Missing phase data, with legacy mean but no fabricated confidence interval.
    report["phases"]=QJsonArray{QJsonObject{{"phase","idle"},{"effects",QJsonArray{}},{"model",QJsonValue()}}};
    report["legacy_effects"]=QJsonArray{QJsonObject{{"key","vm.swappiness"},{"value","10"},{"reference","60"},{"phase","idle"},{"objectives",QJsonArray{0.12,QJsonValue(),QJsonValue(),QJsonValue()}}}};
    CHECK(write(json,QJsonDocument(report).toJson()));
    QPushButton *refresh=nullptr;for(auto *b:page->findChildren<QPushButton*>())if(b->text()=="Refresh model")refresh=b;
    CHECK(refresh);refresh->click();
    CHECK(until([&]{return rows->rowCount()==1&&rows->item(0,0)->text()=="vm.swappiness";}));
    CHECK(rows->item(0,4)->text()=="Unknown");
    const auto plan=QJsonObject{{"schema",1},{"kind","calibration_plan"},{"signature_status","missing"},{"phases",QJsonArray{}},
        {"items",QJsonArray{QJsonObject{{"phase","idle"},{"key","vm.swappiness"},{"reference","60"},{"values",QJsonArray{"10"}},{"estimated_seconds",12},{"coverage",0}}}},{"skipped",QJsonArray{}}};
    CHECK(write(json,QJsonDocument(plan).toJson()));
    CHECK(write(program,"#!/bin/sh\n[ \"$1 $2\" = '--list --json' ] || exit 2\nexec cat '"+json.toUtf8()+"'\n"));
    QPushButton *planButton=nullptr;for(auto *b:page->findChildren<QPushButton*>())if(b->text()=="Inspect current plan")planButton=b;
    CHECK(planButton);planButton->click();
    auto *status=page->findChild<QLabel*>("calibrationReportStatus");
    CHECK(until([&]{return status&&status->text().contains("Plan: No signature yet");}));
    CHECK(rows->rowCount()==1); // model/plan are independent
    // Dedicated lightweight history request (not a model refit, no root command).
    const QString runId="0123456789abcdef0123456789abcdef";
    auto ci=QJsonObject{{"mean",0.05},{"se",0.01},{"ci",QJsonArray{0.01,0.09}},{"blocks",4},{"level",0.95}};
    CHECK(calibrationreport::pairedInterval(ci));
    auto invalid=ci;invalid["ci"]=QJsonArray{0.07,0.09};CHECK(!calibrationreport::pairedInterval(invalid));
    invalid=ci;invalid["blocks"]=1;CHECK(!calibrationreport::pairedInterval(invalid));
    const auto history=QJsonObject{{"schema",1},{"kind","verification_history"},{"signature_status","current"},
        {"verify",QJsonObject{{"total",2},{"records",QJsonArray{
            QJsonObject{{"preset","old"},{"objectives",QJsonObject{{"latency",QJsonArray{0.04,0.02}}}} },
            QJsonObject{{"preset","new"},{"run_id",runId},{"rounds",4},{"complete",true},{"passed",false},
                {"coverage_confirmed",true},{"context_confirmed",true},{"restore_confirmed",true},
                {"objective_intervals",QJsonObject{{"latency",ci},{"power",QJsonValue()}}},
                {"prediction_check",QJsonObject{{"state","surprise"},{"modelled",2},{"changes",2}}}}
        }}}}};
    CHECK(calibrationreport::parseHistory(QJsonDocument(history).toJson()));
    CHECK(!calibrationreport::parseHistory(blob));
    CHECK(write(json,QJsonDocument(history).toJson()));
    CHECK(write(program,"#!/bin/sh\n[ \"$1 $2\" = '--verify-history --json' ] || exit 2\nexec cat '"+json.toUtf8()+"'\n"));
    auto *verify=page->findChild<QTableWidget*>("calibrationVerifyTable");
    auto *objectives=page->findChild<QTableWidget*>("calibrationVerifyObjectives");
    auto *result=page->findChild<QPlainTextEdit*>("calibrationVerifyResult");
    CHECK(verify&&objectives&&result);
    page->showVerifyHistory(runId);
    CHECK(until([&]{return verify->rowCount()==2&&objectives->rowCount()==2&&result->toPlainText().contains("SURPRISE");}));
    CHECK(objectives->item(0,3)->text()=="0.01");CHECK(objectives->item(0,5)->text()=="95%");
    CHECK(objectives->item(1,3)->text()=="Unknown");
    CHECK(result->toPlainText().contains("Not passed"));
    verify->selectRow(0);
    CHECK(until([&]{return objectives->rowCount()==1&&objectives->item(0,1)->text()=="0.04";}));
    CHECK(objectives->item(0,3)->text()=="Unknown"); // no retrospective CI invented
    page->showVerifyHistory("0123456789abcdef0123456789abcdee");
    CHECK(until([&]{return result->toPlainText().contains("No measurement record for run");}));
    CHECK(objectives->rowCount()==0);
    // Opened straight at the history: the page's own model request waits for it instead of being lost.
    const auto modelJson=tmp.filePath("model.json");CHECK(write(modelJson,blob));
    CHECK(write(program,"#!/bin/sh\ncase \"$1\" in --show) exec cat '"+modelJson.toUtf8()+"';; --verify-history) exec cat '"+json.toUtf8()+"';; esac\nexit 2\n"));
    auto *direct=new CalibrationReportPage(nullptr,program);direct->showVerifyHistory(runId);
    CHECK(until([&]{return direct->findChild<QTableWidget*>("calibrationVerifyTable")->rowCount()==2&&direct->findChild<QTableWidget*>("calibrationModelTable")->rowCount()==1;}));
    delete direct;
    // Settings left out of calibration: the list, and taking one back.
    const auto left=[](QJsonArray parked,QJsonArray back){return QJsonDocument(QJsonObject{{"schema",1},{"kind","calibration_parked"},{"signature_status","current"},
        {"min_sessions",3},{"parked",parked},{"taken_back",back}}).toJson();};
    const QJsonObject byData{{"key","vm.example"},{"label","Example"},{"by","data"},{"t",1767200000},{"kernel","7.4.0"},{"other_kernel",false},{"active",true},
        {"reference","60"},{"values",QJsonArray{"10","100"}},{"sessions",9},{"runs",210},
        {"effect",QJsonObject{{"value","10"},{"phase","load"},{"goal","gaming"},{"mean",0.004},{"lo",-0.007},{"hi",0.015}}}};
    const QJsonObject byUser{{"key","vm.other"},{"label",QJsonValue()},{"by","user"},{"t",1767200000},{"kernel","7.3.0"},{"other_kernel",true},{"active",true}};
    CHECK(!calibrationreport::parseParked(blob));CHECK(!calibrationreport::parseParked("{}"));
    const auto parkedJson=tmp.filePath("parked.json");CHECK(write(parkedJson,left({byData,byUser},{})));
    CHECK(write(program,"#!/bin/sh\ncase \"$1\" in --show) exec cat '"+modelJson.toUtf8()+"';; --parked) exec cat '"+parkedJson.toUtf8()+"';; esac\nexit 2\n"));
    QStringList asked;QString refusal="a calibration is running";
    auto *lists=new CalibrationReportPage(nullptr,program,[&](const QStringList &keys,QObject *,std::function<void(const QString &)> done){asked=keys;done(refusal);});
    auto *parked=lists->findChild<QTableWidget*>("calibrationParkedTable");
    auto *back=lists->findChild<QPushButton*>("calibrationParkedBack");
    auto *note=lists->findChild<QLabel*>("calibrationParkedNote"),*answer=lists->findChild<QLabel*>("calibrationParkedState");
    CHECK(parked&&back&&note&&answer);
    CHECK(until([&]{return parked->rowCount()==2;}));
    CHECK(parked->item(0,0)->text()=="Example"&&parked->item(1,0)->text()=="vm.other");
    CHECK(parked->item(0,3)->text().contains("9")&&parked->item(0,4)->text().contains("+0.4")&&parked->item(1,1)->text()=="Left out by you");
    CHECK(!back->isEnabled());parked->selectRow(0);CHECK(back->isEnabled());
    back->click();
    CHECK(asked==QStringList{"vm.example"}&&answer->text().contains(refusal)&&parked->rowCount()==2&&back->isEnabled());
    refusal.clear();CHECK(write(parkedJson,left({byUser},{QJsonObject{{"key","vm.example"},{"label","Example"},{"t",1767300000}}})));
    back->click();
    CHECK(until([&]{return parked->rowCount()==1&&note->text().contains("Example");}));
    CHECK(answer->isHidden()&&!back->isEnabled());
    delete lists;
    // The list is judged with the margin the calibration itself will use.
    QSettings::setPath(QSettings::NativeFormat,QSettings::UserScope,tmp.filePath("config"));
    QCoreApplication::setOrganizationName("centurion-test");QCoreApplication::setApplicationName("calibrationreportpage");
    QSettings().setValue("autotune/decision_margins",QByteArray(R"({"estimate":0.02,"measured":0.05})"));
    CHECK(write(program,"#!/bin/sh\ncase \"$*\" in '--show --json') exec cat '"+modelJson.toUtf8()+"';; '--parked --json --measured-margin 0.05') exec cat '"+parkedJson.toUtf8()+"';; esac\nexit 2\n"));
    lists=new CalibrationReportPage(nullptr,program);
    parked=lists->findChild<QTableWidget*>("calibrationParkedTable");CHECK(parked);
    CHECK(until([&]{return parked->rowCount()==1;}));
    delete lists;
    // Destroy with a running request; no synchronous wait on a hung fitter.
    CHECK(write(program,"#!/bin/sh\nexec sleep 10\n"));refresh->click();
    QCoreApplication::processEvents();timer.restart();delete page;CHECK(timer.elapsed()<1000);
    until([]{return false;},75);
    std::puts("PASS: schema, invalid intervals, 3500-row report, 1500 paginated effects, old estimate and process teardown");
    return 0;
}
