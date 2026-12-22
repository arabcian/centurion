#pragma once
// Dev aid for tools/perf-measure.sh. Does nothing unless CENTURION_PERF_LOG names a file:
// then startup marks, programs started, (with CENTURION_PERF_TABS=1) tab switch times and (with
// CENTURION_PERF_MEM=1) a memory timeline for the first 30 s and (with CENTURION_PERF_WIDGETS=1) the widget tree
// are appended to it as tab-separated lines. Times are CLOCK_REALTIME nanoseconds, so the script
// can subtract the moment it launched the process; rss and pss are in KiB (-1: not read).
// CENTURION_PERF_HEALTH=1 adds Health-specific scopes and visibility markers; no tab walk.
#include <QString>
#ifdef QT_WIDGETS_LIB  // the window parts below; consolelog.cpp is also built into Qt Core-only programs
#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QWidget>
#endif
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <malloc.h>
#include <unistd.h>

namespace perfprobe {

inline std::FILE *out() {
    static std::FILE *f = [] {
        const char *p = std::getenv("CENTURION_PERF_LOG");
        return p && *p ? std::fopen(p, "ae") : nullptr;
    }();
    return f;
}

inline long long nowNs() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

inline long rssKb() {
    long pages = 0, resident = 0;
    if (std::FILE *f = std::fopen("/proc/self/statm", "re")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

// Proportional set size in KiB. Read here because the process is not dumpable (main.cpp), so
// other programs of the same user cannot read its smaps.
inline long pssKb() {
    long kb = 0;
    if (std::FILE *f = std::fopen("/proc/self/smaps_rollup", "re")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (std::sscanf(line, "Pss: %ld kB", &kb) == 1) break;
        std::fclose(f);
    }
    return kb;
}

// pss costs a walk of the page tables, so only the marks after startup ask for it.
inline void mark(const char *name, bool withPss = false) {
    if (std::FILE *f = out()) {
        std::fprintf(f, "mark\t%s\t%lld\t%ld\t%ld\n", name, nowNs(), rssKb(), withPss ? pssKb() : -1L);
        std::fflush(f);
    }
}

inline int threads() {
    int n = 0;
    if (DIR *d = opendir("/proc/self/task")) {
        while (dirent *e = readdir(d)) n += e->d_name[0] != '.';
        closedir(d);
    }
    return n;
}

// rss, then what malloc holds: in use, free inside its arenas (kept, still resident if touched),
// and in separate mmaps; all KiB. Freed-but-kept memory shows as a large "free".
inline void memory() {
    if (std::FILE *f = out()) {
        const struct mallinfo2 m = mallinfo2();
        std::fprintf(f, "mem\t%lld\t%ld\t%zu\t%zu\t%zu\t%d\n", nowNs(), rssKb(), m.uordblks / 1024, m.fordblks / 1024,
                     m.hblkhd / 1024, threads());
        std::fflush(f);
    }
}

inline void exec(const QString &program) {
    if (std::FILE *f = out()) { std::fprintf(f, "exec\t%s\t%lld\n", qPrintable(program), nowNs()); std::fflush(f); }
}

// Extra Health measurements are strictly opt-in, even when other perf logging is active.
inline bool healthEnabled() {
    static const bool enabled = [] {
        const char *v = std::getenv("CENTURION_PERF_HEALTH");
        return v && v[0] == '1' && v[1] == '\0' && out();
    }();
    return enabled;
}

inline long long healthClock(clockid_t clock) {
    timespec ts{};
    return clock_gettime(clock, &ts) == 0 ? ts.tv_sec * 1000000000LL + ts.tv_nsec : -1LL;
}

struct HealthSample {
    long long real = -1, mono = -1, thread = -1, process = -1;
    long rss = -1;
};

inline HealthSample healthSample() {
    const long rss = rssKb();
    return {healthClock(CLOCK_REALTIME), healthClock(CLOCK_MONOTONIC),
            healthClock(CLOCK_THREAD_CPUTIME_ID), healthClock(CLOCK_PROCESS_CPUTIME_ID),
            rss > 0 ? rss : -1L};
}

inline long long healthDelta(long long start, long long end) {
    return start >= 0 && end >= start ? end - start : -1LL;
}

// Scope deltas use monotonic and CPU clocks, not wall-clock adjustments. RSS is a process-wide
// snapshot, not exclusive allocation. Nested scopes overlap; process CPU includes other threads.
inline void healthRecord(const char *phase, unsigned visit, const HealthSample &a, const HealthSample &b) {
    if (!healthEnabled()) return;
    std::FILE *f = out();
    std::fprintf(f, "health_span\t%s\t%u\t%lld\t%lld\t%lld\t%lld\t%lld\t%lld\t%ld\t%ld\n",
                 phase, visit, a.real, b.real, a.mono, healthDelta(a.mono, b.mono),
                 healthDelta(a.thread, b.thread), healthDelta(a.process, b.process), a.rss, b.rss);
    std::fflush(f);
}

/// Synchronous code only; caller and finish/destructor must be on the same thread.
class HealthSpan {
public:
    explicit HealthSpan(const char *phase) : phase_(healthEnabled() ? phase : nullptr) {
        if (phase_) start_ = healthSample();
    }
    HealthSpan(const HealthSpan &) = delete;
    HealthSpan &operator=(const HealthSpan &) = delete;
    ~HealthSpan() { finish(); }
    void finish() {
        if (!phase_) return;
        healthRecord(phase_, 0, start_, healthSample());
        phase_ = nullptr;
    }
private:
    const char *phase_;
    HealthSample start_;
};

#ifdef QT_WIDGETS_LIB

// Observe the existing visibility lifecycle, without sending events, scheduling timers or rendering.
// First parent paint is a dispatch marker, not proof that all children (or the compositor) finished.
class HealthVisibility final : public QObject {
public:
    explicit HealthVisibility(QWidget *health) : QObject(health) { health->installEventFilter(this); }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Show) {
            ++visit_;
            start_ = healthSample();
            pending_ = true;
            recordEvent("show", start_);
        } else if (e->type() == QEvent::Hide) {
            if (visit_ != 0) recordEvent("hide", healthSample());
            pending_ = false;  // a hidden, unpainted visit has no paint duration
        } else if (e->type() == QEvent::Paint && pending_) {
            const auto end = healthSample();
            recordEvent("first_parent_paint", end);
            healthRecord("health_show_to_parent_paint", visit_, start_, end);
            pending_ = false;
        }
        return false;
    }
private:
    void recordEvent(const char *name, const HealthSample &s) {
        std::FILE *f = out();
        std::fprintf(f, "health_event\t%s\t%u\t%lld\t%lld\n", name, visit_, s.real, s.mono);
        std::fflush(f);
    }
    unsigned visit_ = 0;
    bool pending_ = false;
    HealthSample start_;
};

inline void watchHealth(QWidget *health) {
    if (healthEnabled()) new HealthVisibility(health);
}

// "Health/Monitor" for a page inside nested tab widgets.
inline QString tabPath(QTabWidget *t, int i) {
    QString path = t->tabText(i).remove(QLatin1Char('&'));
    for (QWidget *w = t; w && w->parentWidget(); w = w->parentWidget()) {
        auto *stack = qobject_cast<QStackedWidget *>(w->parentWidget());
        auto *outer = stack ? qobject_cast<QTabWidget *>(stack->parentWidget()) : nullptr;
        if (outer) path.prepend(outer->tabText(outer->indexOf(w)).remove(QLatin1Char('&')) + QLatin1Char('/'));
    }
    return path;
}

// Walks every tab twice (first visit builds lazy pages, the second is a plain switch) and logs
// how long each switch took until it was painted. Returns to the first tab, then marks walk_done.
inline void walkTabs(QWidget *win) {
    if (!out()) return;
    for (int round = 1; round <= 2; ++round)
        for (QTabWidget *t : win->findChildren<QTabWidget *>())
            for (int i = 0; i < t->count(); ++i) {
                QElapsedTimer clock;
                clock.start();
                t->setCurrentIndex(i);
                QCoreApplication::processEvents();
                (void)win->grab();
                std::fprintf(out(), "tab\t%d\t%s\t%.2f\t%ld\n", round, qPrintable(tabPath(t, i)),
                             double(clock.nsecsElapsed()) / 1e6, rssKb());
            }
    for (QTabWidget *t : win->findChildren<QTabWidget *>()) t->setCurrentIndex(0);
    QCoreApplication::processEvents();
    mark("walk_done", true);
}

// Marks the window's first paint and the moment the event loop is idle after it. With
// CENTURION_PERF_TABS set, walks the tabs 3 s later.
class FirstPaint : public QObject {
public:
    explicit FirstPaint(QWidget *win) : QObject(win), win_(win) { win->installEventFilter(this); }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() != QEvent::Paint) return false;
        win_->removeEventFilter(this);
        mark("first_paint");
        QWidget *win = win_;
        QTimer::singleShot(0, win, [win] {
            mark("first_idle", true);
            if (std::getenv("CENTURION_PERF_TABS")) QTimer::singleShot(3000, win, [win] { walkTabs(win); });
        });
        return false;
    }
