// Appended by run.sh to the head of gui/tests/reactivelighting_test.cpp (its fakes and helpers).
#include "onscreen.h"
#include "resourcereactive.h"
#include "lightingframes.h"
#include <QColorDialog>
#include <QTimer>
#include <QJsonArray>
#include <QListWidget>
static void put(const QString&n,const QByteArray&b){QFile f(testDirectory+'/'+n);f.open(QIODevice::WriteOnly);f.write(b);}
static QByteArray get(const QString&n){QFile f(testDirectory+'/'+n);f.open(QIODevice::ReadOnly);return f.readAll();}
static QString eff(int type,QStringList colors,QString keys){QString c;for(auto&x:colors)c+=(c.isEmpty()?"":",")+x;return QStringLiteral("{\"type\":%1,\"speed\":2,\"direction\":0,\"clockwise\":0,\"color_mode\":2,\"colors\":[%2],\"keys\":[%3]}").arg(type).arg(c,keys);}
int main(int argc,char**argv){
 QApplication app(argc,argv);QTemporaryDir temp;testDirectory=temp.path();const QString what=argv[1];
 qputenv("XDG_CONFIG_HOME",testDirectory.toUtf8());qputenv("XDG_STATE_HOME",testDirectory.toUtf8());qputenv("PATH",testDirectory.toUtf8()+':'+qgetenv("PATH"));qputenv("XDG_SESSION_TYPE","x11");qputenv("D",testDirectory.toUtf8());
 script("parec","#!/usr/bin/python3\nimport sys,time\nwhile True:\n sys.stdout.buffer.write(bytes(2048));sys.stdout.buffer.flush();time.sleep(0.02)\n");
 script("pkexec","#!/usr/bin/python3\nimport os,sys\nif len(sys.argv)==3:\n sys.stdin.read();print('{\"ok\":true}');sys.exit(0)\nos.execv(sys.argv[2],sys.argv[2:])\n");
 script("lighting-helper",R"(#!/usr/bin/python3
import json,os,sys,time
D=os.environ["D"]
if len(sys.argv)==1 or sys.argv[1]=="--request":
    if len(sys.argv)>1: print('{"ready":true}',flush=True)
    r=json.loads(sys.stdin.read() or '{"op":"state"}')
    s={"ok":True,"profile":1,"brightness":5,"logo":False}
    if r["op"]=="state": s.update(active_profile=1,keymap_product=1,effects=json.loads(open(D+"/effects").read()),keymap={"rows":1,"cols":5,"grid":[66,67,68,69,70]})
    elif "logo" in r:
        time.sleep(1.0 if r["logo"] else 0.05); open(D+"/log","a").write("logo=%s\n"%r["logo"]); s["logo"]=r["logo"]
    print(json.dumps(s),flush=True); sys.exit(0)
if "--wait-start" in sys.argv:
    print('{"ready":true}',flush=True)
    if sys.stdin.readline()!="start\n": sys.exit(0)
print(json.dumps({"ok":True,"streaming":True,"user_stream":True,"lamps":1,"layout":[[0,10,20]],"min_update_us":32000}),flush=True)
for l in sys.stdin: open(D+"/frame","w").write(l)
time.sleep(0.8)
print('{"ok":true,"frames":1}',flush=True)
)");
 put("effects","[]");LightingAccess access;access.grant();waitFor([&]{return access.granted();});
 auto statusOf=[](QWidget*w){for(auto*l:w->findChildren<QLabel*>())if(l->objectName()=="liveStatus")return l->text();return QString("?");};
 auto settle=[](int ms){waitFor([]{return false;},ms);};
 if(what=="status"||what=="probe"){ReactiveLighting c(access);QWidget p;auto*page=c.liveEffectsPage(&p);auto*res=c.resourcePage(&p);Effects e{page};auto*off=page->findChild<QPushButton*>("liveOff");
  if(what=="status"){e.choose("Audio reactive");waitFor([&]{return QFile::exists(testDirectory+"/frame");});QPushButton*start=nullptr;for(auto*b:res->findChildren<QPushButton*>())if(b->property("rrRun").toString()=="start")start=b;Q_EMIT start->clicked();settle(100);std::cout<<"switching: "<<statusOf(page).toStdString()<<"\n";e.choose("Off");settle(2500);std::cout<<"after Off: "<<statusOf(page).toStdString()<<"\n";}
  else{qputenv("XDG_SESSION_TYPE","wayland");script("gst-launch-1.0","#!/bin/sh\nexit 0\n");script("gst-inspect-1.0","#!/bin/sh\nsleep 1\nexit 0\n");e.choose("Screen color sync");settle(200);std::cout<<"probing: off enabled="<<off->isEnabled()<<" tile checked="<<e.current().toStdString()<<" "<<statusOf(page).toStdString()<<"\n";e.choose("Off");settle(2500);std::cout<<"after Off: "<<statusOf(page).toStdString()<<"\n";}
  return 0;}
 if(what=="layout"){lighting::LampLayout l;l.aspect=3;for(int i=0;i<10;++i){l.lamps<<QPointF(i/9.,.5);l.keys<<4+i;}for(int i=0;i<20;++i){l.lamps<<QPointF(i/19.,i%2);l.keys<<0;}std::cout<<"lamps 30, drawn keys "<<lampcanvas::keys(l).size()<<"\n";l.keys.fill(0);std::cout<<"all usages 0: drawn "<<lampcanvas::keys(l).size()<<"\n";return 0;}
 if(what=="minimized"){ReactiveLighting c(access);auto*res=c.resourcePage(nullptr);res->show();settle(700);res->showMinimized();settle(300);std::cout<<"isVisible="<<res->isVisible()<<" onscreen="<<onscreen::visible(res)<<"\n";return 0;}
 put("effects",('['+eff(what=="paint"?11:6,what=="paint"?QStringList{"\"e0a458\""}:QStringList{"\"ff0000\"","\"00ff00\"","\"0000ff\""},what=="paint"?"101":"66,67,68,69,70")+']').toUtf8());
 LightingTab tab(access);waitFor([&]{return tab.ready()&&!tab.busy();});tab.resize(1500,800);tab.show();settle(100);
 if(what=="logo"){auto*lc=[&]{for(auto*x:tab.findChildren<QCheckBox*>())if(x->text()=="Lid logo")return x;return (QCheckBox*)nullptr;}();lc->setChecked(true);settle(30);lc->setChecked(false);settle(2500);std::cout<<get("log").toStdString()<<"checkbox now "<<lc->isChecked()<<" (user's last choice: 0)\n";return 0;}
 auto*list=tab.findChild<QListWidget*>();std::cout<<"effects "<<list->count()<<": "<<(list->count()?list->item(0)->text().toStdString():"")<<"\n";
 if(what=="paint"){auto*kb=tab.findChild<KeyboardView*>();kb->setSelection({66});for(auto*b:tab.findChildren<QToolButton*>())std::cerr<<"["<<b->text().toStdString()<<"|"<<b->toolTip().toStdString()<<"]\n";for(auto*b:tab.findChildren<QPushButton*>())std::cerr<<"<"<<b->text().toStdString()<<">\n";
  for(auto*b:tab.findChildren<QPushButton*>())if(b->text()==QString(argv[2])){list->setCurrentRow(0);Q_EMIT b->clicked();}
  for(int i=0;i<list->count();++i)std::cout<<" after: "<<list->item(i)->text().toStdString()<<"\n";return 0;}
 if(what=="chip"){list->setCurrentRow(0);QList<QToolButton*> chips;for(auto*b:tab.findChildren<QToolButton*>())if(b->toolTip().contains("click to change"))chips<<b;std::cout<<"chips "<<chips.size()<<std::endl;
  QTimer::singleShot(200,&app,[&]{put("effects",('['+eff(11,{"\"090909\""},"66")+']').toUtf8());tab.refreshIfClean();waitFor([&]{return !tab.busy();});settle(200);auto*d=qobject_cast<QColorDialog*>(QApplication::activeModalWidget());std::cout<<"dialog "<<(d!=nullptr)<<" effects now: "<<list->item(0)->text().toStdString()<<std::endl;d->setCurrentColor(Qt::white);d->accept();});
  Q_EMIT chips.last()->clicked();std::cout<<"survived: "<<list->item(0)->toolTip().toStdString()<<"\n";}
}
