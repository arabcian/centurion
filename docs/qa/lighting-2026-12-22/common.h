// Synthetic inputs for the lighting review: a 319-lamp board, a 120 BPM song and a moving scene.
#pragma once
#include "lightingframes.h"
#include "lightingpreview.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <QPainter>
using namespace lighting;
const double PI2=6.283185307179586;
// Synthetic 319-lamp board: 102 keys in 6 rows (y .2-.8), 217 strip lamps (108 rear y=0, 109 front y=1). Positions are an assumption.
LampLayout board(){LampLayout l;l.aspect=2.6;l.intervalMs=33;
 for(int i=0;i<102;++i){int r=i/17,c=i%17;l.lamps<<QPointF(.03+.94*c/16.,.2+.12*r);l.keys<<4+i;}
 for(int i=0;i<108;++i){l.lamps<<QPointF(i/107.,0);l.keys<<0;}
 for(int i=0;i<109;++i){l.lamps<<QPointF(i/108.,1);l.keys<<0;}return l;}
int colorDistance2(QRgb a,QRgb b){return std::max({std::abs(qRed(a)-qRed(b)),std::abs(qGreen(a)-qGreen(b)),std::abs(qBlue(a)-qBlue(b))});}
double lum(QRgb c){return std::max({qRed(c),qGreen(c),qBlue(c)})/255.;}
// 120 BPM: kick on beats, snare on 2/4, hats on 8ths, bass + C-F-G-Am chords
std::vector<double> songL,songR;
void song(double secs,double vol=1){int n=secs*AudioRate;songL.resize(n);songR.resize(n);std::mt19937 g(1);std::normal_distribution<double> no;
 const double ch[4][3]={{261.6,329.6,392},{349.2,440,523.3},{392,493.9,587.3},{440,523.3,659.3}};
 for(int i=0;i<n;++i){double t=i/double(AudioRate),b=std::fmod(t,.5),s=std::fmod(t+.5,1.),h=std::fmod(t,.25);auto&c=ch[int(t/2)%4];
  double kick=.6*std::exp(-b*18)*std::sin(PI2*(50*b+ (1-std::exp(-b*30))*2)),sn=.3*std::exp(-s*22)*no(g),hh=.1*std::exp(-h*60)*no(g),ba=.15*std::sin(PI2*c[0]/4*t),cc=0;for(double f:{c[0],c[1],c[2]})cc+=.05*std::sin(PI2*f*t);
  songL[i]=vol*(kick+sn+hh*1.3+ba+cc*1.3);songR[i]=vol*(kick+sn+hh*.7+ba+cc*.7);}}
constexpr int History=AudioHistoryBytes/AudioSampleBytes;
QByteArray pcmAt(int end){QByteArray b(AudioHistoryBytes,0);auto*p=reinterpret_cast<qint16*>(b.data());for(int i=0;i<History;++i){int k=end-History+i;if(k<0||k>=int(songL.size()))continue;p[2*i]=qBound(-32767,int(songL[k]*32767),32767);p[2*i+1]=qBound(-32767,int(songR[k]*32767),32767);}return b;}
struct Stat{double key=0,strip=0,flick=0,maxf=0,dark=0,sat=0;int n=0;};
template<class F> Stat run(const LampLayout&l,int frames,F f){Stat s;QVector<QRgb> prev;for(int i=0;i<frames;++i){auto c=frameColors(f(i));if(i<30){prev=c;continue;}double k=0,st=0,d=0,df=0,sa=0;for(int j=0;j<c.size();++j){double v=lum(c[j]);(j<102?k:st)+=v;d+=v<.3;df+=std::abs(v-lum(prev[j]));sa+=QColor(c[j]).saturationF();}
  s.key+=k/102;s.strip+=st/217;s.dark+=d/319;s.flick+=df/319;s.maxf=std::max(s.maxf,df/319);s.sat+=sa/319;++s.n;prev=c;}
 for(double*p:{&s.key,&s.strip,&s.dark,&s.flick,&s.sat})*p/=s.n;return s;}
QImage scene(double t){QImage im(640,360,QImage::Format_RGB32);im.fill(QColor(20,30,60));QPainter p(&im);bool b=int(t/4)%2;p.fillRect(0,0,640,180,b?QColor(200,110,50):QColor(60,120,190));p.fillRect(0,250,640,110,b?QColor(50,30,20):QColor(30,90,40));double x=320+240*std::sin(t*1.3);p.setBrush(QColor(250,240,220));p.drawEllipse(QPointF(x,190),45,60);p.fillRect(int(std::fmod(t*90,640)),60,40,40,QColor(220,30,120));return im;}
