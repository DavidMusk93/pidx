/* Print what an Elias-Fano style docid directory would cost against the gap
 * streams the format ships today, including the per-block pointers that random
 * access needs.
 *
 * usage: pidx-ef-headroom <index.pidx>
 */
#include "pidx.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: pidx-ef-headroom <index.pidx>\n");
        return 2;
    }
    uint64_t cur = 0, ef = 0, ptr = 0, terms = 0, blocks = 0;
    if (pidx_ef_headroom(argv[1], &cur, &ef, &ptr, &terms, &blocks) != PIDX_OK) {
        fprintf(stderr, "ef headroom probe failed\n");
        return 1;
    }
    double c = (double)cur / 8.0 / 1048576.0;
    double e = (double)ef / 8.0 / 1048576.0;
    double p = (double)ptr / 8.0 / 1048576.0;
    printf("terms=%llu blocks=%llu gaps=%.2f MiB ef=%.2f MiB +pointers=%.2f MiB "
           "total=%.2f MiB saving=%.1f%%\n",
           (unsigned long long)terms, (unsigned long long)blocks, c, e, p, e + p,
           c > 0 ? 100.0 * (c - (e + p)) / c : 0.0);
    return 0;
}
