// Which notes Chord garden lights for known tones.
#include "lightingframes.h"
#include <cmath>
#include <cstdio>
using namespace lighting;
int main(){LampLayout l;l.lamps<<QPointF(0,0)<<QPointF(1,1)<<QPointF(.5,.5)<<QPointF(.2,.2)<<QPointF(.7,.7);const char*nn[]={"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
 int ok=0;for(int midi=48;midi<=96;++midi){double f=440*std::pow(2,(midi-69)/12.);QByteArray b(AudioHistoryBytes,0);auto*p=(qint16*)b.data();for(int i=0;i<AudioHistoryBytes/AudioSampleBytes;++i)p[2*i]=p[2*i+1]=qint16(9000*std::sin(6.283185*f*i/AudioRate));AudioLevels s;for(int i=0;i<20;++i)audioFrame(l,b,nullptr,&s,LiveMode::ChordGarden);int m=std::max_element(s.notes.begin(),s.notes.end())-s.notes.begin();bool good=s.notes[m]>0&&m==midi%12;ok+=good;if(!good)printf("%s%d(%.0fHz)->%s ",nn[midi%12],midi/12-1,f,s.notes[m]>0?nn[m]:"-");}printf("\nsingle notes right: %d/49\n",ok);
 struct C{int r;const char*n;};for(int root:{60,65,67,72,77,79,84}){QByteArray b(AudioHistoryBytes,0);AudioLevels s;for(int fr=0;fr<20;++fr){auto*p=(qint16*)b.data();for(int i=0;i<AudioHistoryBytes/AudioSampleBytes;++i){double v=0;for(int k:{0,4,7})v+=4000*std::sin(6.283185*440*std::pow(2,(root+k-69)/12.)*(i+fr*1600)/AudioRate);p[2*i]=p[2*i+1]=qint16(v);}audioFrame(l,b,nullptr,&s,LiveMode::ChordGarden);}printf("major %s%d want %s %s %s got:",nn[root%12],root/12-1,nn[root%12],nn[(root+4)%12],nn[(root+7)%12]);for(int k=0;k<12;++k)if(s.notes[k]>.3*s.noteReference)printf(" %s",nn[k]);puts("");}}
