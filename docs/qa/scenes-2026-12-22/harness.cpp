// Runs the real SceneEngine / ScenesTab offscreen with a fake pkexec and platform profile. See run.sh.
#include "mainwindow.h"
#include "scenes.h"
#include "scenestab.h"
#include "unlock.h"
#include "theme.h"
#include "platformprofile.h"
#include "privileged.h"
#include <QtWidgets>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include "telemetryservice.h"
#include "dgpupage.h"
#include "overviewpage.h"
#include "userhelper.h"
#include <functional>
namespace sysinfo { QString testHwmon="/nonexistent", testPower, testPowercap="/nonexistent", testDrm="/nonexistent"; std::function<void()> testChipCheck=[]{}; qint64 testSuspend=0;
telemetry::Tick testClock{10000}; std::function<PresentationReading(PresentationMetric)> testReader=[](PresentationMetric){return PresentationReading{};}; }
std::function<QString()> testCharge=[]{return QString();}; QString testFanHwmon; std::function<QHash<QString,int>()> testFirmware=[]{return QHash<QString,int>();};
QString testDgpuPath; std::function<DgpuPage::Report()> testDgpuSweep=[]{return DgpuPage::Report{};}; std::function<void(const QJsonObject&)> testDgpuUsage=[](const QJsonObject&){};
std::function<std::optional<QJsonObject>()> testHistoryReader=[]{return std::optional<QJsonObject>{};}; std::function<bool()> testOverviewGpu=[]{return false;}; std::function<void(QJsonObject,userhelper::Callback)> testOverviewHelper=[](QJsonObject,userhelper::Callback){};
#define SAY(...) do{ qInfo().noquote()<<"AUDIT"<<__VA_ARGS__; }while(0)
static QString D; static MainWindow*W; static SceneEngine*E;
static void put(const QString&p,const QByteArray&b){QDir().mkpath(QFileInfo(p).path());QFile f(p);f.open(QIODevice::WriteOnly);f.write(b);}
static QByteArray get(const QString&p){QFile f(p);f.open(QIODevice::ReadOnly);return f.readAll();}
static QString prof(){return get(D+"/pp/platform-profile-0/profile").trimmed();}
static QJsonObject st(){return QJsonDocument::fromJson(get(D+"/run/centurion/scene.json")).object();}
static void wait(int ms){QEventLoop l;QTimer::singleShot(ms,&l,&QEventLoop::quit);l.exec();}
static void idle(int max=20000){QElapsedTimer t;t.start();wait(50);while(E->busy_&&t.elapsed()<max)wait(50);}
static QString comps(){QStringList o;for(auto&i:E->summary_.items())o<<QString::fromStdString(i.step+"="+i.state+(i.detail.empty()?"":" ("+i.detail+")"));return o.join(" | ");}
static void rep(const char*t){SAY(t<<"scene"<<E->current_<<"outcome"<<E->lastOutcome_<<"ok"<<E->ok_<<"profile"<<prof()<<"partial"<<st()["partial"].toBool()<<"\n   "<<comps());}
static void mk(const QString&n,const char*json){put(scenes::dir()+"/"+n+".json",json);}
int main(int c,char**v){
  D=qEnvironmentVariable("AUD_DIR"); QApplication a(c,v); QString T=v[1];
  put(D+"/pp/platform-profile-0/name","lenovo-wmi-gamezone");put(D+"/pp/platform-profile-0/choices","low-power balanced performance custom");put(D+"/pp/platform-profile-0/profile","balanced");
  put(D+"/ps/ACAD/type","Mains");put(D+"/ps/ACAD/online","1");sysinfo::testPower=D+"/ps";
  QStandardPaths::setTestModeEnabled(false); theme::load(); theme::apply(a);
  mk("A",R"({"platform_profile":"balanced"})");mk("B",R"({"platform_profile":"performance"})");
  if(T=="rule"||T=="autosave") put(scenes::dir()+"/../scenes.json",R"({"auto":true,"on_ac":"A","on_battery":"Gone","on_resume":true,"rules":[{"process":"foo","scene":"B","gamemode":false}]})");
  MainWindow w;W=&w;E=w.scenes(); unlock::Manager::instance().unlocked_=true; unlock::Manager::instance().session_=1;
  QObject::connect(E,&SceneEngine::finished,[](const QString&n,bool ok,const QStringList&l){SAY("  finished"<<n<<ok<<l.join(" // ").left(500));});
  wait(300);
  const QString lk=D+"/run/centurion/scene-write.lock";
  if(T=="lock"){
    E->apply("A","manual");idle();rep("prior");
    int fd=::open(lk.toUtf8(),O_RDWR|O_CREAT,0600);flock(fd,LOCK_EX);
    QObject ctx;auto lease=privileged::acquireCoSearchLease(&ctx);int calls=0;QString got;
    bool s=E->applyTracked("B",lease,[&](const QString&o,bool){++calls;got=o;});
    SAY("tracked started"<<s);QElapsedTimer t;t.start();while(t.elapsed()<33000)wait(200);
    SAY("after 33s: busy"<<E->busy_<<"callback calls"<<calls<<"trackedDone_ still set"<<bool(E->trackedDone_)<<"lease"<<(E->trackedCpuLease_!=0)<<"lastOutcome"<<E->lastOutcome_);
    close(fd);privileged::releaseCpuCurveLease(lease);E->apply("A","manual");idle();
    SAY("later unrelated manual apply -> callback calls"<<calls<<got);
  } else if(T=="lockmanual"){
    E->apply("A","manual");idle();rep("prior");int fd=::open(lk.toUtf8(),O_RDWR|O_CREAT,0600);flock(fd,LOCK_EX);
    int started=0;QObject::connect(E,&SceneEngine::started,[&]{++started;});
    E->apply("B","manual");QElapsedTimer t;t.start();while(t.elapsed()<32500)wait(200);
    SAY("timeout: started signals"<<started<<"lastOutcome"<<E->lastOutcome_<<"components"<<comps());close(fd);
  } else if(T=="exit"){
    mk("A",R"({"platform_profile":"balanced","studio":{"exit":"/bin/true x1"}})");
    mk("B",R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"recover":true}})");
    E->apply("A","dbus");idle();rep("A(auto)");E->apply("B","manual");idle();rep("B(manual)");
  } else if(T=="after"){
    mk("B",R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"recover":true,"after":"/nonexistent-program"}})");
    E->apply("B","manual");idle();rep("B after-hook fails");
  } else if(T=="cond"){
    mk("B",R"({"platform_profile":"performance","studio":{"failure":"/bin/true f"}})");E->apply("B","manual");idle();rep("failure hook on success");
  } else if(T=="gamehook"){
    mk("B",R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"command":"/bin/true cmd","studio":{"before":"/bin/true b"}})");
    put(D+"/run/centurion/scene.json",R"({"active":"A","game_scene":"A","scene_generation":"g"})");
    E->apply("B","manual");idle();rep("manual during game");
  } else if(T=="amd"){
    mk("B",R"({"platform_profile":"performance","gpu_curve":{"profile":"UV"},"studio":{"amd":"X"}})");E->apply("B","tray");idle();rep("tray amd");
  } else if(T=="policy"){
    mk("B",R"({"platform_profile":"performance","studio":{"adaptive":true}})");E->apply("B","manual");idle();rep("adaptive");wait(300);
    SAY("policy timer after GUI apply"<<E->policyTimer_->isActive()<<"allowed"<<E->policyAllowed());
    auto o=st();o["scene_generation"]="game1";o["active"]="A";put(D+"/run/centurion/scene.json",QJsonDocument(o).toJson());E->externalStateChanged();
    o["scene_generation"]="post1";o["active"]="B";put(D+"/run/centurion/scene.json",QJsonDocument(o).toJson());E->externalStateChanged();
    SAY("back in B after game: active"<<E->active()<<"policy timer"<<E->policyTimer_->isActive()<<"activeStudio empty"<<E->activeStudio_.isEmpty());
  } else if(T=="pending"){
    mk("B",R"({"platform_profile":"performance","command":"/bin/true"})");E->nextAuto_=true;E->applyScene("B","automatic");
    E->apply("A","manual");SAY("queued"<<E->pending_<<"auto"<<E->pendingAuto_);
    int fd=::open((D+"/run/centurion/gamemode-start.lock").toUtf8(),O_RDWR|O_CREAT,0600);flock(fd,LOCK_EX);idle();
    SAY("pending after game takeover"<<E->pending_<<"outcome"<<E->lastOutcome_<<"active"<<E->active());close(fd);wait(2000);SAY("later active"<<E->active());
  } else if(T=="rule"){
    E->apply("A","manual");idle();E->ac_=true;
    E->rulePending_=true;E->rulePendingBase_="A";E->rulePendingBaseProfile_="balanced";E->rulePendingProfile_="performance";E->nextAuto_=true;
    E->applyScene("B","automatic process rule",st()["scene_generation"].toString());idle();
    SAY("rule active: owner"<<!E->ruleOwner_.isEmpty()<<prof());E->resumePassesLeft_=2;E->resumePass();idle();
    SAY("after resume pass: active"<<E->active()<<prof()<<"owner set"<<!E->ruleOwner_.isEmpty());
  } else if(T=="autosave"){
    auto*t=new ScenesTab(&w,new SceneTabState(E));t->show();wait(300);
    SAY("before: battery"<<E->autoConfig().onBattery<<"combo text"<<t->onBattery_->currentText()<<"rules"<<E->autoConfig().rules.size());
    t->resume_->click();wait(100);SAY("after toggling unrelated checkbox: battery"<<'['+E->autoConfig().onBattery+']'<<get(scenes::dir()+"/../scenes.json").simplified());
  } else if(T=="refresh"){
    mk("C",R"({"platform_profile":"balanced","display":{"refresh":59.94}})");
    auto*t=new ScenesTab(&w,new SceneTabState(E));t->show();t->ratesAsked_=true;t->rates_={59.94,60.0,165.0};t->setEditor(*scenes::load("C"));wait(100);
    SAY("stored"<<scenes::load("C")->refresh<<"editor"<<t->fromEditor().refresh<<"dirty"<<t->hasUnappliedChanges()<<"title"<<t->editor_->title());
    mk("C",R"({"platform_profile":"balanced","display":{"refresh":60.0}})");t->rates_={60.0,59.94};t->loaded_={};t->setEditor(*scenes::load("C"));
    SAY("order 60,59.94 stored 60 -> editor"<<t->fromEditor().refresh<<"dirty"<<t->hasUnappliedChanges());
    mk("C",R"({"platform_profile":"balanced","display":{"refresh":59.94}})");t->rates_={59.94,60.0};t->setEditor(*scenes::load("C"));
    QSettings k(QFileInfo(scenes::dir()).path()+"/scenes/.cards.ini",QSettings::IniFormat);k.setValue("locks/C",true);k.sync();SAY("locked"<<scenes::locked("C"));
    QTimer::singleShot(500,[]{if(auto*d=QApplication::activeModalWidget()){SAY("modal"<<d->windowTitle());d->close();}});
    t->applyCurrent();idle(3000);SAY("locked apply -> active"<<E->active()<<"status"<<t->status_->text());
  } else if(T=="layers"){
    mk("P",R"({"platform_profile":"custom","firmware":{"ppt_pl1_spl":55},"studio":{"mode":"2560x1600@165"}})");
    mk("K",R"({"platform_profile":"balanced","display":{"refresh":60},"studio":{"parent":"P"}})");
    auto r=scenes::resolve(*scenes::load("K"));SAY("resolved refresh"<<r->refresh<<"mode"<<r->studio["mode"].toString()<<"profile"<<r->platformProfile<<"fw"<<r->firmware.size());
    for(auto&x:E->orderedPreview(*r))SAY("  "<<x.join(" | "));E->apply("K","manual");idle();rep("K");
  } else if(T=="pop"){
    E->apply("A","manual");idle();E->pushScene("B");idle();SAY("stack"<<E->stack_.join(","));QFile::remove(scenes::dir()+"/A.json");
    E->popScene();idle();SAY("stack after pop"<<E->stack_.join(",")<<"active"<<E->active());E->popScene();idle();SAY("stack after 2nd pop"<<E->stack_.join(","));
  } else if(T=="names"){ mk("Game (1)",R"({"platform_profile":"balanced"})");mk("v1.2",R"({"platform_profile":"balanced"})");SAY("visible"<<scenes::names().join(","));
  } else if(T=="restart"){
    put(D+"/run/centurion/scene.json",R"({"active":"B","scene_generation":"old","partial":false})");mk("B",R"({"platform_profile":"performance","studio":{"adaptive":true,"exit":"/bin/true"}})");
    SceneEngine e2(&w);wait(500);SAY("fresh engine: active"<<e2.active()<<"policy timer"<<e2.policyTimer_->isActive()<<"studio empty"<<e2.activeStudio_.isEmpty());
  } else if(T=="lightprofile"){ mk("C",R"({"lighting":{"profile":0}})");auto*t=new ScenesTab(&w,new SceneTabState(E));t->setEditor(*scenes::load("C"));SAY("stored"<<scenes::load("C")->lightProfile<<"editor"<<t->fromEditor().lightProfile<<"dirty"<<t->hasUnappliedChanges());
  }
  fflush(nullptr);_exit(0);
}
