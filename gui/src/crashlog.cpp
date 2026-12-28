#include "crashlog.h"

#include <QDir>
#include <QFile>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define CENTURION_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CENTURION_ASAN 1
#endif
#endif

namespace crashlog {
namespace {

constexpr int FRAMES = 200;
constexpr size_t STACK = 128 * 1024;

// Everything the handler reads is set up before a crash: it may neither allocate nor call Qt.
int g_fd = -1;
char g_head[128];
char g_page[96];
volatile int g_width = 0, g_height = 0;
void *g_frames[FRAMES];

void put(const char *text, size_t size) {
    while (size > 0) {
        const ssize_t n = ::write(g_fd, text, size);
        if (n <= 0) return;
        text += n;
        size -= size_t(n);
    }
}
void put(const char *text) { put(text, std::strlen(text)); }
void number(uintptr_t value, unsigned base) {
    char digits[24];
    size_t at = sizeof digits;
    do { digits[--at] = "0123456789abcdef"[value % base]; value /= base; } while (value);
    put(digits + at, sizeof digits - at);
}

void onCrash(int sig, siginfo_t *info, void *) {
    put(g_head);
    put("signal ");
    number(unsigned(sig), 10);
    put(", address 0x");
    number(sig == SIGABRT ? 0 : reinterpret_cast<uintptr_t>(info->si_addr), 16);
    put("\npage ");
    put(g_page);
    put(", window ");
    number(unsigned(std::max(0, int(g_width))), 10);
    put("x");
    number(unsigned(std::max(0, int(g_height))), 10);
    put("\n");
    ::backtrace_symbols_fd(g_frames, ::backtrace(g_frames, FRAMES), g_fd);
    // SA_RESETHAND: this one ends the process the way it would have ended without the report.
    ::raise(sig);
}

}  // namespace

bool install(const QString &dir) {
#ifdef CENTURION_ASAN
    Q_UNUSED(dir)  // its own handler says more
    return false;
#else
    if (g_fd >= 0 || !QDir().mkpath(dir)) return false;
    const QByteArray file = QFile::encodeName(dir + QStringLiteral("/crash.txt"));
    struct stat old {};
    if (::lstat(file.constData(), &old) == 0 && old.st_size > 0
        && ::rename(file.constData(), QFile::encodeName(dir + QStringLiteral("/crash-last.txt")).constData()) != 0) return false;
    const int fd = ::open(file.constData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) return false;
    // A stack of its own: after endless recursion the ordinary one has no room left for the handler.
    stack_t stack {};
    stack.ss_sp = std::malloc(STACK);
    stack.ss_size = STACK;
    if (!stack.ss_sp || ::sigaltstack(&stack, nullptr) != 0) {
        std::free(stack.ss_sp);
        ::close(fd);
        return false;
    }
    g_fd = fd;
    qstrncpy(g_head, "Centurion " CENTURION_VERSION ", Qt ", sizeof g_head - 16);
    const size_t used = std::strlen(g_head);
    qstrncpy(g_head + used, qVersion(), sizeof g_head - used - 1);
    std::strcat(g_head, "\n");
    (void)::backtrace(g_frames, FRAMES);  // the first call loads a library, which the handler must not do
    struct sigaction action {};
    action.sa_sigaction = onCrash;
    ::sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    for (const int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL}) ::sigaction(sig, &action, nullptr);
    return true;
#endif
}

void setPage(const QString &page) { qstrncpy(g_page, page.toUtf8().constData(), sizeof g_page); }

void setWindow(const QSize &size) {
    g_width = size.width();
    g_height = size.height();
}

}  // namespace crashlog
