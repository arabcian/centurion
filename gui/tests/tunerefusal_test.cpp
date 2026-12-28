// Every code of the helper says why in English and in Turkish, and offers what helps.
#include "../src/tunerefusal.h"

#include <QFile>
#include <QHash>
#include <QTranslator>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace tunerefusal;

/// The Turkish texts as they are in the repository, without a compiled .qm.
class Turkish final : public QTranslator {
public:
    Turkish() {
        QFile f(QStringLiteral(TURKISH));
        if (!f.open(QIODevice::ReadOnly)) return;
        QXmlStreamReader x(&f);
        QString context, source;
        while (!x.atEnd()) {
            if (x.readNext() != QXmlStreamReader::StartElement) continue;
            const auto name = x.name();
            if (name == QLatin1String("context")) context.clear();
            else if (name == QLatin1String("name")) context = x.readElementText();
            else if (name == QLatin1String("source")) source = x.readElementText();
            else if (name == QLatin1String("translation") && context == QLatin1String("TuneRefusal")) texts_.insert(source, x.readElementText(QXmlStreamReader::IncludeChildElements).trimmed());
        }
    }
    bool isEmpty() const override { return texts_.isEmpty(); }
    QString translate(const char *context, const char *source, const char *, int) const override {
        if (qstrcmp(context, "TuneRefusal")) return {};
        const QString text = texts_.value(QString::fromUtf8(source));
        if (text.isEmpty()) missing << QString::fromUtf8(source);
        return text;
    }
    mutable QStringList missing;

private:
    QHash<QString, QString> texts_;
};

/// A place left empty in a sentence. A bare percent sign can belong to the setting's own title.
static bool hole(const QString &s) { return s.contains(QRegularExpression(QStringLiteral("%[0-9]"))); }

/// One row of each code with every fact the helper can add, and one with none.
static QList<QJsonObject> samples(const QString &code) {
    const QJsonObject bare{{"key", "vm.dirty_bytes"}, {"code", code}};
    QList<QJsonObject> out{bare};
    for (const char *by : {"kernel", "driver", "centurion", "vm.dirty_background_bytes"}) {
        QJsonObject full = bare;
        full["tried"] = 5; full["now"] = 7; full["old"] = 7; full["by"] = QLatin1String(by); full["errno"] = 22;
        full["limit"] = QJsonObject{{"min", 6}, {"max", 9}};
        full["near"] = QJsonArray{6, 8};
        full["options"] = QJsonArray{"a", "b"};
        full["needs"] = QJsonObject{{"key", "vm.dirty_ratio"}, {"value", 0}};
        full["group"] = QJsonArray{"vm.dirty_bytes", "vm.dirty_ratio"};
        full["error"] = "EINVAL";
        out << full;
        full["needs"] = QJsonObject{{"key", "vm.dirty_ratio"}};
        full["limit"] = QJsonObject{{"min", 6}};
        out << full;
        full["limit"] = QJsonObject{{"max", 6}};
        out << full;
    }
    return out;
}

static void sentences() {
    QStringList codes = CODES;
    codes << QStringLiteral("unread") << QStringLiteral("deferred") << QStringLiteral("left_out") << QStringLiteral("kept_by_kernel") << QStringLiteral("from_a_newer_helper");
    QHash<QString, QStringList> english;
    QStringList first;
    for (const QString &c : std::as_const(codes)) for (const auto &row : samples(c)) {
        const QString s = sentence(row);
        CHECK(!s.isEmpty() && !hole(s) && !(c.contains(QLatin1Char('_')) && s.contains(c)));
        english[c] << s;
    }
    for (const QString &c : std::as_const(codes)) first << english[c].first();
    CHECK(QSet<QString>(first.cbegin(), first.cend()).size() == codes.size() - 1);  // no two say the same, but for the unknown one, which is a refusal

    Turkish tr;
    CHECK(!tr.isEmpty());
    QCoreApplication::installTranslator(&tr);
    for (const QString &c : std::as_const(codes)) {
        int i = 0;
        for (const auto &row : samples(c)) {
            const QString s = sentence(row);
            CHECK(s != english[c].at(i++));
            const QString label = way(row, 0).label;
            CHECK(way(row, 0).kind == Way::None || !label.isEmpty());
        }
    }
    QCoreApplication::removeTranslator(&tr);
    tr.missing.removeDuplicates();
    for (const QString &s : std::as_const(tr.missing)) std::fprintf(stderr, "no Turkish: %s\n", qPrintable(s));
    CHECK(tr.missing.isEmpty());
}

