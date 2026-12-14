/* Print the PForDelta exception-coding headroom on the two POST entry
 * streams, measured from a built index.
 *
 * usage: pidx-for-headroom <index.pidx>
 */
#include "pidx.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: pidx-for-headroom <index.pidx>\n");
        return 2;
    }
    uint64_t blocks = 0, cur_gap = 0, pfd_gap = 0, cur_tf = 0, pfd_tf = 0;
    uint64_t hits = 0, misses = 0;
    if (pidx_for_headroom(argv[1], &blocks, &cur_gap, &pfd_gap, &cur_tf,
                          &pfd_tf, &hits, &misses) != PIDX_OK) {
        fprintf(stderr, "headroom probe failed\n");
        return 1;
    }
    double cur = (double)(cur_gap + cur_tf) / 8.0 / 1048576.0;
    double pfd = (double)(pfd_gap + pfd_tf) / 8.0 / 1048576.0;
    printf("blocks=%llu current=%.2f MiB (gaps %.2f, tf %.2f) "
           "best=%.2f MiB (gaps %.2f, tf %.2f) saving=%.1f%%\n",
           (unsigned long long)blocks, cur, (double)cur_gap / 8.0 / 1048576.0,
           (double)cur_tf / 8.0 / 1048576.0, pfd,
           (double)pfd_gap / 8.0 / 1048576.0,
           (double)pfd_tf / 8.0 / 1048576.0,
           cur > 0 ? 100.0 * (cur - pfd) / cur : 0.0);
    printf("model_selfcheck: %llu stream(s) reproduced, %llu mismatched\n",
           (unsigned long long)hits, (unsigned long long)misses);
    if (misses)
        fprintf(stderr, "model drifted from the encoder: fix the model before "
                        "trusting the headroom\n");
    return misses ? 3 : 0;
}
