#include "../src/coarchive.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
/// The exports of a session: fixed labels, numbers only in the Markdown, and only verified values as results.
static int exports() {
    QJsonObject record{{"id","run <1>"},{"cpu_model","Model"},{"bios","F1"},{"reboots",2},{"verification_passed",true},{"reset_ok",true},
        {"attempts",QJsonArray{QJsonObject{{"core",0},{"value",-10},{"planned_seconds",24},{"pass",true}}, QJsonObject{{"value",-15},{"pass",false}},
            QJsonObject{{"core",1},{"pass",true},{"observed_result","interrupted"}}, QJsonObject{{"what","| x |"}}}},
        {"topology",QJsonArray{QJsonObject{{"ccd",0},{"slot",1},{"value",-10}}, QJsonObject{{"ccd",1},{"slot",0},{"value",-20},{"excluded",true}},
            QJsonObject{{"ccd",1},{"slot",1}}}},
        {"initial_stock_chunks",QJsonObject{{"3",120}}}};
    CHECK(coarchive::exportMarkdown(record)==QByteArray("# Centurion CO Search\n\nUnexpected reboots: 2\n\nVerification passed: Yes\n\n"
        "Stock reset confirmed: Yes\n\n| # | Core index | CO | Planned seconds | Result |\n|---:|---:|---:|---:|---|\n"
        "| 1 | 0 | -10 | 24 | Pass |\n| 2 | — | -15 | — | Fail |\n| 3 | 1 | — | — | Interrupted |\n| 4 | — | — | — | Unknown |\n"));
    const auto results=[](const QJsonObject &r) {
        QStringList out; const auto bytes=coarchive::exportXml(r); if (!bytes) return out;
        QXmlStreamReader xml(*bytes);
        while (!xml.atEnd())
            if (xml.readNext()==QXmlStreamReader::StartElement && (xml.name()==u"Title" || xml.name()==u"Value")) out<<xml.readElementText();
        return xml.hasError() ? QStringList() : out;
    };
    CHECK(results(record)==QStringList({"Centurion CO Search","CO search attempts","4","Unexpected reboots","2","Verification passed","1",
        "CCD 0 slot 1","-10","Stock CPU 3","120"}));
    CHECK(coarchive::exportXml(record)->contains("<Description>run &lt;1&gt;</Description>"));
    // Offsets of a search that was not verified, or not reset to stock, are no result.
    record["reset_ok"]=false; CHECK(!results(record).contains("CCD 0 slot 1"));
    record["id"]=QStringLiteral("a\u0001b"); CHECK(!coarchive::exportXml(record));  // cannot be written as XML
    return 0;
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (exports()) return 1;
    QTemporaryDir dir; CHECK(dir.isValid());
    const auto path = dir.filePath("co-search-runs.json");
    CHECK(coarchive::read(path)->isEmpty());
    for (int i=0;i<45;++i) CHECK(coarchive::append(path, QJsonObject{{"id",i}}));
    auto rows=coarchive::read(path); CHECK(rows && rows->size()==40 && rows->first().toObject().value("id").toInt()==5);
    QJsonArray attempts;
    for (int i=0;i<80;++i) attempts << QJsonObject{{"note", QString(20000, QLatin1Char('x'))}};
    CHECK(coarchive::append(path,QJsonObject{{"id",46},{"attempts",attempts}}));
    rows=coarchive::read(path); CHECK(rows && QFile(path).size()<=coarchive::limit);
    const auto last=rows->last().toObject(); CHECK(last.value("omitted_attempts").toInt()>0);
    CHECK(last.value("attempts").toArray().size()+last.value("omitted_attempts").toInt()==80);
    const auto frozen=*rows;
    CHECK(coarchive::append(path,QJsonObject{{"id",48}}));
    CHECK(!coarchive::remove(path,frozen,0));
    rows=coarchive::read(path); CHECK(rows && coarchive::remove(path,*rows,0));
    CHECK(coarchive::read(path)->size()==rows->size()-1);
    const QJsonObject c1{{"ccd",0},{"slot",1},{"value",-10}}, c2{{"ccd",1},{"slot",0},{"value",-20}};
    QJsonObject a{{"cpu_fingerprint","fixture"},{"topology",QJsonArray{c1,c2}}};
    QJsonObject b{{"cpu_fingerprint","fixture"},{"topology",QJsonArray{c2,c1}}};
    CHECK(coarchive::compare(a,b).last()==QStringLiteral("No recorded offset differences."));
    b["cpu_fingerprint"]="other"; CHECK(coarchive::compare(a,b).first().contains("different CPU"));
    QFile corrupt(path); CHECK(corrupt.open(QIODevice::WriteOnly|QIODevice::Truncate)); CHECK(corrupt.write("broken")==6); corrupt.close();
    CHECK(!coarchive::read(path)); CHECK(!coarchive::remove(path,frozen,0)); CHECK(!coarchive::append(path,QJsonObject{{"id",47}}));
    CHECK(corrupt.open(QIODevice::ReadOnly)); CHECK(corrupt.readAll()=="broken");
    return 0;
}
