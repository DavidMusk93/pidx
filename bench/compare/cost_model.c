/* Print the information-theoretic cost model of a built index.
 *
 * usage: pidx-cost-model <index.pidx> [corpus_bytes]
 * All numbers come from the artifact: section byte counts are what the file
 * spends, ideal bits come from the data's own combinatorics.
 */
#include "pidx.h"

#include <stdio.h>
#include <stdlib.h>

static double mib(uint64_t bytes) { return (double)bytes / 1048576.0; }

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: pidx-cost-model <index.pidx> [corpus_bytes]\n");
        return 2;
    }
    pidx_cost_model_t m;
    int rc = pidx_cost_model(argv[1], &m);
    if (rc != PIDX_OK) {
        fprintf(stderr, "cost model failed rc=%d\n", rc);
        return 1;
    }
    uint64_t ideal_bits = m.docid_bits + m.tf_bits + m.occ_bits;
    double ideal_mib = (double)ideal_bits / 8.0 / 1048576.0;
    uint64_t actual_postings_bytes = m.post_bytes + m.posi_bytes;
    double bits_per_posting = m.postings ? (double)ideal_bits / (double)m.postings : 0.0;
    printf("terms=%llu postings=%llu occ_pairs=%llu\n",
           (unsigned long long)m.terms, (unsigned long long)m.postings,
           (unsigned long long)m.occ_pairs);
    printf("bytes  TERM=%.2f POST=%.2f POSI=%.2f LIDX=%.2f DOCS=%.2f STRN=%.2f total=%.2f MiB\n",
           mib(m.term_bytes), mib(m.post_bytes), mib(m.posi_bytes),
           mib(m.lidx_bytes), mib(m.docs_bytes), mib(m.strn_bytes),
           mib(m.term_bytes + m.post_bytes + m.posi_bytes + m.lidx_bytes +
               m.docs_bytes + m.strn_bytes));
    printf("ideal  docid=%.2f tf=%.2f occ=%.2f total=%.2f MiB (%.2f bits/posting)\n",
           mib(m.docid_bits / 8), mib(m.tf_bits / 8), mib(m.occ_bits / 8), ideal_mib,
           bits_per_posting);
    printf("ratio  postings section vs ideal = %.2fx (POST+POSI %.2f MiB vs %.2f MiB)\n",
           ideal_mib > 0 ? mib(actual_postings_bytes) / ideal_mib : 0.0,
           mib(actual_postings_bytes), ideal_mib);
    if (argc > 2) {
        double corpus = (double)strtod(argv[2], NULL) / 1048576.0;
        printf("corpus %.2f MiB -> index/corpus = %.3f\n", corpus,
               corpus > 0
                   ? mib(m.term_bytes + m.post_bytes + m.posi_bytes +
                         m.lidx_bytes + m.docs_bytes + m.strn_bytes) /
                         corpus
                          : 0.0);
    }
    return 0;
}
