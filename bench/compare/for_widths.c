/* Print the histogram of FOR bit widths the encoder chose for gap and tf
 * streams: which decoder specialisations a corpus actually hits.
 *
 * usage: pidx-for-widths <index.pidx>
 */
#include "pidx.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: pidx-for-widths <index.pidx>\n");
        return 2;
    }
    uint32_t gaps[16] = {0}, tfs[16] = {0};
    if (pidx_for_widths(argv[1], gaps, tfs) != PIDX_OK) {
        fprintf(stderr, "width probe failed\n");
        return 1;
    }
    printf("gap widths:");
    for (int i = 0; i < 16; i++)
        if (gaps[i])
            printf(" %d:%u", i, gaps[i]);
    printf("\ntf  widths:");
    for (int i = 0; i < 16; i++)
        if (tfs[i])
            printf(" %d:%u", i, tfs[i]);
    printf("\n");
    return 0;
}
