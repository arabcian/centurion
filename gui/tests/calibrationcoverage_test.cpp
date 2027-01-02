#include "../src/calibrationcoverage.h"
#include "../src/calibrationmath.h"
#include <QFile>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main() {
    const QJsonObject signature{{"version",10},{"rows",QJsonArray{}},{"fingerprint",QJsonObject{}}};
    CHECK(calibrationcoverage::supportedSignature(signature));
    auto current=signature; current["version"]=11;
    CHECK(calibrationcoverage::supportedSignature(current));
    for (const QJsonValue &version : QJsonArray{9,12,10.5,11.5,"11",QJsonValue::Null}) {
        auto invalid=signature; invalid["version"]=version;
        CHECK(!calibrationcoverage::supportedSignature(invalid));
    }
    auto missing=signature; missing.remove("version");
    CHECK(!calibrationcoverage::supportedSignature(missing));
    auto invalidRows=current; invalidRows["rows"]=QJsonObject{};
    CHECK(!calibrationcoverage::supportedSignature(invalidRows));
    auto invalidFingerprint=current; invalidFingerprint["fingerprint"]=QJsonArray{};
    CHECK(!calibrationcoverage::supportedSignature(invalidFingerprint));
    const auto a=QJsonObject{{"ph",0},{"t",100},{"bv",6},{"k","7.2"},{"cx","a"},{"ps","rapl"},{"w",1.0},{"y",QJsonArray{0.1,QJsonValue::Null,0.0,0.3}}};
    auto b=a; b["y"]=QJsonArray{QJsonValue::Null,0.1,"bad",0.4}; b.remove("w"); b["t"]=200; b.remove("bv");
    auto c=a; c["cx"]="b";
    const auto groups=calibrationcoverage::summarize(QJsonArray{a,b,c});
    CHECK(groups.size()==2);
    for (const auto &g:groups) if (g.fields.at(2)=="a") {
        CHECK(g.rows==2 && g.measured[0]==1 && g.measured[1]==1 && g.measured[2]==1 && g.measured[3]==2 && g.unknownWeight==1);
        CHECK(g.latest==200 && g.benchmarkVersions.contains(6) && g.unknownBenchmark==1);
    } else CHECK(g.rows==1);
    CHECK(calibrationcoverage::summarize({}).isEmpty());
    // The same file is read by the helper's count (calibrate/report.rs).
    QFile fixture(WEAK_NOW_FIXTURE);
    CHECK(fixture.open(QIODevice::ReadOnly));
    const auto sig=QJsonDocument::fromJson(fixture.readAll()).object();
    const auto weak=calibrationcoverage::weakNow(sig);
    const auto quality=sig.value("quality").toArray(), expected=sig.value("expected").toArray();
    CHECK(!quality.isEmpty() && quality.size()==expected.size());
    for (qsizetype i=0;i<quality.size();++i) {
        const auto q=quality.at(i).toObject(), e=expected.at(i).toObject();
        const auto w=weak.value({q.value("sess").toInteger(),q.value("phase").toString()});
        CHECK(w.kept==e.value("kept").toInteger(-1) && w.now==e.value("weak_now").toInteger(-1));
    }
    const auto prediction = calibrationmath::prediction(0.5,0.25,0.0);
    CHECK(prediction && prediction->error == -0.5 && prediction->z == -2 && prediction->withinTwoSigma);
    CHECK(!calibrationmath::prediction(0.5,0.0,0.0));
    CHECK(calibrationmath::ramMatches(16000,16320));
    CHECK(!calibrationmath::ramMatches(16000,16321));
    return 0;
}
