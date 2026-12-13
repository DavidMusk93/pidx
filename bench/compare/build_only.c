/* Build-only memory/time probe (harness, not a serving path).
 *
 * The comparison harnesses keep the whole corpus in memory for their brute
 * scans, which inflates the *build* footprint of whichever arm retains it.
 * This probe streams one file at a time into the builder and exits, so the
 * number it reports is the builder's footprint alone -- the same discipline
 * the tantivy arm uses when it is run with PIDX_BUILD_ONLY=1.
 *
 * usage: pidx-build-only <corpus_dir> <index_path>
 */
#define _POSIX_C_SOURCE 200809L
#include "pidx.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static double peak_rss_mib(void) {
    unsigned long hwm = 0;
    FILE *st = fopen("/proc/self/status", "r");
    if (!st)
        return 0.0;
    char line[256];
    while (fgets(line, sizeof line, st)) {
        if (strncmp(line, "VmHWM:", 6) == 0)
            hwm = strtoul(line + 6, NULL, 10);
    }
    fclose(st);
    return (double)hwm / 1024.0;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: pidx-build-only <corpus_dir> <index_path>\n");
        return 2;
    }
    DIR *dp = opendir(argv[1]);
    if (!dp) {
        perror("opendir");
        return 1;
    }
    char **names = NULL;
    size_t n = 0, cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        size_t l = strlen(ent->d_name);
        if (l < 4 || strcmp(ent->d_name + l - 4, ".txt") != 0)
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 1024;
            names = (char **)realloc(names, cap * sizeof(char *));
            if (!names)
                return 1;
        }
        names[n++] = strdup(ent->d_name);
    }
    closedir(dp);
    qsort(names, n, sizeof(char *), cmp_str);

    pidx_builder *b = pidx_builder_new(0);
    if (!b)
        return 1;
    double t0 = now_s();
    size_t total = 0;
    for (size_t i = 0; i < n; i++) {
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", argv[1], names[i]);
        FILE *fp = fopen(path, "rb");
        if (!fp)
            return 1;
        fseek(fp, 0, SEEK_END);
        long len = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (len < 0)
            return 1;
        char *buf = (char *)malloc((size_t)len + 1);
        if (!buf)
            return 1;
        if (fread(buf, 1, (size_t)len, fp) != (size_t)len)
            return 1;
        fclose(fp);
        buf[len] = '\0';
        total += (size_t)len;
        int rc = pidx_builder_add_doc(b, names[i], (uint32_t)strlen(names[i]),
                                      NULL, 0, buf, (size_t)len, NULL);
        free(buf); /* streamed: the corpus is never retained */
        if (rc != PIDX_OK) {
            fprintf(stderr, "add_doc failed %d\n", rc);
            return 1;
        }
    }
    if (pidx_builder_finish(b, argv[2]) != PIDX_OK) {
        fprintf(stderr, "finish failed\n");
        return 1;
    }
    double dt = now_s() - t0;
    struct stat st;
    long bytes = stat(argv[2], &st) == 0 ? (long)st.st_size : -1;
    printf("pidx-build-only docs=%zu corpus_bytes=%zu index_bytes=%ld "
           "build_s=%.3f peak_rss_mib=%.1f\n",
           n, total, bytes, dt, peak_rss_mib());
    for (size_t i = 0; i < n; i++)
        free(names[i]);
    free(names);
    return 0;
}
