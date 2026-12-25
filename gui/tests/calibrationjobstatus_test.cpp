#include "../src/calibrationjobstatus.h"
#include <cstdio>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#c); return 1; } } while(false)
int main() {
    using calibrationjob::parse;
    const QString id = QStringLiteral("0123456789abcdef0123456789abcdef");
    QJsonObject o{{"version",1},{"run_id",id},{"state","starting"},{"updated",100},{"session",0},{"sessions",4},{"phase","preparing"}};
    auto s = parse(o,101); CHECK(s.valid && s.active && !s.stale && s.session == 0);
    o["state"] = "running"; o["phase"] = "load"; o["session"] = 2;
    s = parse(o,120); CHECK(s.valid && s.active && !s.stale && s.id == id && s.phase == "load" && s.session == 2);
    s = parse(o,121); CHECK(s.valid && s.active && s.stale);
    s = parse(o,90); CHECK(s.valid && s.stale);
    o["state"] = "stopping"; CHECK(parse(o,102).active);
    o["state"] = "stopped"; s = parse(o,900); CHECK(s.valid && !s.active && !s.stale);
    o["state"] = "recovery_required"; CHECK(parse(o,900).valid && !parse(o,900).active);
    o["state"] = "made-up"; CHECK(!parse(o,101).valid);
    o["state"] = "running"; o["run_id"] = "../other"; CHECK(!parse(o,101).valid);
    o["run_id"] = id; o["session"] = 5; CHECK(!parse(o,101).valid);
    o["session"] = 2; o["version"] = 2; CHECK(!parse(o,101).valid);
    CHECK(!parse({},101).valid);
    o["version"]=1; o["kind"]="verify";o["preset"]="Gaming test";o["goal"]="gaming";o["state"]="running";
    s=parse(o,101); CHECK(s.valid && s.verify && s.preset=="Gaming test" && s.session==2 && s.sessions==4);
    o["state"]="stopping"; CHECK(parse(o,101).verify && parse(o,101).active);
    o["state"]="done"; CHECK(parse(o,101).valid && !parse(o,101).active);
    o["state"]="recovery_required"; CHECK(parse(o,101).valid && !parse(o,101).active);
    o["preset"]="--restore"; CHECK(!parse(o,101).valid);
    o["preset"]="Gaming test";o["sessions"]=3;CHECK(!parse(o,101).valid);
    o["sessions"]=4;o["goal"]="invalid";CHECK(!parse(o,101).valid);
    // A calibration may have up to twelve sessions; what is left of its time and the preset that comes back.
    QJsonObject c{{"version",1},{"run_id",id},{"state","running"},{"updated",1000},{"session",2},{"sessions",12},{"phase","load"},{"started",400},{"budget",15}};
    s=parse(c,1000);CHECK(s.valid && s.sessions==12 && s.minutesLeft==170 && s.reapply.isEmpty() && s.reapplied==-1);
    CHECK(parse(c,400+12*15*60+90).minutesLeft==0);
    c["sessions"]=13;CHECK(!parse(c,1000).valid);
    c["sessions"]=2;c["state"]="done";c["reapply"]="Gaming";CHECK(parse(c,1000).reapplied==-1);
    c["reapplied"]=true;CHECK(parse(c,1000).reapplied==1 && parse(c,1000).reapply=="Gaming");
    c["reapplied"]=false;CHECK(parse(c,1000).reapplied==0);
    CHECK(!parse(c,1000).writeLimited);
    c["write_limited"]=true;CHECK(parse(c,1000).writeLimited);
    return 0;
}
