// Numbers for the live effects: brightness, flicker, curtain drift, edge flips, chords, skipped audio, preview direction.
#include "common.h"
unsigned hex(const Shade&c){return qRgb(std::lround(c[0]),std::lround(c[1]),std::lround(c[2]))&0xffffff;}
int main(){
 auto l=board();const char*an[]={"Audio","BassBloom","SpiralRainbow","SoundLoom","StereoWings","CrossEcho","VinylGroove","Pendulum","ChordGarden","RhythmWeave"};
 LiveMode am[]={LiveMode::Audio,LiveMode::BassBloom,LiveMode::SpiralRainbow,LiveMode::SoundLoom,LiveMode::StereoWings,LiveMode::CrossEcho,LiveMode::VinylGroove,LiveMode::Pendulum,LiveMode::ChordGarden,LiveMode::RhythmWeave};
 song(13);const double dt=.0333;
 puts("mode           keyLum stripLum dark<.3 flicker maxStep sat");
 for(int m=0;m<10;++m){AudioLevels s;s.seconds=dt;s.fresh=1600;auto r=run(l,380,[&](int i){return audioFrame(l,pcmAt(int(i*dt*AudioRate)),nullptr,&s,am[m]);});printf("%-14s %.2f  %.2f  %.2f  %.3f  %.3f  %.2f\n",an[m],r.key,r.strip,r.dark,r.flick,r.maxf,r.sat);}
 const char*sn[]={"Screen","ScreenEdge","MotionEmbers","StainedGlass","PanCompass","SceneCurtain","InkContour","ShadowTheatre","DepthOfField","RainGlass"};
 LiveMode sm[]={LiveMode::Screen,LiveMode::ScreenEdge,LiveMode::MotionEmbers,LiveMode::StainedGlass,LiveMode::PanCompass,LiveMode::SceneCurtain,LiveMode::InkContour,LiveMode::ShadowTheatre,LiveMode::DepthOfField,LiveMode::RainGlass};
 for(int m=0;m<10;++m){MotionHistory s;s.seconds=dt;auto r=run(l,360,[&](int i){return screenFrame(l,scene(i*dt),sm[m],&s);});printf("%-14s %.2f  %.2f  %.2f  %.3f  %.3f  %.2f\n",sn[m],r.key,r.strip,r.dark,r.flick,r.maxf,r.sat);}
 // curtain convergence
 {MotionHistory s;s.seconds=dt;QImage a(64,36,QImage::Format_RGB32),b=a;a.fill(QColor(60,60,60));b.fill(QColor(84,84,84));QColor lo(150,40,30),hi(170,60,45);
  for(auto pr:{std::pair{lo,hi},std::pair{hi,lo}}){s=MotionHistory{};s.seconds=dt;a.fill(pr.first);b.fill(pr.second);screenFrame(l,a,LiveMode::SceneCurtain,&s);for(int i=0;i<600;++i)screenFrame(l,b,LiveMode::SceneCurtain,&s);MotionHistory f;f.seconds=dt;screenFrame(l,b,LiveMode::SceneCurtain,&f);printf("curtain after 20s: %06x target %06x\n",hex(s.drapes[0]),hex(f.drapes[0]));}}
 // edge flip: two balanced hues with +-1 noise
 {MotionHistory s;s.seconds=dt;std::mt19937 g(2);int waves=0,flips=0;QRgb last=0;for(int i=0;i<300;++i){QImage a(64,36,QImage::Format_RGB32);for(int y=0;y<36;++y)for(int x=0;x<64;++x){int n=int(g()%5)-2;a.setPixel(x,y,(x%2)?qRgb(200+n,40,40):qRgb(40,40,200+n));}screenFrame(l,a,LiveMode::ScreenEdge,&s);if(s.edgeColors[3]!=last&&i&&colorDistance2(s.edgeColors[3],last)>48)++flips;last=s.edgeColors[3];waves+=s.waveAge[3]==0&&s.wavePower[3]>0;}
  printf("edge: 10s near-static picture, zone 3: big colour flips %d, waves launched %d\n",flips,waves);}
 // chord: which notes light for C4 E4 G4 and for C3 E3 G3
 for(double oct:{1.,.5,.25}){for(auto c:{std::array{261.63,329.63,392.0},std::array{220.0,261.63,329.63}}){songL.assign(AudioRate,0);for(int i=0;i<AudioRate;++i)for(double f:c)songL[i]+=.15*std::sin(PI2*f*oct*i/AudioRate);songR=songL;AudioLevels s;s.seconds=dt;s.fresh=1600;for(int i=5;i<25;++i)audioFrame(l,pcmAt(int(i*dt*AudioRate)),nullptr,&s,LiveMode::ChordGarden);printf("chord %.0f/%.0f/%.0f Hz:",c[0]*oct,c[1]*oct,c[2]*oct);const char*nn[]={"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};for(int k=0;k<12;++k)if(s.notes[k]>.2*s.noteReference)printf(" %s=%.2f",nn[k],s.notes[k]/s.noteReference);puts("");}}
 // skipped audio: a 4 ms click at every phase of the 33 ms frame
 {int seen=0,tot=0;for(int off=0;off<1600;off+=50){songL.assign(AudioRate,0);for(int i=0;i<192;++i)songL[16000+off+i]=.8*std::sin(PI2*3000*i/AudioRate);songR=songL;AudioLevels s;s.seconds=dt;s.fresh=1600;double mx=0;for(int i=0;i<25;++i){audioFrame(l,pcmAt(i*1600),nullptr,&s,LiveMode::Audio);for(double v:s.bands)mx=std::max(mx,v);}++tot;seen+=mx>.3;}printf("4ms click seen at %d of %d phases\n",seen,tot);}
 // whiteness under palette rotation
 {QImage w(64,36,QImage::Format_RGB32);w.fill(Qt::white);for(auto m:{LiveMode::Screen,LiveMode::ScreenEdge,LiveMode::ShadowTheatre}){auto c=frameColors(screenFrame(l,w,m,nullptr,0.1));printf("white screen + rotate: sat key0 %.2f\n",QColor(c[0]).saturationF());}}
 // preview direction
 for(int type:{2,5})for(int d=1;d<=4;++d){auto peak=[&](double t){double b=9;double at=0;for(int i=20;i<80;++i){auto f=lightingpreview::frame(type,1,d,0,t,d>2?i/100.:.5,d>2?.5:i/100.,0);double e=std::abs(f.hue-.5);if(e<b)b=e,at=i/100.;}return at;};double a=peak(0),b=peak(.2);printf("preview type %d dir %d: .5 hue at %.2f -> %.2f\n",type,d,a,b);}
}
