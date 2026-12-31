#include "../src/tuneoutcome.h"
#include "../src/tunejournal.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <cstdlib>
static void check(bool b) { if (!b) std::abort(); }
static QJsonObject match(const QString &key) {
    return {{"key",key},{"ok",true},{"written",1},{"readback_expected",1},
            {"readback_matched",1},{"readback_missing",0},{"mismatch_count",0}};
}

static void applyEvidence() {
    const QJsonObject values{{"cpu.epp","performance"},{"vm.swappiness",60}};
    const auto a = match("cpu.epp"), b = match("vm.swappiness");
    QJsonObject reply{{"ok",true},{"results",QJsonArray{a,b}}};
    const auto good = tuneoutcome::applied(reply,values);
    check(good.verified && good.confirmed.size()==2 && good.written==2);
    auto mismatch = a;
    mismatch["readback_matched"]=0;
    mismatch["mismatch_count"]=1;
    mismatch["mismatch"]=QJsonArray{"clamped"};
    for (const auto &rows : {QJsonArray{a,mismatch,b}, QJsonArray{mismatch,a,b}, QJsonArray{a,a,b}, QJsonArray{b}}) {
        reply["results"]=rows;
        const auto result = tuneoutcome::applied(reply,values);
        check(!result.verified && result.confirmed==QSet<QString>{"vm.swappiness"});
    }
    auto rejected = mismatch;  // a rolled-back row: failed by its readback only
    rejected["ok"]=false;
    reply["results"]=QJsonArray{rejected,b};
    const auto failed = tuneoutcome::applied(reply,values);
    check(failed.errors.isEmpty() && failed.mismatches==QStringList{"cpu.epp: clamped"});
    reply["results"]=QJsonArray{a,b};
    reply["approval_omitted_keys"]=QJsonArray{"cpu.epp"};
    check(tuneoutcome::applied(reply,values).confirmed==QSet<QString>{"vm.swappiness"});
    reply["ok"]=false;
    check(tuneoutcome::applied(reply,values).confirmed.isEmpty());
}

static void restoreEvidence() {
    auto a = match("cpu.epp");
    a["restored"]=1;
    QJsonObject summary{{"restored",1},{"errors",QJsonArray{}},{"per_key",QJsonArray{a}}};
    QJsonObject reply{{"ok",true},{"results",QJsonArray{summary}},{"snapshot",QJsonObject{{"keys",1}}},
                      {"applied",QJsonArray{a}},{"failed",QJsonArray{}}};
    check(tuneoutcome::restored(reply).confirmed.contains("cpu.epp"));
    check(tuneoutcome::confirmedDefaults(reply)==QSet<QString>{"cpu.epp"});
    reply["snapshot"]=QJsonObject{{"keys",2}};
    check(tuneoutcome::confirmedDefaults(reply).isEmpty());
    reply["applied"]=QJsonArray{a,a};
    check(tuneoutcome::confirmedDefaults(reply).isEmpty());
    for (const auto &field : {"per_key","errors","restored"}) {
        auto bad = summary;
        bad.remove(field);
        reply["results"]=QJsonArray{bad};
        check(!tuneoutcome::restored(reply).verified);
    }
    summary["restored"]=2;
    reply["results"]=QJsonArray{summary};
    check(!tuneoutcome::restored(reply).verified);
    summary["per_key"]=QJsonArray{a,a};
    reply["results"]=QJsonArray{summary};
    check(!tuneoutcome::restored(reply).verified);
    summary["per_key"]=QJsonArray{};
    summary["restored"]=0;
    reply["results"]=QJsonArray{summary};
    check(tuneoutcome::restored(reply).verified);
    summary["deferred"]=1;
    reply["results"]=QJsonArray{summary};
    check(!tuneoutcome::restored(reply).verified);
}

