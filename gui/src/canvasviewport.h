#pragma once
// View-only normalized pan/zoom. No key map, device or hardware state.
#include <algorithm>
#include <cmath>
namespace canvasviewport {
struct Point { double x=0,y=0; };
class View {
public:
    double zoom() const { return zoom_; }
    Point offset() const { return offset_; }
    void reset() { zoom_=1; offset_={}; }
    Point map(Point p) const { return {0.5+(p.x-0.5)*zoom_+offset_.x,0.5+(p.y-0.5)*zoom_+offset_.y}; }
    Point inverse(Point p) const { return {0.5+(p.x-0.5-offset_.x)/zoom_,0.5+(p.y-0.5-offset_.y)/zoom_}; }
    void zoomAt(double factor, Point anchor) {
        if(!std::isfinite(factor)||factor<=0||!std::isfinite(anchor.x)||!std::isfinite(anchor.y)) return;
        const auto original=inverse(anchor);
        zoom_=std::clamp(zoom_*factor,1.0,4.0);
        offset_={anchor.x-0.5-(original.x-0.5)*zoom_,anchor.y-0.5-(original.y-0.5)*zoom_};
        clamp();
    }
    void pan(Point delta) {
        if(!std::isfinite(delta.x)||!std::isfinite(delta.y)) return;
        offset_.x+=delta.x; offset_.y+=delta.y; clamp();
    }
private:
    void clamp() { const auto max=(zoom_-1)/2; offset_.x=std::clamp(offset_.x,-max,max); offset_.y=std::clamp(offset_.y,-max,max); }
    double zoom_=1; Point offset_{};
};
/// Calls `visit` for points at most 4 px apart from `from` to `to`, `to` included: a fast drag skips no key between two mouse events.
template <class P, class F> void along(P from, P to, F visit) {
    const int steps=std::max(1,int(std::ceil(std::hypot(to.x()-from.x(),to.y()-from.y())/4)));
    for(int i=1;i<=steps;++i) visit(from+(to-from)*(double(i)/steps));
}
/// The entry of `rects` an arrow key moves to from entry `from`: the nearest one that way (`dx`, `dy`: -1, 0 or 1), or `from` at the edge.
template <class Rects> int neighbour(const Rects &rects, int from, int dx, int dy) {
    int found=from;
    double best=INFINITY;
    const auto start=rects[from].center();
    for(int i=0;i<int(rects.size());++i) {
        const auto way=rects[i].center()-start;
        const double ahead=way.x()*dx+way.y()*dy, aside=std::abs(way.x()*dy)+std::abs(way.y()*dx);
        // In a row a key is at most half a key off the line; between rows the nearest key above or below counts.
        if(ahead<=1e-6||(dx&&aside>rects[from].height()/2)) continue;
        if(const double distance=dx?ahead+aside:3*ahead+aside; distance<best) best=distance,found=i;
    }
    return found;
}
}
