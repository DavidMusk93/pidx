#!/usr/bin/env python3
"""Run the tantivy comparison and emit a merged receipt.

Protocol (mirrors bench/bench.c): same corpus files, same queries,
3 rounds x 200 iterations, median + relMAD stability gate (0.10).
Identity: git rev of this repo, compiler versions, CPU, corpus
digest are recorded by the runners; this script merges their JSON
fragments and computes recall overlap of top-10 docid sets (both
engines add docs in sorted filename order, docid = insertion index).
Renderers must not recompute candidate metrics — only overlap,
which is a derived comparison statistic, computed here once.
"""
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, check=True, **kw)


def main() -> int:
    corpus = HERE / "corpus"
    receipt_name = "comparison-receipt.json"
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_dir():
        corpus = Path(sys.argv[1])
        receipt_name = f"comparison-{corpus.name}-receipt.json"
    else:
        n_docs = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
        if not (corpus / "file00000.txt").exists():
            run(["python3", str(HERE / "gen_corpus.py"), str(corpus), str(n_docs)])

    # pidx side (already-built binary expected via make, else build it)
    pidx_bin = ROOT / "build" / "pidx-compare"
    if not pidx_bin.exists():
        run(["make", "-C", str(ROOT), "build/pidx-compare"])
    pidx_json = HERE / "pidx-result.json"
    run([str(pidx_bin), str(corpus), str(pidx_json)])

    # tantivy side
    tantivy_bin = HERE / "tantivy-bench" / "target" / "release" / "tantivy-bench"
    if not tantivy_bin.exists():
        run(["cargo", "build", "--release", "--manifest-path",
             str(HERE / "tantivy-bench" / "Cargo.toml")])
    tantivy_json = HERE / "tantivy-result.json"
    idx_dir = HERE / "tantivy-index"
    run([str(tantivy_bin), str(corpus), str(tantivy_json), str(idx_dir)])

    pidx = json.loads(pidx_json.read_text())
    tantivy = json.loads(tantivy_json.read_text())

    def by_query(data):
        return {q["query"]: q for q in data["queries"]}

    pq, tq = by_query(pidx), by_query(tantivy)
    rows = []
    misaligned = []
    for name in pq:
        p, t = pq[name], tq[name]
        pset, tset = set(p["top10"]), set(t["top10"])
        denom = max(1, min(len(pset), len(tset)))
        # Work identity gate: a latency ratio is only meaningful when both
        # engines resolve the same term set against the same df. Anything
        # else compares different work, so the row carries no speedup.
        pterms = p.get("terms") or []
        tterms = t.get("terms") or []
        terms_aligned = bool(p.get("terms_aligned", False)) and pterms == tterms
        if not terms_aligned:
            misaligned.append(name)
        row = {
            "query": name,
            "aligned": terms_aligned,
            "terms": pterms,
            "tantivy_terms": tterms,
            "pidx_median_us": p["median_us"],
            "tantivy_median_us": t["median_us"],
            "pidx_p95_us": p["p95_us"],
            "tantivy_p95_us": t["p95_us"],
            "pidx_stable": p["stable"],
            "tantivy_stable": t["stable"],
            "recall_at_10_vs_tantivy": round(len(pset & tset) / denom, 3),
            "pidx_top10": p["top10"],
            "tantivy_top10": t["top10"],
        }
        if terms_aligned:
            row["speedup_median_x"] = round(
                t["median_us"] / max(p["median_us"], 1e-9), 2)
        else:
            row["speedup_median_x"] = None
        rows.append(row)

    rev = subprocess.run(
        ["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
        capture_output=True, text=True, check=True).stdout.strip()
    receipt = {
        "schema": "pidx-compare-receipt.v1",
        "git_rev": rev,
        "corpus": {"docs": pidx["docs"], "bytes": pidx["corpus_bytes"]},
        "pidx": {k: pidx[k] for k in ("build_seconds", "index_bytes", "terms")},
        "tantivy": {
            "version": tantivy["tantivy_version"],
            "writer_threads": tantivy["writer_threads"],
            "distinct_terms_approx": tantivy["distinct_terms_approx"],
            "build_seconds": tantivy["build_seconds"],
            "index_bytes": tantivy["index_bytes"],
        },
        "alignment": {
            "contract": "both engines resolve the same raw-token term set and report the same df per term before any latency ratio is emitted; tantivy fieldnorm quantization keeps top-10 equality a diagnostic, not the gate",
            "all_aligned": not misaligned,
        },
        "queries": rows,
        "generated_at_unix": int(time.time()),
    }
    out = HERE / receipt_name
    out.write_text(json.dumps(receipt, indent=2))
    print(f"receipt: {out}")
    for r in rows:
        mark = "" if r["aligned"] else "  MISALIGNED (no speedup claimed)"
        speed = "-" if r["speedup_median_x"] is None else f"{r['speedup_median_x']}x"
        print(f"{r['query']:<18} pidx={r['pidx_median_us']:8.1f}us "
              f"tantivy={r['tantivy_median_us']:8.1f}us "
              f"speedup={speed} recall@10={r['recall_at_10_vs_tantivy']}{mark}")
    if misaligned:
        print(f"alignment gate failed on {len(misaligned)} quer"
              f"{'y' if len(misaligned) == 1 else 'ies'}: {misaligned}")
        return 3
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
