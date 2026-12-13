#!/usr/bin/env python3
"""Generate the shared comparison corpus, byte-identical to bench/bench.c.

Replicates the C generator exactly: u64 LCG (6364136223846793005,
1442695040888963407, output state>>33), seed 20261212, vocabulary by
i%3 pattern, Zipf idx = int(4096 * (r/1000)**2) capped.
Output: <dir>/file%05d.txt for d in 0..n_docs-1.
"""
import os
import sys

MASK = (1 << 64) - 1


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: gen_corpus.py <out_dir> <n_docs>", file=sys.stderr)
        return 2
    out_dir = sys.argv[1]
    n_docs = int(sys.argv[2])
    os.makedirs(out_dir, exist_ok=True)
    state = 20261212

    def rnd() -> int:
        nonlocal state
        state = (state * 6364136223846793005 + 1442695040888963407) & MASK
        return state >> 33

    vocab = []
    for i in range(4096):
        if i % 3 == 0:
            vocab.append(f"term_{i}")
        elif i % 3 == 1:
            vocab.append(f"Term{i}")
        else:
            vocab.append(f"term{i}")

    total = 0
    for d in range(n_docs):
        toks = []
        ntok = 200 + rnd() % 400
        for _ in range(ntok):
            r = rnd() % 1000
            idx = int(4096 * (r / 1000.0) ** 2)
            if idx >= 4096:
                idx = 4095
            toks.append(vocab[idx])
        text = "".join(t + " " for t in toks)
        total += len(text)
        with open(os.path.join(out_dir, f"file{d:05d}.txt"), "w") as fh:
            fh.write(text)
    print(f"wrote {n_docs} docs, {total} bytes to {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
