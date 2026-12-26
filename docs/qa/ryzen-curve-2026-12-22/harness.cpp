// Drives the real RyzenTab offscreen against a simulated SMU (no hardware, no pkexec). See run.sh.
// Acceptance checks for the RC-xx findings; output.txt is the run before the fixes.
#include <QtWidgets>
#include <functional>
#include <optional>
#include <memory>
#include <vector>
#include <map>
#include <set>
#include <chrono>
#include <sstream>
#include <QtNetwork>
#define private public
#define protected public
#include "ryzentab.h"
#include "unlock.h"
#include "ryzenadvanced.h"
#include "trialbar.h"
#undef private
#undef protected
#include "privileged.h"
#include "theme.h"
#include "consolelog.h"
#include "scenes.h"
#include "smulayout.h"
// ---- fake helper: ryzen-co-helper semantics (reset_first=true) on a 2x8 Fire Range model
static QMap<QPair<int,int>,int> smu; static QStringList ops; static QJsonObject last; static QJsonObject forced;
static void touch(){static int n=0;QFile f(QStringLiteral(FX "/run/co-state.json"));f.open(QIODevice::WriteOnly);f.write("{\"n\":"+QByteArray(++n%50+1,'1')+"}");}
namespace privileged {
QString helperPath(const QString&s){return "/opt/fake/"+s;} QString pkexecPath(){return {};}
QString Result::message() const {return error.isEmpty()?json.value("error").toString():error;}
bool coSearchActive(){return false;} QString coSearchUnavailable(){return "search";}
void runUntilExit(const QString&,const QJsonObject&q,QObject*c,Callback cb,int,std::function<void()>,std::uint64_t){
  Result r;r.reached=true; QString op=q["op"].toString(); if(op=="trial_apply")op=q["action"].toString(); ops<<q["op"].toString(); auto p=q["params"].toObject(); if(op.startsWith("set_"))last=q;
  QJsonObject o{{"ok",true}};
  if(!forced.isEmpty()&&op!="read_curve"){o=forced;forced={};}
  else if(op=="set_coall"||op=="reset"){int v=op=="reset"?0:p["value"].toInt();for(auto&x:smu)x=v;touch();o["verification"]="verified";}
  else if(op=="set_coper_batch"){for(auto&x:smu)x=0;for(auto v:p["entries"].toArray()){auto e=v.toObject();smu[{e["ccd"].toInt(),e["core"].toInt()}]=e["coper"].toInt();}touch();o["verification"]="verified";}
  else if(op=="read_curve"){QJsonArray a;std::set<int> s;for(auto i=smu.cbegin();i!=smu.cend();++i){a<<QJsonObject{{"ccd",i.key().first},{"slot",i.key().second},{"coper",i.value()}};s.insert(i.value());}
    o["live_readback"]=true;o["offsets"]=QJsonObject{{"coall",s.size()==1?QJsonValue(*s.begin()):QJsonValue()},{"cores",a}};}
  if(q["op"]=="trial_apply"&&o["ok"].toBool()){o["trial"]="id1";o["deadline_ms"]=TrialBar::nowMs()+30000;}
  r.json=o; QPointer<QObject> g(c); QTimer::singleShot(5,qApp,[=]{if(g)cb(r);});}
}
namespace unlock{Manager::Manager(){} Manager&Manager::instance(){static Manager m;return m;} bool Manager::eventFilter(QObject*,QEvent*){return false;}}
void SceneEngine::applyCpuProfile(const QString&,bool,Done,std::uint64_t,const QString&){}
static void setUnlock(bool u){auto&m=unlock::Manager::instance();m.unlocked_=u;if(u)++m.session_;Q_EMIT m.changed(u);}
static void spin(int ms=80){QEventLoop l;QTimer::singleShot(ms,&l,&QEventLoop::quit);l.exec();}
static QString cells(RyzenTab&t){QStringList a;for(auto&s:t.slots_)a<<(s.entry->text().isEmpty()?"_":s.entry->text());return "coall="+t.coall_->text()+" cores="+a.join(',');}
static QString smuS(){QStringList a;for(int v:smu)a<<QString::number(v);return a.join(',');}
// Answers the next dialogs: buttons of message boxes by text ("" = default), the profile name dialog with `name`.
static QStringList boxes;
static void answer(const QString&button,const QString&name={}){auto*t=new QTimer(qApp);auto left=std::make_shared<int>(40);QObject::connect(t,&QTimer::timeout,[=]{if(!--*left){t->deleteLater();return;}
  for(auto*w:QApplication::topLevelWidgets()){if(!w->isVisible())continue;
    if(auto*d=qobject_cast<QInputDialog*>(w)){d->setTextValue(name);d->accept();}
    else if(auto*m=qobject_cast<QMessageBox*>(w)){boxes<<m->text();QAbstractButton*hit=nullptr;for(auto*b:m->buttons())if(b->text().remove('&')==button)hit=b;if(hit)hit->click();else m->reject();}}});t->start(10);}
