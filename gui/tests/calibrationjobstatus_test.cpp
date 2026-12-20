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
    return 0;
}
