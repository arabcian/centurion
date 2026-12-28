// Unit test for Health → Curve stability → GPU test (gpustress.cpp). Plain asserts, like memtest_test.cpp.
#include "../src/gpustress.h"
#include "../src/curvehistory.h"

#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <cstdio>
#include <cmath>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace gpustress;

static Run fed(const QStringList &lines) {
    Run r;
    for (const QString &l : lines) feed(r, l);
    return r;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);

    // Plan arguments: --percent only for the VRAM test.
    Plan v = plan(Mode::Vram, "0000:01:00.0", 80, 600);
    CHECK(v.error.isEmpty() && v.args == (QStringList{"vram", "--device", "0000:01:00.0", "--percent", "80", "--seconds", "600"}));
    CHECK(plan(Mode::Core, "0000:01:00.0", 80, 60, "droop-fma").args.endsWith("droop-fma"));
    for (const auto *profile : {"invert","combo-power","combo-droop","scattered","retention"}) {
        const auto p=plan(Mode::Vram,"0000:01:00.0",80,60,profile);
        CHECK(p.error.isEmpty() && p.args.endsWith(profile) && p.args.contains("--vram-profile"));
    }
    CHECK(!plan(Mode::Vram,"0000:01:00.0",80,60,"power-4").error.isEmpty());
    CHECK(!plan(Mode::Vram,"0000:01:00.0",80,30,"retention").error.isEmpty());
    CHECK(plan(Mode::Core,"0000:01:00.0",80,60,"cache").args.endsWith("cache"));
    CHECK(plan(Mode::Core,"0000:01:00.0",80,60,"branch").args.endsWith("branch"));

    CHECK(!plan(Mode::Core, "0000:01:00.0", 80, 60, "bogus").error.isEmpty());
    Plan c = plan(Mode::Core, "0000:01:00.0", 80, 600);
    CHECK(c.error.isEmpty() && c.args == (QStringList{"core", "--device", "0000:01:00.0", "--seconds", "600"}));
    CHECK(plan(Mode::Vram, "", 80, 600).error == QLatin1String("device") && plan(Mode::Core, "", 0, 600).args.isEmpty());
    CHECK(plan(Mode::Vram, "x", 9, 600).error == QLatin1String("percent") && plan(Mode::Vram, "x", 96, 600).error == QLatin1String("percent"));
    CHECK(plan(Mode::Vram, "x", 10, 600).error.isEmpty() && plan(Mode::Vram, "x", 95, 600).error.isEmpty());
    CHECK(plan(Mode::Core, "x", 0, 600).error.isEmpty());  // percent means nothing to the core test
    CHECK(plan(Mode::Core, "x", 0, 0).error == QLatin1String("seconds"));

    QJsonArray powers;
    for (const auto *name:{"power-1","power-2","power-4","power-mem64","power-mem256"}) {
        for (int repeat=0;repeat<2;++repeat) {
            const double watts=QString(name)=="power-4"?100.0+repeat:80.0+repeat;
            powers.append(QJsonObject{{"pci","p"},{"mode","core"},{"test_load",name},
                {"verdict","pass"},{"curve_unchanged",true},{"curve_journal_verified",true},
                {"errors",0},{"faults",0},{"curve_fp","fp"},{"driver","drv"},{"boot","boot"},
                {"active_s",60},{"requested_seconds",60},
                {"experiment",QJsonObject{{"profile",name},{"requested_rounds",QJsonValue()},{"rounds",4000+repeat}}},
                {"test_loads",QJsonObject{{name,QJsonObject{{"passes",1}}}}},
                {"submissions",QJsonObject{{"coverage_complete",true},{"timing_invalid",0}}},
                {"load",QJsonObject{{"window_watts",watts},{"window_power_valid",true},{"window_intervals",50}}}});
        }
    }
    CHECK(powerWinner(powers,"p").value_or("")=="power-4");
    // The size each run fitted for itself may differ; one that was asked for may not.
    auto fixedSize=powers;
    auto lastRun=fixedSize.last().toObject();
    auto shape=lastRun["experiment"].toObject();
    shape["requested_rounds"]=4001;lastRun["experiment"]=shape;
    fixedSize.replace(fixedSize.size()-1,lastRun);
    CHECK(!powerWinner(fixedSize,"p"));
    powers.removeLast();
    CHECK(!powerWinner(powers,"p"));

    // `list`: CPU implementations are hidden, the discrete GPU is preselected (an iGPU may come first).
    const QByteArray list = R"j([
        {"pci":"0000:06:00.0","name":"AMD Radeon Graphics","vendor_id":4098,"device_id":5688,"type":"integrated","vram_mib":512,"driver":"radv"},
        {"pci":"vk:2","name":"llvmpipe (LLVM 20.1.2, 256 bits)","vendor_id":65541,"device_id":0,"type":"cpu","vram_mib":8027,"driver":"llvmpipe"},
        {"pci":"0000:01:00.0","name":"NVIDIA GeForce RTX 4060","vendor_id":4318,"device_id":10246,"type":"discrete","vram_mib":8188,"driver":"NVIDIA"}])j";
    const QList<Device> devs = parseDevices(list);
    CHECK(devs.size() == 2 && devs[0].pci == "0000:06:00.0" && devs[1].pci == "0000:01:00.0" && devs[1].vramMib == 8188);
    CHECK(devs[0].vendorId == AMD && devs[1].vendorId == NVIDIA);
    CHECK(preselect(devs) == 1);
    CHECK(parseDevices("[]").isEmpty() && parseDevices("not json").isEmpty() && preselect({}) == 0);
    CHECK(preselect(QList<Device>{{"a", "A", "integrated", 0}, {"b", "B", "other", 0}}) == 0);  // no discrete GPU: the first

    // Line parsing: start / progress / error / end; garbage and unknown lines are ignored.
    Run ok = fed({R"j({"ev":"start","mode":"vram","pci":"0000:01:00.0","name":"RTX","driver":"NVIDIA","bytes":6442450944,"chunks":24})j",
                  "not json at all", R"j({"ev":"something-new"})j",
                  R"j({"ev":"progress","t":1.0,"passes":3,"bytes_checked":100,"errors":0})j",
                  R"j({"ev":"end","status":"pass","t":600.0,"passes":40,"errors":0,"msg":"no errors"})j"});
    CHECK(ok.name == "RTX" && ok.bytes == 6442450944 && ok.passes == 40 && ok.errors == 0 && ok.ended && ok.status == "pass" && !ok.deviceLost);
    // Error lines are capped by the tool: the full count in progress / end wins, but never less than the lines seen.
    Run bad = fed({R"j({"ev":"error","t":2.0,"pass":3,"pattern":"walk0","word":7,"expected":"0x1","actual":"0x0"})j",
                   R"j({"ev":"error","t":2.1,"pass":3,"pattern":"walk0","word":9,"expected":"0x1","actual":"0x0"})j"});
    CHECK(bad.errors == 2 && !bad.ended);
    feed(bad, R"j({"ev":"progress","t":3.0,"passes":3,"bytes_checked":1,"errors":5000})j");
    CHECK(bad.errors == 5000);
    feed(bad, R"j({"ev":"error","t":3.1,"pass":4,"pattern":"addr","word":1,"expected":"0x1","actual":"0x0"})j");
    CHECK(bad.errors == 5000);
    feed(bad, R"j({"ev":"progress","t":4.0,"passes":3,"bytes_checked":1,"errors":5000000000})j");  // more than INT_MAX
    CHECK(bad.errors == 5000000000LL);
    Run lost = fed({R"j({"ev":"end","status":"device_lost","t":9.0,"passes":1,"errors":0,"msg":"the device was lost"})j"});
    CHECK(lost.deviceLost && lost.ended && lost.msg == "the device was lost");

    // Kernel events that count against a running test.
    // Only the tested GPU's own driver: every vendor against every kind of event.
    struct { const char *kind; int code, vendor; } own[] = {
        {"xid", 79, NVIDIA}, {"xid", 13, NVIDIA}, {"amdgpu", 0, AMD}, {"igpu", 0, INTEL},
        {"xid", 45, 0}, {"xid", 154, 0},  // follow-ups of another Xid
        {"mce", 0, 0}, {"gsp", 0, 0}, {"lockup", 0, 0}, {"", 0, 0}};
    for (const auto &e : own)
        for (const int vendor : {NVIDIA, AMD, INTEL, 0x10005 /* llvmpipe */, 0})
            if (isGpuFault(e.kind, e.code, vendor) != (e.vendor != 0 && e.vendor == vendor)) {
                std::fprintf(stderr, "FAIL isGpuFault(%s, %d, 0x%x)\n", e.kind, e.code, unsigned(vendor));
                ++failures;
            }

    // Two GPUs of one vendor: the event's address decides, whichever way it is written; without one it counts.
    const auto event = [](const char *kind, const char *pci, const char *text) {
        return QJsonObject{{"kind", kind}, {"code", 79}, {"pci", pci}, {"text", text}};
    };
    CHECK(faultOf(event("xid", "0000:01:00", ""), NVIDIA, "0000:01:00.0") && !faultOf(event("xid", "0000:02:00", ""), NVIDIA, "0000:01:00.0"));
    CHECK(faultOf(event("xid", "00000000:01:00", ""), NVIDIA, "0000:01:00.0") && !faultOf(event("xid", "0000:01:00", ""), AMD, "0000:01:00.0"));
    const char *ring = "amdgpu 0000:65:00.0: [drm] *ERROR* ring gfx_0.0.0 timeout, signaled seq=2, emitted seq=4";
    CHECK(faultOf(event("amdgpu", "", ring), AMD, "0000:65:00.0") && !faultOf(event("amdgpu", "", ring), AMD, "0000:03:00.0"));
    CHECK(faultOf(event("amdgpu", "", "[drm:amdgpu_job_timedout [amdgpu]] *ERROR* ring gfx timeout"), AMD, "0000:03:00.0"));
    CHECK(faultOf(event("igpu", "", "xe 0000:00:02.0: [drm] GT0: Timedout job"), INTEL, "0000:00:02.0"));
    CHECK(faultOf(event("igpu", "", "i915 0000:00:02.0: [drm] GPU HANG"), INTEL, "vk:0"));  // no address for the tested GPU

    // What the tool adds to the lines: old output without it reads as before.
    Run timed = fed({R"j({"ev":"start","mode":"core","load":"exact","suite":2,"name":"RTX","bytes":1})j",
                     R"j({"ev":"end","status":"device_lost","reason":"timeout","vk_result":2,"passes":1,"errors":0,"loads":{"exact":{"passes":1,"errors":0,"gpu_s":0.1}},"gpu_busy_pct":99.1,"submit_ms_max":104.2,"timing":"gpu","timing_invalid":0})j"});
    CHECK(timed.suite == 2 && timed.loads.value("exact").toObject().value("passes").toInt() == 1);
    CHECK(timed.load == "exact" && timed.reason == "timeout" && timed.deviceLost && timed.timing.size() == 4 && timed.timing.value("gpu_busy_pct").toDouble() == 99.1);
    CHECK(ok.load.isEmpty() && ok.reason.isEmpty() && ok.timing.isEmpty());

    // Verdict: every branch.
    CHECK(verdict(ok, 0, false, false, 0) == Verdict::Pass);
    CHECK(verdict(ok, 1, false, false, 0) == Verdict::Incomplete);        // end said pass but the exit code disagrees
    CHECK(verdict(Run{}, 0, false, false, 0) == Verdict::Incomplete);     // no end line
    CHECK(verdict(ok, 0, true, false, 0) == Verdict::Incomplete);         // crashed (or killed after the deadline)
    CHECK(verdict(ok, 4, false, true, 0) == Verdict::Incomplete);         // cancelled
    CHECK(verdict(fed({R"j({"ev":"end","status":"stopped","t":5.0,"passes":1,"errors":0,"msg":"stopped"})j"}), 4, false, false, 0) == Verdict::Incomplete);
    CHECK(verdict(fed({R"j({"ev":"end","status":"init_failed","t":0.0,"passes":0,"errors":0,"msg":"could not allocate enough VRAM"})j"}), 3, false, false, 0) == Verdict::Incomplete);
    CHECK(verdict(fed({R"j({"ev":"end","status":"fail","t":600.0,"passes":40,"errors":1,"msg":"1 wrong word(s)"})j"}), 1, false, false, 0) == Verdict::Fail);
    CHECK(verdict(bad, 0, true, true, 0) == Verdict::Fail);               // error then cancelled (or crashed): still a failure
    CHECK(verdict(bad, 4, false, true, 0) == Verdict::Fail);
    CHECK(verdict(lost, 2, false, false, 0) == Verdict::Fail);            // a lost device is itself a failed test
    CHECK(verdict(Run{}, -1, true, false, 0) == Verdict::Incomplete);
    CHECK(verdict(ok, 0, false, false, 1) == Verdict::Fail);              // fault event, zero errors
    CHECK(verdict(Run{}, 0, false, true, 2) == Verdict::Fail);            // fault event, then cancelled
    CHECK(verdictName(Verdict::Pass) == "pass" && verdictName(Verdict::Fail) == "fail" && verdictName(Verdict::Incomplete) == "incomplete");
    CHECK(modeName(Mode::Vram) == "vram" && modeName(Mode::Core) == "core");

    // The record keeps the newest KEEP results.
    QTemporaryDir dir;
    qputenv("XDG_STATE_HOME", dir.path().toUtf8());
    CHECK(load().isEmpty() && stateFile().endsWith("/centurion/gpustress.json"));
    for (int i = 0; i < KEEP + 3; ++i) CHECK(store(QJsonObject{{"t", i}}));
    QJsonArray all = load();
    CHECK(all.size() == KEEP && all.first().toObject().value("t").toInt() == 3 && all.last().toObject().value("t").toInt() == KEEP + 2);

    // A run is stored while it runs and replaced by its result; one left behind is a crash only in another boot.
    CHECK(store({{"id", 7}, {"boot", "a"}, {"verdict", "running"}}) && store({{"id", 7}, {"boot", "a"}, {"verdict", "pass"}}));
    all = load();
    CHECK(all.last().toObject().value("verdict").toString() == "pass" && all.at(KEEP - 2).toObject().value("t").toInt() == KEEP + 2);
    CHECK(settle("a").isEmpty());
    CHECK(store({{"id", 8}, {"boot", "a"}, {"verdict", "running"}}) && store({{"id", 9}, {"boot", "b"}, {"verdict", "running"}}));
    const QJsonArray crashed = settle("b");
    all = load();
    CHECK(crashed.size() == 1 && crashed.first().toObject().value("id").toInt() == 8);
    CHECK(all.at(KEEP - 2).toObject().value("verdict").toString() == "crashed" && all.last().toObject().value("verdict").toString() == "incomplete");
    CHECK(settle("c").isEmpty());

    // Readings under load: idle ones and too few of them give no average.
    Load l;
    for (int i = 0; i < MIN_SAMPLES - 1; ++i) l.add(99, 2000 + 2 * i, 80000, 70, i % 4 != 0);
    l.add(10, 300, 12000, 45, false);
    l.add(99, 0, 80000, 70, true);
    CHECK(l.samples == MIN_SAMPLES - 1 && !l.summary().contains("mhz"));
    l.add(99, 2000 + 2 * (MIN_SAMPLES - 1), 80000, 70, true);
    CHECK(l.summary().value("mhz").toInt() == 2019 && l.summary().value("watts").toDouble() == 80 && l.summary().value("power_limited").toBool());
    CHECK(loadText(l.summary()) == QStringLiteral("2019 MHz · 80 W · 70 °C"));
    Load bare;  // a driver without power readings
    for (int i = 0; i < MIN_SAMPLES; ++i) bare.add(99, 1500, std::nullopt, std::nullopt, false);
    CHECK(loadText(bare.summary()) == QStringLiteral("1500 MHz") && !bare.summary().value("power_limited").toBool());

    Load missing;
    for (int i = 0; i < 20; ++i)
        missing.add(99, 1500, i < 10 ? std::optional<unsigned>(150000) : std::nullopt, std::nullopt, std::nullopt);
    CHECK(missing.summary().value("watts").toDouble() == 150);
    CHECK(missing.summary().value("window_watts").toDouble() == 150);
    CHECK(!missing.summary().value("window_power_valid").toBool());
    Load window;
    for (int i = 0; i < 29; ++i) window.add(100, 1500, 100000, 60, false);
    CHECK(!window.summary().value("window_power_valid").toBool());
    window.add(100, 1500, 100000, 60, false);
    CHECK(window.summary().value("window_power_valid").toBool());
    window.intervals += 8;
    CHECK(!window.summary().value("window_power_valid").toBool());
    CHECK(!missing.summary().contains("celsius") && !missing.summary().contains("power_limited"));
    // A fake sysfs tree, including runtime status and driver identity. No physical device is probed.
    QTemporaryDir sys;
    const auto writeAttr = [&](const QString &path, const QByteArray &value) {
        QDir().mkpath(QFileInfo(path).absolutePath()); QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        return f.write(value) == value.size();
    };
    const auto deviceRoot = sys.path() + "/bus/pci/devices/0000:01:00.0";
    const auto hw = deviceRoot + "/hwmon/hwmon0/";
    const auto drivers = sys.path() + "/drivers/";
    QDir().mkpath(drivers + "amdgpu");
    QDir().mkpath(drivers + "xe");
    CHECK(writeAttr(deviceRoot+"/vendor", "0x1002"));
    CHECK(writeAttr(deviceRoot+"/power/runtime_status", "active"));
    CHECK(QFile::link(drivers+"amdgpu",deviceRoot+"/driver"));
    CHECK(writeAttr(deviceRoot+"/gpu_busy_percent", "98"));
    CHECK(writeAttr(hw+"name", "amdgpu"));
    CHECK(writeAttr(hw+"power1_average", "150000000"));
    CHECK(writeAttr(hw+"freq1_input", "2300000000"));
    CHECK(writeAttr(hw+"freq2_input", "2000000000"));
    CHECK(writeAttr(hw+"temp1_input", "69000"));
    SysfsMeter meter;
    Load amd;
    for(int i=0;i<30;++i) amd.merge(meter.read(sys.path(),"0000:01:00.0", AMD, i*1000));
    CHECK(amd.summary().value("mhz").toInt()==2300 && amd.summary().value("mem_mhz").toInt()==2000);
    CHECK(amd.summary().value("watts").toInt()==150 && amd.summary().value("celsius").toInt()==69);
    CHECK(writeAttr(deviceRoot+"/power/runtime_status","suspended"));
    CHECK(meter.read(sys.path(),"0000:01:00.0",AMD,31000).windowSamples==0);
    CHECK(meter.read(sys.path(),"../",AMD,32000).windowSamples==0);
    CHECK(writeAttr(deviceRoot+"/power/runtime_status","active") && writeAttr(deviceRoot+"/vendor","0x8086"));
    CHECK(QFile::remove(deviceRoot+"/driver") && QFile::link(drivers+"xe",deviceRoot+"/driver"));
    CHECK(QFile::remove(hw+"power1_average") && QFile::remove(deviceRoot+"/gpu_busy_percent"));
    CHECK(writeAttr(hw+"name","xe") && writeAttr(deviceRoot+"/tile0/gt0/freq0/act_freq","1600"));
    CHECK(writeAttr(hw+"energy1_input","100000000"));
    CHECK(meter.read(sys.path(),"0000:01:00.0",INTEL,1000).windowSamples==0);
    CHECK(writeAttr(hw+"energy1_input","140000000"));
    auto xe=meter.read(sys.path(),"0000:01:00.0",INTEL,2000);
    CHECK(xe.windowSamples==1 && xe.windowWatts==40 && xe.windowMhz==1600 && xe.busySamples==0);
    CHECK(writeAttr(hw+"energy1_input","1")); // counter reset, no fabricated delta
    CHECK(meter.read(sys.path(),"0000:01:00.0",INTEL,3000).windowSamples==0);
    CHECK(QFile::remove(deviceRoot+"/driver") && QDir().mkpath(drivers+"i915") && QFile::link(drivers+"i915",deviceRoot+"/driver"));
    CHECK(writeAttr(deviceRoot+"/drm/card1/gt_act_freq_mhz","1450"));
    CHECK(meter.read(sys.path(),"0000:01:00.0",INTEL,4000).windowMhz==1450);

    const QJsonObject candidate{{"id",2},{"mode","vram"},{"verdict","pass"},{"curve_unchanged",true},{"curve_journal_verified",true},
        {"pci","0000:01:00.0"},{"device","GPU"},{"driver","driver"},{"tested_bytes",1048576},
        {"requested_seconds",60},{"passes",20},{"errors",0},{"faults",0},
        {"traffic",QJsonObject{{"schema",1},{"elapsed_s",60},{"gbps",90}}}};
    auto prior=candidate; prior["id"]=1; prior["traffic"]=QJsonObject{{"schema",1},{"elapsed_s",60},{"gbps",100}};
    CHECK(vramDrop(candidate,QJsonArray{prior}).has_value() && std::abs(*vramDrop(candidate,QJsonArray{prior})-10.0)<0.001);
    CHECK(!vramDrop(candidate,QJsonArray{candidate}));
    // No curve was ever written (no journal) is not a changed curve.
    auto stock=candidate, stockPrior=prior; stock["curve_journal_verified"]=false; stockPrior["curve_journal_verified"]=false;
    CHECK(vramDrop(stock,QJsonArray{stockPrior}).has_value());
    prior["driver"]="other"; CHECK(!vramDrop(candidate,QJsonArray{prior}));
    prior["driver"]=candidate.value("driver"); prior["vram_profile"]="combo-power";
    CHECK(!vramDrop(candidate,QJsonArray{prior}));

    CHECK(fed({R"j({"ev":"phase","phase":"active"})j"}).active);
    CHECK(!fed({R"j({"ev":"phase","phase":"active"})j", R"j({"ev":"phase","phase":"setup"})j"}).active);
    { QFile f(stateFile()); CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate)); f.write("broken"); }
    CHECK(!store({{"id", 99}}));
    { QFile f(stateFile()); CHECK(f.open(QIODevice::ReadOnly)); CHECK(f.readAll() == "broken"); }
    { QFile f(stateFile()); CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate)); f.write("[]"); }
    for (int i = 0; i < 50; ++i) CHECK(store({{"id", i}, {"payload", QString(25000, 'x')}}));
    CHECK(!load().isEmpty() && load().size() < KEEP && load().last().toObject().value("id").toInt() == 49);
    { QFile f(stateFile()); CHECK(f.size() <= 1024 * 1024); }

    curvehistory::Sources src;
    src.journal = dir.filePath("oc-journal.jsonl");
    auto appendJournal = [&](const QByteArray &bytes) {
        QFile f(src.journal);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Append));
        CHECK(f.write(bytes) == bytes.size());
    };
    bool complete = true;
    const auto none = curvehistory::gpuJournalToken(src, &complete);  // no curve was ever written
    CHECK(!complete);
    CHECK(none.has_value());
    appendJournal("{\"kind\":\"gpu_curve\",\"state\":\"A\"}\n");
    const auto token = curvehistory::gpuJournalToken(src, &complete);
    CHECK(complete);
    CHECK(token.has_value() && token != none);
    appendJournal("{\"kind\":\"cpu_curve\"}\n");
    CHECK(curvehistory::gpuJournalToken(src) == token);
    appendJournal("{\"kind\":\"gpu_curve\",\"state\":\"B\"}\n{\"kind\":\"gpu_curve\",\"state\":\"A\"}\n");
    CHECK(curvehistory::gpuJournalToken(src).has_value() && curvehistory::gpuJournalToken(src) != token);
    const auto before = curvehistory::gpuJournalToken(src);
    appendJournal("{\"kind\":\"gpu");  // being written, or torn: it must not spoil every later test
    CHECK(curvehistory::gpuJournalToken(src, &complete) == before);
    CHECK(!complete);
    appendJournal("_curve\"}\n");
    CHECK(curvehistory::gpuJournalToken(src).has_value() && curvehistory::gpuJournalToken(src) != before);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
