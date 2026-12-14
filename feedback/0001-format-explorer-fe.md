---
id: "0001"
title: "Client-side pidx format explorer (fe) + query trace"
status: done
priority: P1
area: [wire-format, docs, tools]
created: 2026-12-14
updated: 2026-12-14
target_gain: "Zero-friction visual understanding of a .pidx snapshot for humans and agents; a traceable query path instead of a black box"
compat: "Static, 100% client-side; reads format v8; no server, no dependencies"
---

## Summary

`.pidx` is a dense binary snapshot: a 64-byte header, a section directory, seven
sections of FOR-packed blocks, and a front-coded dictionary. Understanding why a
query is fast — which blocks were decoded, how wide the streams are, what a
term's occurrence stream looks like — currently needs the C tools or the cost
model.

This adds `tools/explorer/`, a static web app in the shape the rest of the fidx
family uses (see `fidx` `feedback/0004` and `tools/explorer`): drag a `.pidx`
into the browser, see the space map, browse the dictionary, decode a term's
blocks, and trace a query with the reader's own counters. Nothing is uploaded;
the file never leaves the tab.

The other half of this note is the module itself: pidx now has `feedback/`, the
numbered design-note convention (front-matter + fixed sections + decision log).
Every future design decision, accepted or rejected, gets a file here rather than
living in a commit message.

## Architecture / Flow

```text
[user drops a .pidx]
        |
        v
[js/core.js: header + directory + DOCS + TERM + POST + POSI + LIDX]
        |                                   (bounds-checked, FormatError on damage)
        v
[js/app.js: space map | section table | term list | term detail | query trace]
        |
        v
[trace: tokenize -> dictionary -> blocks (widths, bound) -> scores -> top-k]
```

Three properties make this safe to ship as a second parser:

| Property                  | How it is kept                                                                                                                                                                                                    |
| ------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| It cannot drift silently  | `make fe-test` builds a fixture with the C library, dumps the engine's own answers, and the JS must reproduce df, posting counts, occurrence counts, line monotonicity and every traced top-k (docids and scores) |
| It cannot crash on damage | every read is bounds-checked and raises `FormatError`; the same rule the C reader enforces since v0.37.0                                                                                                          |
| It cannot lie about speed | the trace reports the engine's own counters (blocks decoded, postings visited, docs scored) instead of inventing a model                                                                                          |

## Code targets

| File                             | Role                                                                  |
| -------------------------------- | --------------------------------------------------------------------- |
| `tools/explorer/index.html`      | layout: snapshot card, sections, dictionary, term detail, query trace |
| `tools/explorer/styles.css`      | dark/light theme, responsive grid, 40 px touch targets                |
| `tools/explorer/js/core.js`      | format parser + `PidxIndex.search()` mirroring `pidx_search`          |
| `tools/explorer/js/app.js`       | rendering, drag-drop, query trace                                     |
| `tools/explorer/fixture.c`       | builds the fixture index and dumps the engine's answers               |
| `tools/explorer/test_parser.mjs` | node test comparing JS against those answers                          |

## Verification gates

| Gate          | Command          | Proves                                                                                 |
| ------------- | ---------------- | -------------------------------------------------------------------------------------- |
| Parser parity | `make fe-test`   | JS reproduces the C engine's df, postings, occurrences, lines and top-k on the fixture |
| Determinism   | `make test`      | the C side still passes four seeds                                                     |
| Sanitizers    | `make test-asan` | the fixture generator inherits the C suite's memory gates                              |
| Layout        | `make lint-docs` | this note and the README stay canonically aligned                                      |

## Decision log

- **2026-12-14** — built as a static client-side app rather than a served UI: the
  format is self-describing (section directory + front-coded dictionary), so the
  browser can parse it without the C library; that keeps the tool free of a
  server and usable from a plain static host.
- **2026-12-14** — a second parser is a real risk, so it is checked against the
  engine's own answers (`fixture.c` writes them) instead of against hand-written
  expectations. The test compares docids *and* float scores for six queries,
  including two AND queries.
- **2026-12-14** — the first fixture only produced inline terms (df ≤ 16), so
  `make fe-test` passed while the block path was never executed. A smoke run
  against the 20k-document synthetic index then failed with `for width 132`: the
  JS used the term's `occ_base` as an absolute offset, while POSI offsets are
  relative to the POSI section (the C reader adds `posi_off`). The fixture now
  generates 80 extra documents so `hot` is a block-mode term, and the parity test
  covers block headers, POSI and LIDX as well.
- **2026-12-14** — the trace reproduces the engine's algorithm (raw-token query
  terms, single-term block bounds, driver-based AND) and reports the engine's
  counters, so the picture matches what the release actually does rather than a
  didactic simplification.