static void save(RyzenTab&t,const QString&name,const QString&button={}){boxes.clear();answer(button,name);t.saveProfile();spin(450);}
static QJsonObject prof(const QString&n){QFile f(ryzen::profilesDir()+"/"+n+".json");f.open(QIODevice::ReadOnly);return QJsonDocument::fromJson(f.readAll()).object();}
static void live(RyzenTab&t){t.loadedName_.clear();t.requestLiveOffsets();spin();}
static int failed=0;
static void check(bool ok,const char*what,const QString&got={}){qInfo().noquote()<<(ok?"ok  ":"FAIL")<<what<<(ok?QString():"| got: "+got);failed+=!ok;}
static QString all(int v){return QStringList(16,QString::number(v)).join(',');}
static QString field(RyzenTab&t,int i){return t.slots_[i].entry->text();}
int main(int c,char**v){QApplication app(c,v);theme::apply(app);QTranslator tr;if(c>2&&qEnvironmentVariableIsSet("QM")&&tr.load(qEnvironmentVariable("QM")))app.installTranslator(&tr);
 for(int d=0;d<2;++d)for(int s=0;s<8;++s)smu[{d,s}]=-20;
 setUnlock(true); QStackedWidget host; auto*tp=new RyzenTab;auto&t=*tp;host.addWidget(tp);host.addWidget(new QWidget);host.resize(1765,765);host.show();spin(300);
 const QString mode=c>1?v[1]:"";
 if(mode=="shot"){const QString dir=c>2?v[2]:OUTD;host.grab().save(dir+"/unlocked.png");t.findChildren<QRadioButton*>().first()->setChecked(true);spin();host.grab().save(dir+"/ccd0.png");setUnlock(false);host.resize(1100,620);spin(200);host.grab().save(dir+"/locked_small.png");return 0;}
 if(mode=="harv"||mode=="smtoff"){
   if(mode=="harv"){smu.clear();for(int s:{0,1,3,4,6,7})smu[{0,s}]=-10-s;for(int s=0;s<8;++s)smu[{1,s}]=-20;}
   live(t);QJsonObject cpus;for(int i=0;i<32;++i)cpus[QString::number(i)]=QJsonObject{{"v",1.0},{"w",2.0}};t.showMsr(QJsonObject{{"cpus",cpus}});t.monitorTick();
   bool blank=true,full=true;for(int i=0;i<8;++i){auto&s=t.slots_[i];for(auto*l:{s.mhz,s.volt,s.watt,s.cppc})blank&=l->text()==QStringLiteral("–");full&=s.mhz->text()==QString::number(3000+i)&&s.volt->text()!=QStringLiteral("–");}
   if(mode=="harv"){check(blank,"RC-06 CCD with missing cores shows no telemetry per slot");check(t.mapNote_->isVisible(),"RC-06 the reason is on screen");check(t.slots_[2].row->toolTip().contains("unknown"),"RC-06 tooltip does not name a CPU",t.slots_[2].row->toolTip());
     check(t.slots_[8].mhz->text()=="3008","RC-06 the complete CCD keeps its telemetry",t.slots_[8].mhz->text());check(field(t,3)=="-13","RC-06 offsets stay in their slot",field(t,3));check(t.ccdPowers_[0]->isVisible()&&t.ccdPowers_[0]->text().contains("12"),"RC-06 the CCD total stays",t.ccdPowers_[0]->text());}
   if(mode=="harv"&&failed==0){t.coall_->setText("-10");for(auto&s:t.slots_)if(!s.entry->text().isEmpty())s.entry->setText("-10");save(t,"H","Cancel");check(boxes.isEmpty(),"RC-25 slots the CPU does not have raise no question",boxes.join('|'));}
   if(mode=="smtoff"){check(full,"RC-06 SMT off keeps the telemetry");check(!t.mapNote_->isVisible(),"RC-06 SMT off shows no notice");}
   return failed?1:0;}
 if(mode=="fused"){smu.clear();for(int s:{0,1,3,4,6,7})smu[{0,s}]=-10;for(int s=0;s<8;++s)smu[{1,s}]=-10;live(t);t.monitorTick();
   check(t.mapNote_->isVisible()&&t.slots_[2].mhz->text()==QStringLiteral("–")&&t.slots_[2].row->toolTip().contains("unknown"),"RC-28 cores numbered without a gap: the SMU's slots show the missing one",t.slots_[2].row->toolTip());
   check(!ryzen::slotMappingProblem(ryzen::detect()).isEmpty(),"RC-28 CO Search refuses per-core on it");check(t.slots_[8].mhz->text()=="3008","RC-28 the complete CCD keeps its telemetry",t.slots_[8].mhz->text());return failed?1:0;}
 if(mode=="parked"){ops.clear();
   check(!t.perCoreApply_->isEnabled(),"RC-04 Apply Per-Core is off while a CCD is parked");check(t.coreNote_->isVisible()&&t.coreNote_->text().contains("parked"),"RC-04 the reason is on screen",t.coreNote_->text());
   t.slots_[0].entry->setText("-3");check(!t.applyPerCore()&&ops.isEmpty(),"RC-04 no request is sent",ops.join(','));
   t.coall_->setText("-3");t.trial_->on_->setChecked(true);check(!t.applyAllCore()&&ops.isEmpty(),"RC-04 no all-core trial is sent",ops.join(','));t.trial_->on_->setChecked(false);
   check(t.applyAllCore(),"RC-04 plain all-core still works");spin();
   QFile::remove(FX "/run/tune/ccd-park.json");{QFile f(FX "/cpu/online");f.open(QIODevice::WriteOnly);f.write("0-31\n");}t.monitorTick();check(t.perCoreApply_->isEnabled(),"RC-04 the button returns when the CCD is online");
   return failed?1:0;}
 if(mode=="strix"){check(!t.perCoreApply_->isEnabled()&&!t.slots_[0].entry->isEnabled()&&!t.fillEntries_[0]->isEnabled(),"RC-11 per-core inputs are off");check(t.coreNote_->text().contains("monitoring"),"RC-11 the reason is on screen",t.coreNote_->text());
   check(t.coall_->isEnabled(),"RC-11 all-core stays available");return failed?1:0;}
 check(cells(t).startsWith("coall=-20 cores=-20"),"live values shown",cells(t));
 // RC-01
 t.coall_->setText("-10");save(t,"A","All-core");auto a=prof("A");
 check(boxes.size()==1,"RC-01 a mixed grid asks which offsets to save",boxes.join('|'));
 check(a["coall"].toInt()==-10&&a["cores"].toArray().isEmpty(),"RC-01 all-core profile holds no per-core value",QJsonDocument(a).toJson(QJsonDocument::Compact));
 t.applyAllCore();spin();check(last["params"].toObject()["profile"]=="A"&&smuS()==all(-10),"RC-01 all-core profile named by all-core apply",smuS());
 t.applyPerCore();spin();check(!last["params"].toObject().contains("profile"),"RC-01 all-core profile not named by per-core apply");
 save(t,"P","Per-core");a=prof("P");check(a["coall"].isNull()&&a["cores"].toArray().size()==16,"RC-01 per-core profile holds no all-core value");
 t.applyAllCore();spin();check(!last["params"].toObject().contains("profile"),"RC-01 per-core profile not named by all-core apply");
 check(t.liveNote_->isVisible()&&field(t,0)=="-20","RC-02 a loaded profile is kept, with a note",field(t,0));
 t.applyPerCore();spin();check(last["params"].toObject()["profile"]=="P"&&!t.liveNote_->isVisible(),"RC-01 per-core profile named by per-core apply");
 save(t,"X","Cancel");check(!QFile::exists(ryzen::profilesDir()+"/X.json"),"RC-01 Cancel saves nothing");
 // RC-02
 live(t);t.coall_->setText("-10");t.applyAllCore();spin();check(field(t,0)=="-10"&&field(t,15)=="-10","RC-02 slots follow an all-core apply",cells(t));
 t.applyReset();spin();check(t.coall_->text()=="0"&&field(t,0)=="0","RC-02 fields are 0 after reset",cells(t));
 t.slots_[0].entry->setText("-7");t.coall_->setText("-5");t.applyAllCore();spin();check(field(t,0)=="-7"&&t.liveNote_->isVisible(),"RC-02 unsaved per-core edits survive an all-core apply",cells(t));
 // RC-05
 live(t);t.slots_[0].entry->setText("-7");t.slots_[1].entry->setText("-8");host.setCurrentIndex(1);spin();touch();host.setCurrentIndex(0);spin(200);
 check(field(t,0)=="-7"&&field(t,1)=="-8","RC-05 unsaved offsets survive a tab switch",cells(t));check(t.liveNote_->isVisible(),"RC-05 the change is noted");
 t.liveCoRefresh_->click();spin();check(field(t,0)=="-5"&&!t.liveNote_->isVisible(),"RC-05 Refresh replaces them",cells(t));
 host.setCurrentIndex(1);spin();for(auto&x:smu)x=-9;touch();host.setCurrentIndex(0);spin(200);check(field(t,0)=="-9","RC-05 an unedited page still refreshes itself",cells(t));
 // RC-10
 t.slots_[2].entry->setText("25");save(t,"B");check(!QFile::exists(ryzen::profilesDir()+"/B.json")&&boxes.join('|').contains("25"),"RC-10 an out-of-range offset is not saved",boxes.join('|'));live(t);
 // RC-03
 t.rAll_->setChecked(false);for(auto*r:t.findChildren<QRadioButton*>())if(r->text().startsWith("CCD0 only"))r->setChecked(true);
 check(t.coreNote_->isVisible(),"RC-03 CCD0 only says the other CCD returns to 0");t.applyPerCore();spin();check(smuS()=="-9,-9,-9,-9,-9,-9,-9,-9,0,0,0,0,0,0,0,0","RC-03 and it does",smuS());t.rAll_->setChecked(true);check(!t.coreNote_->isVisible(),"RC-03 no note for all CCDs");
 // RC-07, lock
 t.msrOn_->setChecked(true);t.recording_=new QFile(OUTD "/rec",&t);t.recording_->open(QIODevice::WriteOnly);setUnlock(false);check(t.recordButton_->isEnabled(),"RC-07 a recording can be stopped while locked");
 t.recordButton_->click();check(!t.recording_&&!t.recordButton_->isEnabled(),"RC-07 and only stopped");
 check((!t.coreScroll_||(t.coreScroll_->isEnabled()&&t.coreScroll_->verticalScrollBar()->isEnabled()))&&!t.slots_[0].entry->isEnabled()&&!t.fillEntries_[0]->isEnabled()&&!t.perCoreApply_->isEnabled(),"RC-15 locked cores scroll but cannot be edited");setUnlock(true);
 // RC-08
 t.log_->clear();forced=QJsonObject{{"ok",false},{"error","CO mismatch"},{"verification","mismatch"},{"rollback",QJsonArray{}},{"rollback_verification","conflict"},{"rollback_detail","CCD0/S3 is 5: changed by another writer, not overwritten"},{"state","unknown"}};
 t.coall_->setText("-5");t.applyAllCore();spin();check(t.log_->toPlainText().contains("changed by another writer"),"RC-08 the conflict is logged",t.log_->toPlainText());
 // RC-09
 live(t);t.trial_->on_->setChecked(true);t.coall_->setText("-6");t.applyAllCore();spin();forced=QJsonObject{{"ok",false},{"error","Locked"}};t.trial_->keep_->click();spin();
 check(t.trial_->running()&&t.trial_->revert_->isVisible(),"RC-09 a refused Keep keeps the buttons",t.trial_->text_->text());
 for(auto&x:smu)x=-4;touch();forced=QJsonObject{{"ok",true},{"rollback_verification","verified"}};t.trial_->revert_->click();spin(150);check(!t.trial_->running()&&t.coall_->text()=="-4","RC-02 fields follow a revert",cells(t));
 forced={};t.applyAllCore();spin();forced=QJsonObject{{"ok",true},{"kept",true}};t.trial_->keep_->click();spin();check(!t.trial_->running(),"RC-09 an accepted Keep ends the trial");t.trial_->on_->setChecked(false);
 // RC-13
 t.showMsr(QJsonObject{{"pkg_w",55.5}});t.stopMsrStream();t.monitorTick();check(!t.packagePower_->text().contains("55"),"RC-13 a stopped stream leaves no live value",t.packagePower_->text());
 // RC-14
 t.reloadProfiles();t.profileCombo_->setCurrentIndex(t.profileCombo_->findData("A"));t.loadProfile();check(t.namedProfile("set_coall")["profile"]=="A","RC-14 loaded profile is named");
 answer("Yes");t.deleteProfile();spin(450);check(t.namedProfile("set_coall").isEmpty()&&t.loadedName_.isEmpty(),"RC-14 a deleted profile is not");
 // RC-15
 {QFile f(ryzen::profilesDir()+"/Big.json");f.open(QIODevice::WriteOnly);f.write(QByteArray(300*1024,' '));}t.reloadProfiles();t.profileCombo_->setCurrentIndex(t.profileCombo_->findData("Big"));boxes.clear();answer("");t.loadProfile();spin(450);check(boxes.join('|').contains("256 KiB"),"RC-15 an oversized profile names the reason",boxes.join('|'));
 // 2026-12-26. RC-25: what a profile applies must be what the fields say
 for(auto&x:smu)x=-10;live(t);t.slots_[5].entry->clear();save(t,"E","Cancel");check(boxes.join('|').contains("all-core"),"RC-25 an empty slot next to an all-core offset asks",boxes.join('|'));
 live(t);for(auto*r:t.findChildren<QRadioButton*>())if(r->text().startsWith("CCD0 only"))r->setChecked(true);save(t,"E","Cancel");check(boxes.join('|').contains("all-core"),"RC-25 CCD0 only next to an all-core offset asks",boxes.join('|'));t.rAll_->setChecked(true);
 live(t);save(t,"U");check(boxes.isEmpty()&&prof("U")["coall"].toInt()==-10,"RC-25 a uniform curve is saved without a question",boxes.join('|'));
 live(t);for(auto&s:t.slots_)s.entry->clear();save(t,"U2");check(boxes.isEmpty(),"RC-25 all-core alone asks nothing",boxes.join('|'));
 // RC-26: a trial closed elsewhere
 live(t);t.trial_->on_->setChecked(true);t.coall_->setText("-6");t.applyAllCore();spin();for(auto&x:smu)x=0;touch();forced=QJsonObject{{"ok",false},{"trial_missing",true},{"error","No matching Ryzen CO trial"}};t.trial_->keep_->click();spin(150);
 check(!t.trial_->running()&&!t.trialActive(),"RC-26 a trial closed elsewhere is over");t.trial_->on_->setChecked(false);check(t.coall_->text()=="0"||t.liveNote_->isVisible(),"RC-26 the fields follow",cells(t));
 // RC-27: a profile saved since the list was read; advanced settings only; a write that left the state unknown
 QFile::copy(ryzen::profilesDir()+"/U.json",ryzen::profilesDir()+"/New.json");boxes.clear();answer("");t.applyNamedProfile("New");spin(450);check(boxes.isEmpty()&&t.loadedName_=="New","RC-27 a new profile file is found",boxes.join('|')+t.loadedName_);
 t.setBusy(false);for(auto&x:smu)x=-3;touch();{QFile f(ryzen::profilesDir()+"/Adv.json");f.open(QIODevice::WriteOnly);f.write(R"({"version":"2.0.0","coall":null,"cores":[],"advanced":{"ppt":100}})");}t.reloadProfiles();t.profileCombo_->setCurrentIndex(t.profileCombo_->findData("Adv"));boxes.clear();answer("");t.loadProfile();spin(450);
 check(boxes.isEmpty()&&t.loadedName_.isEmpty()&&t.coall_->text()=="-3","RC-27 advanced settings alone leave the live offsets on the page",boxes.join('|')+cells(t));
 t.reloadProfiles();t.profileCombo_->setCurrentIndex(t.profileCombo_->findData("U"));t.loadProfile();forced=QJsonObject{{"ok",false},{"error","x"},{"state","unknown"}};t.applyAllCore();spin();check(t.liveNote_->isVisible(),"RC-27 an unknown state is noted");forced={};
 qInfo()<<(failed?"FAILED":"all passed");return failed?1:0;}
