#include "../src/coarchive.h"
#include "../src/diagnosticlogarchive.h"
#include "../src/tunejournal.h"
#include "../src/vfcoveragehistory.h"
#include <QTemporaryDir>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (false)

// Each store runs in its own process with a CTest deadline for a FIFO with no peer.
static int exercise(const QString &path, qint64 limit, auto read, auto append) {
    QFile file(path);
    const auto initial = read();
    CHECK(initial && initial->isEmpty());
    CHECK(append());
    const auto rows = read();
    CHECK(rows && rows->size() == 1);
    CHECK(file.open(QIODevice::ReadOnly));
    const auto valid = file.readAll();
    file.close();
    for (const auto &bytes : {QByteArray(), QByteArray("broken"), valid.chopped(1),
                              valid + QByteArray(limit + 1 - valid.size(), ' ')}) {
        CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        CHECK(!read() && !append());
        CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == bytes);
        file.close();
    }
    CHECK(file.open(QIODevice::WriteOnly) && file.write(valid) == valid.size());
    file.close();
    CHECK(file.setPermissions({}));
    if (::geteuid() != 0) CHECK(!read() && !append());
    CHECK(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == valid);
    file.close();
    CHECK(file.remove());

    const auto target = path + ".target";
    CHECK(QFile::link(target, path));
    const bool rejected = !read();
    const bool stored = append();
    CHECK(rejected && !stored && !QFile::exists(target) && QFileInfo(path).isSymLink());
    QFile destination(target);
    CHECK(destination.open(QIODevice::WriteOnly) && destination.write(valid) == valid.size());
    destination.close();
    const bool followed = read().has_value();
    const bool wrote = append();
    CHECK(destination.open(QIODevice::ReadOnly) && destination.readAll() == valid);
    CHECK(!followed && !wrote && QFileInfo(path).isSymLink());
    CHECK(file.remove());
    CHECK(QDir().mkdir(path));
    CHECK(!read() && !append() && QFileInfo(path).isDir());
    CHECK(QDir().rmdir(path));
    CHECK(::mkfifo(QFile::encodeName(path).constData(), 0600) == 0);
    CHECK(!read() && !append());
    struct stat st{};
    CHECK(::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISFIFO(st.st_mode));
    return 0;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid() && argc == 2);
    const auto kind = app.arguments().at(1);
    const auto path = dir.filePath("history.json");
    if (kind == "lookup") {
        // A non-directory component produces ENOTDIR even for privileged test users.
        QFile blocker(path);
        CHECK(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const auto child = path + "/history.json";
        const bool co = coarchive::read(child).has_value();
        const bool tune = tunejournal::read(child).has_value();
        const bool vf = vfcoverage::loadHistory(child).has_value();
        const bool diag = diagnostichistory::readArchive(path, "S01").has_value();
        const bool logs = diagnostichistory::readImportedLogs(path).has_value();
        if (co || tune || vf || diag || logs)
            std::fprintf(stderr, "lookup failure accepted: co=%d tune=%d vf=%d diag=%d logs=%d\n", co, tune, vf, diag, logs);
        CHECK(!co && !tune && !vf && !diag && !logs);
        return 0;
    }
    int id = 0;
    if (kind == "co")
        return exercise(path, coarchive::limit, [&] { return coarchive::read(path); },
                        [&] { return coarchive::append(path, {{"id", ++id}}); });
    if (kind == "autotune")
        return exercise(path, tunejournal::limit, [&] { return tunejournal::read(path); },
                        [&] { return tunejournal::store(path, {{"id", QString::number(++id)}}, false); });
    if (kind == "vf") {
        const vfcoverage::Session session{QString(64, 'a'), QDateTime::currentDateTimeUtc(), {650000}, {{1}, 1}};
        return exercise(path, 256 * 1024, [&] { return vfcoverage::loadHistory(path); },
                        [&] { return vfcoverage::saveSession(path, session); });
    }
    using namespace diagnostichistory;
    if (kind == "logs") {
        QFile source(dir.filePath("kernel.log"));
        CHECK(source.open(QIODevice::WriteOnly));
        CHECK(source.write("2026-01-02 10:00:00 boot=12345678 seq=1 warn [1.2] test\n") > 0);
        source.close();
        return exercise(logArchivePath(dir.path()), ArchiveFileBytes,
                        [&] { return readImportedLogs(dir.path()); },
                        [&] { return importSavedLog(dir.path(), source.fileName()).status == ImportArchive::Imported; });
    }
    CHECK(kind == "diagnostic");
    diag::Report report;
    report.code = "S01";
    report.title = "Report";
    report.add(diag::Level::Ok, "Finding");
    const QJsonObject entry{{"id", "12345678-0000-0000-0000-000000000001"},
                            {"time", "2026-01-01T10:00:00Z"}, {"snapshot", diag::archiveSnapshot(report)}};
    const auto input = dir.filePath("import.archive");
    CHECK(diagsrc::saveJson(input, archiveObject({entry})).isEmpty());
    return exercise(dir.filePath(archiveFileName(report.code)), ArchiveFileBytes,
                    [&] { return readArchive(dir.path(), report.code); },
                    [&] { return importArchive(dir.path(), input) == ImportArchive::Imported; });
}