static void sceneEvidence() {
    const QJsonObject irq{{"key","irq.nvme"},{"refused",1}};
    const QJsonObject shadow{{"key","cpu.epp"},{"controlled_by","global"},{"skipped","controlled"}};
    QJsonObject reply{{"ok",true},{"results",QJsonArray{irq,shadow}}};
    const auto irqOnly = tuneoutcome::scene(reply,"omitted");
    check(irqOnly.accepted && irqOnly.exceptions.isEmpty() && irqOnly.irqNotes.size()==1);
    reply["ok"]=false;
    reply["applied"]=false;
    check(tuneoutcome::scene(reply,"omitted").accepted);
    reply["state_error"]="disk full";
    check(!tuneoutcome::scene(reply,"omitted").accepted);
    reply.remove("state_error");
    reply["applied"]=true;
    check(!tuneoutcome::scene(reply,"omitted").accepted);
    reply["applied"]=false;
    reply["restored"]=QJsonObject{{"deferred",1}};
    reply["approval_omitted_keys"]=QJsonArray{"cpu.boost"};
    reply["results"]=QJsonArray{irq,QJsonObject{{"key","vm.swappiness"},{"mismatch_count",2},
        {"mismatch",QJsonArray{"clamped"}},{"readback_missing",1}}};
    const auto partial = tuneoutcome::scene(reply,"omitted");
    check(partial.accepted && partial.exceptions.size()==3 && partial.irqNotes.size()==1);
    check(partial.exceptions.first().contains("1 more place(s) differ") && partial.exceptions.first().contains("1 value(s) could not be read back"));
    check(!tuneoutcome::scene(QJsonObject{{"ok",false},{"error","unapproved"}},"omitted").accepted);
}

// The receipts of a reply: put back, written (each with its places), the defaults, rolled back.
static void replyReceipts() {
    const QJsonObject reply{{"restored",QJsonObject{{"per_key",QJsonArray{match("a")}}}},
        {"results",QJsonArray{QJsonObject{{"key","b"},{"ok",true},{"per_key",QJsonArray{match("b.0"),"no row"}}},"no result"}},
        {"applied",QJsonArray{match("c")}},{"rollback_per_key",QJsonArray{match("d")}}};
    const auto text = [&](const char *op) {
        QStringList out;
        for (const auto &v : tunejournal::receipts(op,reply)) out << v.toObject().value("phase").toString() + ':' + v.toObject().value("key").toString();
        return out.join(' ');
    };
    check(text("apply")=="restore:a :b :b.0 rollback:d");
    check(text("restore_defaults")=="restore:a :b :b.0 :c rollback:d");
    check(tunejournal::receipts("apply",{}).isEmpty());
}

int main(int argc, char **argv) {
    QCoreApplication app(argc,argv);
    applyEvidence();
    restoreEvidence();
    sceneEvidence();
    replyReceipts();
    QTemporaryDir dir; check(dir.isValid()); const auto path=dir.filePath("journal.json");
    QJsonObject record{{"id","one"},{"reply","pending"},{"requested",QJsonObject{{"cpu.epp","performance"}}}};
    check(tunejournal::store(path,record,false));
    check(!tunejournal::store(path,record,false));
    const auto first=tunejournal::read(path); check(first && first->size()==1);
    record["reply"]="reported_ok";
    record["receipts"]=QJsonArray{tunejournal::receipt(QJsonObject{{"key","cpu.epp"},{"ok",true},{"written",1},{"readback_expected",1},{"readback_matched",1},{"readback_missing",0},{"mismatch_count",0},{"error","private path"}})};
    check(tunejournal::store(path,record,true));
    const auto updated=tunejournal::read(path); check(updated && updated->at(0).toObject()==record);
    const auto receipt=record.value("receipts").toArray().at(0).toObject();
    check(!receipt.contains("error") && tunejournal::status(receipt)==tunereceipt::Status::Match);
    check(!(QFile::permissions(path)&(QFileDevice::ReadGroup|QFileDevice::ReadOther)));
    const auto pendingPath=dir.filePath("pending.json");
    for (int i=0; i<tunejournal::maxRows; ++i)
        check(tunejournal::store(pendingPath,QJsonObject{{"id",QString::number(i)},{"reply","pending"}},false));
    check(!tunejournal::store(pendingPath,QJsonObject{{"id","overflow"},{"reply","pending"}},false));
    check(tunejournal::store(pendingPath,QJsonObject{{"id","0"},{"reply","reported_ok"}},true));
    check(tunejournal::store(pendingPath,QJsonObject{{"id","overflow"},{"reply","pending"}},false));
    const auto pending=tunejournal::read(pendingPath); check(pending && pending->size()==tunejournal::maxRows);
    check(pending->at(0).toObject().value("id").toString()==QStringLiteral("1"));
    QFile f(path); check(f.open(QIODevice::WriteOnly|QIODevice::Truncate)); check(f.write("broken")==6); f.close();
    check(!tunejournal::store(path,record,true)); check(!tunejournal::read(path));
    check(f.open(QIODevice::ReadOnly) && f.readAll()=="broken");
}
