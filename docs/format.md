# pidx wire format (final, single version)

One immutable file per snapshot. All integers little-endian. Sections
are 8-byte aligned; a directory after the last section lists them;
a CRC32C (Castagnoli, reflected) trailer covers everything before it.

```text
+--------------------------------------------------------------+
| header (64 B)                                                |
+--------------------------------------------------------------+
| STRN  strings blob (paths + payloads, DOCS offsets into it)  |
+--------------------------------------------------------------+
| DOCS  20 B/doc: path_off path_len token_len payload_off      |
|       payload_len (all u32)                                  |
+--------------------------------------------------------------+
| POST  per-term posting blocks (terms in sorted order)        |
+--------------------------------------------------------------+
| TERM  front-coded term blocks of 32                          |
+--------------------------------------------------------------+
| directory: 24 B/section {fourcc, offset u64, len u64, u32}   |
+--------------------------------------------------------------+
| CRC32C trailer (u32)                                         |
+--------------------------------------------------------------+
```

Header (64 B): magic `PIDX`, version u8=1, flags u8 (builder
tokenization flags), section_count u16, header_len u32 (=64),
total_len u64 (bytes before trailer), dir_offset u64,
field_a = doc_count, field_b = term_count, field_c = total_tokens,
reserved.

TERM blocks: `u32 first_len, first term bytes, u32 n`, then n entries
`u8 shared_prefix, u8 suffix_len, suffix bytes, u32 df,
u32 post_off, u32 post_len`, front-coded against the previous term in
the block. The reader builds a block directory at open (offsets +
first-term slices) and binary-searches it; lookup decodes at most one
32-term block.

POST blocks (≤64 postings), header 28 B = `u32 max_tf,
f32 block_max_norm, u32 n, u32 entry_len, u32 occ_len,
u32 first_docid, u32 last_docid`. Payload = entries section
followed by a separate occurrences section; both are
PForDelta bitpacked streams (`[u32 min][u8 width]` header,
packed (v−min) truncated to width, then an exception list of
`[varint idx_delta][varint (v−min)]` for values that overflow
the width — width chosen per stream by exact byte cost over
bit-length candidates): entries pack
docid gaps (first docid lives in the block header), tf, and
n_occ; occurrences pack seq deltas and line deltas. Splitting
entries from occurrences lets scoring paths decode docid/tf
without touching occurrence bytes. There is exactly one wire
version (final-state, fidx discipline): files written by older
releases are rejected and must be rebuilt. Stored occurrences
are capped at 16 per posting (tf remains exact; phrase counts
saturate at the cap).
`block_max_norm` is the maximum BM25 tf-normalization
`tf·(k1+1)/(tf + k1·(1−b + b·dl/avg))` over the block, computed at
build time with true document lengths. Query upper bound for any doc
in the block is `idf · block_max_norm` — valid for every doc in the
block regardless of length, which is what makes header-only skipping
sound. (Using max-tf with the candidate's length instead is *not* a
bound: a shorter doc with the same tf scores higher. The dst suite's
brute-force oracle caught exactly this in an earlier iteration.)

Query semantics: the reader resolves a query to raw tokens (lowercased,
de-duplicated, PX_TERM_MIN..PX_TERM_MAX). Index-side snake/camel views are
not re-required at query time: for a token t and any of its views v,
docs(t) is a subset of docs(v), so an AND over raw tokens already implies
every view constraint, and scoring the views again would count one
occurrence more than once (v0.23.0).

Block header (v7): 16 bytes — `u32 first_doc, u32 last_doc, u32 max_norm
bits, u16 entry_len, u16 occ_len`. The postings-per-block count is derived
from the term's `df` and the block index (every block is full except the last),
and the stored per-block max tf had no reader in either path, so both left the
header. That took POST headers from 3.50 MiB to 2.00 MiB on the comparison
corpus (32 % of the section).

Block payload (v5): each block's entries are `gaps, tfs` — two
FOR-packed streams, no occurrence-count stream. An occurrence count is
always `min(tf, PX_OCC_STORE_CAP)`, so storing it independent of `tf`
would be redundant; the reader derives it. Dropping the stream cut POST
from 13.50 MiB to 10.86 MiB on the comparison corpus (v0.28.0).

Inline postings: terms with df <= PX_INLINE_MAX keep their postings in POST
as a compact varint stream (`docid_delta, tf`, then
`min(tf, PX_OCC_STORE_CAP) x (seq_delta, line_delta)`) with no block header
and no POSI entry; bit 31 of the TERM `df` field marks the mode.

Occurrences (POSI): per posting, one FOR-packed `seq_delta` stream over the
block's occurrences, up to PX_OCC_STORE_CAP per posting. Since v6 there are no
line deltas: a line number is a function of the token sequence plus the
document's line transitions.

LIDX: per-doc line transitions, as `(n_docs + 1) u32` payload offsets followed
by the payload. Each doc's slice holds `(seq_delta, line_delta)` varint pairs
from `(0, 1)`, i.e. where each new line starts in the token sequence; a doc
with no entries is one line. Readers derive a posting's line numbers from this
table, so the occurrence streams no longer pay for them.

DELE (optional section): tombstone bitmap over docids (bit i =
byte i/8, bit i%8), written by builders that saw explicit deletes
(`pidx_builder_mark_deleted`). Readers filter marked docs at query
time. Merge unions segment bitmaps plus an optional external
tombstone file (`pidx_merge2`) and *compacts*: deleted postings are
dropped from the output and no DELE section is written. Docids are
never renumbered — deleted docs keep their DOCS entries.

Open is lean by default: no CRC scan and no term-directory walk at
open (the directory builds lazily on first lookup; the multi-term path
drives from the rarest posting list and keeps no per-term suffix maxima).
Pass `PIDX_OPEN_VERIFY_CRC` to verify on open;
CLI `verify` does exactly that.

Incremental collections (CLI): a directory holds one merged
snapshot + optional tombstone file. `delete` is an O(1) bitmap
update effective immediately; `add` builds a segment at
docid_base=ndocs and merges, applying and clearing tombstones.
Updates are expressed as tombstone(old) + append(new docid).

pgraph files share the header/directory/CRC conventions with magic
`PGRH` (see `docs/graph.md`).
