#include "../src/corecovery.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <sys/stat.h>
#include <cstdio>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (false)

static bool put(const QString &path, const QByteArray &data) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.flush();
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid() && argc == 2);
    const auto kind = app.arguments().at(1);
    const auto path = dir.filePath("record.json");
    using namespace corecovery;
    if (kind == "boot") {
        const QString boot = "12345678-1234-1234-1234-123456789abc";
        CHECK(sameBoot(boot, {}));
        CHECK(sameBoot(boot, {{"boot", "broken"}}));
        CHECK(sameBoot(boot, {{"boot", boot.toUpper()}}));
        CHECK(sameBoot({}, {{"boot", boot}}));
        CHECK(!sameBoot(boot, {{"boot", "12345678-1234-1234-1234-123456789abd"}}));
        return 0;
    }
    if (kind == "changes") {
        std::optional<QByteArray> owned;
        CHECK(commit(path, owned, "first"));
        CHECK(commit(path, owned, "next") && *owned == "next");
        CHECK(!commit(path, owned, QByteArray(journalLimit + 1, 'x')));
        {
            QLockFile lock(path + ".lock");
            CHECK(lock.tryLock(0));
            CHECK(!commit(path, owned, "busy") && !corecovery::remove(path, owned));
        }
        CHECK(readJournal(path) == owned);
        CHECK(put(path, "external"));
        CHECK(!commit(path, owned, "late") && !corecovery::remove(path, owned));
        CHECK(readJournal(path) == QByteArray("external"));
        owned.reset();
        CHECK(!commit(path, owned, "new") && !corecovery::remove(path, owned));
        CHECK(put(path, QByteArray(journalLimit + 1, 'x')));
        const auto reviewed = stamp(path);
        CHECK(reviewed && !readJournal(path));
        CHECK(put(path, QByteArray(journalLimit + 2, 'y')));
        CHECK(!corecovery::remove(path, owned, reviewed));
        CHECK(corecovery::remove(path, owned, stamp(path)));
        CHECK(commit(path, owned, "final") && corecovery::remove(path, owned));
        CHECK(journalAbsent(path));
        return 0;
    }
    if (kind == "limits") {
        const QJsonObject row{{"ccd", 0}, {"slot", 1}, {"failed", -10}, {"cpus", QJsonArray{1}}};
        QJsonArray rows{row};
        CHECK(saveGuards(path, rows));
        auto bad = row;
        bad["cpus"] = QJsonArray{"invalid"};
        CHECK(!saveGuards(path, {bad}));
        bad = row;
        bad["ccd"] = 2147483647;
        CHECK(!saveGuards(path, {bad}));
        QJsonArray oversized;
        for (int i = 0; i < 513; ++i) oversized.append(row);
        CHECK(!saveGuards(path, oversized));
        CHECK(readCrashGuards(path) == rows);
        return 0;
    }
    if (kind == "lookup") {
        CHECK(journalAbsent(path));
        CHECK(readCrashGuards(path).value_or(QJsonArray{1}).isEmpty());
        CHECK(readAllCoreGuard(path).value_or(QJsonObject{{"x",1}}).isEmpty());
        CHECK(put(path, "blocker"));
        const auto child = path + "/record";
        CHECK(!journalAbsent(child));
        CHECK(!readCrashGuards(child) && !readAllCoreGuard(child));
        return 0;
    }
    const bool per = kind == "per", all = kind == "all";
    CHECK(per || all || kind == "journal");
    const auto read = [&] {
        if (per) return readCrashGuards(path).has_value();
        if (all) return readAllCoreGuard(path).has_value();
        return readJournal(path).has_value();
    };
    CHECK(::mkfifo(QFile::encodeName(path).constData(), 0600) == 0);
    CHECK(!read() && !journalAbsent(path));
    CHECK(QFile::remove(path));
    const auto target = dir.filePath("target");
    CHECK(QFile::link(target, path));
    CHECK(!read() && !journalAbsent(path));
    const QByteArray valid = per ? R"({"version":1,"guards":[{"ccd":0,"slot":1,"cpus":[1],"failed":-10}]})"
        : all ? R"({"version":1,"failed":-10})" : R"({"version":3})";
    CHECK(put(target, valid));
    CHECK(!read());
    CHECK(QFile::remove(path) && put(path, valid) && read());
    CHECK(QFile::setPermissions(path, {}));
    if (::geteuid() != 0) CHECK(!read() && !journalAbsent(path));
    CHECK(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    CHECK(put(path, valid + QByteArray(all ? 65536 : 1048576, ' ')) && !read());
    if (per || all) CHECK(put(path, valid.chopped(1)) && !read());
    return 0;
}
