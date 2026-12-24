#pragma once
// Pure presentation math: not a controller timing model and never a write path.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <cstddef>
#include <cstdint>
#include "canvasviewport.h"
namespace lightingpreview {
/// `color` and `next` are the two list colours a key shows, `blend` (0..1) how far it is on its way to `next`.
struct Frame { double hue, brightness; std::size_t color, next; double blend; };
/// A number in 0..1 that looks random and is the same for the same `n` and `salt`.
inline double chance(std::uint64_t n, std::uint64_t salt) {
    std::uint64_t v=n*0x9E3779B97F4A7C15ull+salt*0xD1B54A32D192ED03ull;
    v=(v^(v>>30))*0xBF58476D1CE4E5B9ull;
    v=(v^(v>>27))*0x94D049BB133111EBull;
    return static_cast<double>((v^(v>>31))>>11)*0x1.0p-53;
}
inline constexpr double Aspect=2.6; // how much wider than high the keyboard is
/// `x` and `y`: where the key is, 0..1 across and down the keyboard. Rain, ripple and type lighting leave a key dark
/// until something lights it. The last two answer key presses; the preview makes up some typing for them.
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
    // One colour for a while, chosen by `n`: from the list, else any hue.
    const auto single=[&](std::uint64_t n, bool inOrder, double brightness) {
        const double pick=chance(n,7);
        const std::size_t color=!colorCount?0:inOrder?static_cast<std::size_t>(n%colorCount):std::min(colorCount-1,static_cast<std::size_t>(pick*static_cast<double>(colorCount)));
        return Frame{pick,std::clamp(brightness,0.,1.),color,color,0};
    };
    const double turns=std::max(0.,std::fmod(time,3600.))*rate;
    // Each key by itself: now and then a light comes up quickly and fades. `share` of the rounds light it.
    const auto flicker=[&](double rounds, double share, double fade) {
        const auto key=static_cast<std::uint64_t>(x*4095)*4096+static_cast<std::uint64_t>(y*4095);
        const double at=turns*rounds+chance(key,1);
        const auto round=static_cast<std::uint64_t>(at);
        const std::uint64_t n=key*8191+round;
        const double age=(at-static_cast<double>(round)-chance(n,2)*(1-fade))/fade;
        if(chance(n,3)>=share||age<0||age>=1)return single(n,false,0);
        return single(n,false,age<0.12?age/0.12:(1-age)/0.88);
    };
    switch(type) {
    case 1: { // turns around the middle, clockwise unless rotation is 2 (y grows downwards)
        const double angle=std::atan2(y-0.5,x-0.5)/(2*std::numbers::pi);
        hue=wrap(phase-(rotation==2?-angle:angle));
        break;
    }
    case 2: case 5: hue=wrap(phase-along);break; // the pattern moves along with time
    case 3: case 6: hue=phase;break;
    case 4: // breathes; every breath has one colour
        return single(static_cast<std::uint64_t>(turns),true,0.5-0.5*std::cos(phase*2*std::numbers::pi));
    case 7: return flicker(1.2,0.55,0.55);   // rain: keys light up at random and go out
    case 12: return flicker(0.5,0.12,0.45);  // the pressed key lights up and fades
    case 8: { // a ring runs outwards from the pressed key
        Frame best=single(0,false,0);
        for(int hand=0;hand<2;++hand) {
            const double at=turns*1.3+hand*0.5;
            const auto press=static_cast<std::uint64_t>(at)*2+static_cast<std::uint64_t>(hand);
            const double age=at-std::floor(at), dx=(x-0.1-0.8*chance(press,4))*Aspect, dy=y-0.15-0.7*chance(press,5);
            const double off=(std::sqrt(dx*dx+dy*dy)-age*1.5)/0.16;
            const double light=std::exp(-off*off)*(1-age);
            if(light>best.brightness)best=single(press,false,light);
        }
        if(best.brightness<0.02)best.brightness=0;
        return best;
    }
    // Effects that need the host (sound, Aurora) are not made up here.
    default: break;
    }
    if(!colorCount)return {hue,level,0,0,0};
    const double place=hue*static_cast<double>(colorCount);
    const auto color=std::min(colorCount-1,static_cast<std::size_t>(place));
    return {hue,level,color,(color+1)%colorCount,std::clamp(place-static_cast<double>(color),0.,1.)};
}
inline bool animated(int type) {return (type>=1 && type<=8) || type==12;}
inline std::optional<int> zoneAt(const canvasviewport::View &view,canvasviewport::Point p) {
    if(!std::isfinite(p.x)||!std::isfinite(p.y)||p.x<0||p.x>=1||p.y<0||p.y>=1)return {};
    p=view.inverse(p);
    if(p.x<0||p.x>=1||p.y<0||p.y>=1)return {};
    return std::min(3,static_cast<int>(p.x*4));
}
}
