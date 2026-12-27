// Endless recursion, the kind of crash that leaves the handler no stack: the report must be written all the same.
#include "../src/crashlog.h"
#include <QFile>
#include <QMap>
#include <QTemporaryDir>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (false)

__attribute__((noinline)) int endless(volatile int *depth) {
    volatile char frame[256];
    frame[0] = char(*depth);
    *depth = *depth + 1;
    return endless(depth) + frame[0];
}

template <typename Crash> static int ends(const QString &dir, Crash crash) {
    const pid_t child = ::fork();
    if (child == 0) {
        const rlimit none{0, 0}, small{1 << 20, 1 << 20};
        ::setrlimit(RLIMIT_CORE, &none);
        ::setrlimit(RLIMIT_STACK, &small);
        if (!crashlog::install(dir)) ::_exit(3);
        crashlog::setPage(QStringLiteral("NVIDIA"));
        crashlog::setWindow({620, 420});
        crash();
        ::_exit(4);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    return WIFSIGNALED(status) ? WTERMSIG(status) : -WEXITSTATUS(status);
}

static QList<QByteArray> lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed().split('\n') : QList<QByteArray>{};
}

int main() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("state")), now = dir + QStringLiteral("/crash.txt"), last = dir + QStringLiteral("/crash-last.txt");
    CHECK(ends(dir, [] { volatile int depth = 0; endless(&depth); }) == SIGSEGV);
    struct stat st {};
    CHECK(::stat(QFile::encodeName(now).constData(), &st) == 0 && (st.st_mode & 0777) == 0600);
    const auto report = lines(now);
    CHECK(report.size() >= 53 && report[0].startsWith("Centurion ") && report[1].startsWith("signal 11,"));
    CHECK(report[2] == "page NVIDIA, window 620x420");
    QMap<QByteArray, int> frames;
    int most = 0;
    for (qsizetype i = 3; i < report.size(); ++i) most = std::max(most, ++frames[report[i]]);
    CHECK(most >= 50);  // the repeating call is what the report is for

    // The next start keeps the report; one without a crash leaves both as they are.
    CHECK(ends(dir, [] { std::abort(); }) == SIGABRT);
    CHECK(lines(last) == report && lines(now)[1].startsWith("signal 6,"));
    CHECK(ends(dir, [] { ::_exit(0); }) == 0);
    CHECK(lines(last)[1].startsWith("signal 6,"));
    CHECK(ends(dir, [] { ::_exit(0); }) == 0);
    CHECK(lines(last)[1].startsWith("signal 6,"));
    return 0;
}
