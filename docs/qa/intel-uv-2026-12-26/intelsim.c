// Simulated Intel CPU for the real intel-uv-helper / centurion-intel-uv binaries (LD_PRELOAD).
//
// $INTELSIM/hw    shared register file (every process sees the same CPU), created by sim.py
// $INTELSIM/root  fake /proc, /sys, /dev, /run, /etc, /var files; paths listed in PREFIXES are redirected there
// $INTELSIM/log   one line per hardware write: "<pid> msr|oc|mem|sysfs <address or file> <value> <result>"
//
// It models what the public documents and the referenced open tools describe: an MSR that is not implemented or
// is locked raises #GP (EIO), lockdown refuses writes (EPERM), the OC mailbox answers through the busy bit with a
// status byte, power limits read back in RAPL units, and powercap drives the same register as MSR 0x610. It says
// nothing about how a real chip behaves outside of that.
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NREG 512
enum { WR = 1, LOCK63 = 2, LOCK31 = 4, LOCK15 = 8, IGNORE = 16 };  // register flags
struct reg { uint64_t key, val, flags; };  // key = cpu << 32 | address (cpu 0 for package registers)
struct hw {
    uint64_t magic;
    uint64_t lockdown;     // 1: MSR and /dev/mem writes are refused with EPERM
    uint64_t uv_mode;      // 0 writable, 1 write ignored (status 0), 2 write refused with status 0x01 (locked)
    uint64_t busy_reads;   // how often the mailbox reads back busy before it answers
    uint64_t busy_left;
    uint64_t stuck;        // 1: the mailbox never completes
    uint64_t refuse_domain;// domain + 1 whose write is refused with status 0x01 (locked)
    uint64_t mb_writes;    // voltage writes that took effect
    uint64_t suspended_ms; // added to CLOCK_BOOTTIME: time spent suspended
    struct reg r[NREG];
};
#define OC_V(d) (0x100000000000ull | (d))
#define OC_I(d) (0x200000000000ull | (d))

static struct hw *hw;
static const char *base;
static int kind[4096];      // per fd: 0 none, 1 msr, 2 kmsg, 3 rapl limit file
static int fdcpu[4096];
static char fdpath[4096][200];
static const char *PREFIXES[] = {"/dev/cpu", "/dev/mem", "/dev/kmsg", "/proc/cpuinfo", "/proc/iomem", "/proc/stat",
    "/proc/sys/kernel/random/boot_id", "/sys/", "/run/centurion", "/etc/centurion", "/var/lib/centurion", 0};

#define REAL(name) ({ static __typeof__(&name) f; if (!f) f = (__typeof__(&name))dlsym(RTLD_NEXT, #name); f; })

