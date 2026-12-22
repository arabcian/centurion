// Kick detector: share of kicks found, extra hits and tempo error over tempi, start phases and loudness.
// kind 0: steady quiet bass; kind 1: moving bass line and hats; kind 2: loud wobbling bass at 55 Hz.
#include "common.h"
int main(){auto l=LampLayout{};l.lamps={{0,0},{1,1},{.5,.5},{.2,.2},{.7,.7}};const double dt=.0333;
 for(int kind=0;kind<3;++kind)for(double bpm:{90.,100.,110.,120.,128.,140.,150.,160.,174.}){int hit=0,want=0,extra=0;double perr=0;
  for(double ph:{0.,.011,.023})for(double vol:{1.,.25}){int secs=20,n=secs*AudioRate;songL.assign(n,0);std::mt19937 g(1);std::normal_distribution<double> no;double T=60/bpm;
   for(int i=0;i<n;++i){double t=i/double(AudioRate)-ph-.2;if(t<0)continue;double b=std::fmod(t,T),s=std::fmod(t+T,2*T),h=std::fmod(t,T/2);
    double v=.6*std::exp(-b*18)*std::sin(PI2*50*b)+.25*std::exp(-s*22)*no(g);
    if(kind==0)v+=.12*std::sin(PI2*55*t)+.05*std::sin(PI2*330*t);
    if(kind==1)v+=.12*std::sin(PI2*(int(t/T/2)%2?65.4:49)*t)+.1*std::exp(-h*60)*no(g)+.05*std::sin(PI2*262*t);   // moving bass line, hats
    if(kind==2)v+=.25*std::sin(PI2*55*t)*(.8+.2*std::sin(PI2*3*t));                                              // loud wobbling bass
    songL[i]=vol*v;}
   songR=songL;AudioLevels s;s.seconds=dt;s.fresh=1600;std::vector<double> hits;for(int i=0;i*dt<secs;++i){audioFrame(l,pcmAt(int(i*dt*AudioRate)),nullptr,&s,LiveMode::Pendulum);if(s.hit)hits.push_back(i*dt);}
   std::vector<bool> used(hits.size());for(double k=.2+ph;k<secs-.1;k+=T){++want;for(size_t j=0;j<hits.size();++j)if(!used[j]&&hits[j]>=k-.01&&hits[j]<k+.1){used[j]=true;++hit;break;}}
   for(bool u:used)extra+=!u;perr=std::max(perr,std::abs(s.period*.05/T-1));}
  printf("kind %d bpm %3.0f: %3d/%3d (%.0f%%) extra %d, worst period error %.1f%%\n",kind,bpm,hit,want,100.*hit/want,extra,100*perr);}}
