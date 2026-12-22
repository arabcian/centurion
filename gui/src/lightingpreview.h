#pragma once
// Pure presentation math: not a controller timing model and never a write path.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <cstddef>
#include "canvasviewport.h"
namespace lightingpreview {
/// `color` and `next` are the two list colours a key shows, `blend` (0..1) how far it is on its way to `next`.
struct Frame { double hue, brightness; std::size_t color, next; double blend; };
/// `x` and `y`: where the key is, 0..1 across and down the keyboard.
inline Frame frame(int type, int speed, int direction, int rotation, double time,
                   double x, double y, std::size_t colorCount) {
    if (!std::isfinite(time)) time=0;
    x=std::isfinite(x)?std::clamp(x,0.,1.):0.5;
    y=std::isfinite(y)?std::clamp(y,0.,1.):0.5;
    const double rate=0.25*std::clamp(speed,1,4);
    const auto wrap=[](double v){return v-std::floor(v);};
    const double phase=wrap(std::fmod(time,3600.)*rate);
    // How far along its way the wave reaches this key: 1 = bottom to top, 2 = top to bottom, 3 = right to left, else left to right.
    const double along=direction==1?1-y:direction==2?y:direction==3?1-x:x;
    double hue=along, level=1;
    switch(type) {
    case 1: { // turns around the middle, clockwise unless rotation is 2 (y grows downwards)
        const double angle=std::atan2(y-0.5,x-0.5)/(2*std::numbers::pi);
        hue=wrap(phase-(rotation==2?-angle:angle));
        break;
    }
    case 2: case 5: hue=wrap(phase-along);break; // the pattern moves along with time
    case 3: case 6: hue=phase;break;
    case 4: hue=phase;level=0.2+0.8*(0.5-0.5*std::cos(phase*2*std::numbers::pi));break;
    // Host/reactive effects are intentionally not fabricated by the caller.
    default: break;
    }
    if(!colorCount)return {hue,level,0,0,0};
    const double place=hue*static_cast<double>(colorCount);
    const auto color=std::min(colorCount-1,static_cast<std::size_t>(place));
    return {hue,level,color,(color+1)%colorCount,std::clamp(place-static_cast<double>(color),0.,1.)};
}
inline bool animated(int type) {return type>=1 && type<=6;}
inline std::optional<int> zoneAt(const canvasviewport::View &view,canvasviewport::Point p) {
    if(!std::isfinite(p.x)||!std::isfinite(p.y)||p.x<0||p.x>=1||p.y<0||p.y>=1)return {};
    p=view.inverse(p);
    if(p.x<0||p.x>=1||p.y<0||p.y>=1)return {};
    return std::min(3,static_cast<int>(p.x*4));
}
}