static void facts() {
    const auto say = [](const QJsonObject &row) { return sentence(row); };
    CHECK(say({{"key", "a"}, {"ok", true}}).isEmpty());
    CHECK(say({{"key", "a"}, {"code", "out_of_range"}, {"limit", QJsonObject{{"min", 10}, {"max", 20}}}, {"by", "kernel"}}) == "The value is outside the allowed range. Allowed here: 10 to 20. The limit comes from the kernel.");
    CHECK(say({{"key", "a"}, {"code", "rounded"}, {"now", 4096}}) == "Applied. The kernel rounds it to 4096.");
    CHECK(sentence({{"key", "a"}, {"code", "rounded"}, {"now", 4096}}, {}, true) == "It will be applied as 4096, because the kernel rounds it.");
    CHECK(say({{"key", "a"}, {"code", "needs_first"}, {"needs", QJsonObject{{"key", "b.c"}, {"value", "on"}}}}).contains("“b.c” is set to “on”"));
    // A helper from before the codes: its counters and texts are still told, and its English stays a quotation.
    CHECK(code({{"error", "unknown key"}}) == "refused" && say({{"error", "unknown key"}}).contains("Reported: “unknown key”"));
    CHECK(code({{"ok", true}, {"skipped", "not available"}}) == "left_out" && code({{"ok", true}, {"refused", 3}}) == "refused");
    CHECK(code({{"ok", true}, {"readback_missing", 1}}) == "unread" && say({{"ok", false}, {"mismatch", QJsonArray{"expected 42"}}}).contains("expected 42"));
    CHECK(code({{"key", "irq.nvme"}, {"ok", true}, {"refused", 2}}) == "kept_by_kernel" && code({{"key", "irq.nvme"}, {"ok", false}, {"refused", 2}, {"error", "EIO"}}) == "refused");
    const QString pci = say({{"key", "pci.latency_timer"}, {"deferred", 1}, {"readback_missing", 1},
        {"deferred_devices", QJsonArray{QJsonObject{{"pci", "0000:08:00.6"}, {"runtime", "suspended"}, {"audio", true}}}}});
    CHECK(pci.contains("0000:08:00.6") && pci.contains("Play a sound") && !pci.contains("could not be read back"));
    CHECK(say({{"deferred", 1}, {"policy_skipped", 1}}).contains("Bluetooth") && say({{"ok", true}, {"deferred", 0}}).isEmpty());
}

static void ways() {
    const QJsonObject low{{"key", "a"}, {"code", "out_of_range"}, {"tried", 5}, {"limit", QJsonObject{{"min", 10}, {"max", 20}}}};
    const auto near = way(low, 0);
    CHECK(near.kind == Way::Stage && near.value.toInt() == 10 && near.label == "Use the nearest valid value: 10");
    CHECK(way(low, 2).kind == Way::Open);  // a value of a risky setting is never offered ready to press
    const auto other = way({{"key", "a"}, {"code", "needs_first"}, {"needs", QJsonObject{{"key", "b.c"}}}}, 0);
    CHECK(other.kind == Way::Open && other.key == "b.c");
    CHECK(way({{"key", "a"}, {"code", "needs_confirm"}, {"tried", 3}}, 2).kind == Way::Try && way({{"key", "a"}, {"code", "busy"}, {"tried", 3}}, 0).kind == Way::Retry);
    CHECK(way({{"key", "a"}, {"code", "rounded"}}, 0).kind == Way::None && way({{"key", "a"}, {"code", "not_here"}}, 0).kind == Way::None);
    // Nothing that went wrong is a dead end, but for a setting nobody knows and a failed way back.
    for (const QString &c : CODES) if (!harmless(c) && c != QLatin1String("unknown_key")) CHECK(way({{"key", "a"}, {"code", c}}, 0).kind != Way::None);
}

static void lists() {
    const QJsonObject request{{"values", QJsonObject{{"a", 1}, {"b", 2}, {"c", 3}}}};
    const auto got = rows(request, {{"results", QJsonArray{QJsonObject{{"key", "a"}, {"ok", true}}, QJsonObject{{"key", "b"}, {"ok", false}, {"code", "busy"}}, QJsonObject{{"key", "b"}, {"ok", false}, {"code", "refused"}}}},
                                    {"approval_omitted_keys", QJsonArray{"c"}}});
    CHECK(got.size() == 2 && got[0]["key"] == QLatin1String("b") && got[0]["tried"].toInt() == 2 && code(got[0]) == "busy" && code(got[1]) == "left_out");
    // What could not be put back is told as that, whatever the row says.
    const auto back = rows({}, {{"rolled_back", false}, {"rollback_per_key", QJsonArray{QJsonObject{{"key", "a"}, {"error", "EIO"}}}}});
    CHECK(back.size() == 1 && code(back[0]) == "restore_failed");
    CHECK(report(got).contains("b = 2\n") && report(got).contains("\n\n"));
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    facts();
    ways();
    lists();
    sentences();
    return failures ? 1 : 0;
}
