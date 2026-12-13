#!/usr/bin/env python3
"""Byte ledger + entropy audit for the pidx comparison corpus.

SUPERSEDED by `make cost-model` (bench/compare/cost_model.c): this script
re-tokenizes the whole corpus in Python at O(tokens) and rebuilds an
in-memory inverted index, so it takes minutes and hundreds of MB. The cost
model derives the same kind of ledger from the shipped index in seconds,
which also removes the risk of a second tokenizer drifting from the engine.
Kept only as a cross-check for small corpora.

Tokenizes exactly like pidx (full/snake/camel lowercase views,
first-16 occs stored per posting), then measures per-stream:
  - varint bytes (current v3 encoding)
  - FOR bytes (per-128-block min + bitwidth bitpacking)
  - order-0 entropy estimate (sum -log2 p)
Streams: docid gaps (per term over sorted postings, block=128),
tf, n_occ, occ seq deltas, occ line deltas.
Output: JSON to stdout; also printed as a table.
"""
import json
import math
import os
import sys
from collections import Counter, defaultdict

def views(raw):
    out = []
    def push(v):
        if 2 <= len(v) <= 64 and v not in out:
            out.append(v)
    push(raw.lower())
    parts = raw.split('_')
    for idx, part in enumerate(parts):
        if not part:
            continue
        whole = idx == 0 and len(parts) == 1
        if not whole:
            push(part.lower())
        # camel segments
        starts = [0]
        for i in range(1, len(part)):
            p, c = part[i-1], part[i]
            nl = i + 1 < len(part) and part[i+1].islower()
            if ((p.islower() or p.isdigit()) and c.isupper()) or \
               (p.isupper() and c.isupper() and nl):
                starts.append(i)
        if len(starts) > 1:
            for k, st in enumerate(starts):
                en = starts[k+1] if k+1 < len(starts) else len(part)
                push(part[st:en].lower())
    return out

def is_tok(c):
    return c.isalnum() or c == '_' or ord(c) >= 0x80

def varint_len(v):
    n = 1
    while v >= 0x80:
        v >>= 7
        n += 1
    return n

def for_bytes(values, block=128):
    total = 0
    for i in range(0, len(values), block):
        chunk = values[i:i+block]
        if not chunk:
            continue
        mn = min(chunk)
        mx = max(chunk)
        width = max(0, (mx - mn).bit_length())
        total += 5 + (len(chunk) * width + 7) // 8
    return total

def entropy_bytes(values):
    if not values:
        return 0.0
    c = Counter(values)
    n = len(values)
    bits = 0.0
    for cnt in c.values():
        p = cnt / n
        bits -= cnt * math.log2(p)
    return bits / 8.0

def main():
    corpus = sys.argv[1]
    files = sorted(f for f in os.listdir(corpus) if f.endswith(".txt"))
    # term -> list of (docid, tf, occ_seqs[<=16], occ_lines[<=16])
    postings = defaultdict(list)
    for docid, fname in enumerate(files):
        text = open(os.path.join(corpus, fname)).read()
        per_term = {}
        seq = 0
        line = 1
        cur = ""
        toks = []  # (raw, seq, line)
        for ch in text + " ":
            if ch == "\n":
                if cur:
                    toks.append((cur, seq, line)); seq += 1; cur = ""
                line += 1
            elif is_tok(ch):
                cur += ch
            elif cur:
                toks.append((cur, seq, line)); seq += 1; cur = ""
        for raw, s, ln in toks:
            for v in views(raw):
                per_term.setdefault(v, []).append((s, ln))
        for term, occs in per_term.items():
            occs.sort()
            postings[term].append((docid, len(occs), occs[:16]))

    streams = {k: [] for k in ("gap", "tf", "nocc", "seqd", "lined")}
    for term, posts in postings.items():
        prev_doc = 0
        for pi, (docid, tf, occs) in enumerate(posts):
            streams["gap"].append(docid if pi == 0 else docid - prev_doc)
            # NOTE: builder encodes first-in-block absolute, then deltas;
            # FOR audit uses raw gaps between successive postings,
            # first-in-block handled by block header first_doc.
            streams["tf"].append(tf)
            streams["nocc"].append(len(occs))
            prev_seq = 0
            prev_line = 0
            for (s, ln) in occs:
                streams["seqd"].append(s - prev_seq)
                streams["lined"].append(ln - prev_line)
                prev_seq, prev_line = s, ln
            prev_doc = docid

    ledger = {}
    for name, vals in streams.items():
        ledger[name] = {
            "n": len(vals),
            "varint_bytes": sum(varint_len(v) for v in vals),
            "for_bytes": for_bytes(vals),
            "entropy_bytes": round(entropy_bytes(vals), 1),
            "max": max(vals) if vals else 0,
        }
    total_varint = sum(v["varint_bytes"] for v in ledger.values())
    total_for = sum(v["for_bytes"] for v in ledger.values())
    total_ent = sum(v["entropy_bytes"] for v in ledger.values())
    print(f"{'stream':<8} {'n':>10} {'varint':>10} {'FOR':>10} {'entropy':>12} {'max':>8}")
    for name, v in ledger.items():
        print(f"{name:<8} {v['n']:>10} {v['varint_bytes']:>10} {v['for_bytes']:>10} {v['entropy_bytes']:>12} {v['max']:>8}")
    print(f"{'TOTAL':<8} {'':>10} {total_varint:>10} {total_for:>10} {total_ent:>12}")
    print(json.dumps({"streams": ledger, "total_varint": total_varint,
                      "total_for": total_for, "total_entropy_est": total_ent}, indent=1))

if __name__ == "__main__":
    main()
