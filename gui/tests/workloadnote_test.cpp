// What the page says about a goal's workloads, and that every sentence the helper can send has its Turkish text.
// Arguments: the helper's workload.rs and centurion_tr.ts.
#include "../src/workloadnote.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QByteArray read(const QString &path) {
    QFile f(path);
    CHECK(f.open(QIODevice::ReadOnly));
    return f.readAll();
}

static QHash<QString, QString> turkish(const QByteArray &ts) {
    QHash<QString, QString> out;
    QXmlStreamReader x(ts);
    QString context, source;
    while (!x.atEnd()) {
        if (x.readNext() != QXmlStreamReader::StartElement) continue;
        if (x.name() == QLatin1String("name")) context = x.readElementText();
        else if (x.name() == QLatin1String("source")) source = x.readElementText();
        else if (x.name() == QLatin1String("translation") && context == QLatin1String("WorkloadNote")) out.insert(source, x.readElementText(QXmlStreamReader::IncludeChildElements).trimmed());
    }
    return out;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    CHECK(app.arguments().size() == 3);
    if (failures) return 1;
    using namespace workloadnote;
    const QJsonObject report = QJsonDocument::fromJson(R"json({"workloads": [
        {"key": "game", "label": "Games", "relation": "direct"}, {"key": "storage", "label": "File transfers", "relation": "indirect"},
        {"key": "network", "label": "Network traffic", "relation": "indirect"}]})json").object();
    const auto row = [](const char *relation, const QJsonArray &work) { return QJsonObject{{"relation", relation}, {"workloads", work}}; };
    CHECK(goal(report, "direct") == "Games" && goal(report, "indirect") == "File transfers, Network traffic");
    // Only what the goal is about is named, not everything the setting shows in.
    CHECK(chosenFor(report, row("direct", {"game", "storage"})) == "Games");
    CHECK(chosenFor(report, row("indirect", {"storage"})) == "Files (on the side)");
    CHECK(chosenWhy(report, row("direct", {"game"})) == "Chosen for: Games.");
    // A measurement outranked the table: the goal is about none of them.
    CHECK(chosenFor(report, row("indirect", {"idle"})).isEmpty() && chosenWhy(report, row("indirect", {"idle"})).contains("measurement"));
    CHECK(chosenFor(report, row("restore", {"idle"})).isEmpty() && chosenWhy(report, row("restore", {"idle"})).isEmpty());
    // A report of an older helper, and a workload this window does not know.
    CHECK(goal({}, "direct").isEmpty() && chosenFor({}, {}).isEmpty() && chosenWhy({}, {}).isEmpty() && leftWhy({}).isEmpty() && note({}).isEmpty());
    CHECK(name("cluster") == "cluster");

    const QString table = QString::fromUtf8(read(app.arguments().at(1))).section(QStringLiteral("pub const REPAIRS"), 0, 0);
    const auto texts = turkish(read(app.arguments().at(2)));
    static const QRegularExpression sentence(QStringLiteral("\"([A-Z][^\"]*\\.|(?<==> \")[A-Z][^\"]*)\""));
    int seen = 0;
    for (auto it = sentence.globalMatch(table); it.hasNext(); ++seen) {
        const QString said = it.next().captured(1);
        if (texts.value(said).isEmpty()) { std::fprintf(stderr, "not translated: %s\n", qPrintable(said)); ++failures; }
    }
    CHECK(seen > 70);
    if (!failures) std::puts("workloadnote ok");
    return failures ? 1 : 0;
}
