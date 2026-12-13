/* Statistical stack sampler (flame-graph source data).
 *
 * Installs SIGPROF via setitimer(ITIMER_PROF) and records the return
 * addresses of the interrupted stack, one line per sample:
 *
 *   frame;frame;frame;1        (leaf last, folded format)
 *
 * Frames are resolved with glibc dladdr() at dump time, so binaries
 * must be linked with -rdynamic. Sampling is process-wide and only
 * measures on-CPU time of the calling thread, which is exactly what a
 * flame graph needs.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <execinfo.h>
#include <unistd.h>
#include <stdint.h>

#define PXS_MAX_FRAMES 48
#define PXS_MAX_SAMPLES 200000

static void *samples[PXS_MAX_SAMPLES][PXS_MAX_FRAMES];
static int sample_depth[PXS_MAX_SAMPLES];
static volatile int n_samples;
static int inited;

static void on_prof(int sig, siginfo_t *si, void *uc) {
    (void)sig;
    (void)si;
    (void)uc;
    int i = n_samples;
    if (i >= PXS_MAX_SAMPLES)
        return;
    void *buf[PXS_MAX_FRAMES];
    int n = backtrace(buf, PXS_MAX_FRAMES);
    if (n <= 0)
        return;
    memcpy(samples[i], buf, sizeof(void *) * (size_t)n);
    sample_depth[i] = n;
    n_samples = i + 1;
}

static const char *sym(void *pc) {
    Dl_info info;
    if (dladdr(pc, &info) && info.dli_sname)
        return info.dli_sname;
    return "?";
}

void pxs_start(int hz) {
    if (inited)
        return;
    inited = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it;
    memset(&it, 0, sizeof it);
    it.it_interval.tv_usec = 1000000 / hz;
    it.it_value = it.it_interval;
    setitimer(ITIMER_PROF, &it, NULL);
}

void pxs_stop(void) {
    struct itimerval it;
    memset(&it, 0, sizeof it);
    setitimer(ITIMER_PROF, &it, NULL);
}

/* Write folded stacks; skip frames above the sampler's own machinery. */
/* Executable mapping range, so PCs can be made file-relative
 * (ASLR-neutral) for offline addr2line symbolization. */
static uintptr_t g_lo, g_hi;
static void exe_range(void) {
    FILE *m = fopen("/proc/self/maps", "r");
    if (!m)
        return;
    char line[512];
    char exe[512] = {0};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) {
        fclose(m);
        return;
    }
    exe[n] = '\0';
    while (fgets(line, sizeof line, m)) {
        if (!strstr(line, exe))
            continue;
        uintptr_t lo = (uintptr_t)strtoull(line, NULL, 16);
        char *dash = strchr(line, '-');
        uintptr_t hi = dash ? (uintptr_t)strtoull(dash + 1, NULL, 16) : lo;
        unsigned long off = 0;
        char perms[8] = {0};
        if (sscanf(strchr(line, ' ') + 1, "%7s %lx", perms, &off) == 2 &&
            off == 0)
            g_lo = lo;
        if (g_lo && hi > g_hi)
            g_hi = hi;
    }
    fclose(m);
}

void pxs_dump(const char *path) {
    FILE *fp = fopen(path, "w");
    if (!fp)
        return;
    exe_range();
    for (int i = 0; i < n_samples; i++) {
        int d = sample_depth[i];
        int start = 0;
        /* drop leading frames inside the signal machinery */
        while (start < d) {
            const char *s = sym(samples[i][start]);
            if (strstr(s, "on_prof") || strstr(s, "sigtramp") ||
                strstr(s, "pxs_"))
                start++;
            else
                break;
        }
        for (int f = d - 1; f >= start; f--) {
            uintptr_t pc = (uintptr_t)samples[i][f];
            if (g_lo && pc >= g_lo && pc < g_hi)
                pc -= g_lo;
            else
                pc = 0; /* outside the binary: libc/syscall frames */
            fprintf(fp, "%#lx;", (unsigned long)pc);
        }
        fputs("1\n", fp);
    }
    fclose(fp);
}