private:
    QWidget *win_;
};

inline int subtree(const QWidget *w) {
    int n = 1;
    for (const QWidget *c : w->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) n += subtree(c);
    return n;
}

// CENTURION_PERF_WIDGETS=1: where the widgets are once the window is built and styled. Every
// subtree of 20 or more widgets, then the widgets that carry their own style sheet (Qt re-styles
// their whole subtree for each of them).
inline void widgets(QWidget *root, int depth = 0) {
    const int n = subtree(root);
    if (n < 20 || depth > 14) return;
    std::fprintf(out(), "wtree\t%d\t%d\t%s\t%s\t%d\n", depth, n, root->metaObject()->className(),
                 qPrintable(root->objectName()), int(root->isHidden()));
    for (QWidget *c : root->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) widgets(c, depth + 1);
}

inline void widgetReport() {
    const QWidgetList all = QApplication::allWidgets();
    std::fprintf(out(), "widgets\t%lld\n", (long long)all.size());
    for (QWidget *top : QApplication::topLevelWidgets()) widgets(top);
    for (QWidget *w : all)
        if (!w->styleSheet().isEmpty())
            std::fprintf(out(), "wsheet\t%d\t%s\t%s\n", subtree(w), w->metaObject()->className(), qPrintable(w->objectName()));
    std::fflush(out());
}

// Also marks the memory when the program quits (the script ends each run with SIGTERM), and with
// CENTURION_PERF_MEM samples it every 250 ms for 30 s, window or tray.
inline void watchWindow(QWidget *win) {
    if (!out()) return;
    if (std::getenv("CENTURION_PERF_WIDGETS")) widgetReport();
    new FirstPaint(win);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp, [] { mark("quit", true); memory(); });
    if (!std::getenv("CENTURION_PERF_MEM")) return;
    memory();
    auto *timer = new QTimer(win);
    timer->setInterval(250);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, ticks = 0]() mutable {
        memory();
        if (++ticks == 120) timer->deleteLater();
    });
    timer->start();
}

#endif

}  // namespace perfprobe
