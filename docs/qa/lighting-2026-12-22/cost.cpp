// Cost of one frame per effect, and how far apart the three similar rhythm effects are (mean RGB difference, 0-255).
#include "common.h"
#include <chrono>
int main(){auto l=board();song(13);const double dt=.0333;
 const char*n[]={"Audio","BassBloom","SpiralRainbow","SoundLoom","StereoWings","CrossEcho","VinylGroove","Pendulum","ChordGarden","RhythmWeave","Screen","ScreenEdge","MotionEmbers","StainedGlass","PanCompass","SceneCurtain","InkContour","ShadowTheatre","DepthOfField","RainGlass"};
 LiveMode m[]={LiveMode::Audio,LiveMode::BassBloom,LiveMode::SpiralRainbow,LiveMode::SoundLoom,LiveMode::StereoWings,LiveMode::CrossEcho,LiveMode::VinylGroove,LiveMode::Pendulum,LiveMode::ChordGarden,LiveMode::RhythmWeave,LiveMode::Screen,LiveMode::ScreenEdge,LiveMode::MotionEmbers,LiveMode::StainedGlass,LiveMode::PanCompass,LiveMode::SceneCurtain,LiveMode::InkContour,LiveMode::ShadowTheatre,LiveMode::DepthOfField,LiveMode::RainGlass};
 std::vector<QVector<QRgb>> f[19];
 for(int k=0;k<20;++k){AudioLevels a;a.seconds=dt;a.fresh=1600;MotionHistory h;h.seconds=dt;double tot=0,mx=0;for(int i=0;i<380;++i){QByteArray p;QImage im;if(k<10)p=pcmAt(i*1600);else im=scene(i*dt);auto t=std::chrono::steady_clock::now();auto fr=k<10?audioFrame(l,p,nullptr,&a,m[k]):screenFrame(l,im,m[k],&h);double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();tot+=ms;mx=std::max(mx,ms);if(k>=5&&k<=7)f[k].push_back(frameColors(fr));}printf("%-14s mean %.2f ms, worst %.2f ms\n",n[k],tot/380,mx);}
 for(auto[a,b]:{std::pair{5,6},{5,7},{6,7}}){double d=0;int c=0;for(size_t i=30;i<f[a].size();++i)for(int j=0;j<319;++j){d+=(std::abs(qRed(f[a][i][j])-qRed(f[b][i][j]))+std::abs(qGreen(f[a][i][j])-qGreen(f[b][i][j]))+std::abs(qBlue(f[a][i][j])-qBlue(f[b][i][j])))/3.;++c;}printf("%s-%s mean colour difference %.1f\n",n[a],n[b],d/c);}
}