static void init(void) {
    if (hw) return;
    base = getenv("INTELSIM");
    if (!base) { fprintf(stderr, "intelsim: INTELSIM is not set\n"); _exit(99); }
    char p[300]; snprintf(p, sizeof p, "%s/hw", base);
    int fd = REAL(open)(p, O_RDWR | O_CLOEXEC);
    if (fd < 0) { fprintf(stderr, "intelsim: %s: %s\n", p, strerror(errno)); _exit(99); }
    hw = mmap(0, sizeof *hw, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    REAL(close)(fd);
}
static void hwlog(const char *k, const char *what, const char *val, const char *res) {
    char p[300], l[600]; snprintf(p, sizeof p, "%s/log", base);
    int fd = REAL(open)(p, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    int n = snprintf(l, sizeof l, "%d %s %s %s %s\n", getpid(), k, what, val, res);
    if (fd >= 0) { (void)!REAL(write)(fd, l, n); REAL(close)(fd); }
}
static void hwlogx(const char *k, uint64_t a, uint64_t v, const char *res) {
    char x[32], y[32]; snprintf(x, 32, "%#lx", a); snprintf(y, 32, "%#lx", v); hwlog(k, x, y, res);
}
static const char *redir(const char *path, char *buf) {
    if (!path) return path;
    init();
    for (const char **p = PREFIXES; *p; ++p)
        if (!strncmp(path, *p, strlen(*p)) || (!strcmp(path, "/sys"))) { snprintf(buf, 512, "%s/root%s", base, path); return buf; }
    return path;
}
static struct reg *find(uint64_t key) { for (int i = 0; i < NREG && hw->r[i].key; ++i) if (hw->r[i].key == key) return &hw->r[i]; return 0; }
static struct reg *msr(int cpu, uint64_t a) { struct reg *r = find((uint64_t)(cpu + 1) << 32 | a); return r ? r : find(a); }

// ── OC mailbox (MSR 0x150) ──
static uint64_t mailbox(uint64_t c) {
    unsigned cmd = (c >> 32) & 0xFF, dom = (c >> 40) & 0xFF;
    uint64_t data = c & 0xFFFFFFFF;
    struct reg *v = find(OC_V(dom)), *i = find(OC_I(dom));
    #define ST(s) ((uint64_t)(s) << 32)
    if (cmd == 0x10) return v ? v->val : ST(2);
    if (cmd == 0x11) {
        if (!v) { hwlogx("oc", c, 2, "absent"); return ST(2); }
        if (hw->uv_mode == 2 || hw->refuse_domain == dom + 1) { hwlogx("oc", c, 1, "refused"); return ST(1); }
        if (hw->uv_mode == 1) { hwlogx("oc", c, 0, "ignored"); return 0; }
        v->val = data; ++hw->mb_writes; hwlogx("oc", c, 0, "ok"); return data;
    }
    if (cmd == 0x16) return i ? i->val : ST(2);
    if (cmd == 0x17) { if (!i) return ST(2); i->val = data; hwlogx("oc", c, 0, "ok"); return data; }
    if (cmd == 0x04) return 0;  // VR topology word 0
    return ST(1);
}

static int rd(int cpu, uint64_t a, uint64_t *out) {
    struct reg *r = msr(cpu, a);
    if (!r) { errno = EIO; return -1; }
    if (a == 0x150 && (r->val >> 63)) {
        if (hw->stuck) { *out = r->val; return 0; }
        if (hw->busy_left) { --hw->busy_left; *out = r->val; return 0; }
        r->val = mailbox(r->val);
    }
    *out = r->val;
    return 0;
}
static int wr(int cpu, uint64_t a, uint64_t v) {
    if (hw->lockdown) { hwlogx("msr", a, v, "EPERM"); errno = EPERM; return -1; }
    struct reg *r = msr(cpu, a);
    int locked = r && (((r->flags & LOCK63) && r->val >> 63) || ((r->flags & LOCK31) && (r->val >> 31 & 1)) || ((r->flags & LOCK15) && (r->val >> 15 & 1)));
    if (!r || !(r->flags & WR) || locked) { hwlogx("msr", a, v, "EIO"); errno = EIO; return -1; }
    if (a == 0x150) {
        if (r->val >> 63) { hwlogx("msr", a, v, "BUSY-OVERWRITTEN"); }
        r->val = v; hw->busy_left = hw->busy_reads; return 0;
    }
    if (r->flags & IGNORE) { hwlogx("msr", a, v, "ignored"); return 0; }
    r->val = v; hwlogx("msr", a, v, "ok");
    return 0;
}

// ── powercap: intel-rapl:0 constraint files are views of MSR 0x610 ──
static int raplfile(const char *p, int *second, int *window) {
    const char *q = strstr(p, "/intel-rapl:0/constraint_");
    if (!q) return 0;
    int n = q[25] - '0';
    *second = n == 1; *window = strstr(q, "_time_window_us") != 0;
    return (n == 0 || n == 1) && (*window || strstr(q, "_power_limit_uw"));
}
static uint64_t pl_to_uw(uint64_t v, int second) { return ((v >> (second ? 32 : 0)) & 0x7FFF) * 125000; }
static uint64_t pl_to_us(uint64_t v, int second) { uint64_t t = (v >> (second ? 49 : 17)) & 0x7F; return (((4 + (t >> 5)) << (t & 31)) / 4) * 976; }
static void rapl_refresh(const char *fake, int second, int window) {
    struct reg *r = find(0x610); if (!r) return;
    char b[32]; int n = snprintf(b, 32, "%lu\n", window ? pl_to_us(r->val, second) : pl_to_uw(r->val, second));
    int fd = REAL(open)(fake, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd >= 0) { (void)!REAL(write)(fd, b, n); REAL(close)(fd); }
}
static int rapl_store(int second, int window, uint64_t x) {
    struct reg *r = find(0x610); if (!r || r->val >> 63) { errno = ENODATA; return -1; }
    int sh = second ? 32 : 0;
    if (!window) r->val = (r->val & ~(0x7FFFull << sh)) | ((x / 125000) & 0x7FFF) << sh;
    else {
        x /= 976; uint64_t y = 0, z = 0; if (x) { while (x >> (y + 1)) ++y; z = (4 * (x - (1ull << y))) >> y; }
        r->val = (r->val & ~(0x7Full << (sh + 17))) | ((y & 31) | (z & 3) << 5) << (sh + 17);
    }
    return 0;
}

// ── file access ──
static int openx(const char *path, int flags, mode_t mode) {
    char b[512]; const char *p = redir(path, b);
    int second, window, rapl = p != path && raplfile(p, &second, &window);
    if (p != path && !strcmp(path, "/dev/mem") && hw->lockdown) { errno = EPERM; return -1; }
    if (p != path && !strncmp(path, "/dev/cpu", 8) && (flags & O_ACCMODE) != O_RDONLY && hw->lockdown == 2) { errno = EPERM; return -1; }
    if (rapl) rapl_refresh(p, second, window);
    int fd = REAL(open)(p, flags, mode);
    if (fd < 0 || fd >= 4096) return fd;
    kind[fd] = 0;
    if (p == path) return fd;
    unsigned cpu;
    if (sscanf(path, "/dev/cpu/%u/msr", &cpu) == 1) { kind[fd] = 1; fdcpu[fd] = cpu; }
    else if (!strcmp(path, "/dev/kmsg")) kind[fd] = 2;
    else if (!strncmp(path, "/sys/", 5) && (flags & O_ACCMODE) != O_RDONLY) { kind[fd] = 3; snprintf(fdpath[fd], 200, "%s", path); }
    return fd;
}
int open(const char *p, int flags, ...) { va_list a; va_start(a, flags); mode_t m = (flags & (O_CREAT | O_TMPFILE)) ? va_arg(a, mode_t) : 0; va_end(a); return openx(p, flags, m); }
int open64(const char *p, int flags, ...) { va_list a; va_start(a, flags); mode_t m = (flags & (O_CREAT | O_TMPFILE)) ? va_arg(a, mode_t) : 0; va_end(a); return openx(p, flags, m); }
int close(int fd) { if (fd >= 0 && fd < 4096) kind[fd] = 0; return REAL(close)(fd); }

static ssize_t prd(int fd, void *buf, size_t n, off_t o) {
    if (fd >= 0 && fd < 4096 && kind[fd] == 1) {
        uint64_t v; if (n != 8) { errno = EINVAL; return -1; }
        if (rd(fdcpu[fd], o, &v)) return -1;
        memcpy(buf, &v, 8); return 8;
    }
    return REAL(pread)(fd, buf, n, o);
}
static ssize_t pwr(int fd, const void *buf, size_t n, off_t o) {
    if (fd >= 0 && fd < 4096 && kind[fd] == 1) {
        uint64_t v; if (n != 8) { errno = EINVAL; return -1; }
        memcpy(&v, buf, 8);
        return wr(fdcpu[fd], o, v) ? -1 : 8;
    }
    return REAL(pwrite)(fd, buf, n, o);
}
ssize_t pread(int fd, void *b, size_t n, off_t o) { return prd(fd, b, n, o); }
ssize_t pread64(int fd, void *b, size_t n, off64_t o) { return prd(fd, b, n, o); }
ssize_t pwrite(int fd, const void *b, size_t n, off_t o) { return pwr(fd, b, n, o); }
ssize_t pwrite64(int fd, const void *b, size_t n, off64_t o) { return pwr(fd, b, n, o); }

ssize_t read(int fd, void *buf, size_t n) {
    if (fd >= 0 && fd < 4096 && kind[fd] == 2) {  // /dev/kmsg: one record per read
        char *b = buf; size_t i = 0;
        while (i < n && REAL(read)(fd, b + i, 1) == 1) if (b[i++] == '\n') return i;
        errno = EAGAIN; return -1;
    }
    return REAL(read)(fd, buf, n);
}
ssize_t write(int fd, const void *buf, size_t n) {
    if (fd >= 0 && fd < 4096 && kind[fd] == 3) {
        char v[128]; snprintf(v, sizeof v, "%.*s", (int)(n < 100 ? n : 100), (const char *)buf);
        int second, window; char full[600]; snprintf(full, sizeof full, "%s", fdpath[fd]);
        if (raplfile(full, &second, &window)) {
            if (rapl_store(second, window, strtoull(v, 0, 10))) { hwlog("sysfs", full, v, "ENODATA"); return -1; }
        } else if (strstr(full, "tcc_offset_degree_celsius")) {
            struct reg *r = find(0x1A2);
            if (!r || r->val >> 31 & 1) { hwlog("sysfs", full, v, "EPERM"); errno = EPERM; return -1; }
            r->val = (r->val & ~(0x3Full << 24)) | (strtoull(v, 0, 10) & 0x3F) << 24;
        }
        hwlog("sysfs", full, v, "ok");
    }
    return REAL(write)(fd, buf, n);
}

#define PATHFN(ret, name, args, call) ret name args { char b[512]; return REAL(name) call; }
PATHFN(int, stat, (const char *p, struct stat *s), (redir(p, b), s))
PATHFN(int, stat64, (const char *p, struct stat64 *s), (redir(p, b), s))
PATHFN(int, lstat, (const char *p, struct stat *s), (redir(p, b), s))
PATHFN(int, lstat64, (const char *p, struct stat64 *s), (redir(p, b), s))
PATHFN(int, access, (const char *p, int m), (redir(p, b), m))
PATHFN(DIR *, opendir, (const char *p), (redir(p, b)))
PATHFN(ssize_t, readlink, (const char *p, char *o, size_t n), (redir(p, b), o, n))
PATHFN(int, statx, (int d, const char *p, int f, unsigned m, struct statx *s), (d, redir(p, b), f, m, s))
PATHFN(int, mkdir, (const char *p, mode_t m), (redir(p, b), m))
PATHFN(int, unlink, (const char *p), (redir(p, b)))
int rename(const char *from, const char *to) { char a[512], b[512]; return REAL(rename)(redir(from, a), redir(to, b)); }
void sync(void) {}
int clock_gettime(clockid_t id, struct timespec *t) {
    int r = REAL(clock_gettime)(id, t);
    if (!r && id == CLOCK_BOOTTIME) { init(); t->tv_sec += hw->suspended_ms / 1000; }
    return r;
}
char *realpath(const char *p, char *out) {
    char b[512]; const char *q = redir(p, b);
    char *r = REAL(realpath)(q, out);
    size_t n = base ? strlen(base) : 0;
    if (r && q != p && !strncmp(r, base, n) && !strncmp(r + n, "/root", 5)) memmove(r, r + n + 5, strlen(r + n + 5) + 1);  // the caller's view
    return r;
}

// /dev/mem is a sparse file: MCHBAR writes are plain memory; a locked or read-only copy cannot be modelled here.
