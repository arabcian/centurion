// Drives the real RyzenTab offscreen against a simulated SMU (no hardware, no pkexec). See run.sh.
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
static QMap<QPair<int,int>,int> smu; static QStringList ops; static QJsonObject last; static QJsonObject forced; static bool parked=false;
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
static void type(QWidget*w,const QString&s){for(QChar c:s){QKeyEvent k(QEvent::KeyPress,0,Qt::NoModifier,s==QString()?QString():QString(c));QApplication::sendEvent(w,&k);}}
static void save(RyzenTab&t,const QString&name){QTimer::singleShot(50,[&]{for(auto*w:QApplication::topLevelWidgets())if(auto*d=qobject_cast<QInputDialog*>(w);d&&d->isVisible()){d->setTextValue(name);d->accept();}});t.saveProfile();}
static QJsonObject prof(const QString&n){QFile f(ryzen::profilesDir()+"/"+n+".json");f.open(QIODevice::ReadOnly);return QJsonDocument::fromJson(f.readAll()).object();}
static void live(RyzenTab&t){t.loadedName_.clear();t.requestLiveOffsets();spin();}
#define P(...) qInfo().noquote()<<__VA_ARGS__
int main(int c,char**v){QApplication app(c,v);theme::apply(app);
 for(int d=0;d<2;++d)for(int s=0;s<8;++s)smu[{d,s}]=-20;
 setUnlock(true); QStackedWidget host; auto*tp=new RyzenTab;auto&t=*tp;host.addWidget(tp);host.addWidget(new QWidget);host.resize(1765,765);host.show();spin(300);
 QString mode=c>1?v[1]:"";
 if(mode=="shot"){host.grab().save(OUTD "/unlocked.png");setUnlock(false);spin();host.grab().save(OUTD "/locked.png");
   P("core scroll vp"<<t.coreScroll_->viewport()->height()<<"grid"<<t.coreGrid_->height()<<"enabled"<<t.coreScroll_->isEnabled());
   host.resize(1100,620);spin(200);host.grab().save(OUTD "/locked_small.png");P("small: core vp"<<t.coreScroll_->viewport()->height()<<"grid"<<t.coreGrid_->height()<<"max"<<t.coreScroll_->verticalScrollBar()->maximum());return 0;}
 if(mode=="badge"){t.coall_->setText("-10");save(t,"A");t.applyAllCore();spin();P("request"<<QJsonDocument(last).toJson(QJsonDocument::Compact)<<"SMU"<<smuS());return 0;}
 if(mode=="harv"){smu.clear();for(int s:{0,1,3,4,6,7})smu[{0,s}]=-10-s;for(int s=0;s<8;++s)smu[{1,s}]=-20;live(t);t.monitorTick();for(int i=0;i<8;++i){auto&s=t.slots_[i];P("S"<<i<<"live CO"<<s.entry->text()<<"| MHz"<<s.mhz->text()<<"|"<<s.row->toolTip().section('\n',1));}P("problem:"<<ryzen::slotMappingProblem(t.layout_));return 0;}
 if(mode=="wheel"){host.resize(1100,620);for(bool u:{true,false}){setUnlock(u);auto*b=t.coreScroll_->verticalScrollBar();b->setValue(0);spin(50);QWidget*w=t.slots_[3].mhz;QWheelEvent e(QPointF(3,3),w->mapToGlobal(QPointF(3,3)),{0,-120},{0,-120},Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(w,&e);spin(50);P("unlocked"<<u<<"max"<<b->maximum()<<"after wheel"<<b->value()<<"bar enabled"<<b->isEnabled());}return 0;}
 P("[0] live      "<<cells(t));
 t.coall_->setText("-10");t.applyAllCore();spin(); P("[1] SMU after Apply All-Core -10:"<<smuS());P("[1] page:"<<cells(t));
 save(t,"A");auto a=prof("A");int n=0;for(auto x:a["cores"].toArray())n+=x.toObject()["coper"].toInt()==-20;P("[1] saved coall="<<a["coall"].toInt()<<" cores at -20:"<<n<<"loadedName"<<t.loadedName_);
 live(t);P("[2] before reset"<<cells(t));t.applyReset();spin();P("[2] after reset SMU"<<smuS()<<"| page"<<cells(t));
 live(t);t.slots_[0].entry->setText("-7");t.slots_[1].entry->setText("-8");host.setCurrentIndex(1);spin();touch();host.setCurrentIndex(0);spin(200);P("[3] unsaved S0=-7,S1=-8 after tab switch+scene write:"<<cells(t));
 live(t);t.slots_[2].entry->clear();type(t.slots_[2].entry,"25");type(t.slots_[3].entry,"");save(t,"B");P("[4] typed 25 → field"<<t.slots_[2].entry->text()<<" saved S2:"<<QJsonDocument(QJsonArray{prof("B")["cores"].toArray()[2]}).toJson(QJsonDocument::Compact));
 t.loadedName_.clear();for(auto&x:smu)x=-20;live(t);t.setCoreMode(false);t.applyPerCore();spin();P("[5] CCD0-only apply, SMU"<<smuS());t.rAll_->setChecked(true);t.setCoreMode(true);
 for(auto&x:smu)x=-20;live(t);t.slots_[4].disable->setChecked(true);t.applyPerCore();spin();P("[6] S4 disabled, apply, SMU"<<smuS());t.slots_[4].disable->setChecked(false);
 t.msrOn_->setChecked(true);t.recording_=new QFile(OUTD "/rec",&t);t.recording_->open(QIODevice::WriteOnly);setUnlock(false);P("[7] recording while locked: stop enabled"<<t.recordButton_->isEnabled()<<"text"<<t.recordButton_->text()<<"still recording"<<bool(t.recording_));setUnlock(true);t.stopRecording();
 t.log_->clear();forced=QJsonObject{{"ok",false},{"error","CO mismatch"},{"verification","mismatch"},{"rollback",QJsonArray{}},{"rollback_verification","conflict"},{"rollback_detail","CCD0/S3 is 5: changed by another writer, not overwritten"},{"state","unknown"}};
 t.coall_->setText("-5");t.applyAllCore();spin();P("[8] log:"<<t.log_->toPlainText());
 t.trial_->on_->setChecked(true);t.coall_->setText("-6");t.applyAllCore();spin();P("[9] trial running"<<t.trial_->running());forced=QJsonObject{{"ok",false},{"error","Locked"}};t.log_->clear();t.trial_->keep_->click();spin();
 P("[9] keep refused: running"<<t.trial_->running()<<"revert visible"<<t.trial_->revert_->isVisible()<<"bar:"<<t.trial_->text_->text()<<"| log"<<t.log_->toPlainText());t.trial_->on_->setChecked(false);
 t.msr_={};t.showMsr(QJsonObject{{"pkg_w",55.5},{"cpus",QJsonObject{{"0",QJsonObject{{"v",1.1},{"w",9.0}}}}}});t.stopMsrStream();spin(2300);P("[10] stream dead 2.3s, pkg shown"<<t.packagePower_->text());
 t.reloadProfiles();t.profileCombo_->setCurrentIndex(t.profileCombo_->findData("A"));t.loadProfile();QTimer::singleShot(50,[&]{for(auto*w:QApplication::topLevelWidgets())if(auto*d=qobject_cast<QMessageBox*>(w);d&&d->isVisible())d->button(QMessageBox::Yes)->click();});t.deleteProfile();P("[11] deleted; namedProfile"<<QJsonDocument(t.namedProfile()).toJson(QJsonDocument::Compact));
 return 0;}
