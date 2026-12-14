/* Check the explorer's parser and query trace against the C engine.
 *
 * usage: node tools/explorer/test_parser.mjs <index.pidx> <expected.json>
 * The expected file is produced by tools/explorer/fixture.c from the same
 * library the frontend must reproduce, so the JS cannot drift silently.
 */
import { readFileSync } from "node:fs";
import { PidxIndex, queryTerms, crc32c } from "./js/core.js";

let failures = 0;
function check(cond, msg) {
  if (!cond) {
    console.error(`FAIL ${msg}`);
    failures++;
  }
}

const [indexPath, expectedPath] = process.argv.slice(2);
if (!indexPath || !expectedPath) {
  console.error("usage: node test_parser.mjs <index.pidx> <expected.json>");
  process.exit(2);
}
const buf = readFileSync(indexPath);
const expected = JSON.parse(readFileSync(expectedPath, "utf8"));
const idx = new PidxIndex(buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength));

check(idx.version === 8, `format version 8 (got ${idx.version})`);
check(idx.docCount === expected.docs, `doc count ${expected.docs} (got ${idx.docCount})`);
check(idx.terms.length === expected.terms, `term count ${expected.terms} (got ${idx.terms.length})`);
check(Math.abs(idx.avgDocLen - expected.avg_len) < 1e-5,
      `avg doc length ${expected.avg_len} (got ${idx.avgDocLen})`);

for (let d = 0; d < expected.doc_paths.length; d++)
  check(idx.docs[d].path === expected.doc_paths[d],
        `doc ${d} path ${expected.doc_paths[d]} (got ${idx.docs[d].path})`);

for (const t of expected.terms_sample) {
  const meta = idx.lookup(t.term);
  check(meta !== null, `term ${t.term} present`);
  if (meta) check(meta.df === t.df, `term ${t.term} df ${t.df} (got ${meta.df})`);
}

/* Postings must agree with the doc store: every posting's docid is a real doc,
 * and its occurrence count is min(tf, cap). */
for (const meta of idx.terms) {
  const posts = idx.postings(meta);
  check(posts.length === meta.df, `term ${meta.term} posting count ${meta.df}`);
  for (const p of posts) {
    check(p.docid < idx.docCount, `term ${meta.term} docid in range`);
    check(p.occs.length === Math.min(p.tf, 16), `term ${meta.term} occ count`);
    const lines = idx.lines(p.docid, p.occs);
    for (let i = 1; i < lines.length; i++)
      check(lines[i] >= lines[i - 1], `term ${meta.term} lines non-decreasing`);
  }
  check(posts.every((p, i) => i === 0 || posts[i - 1].docid < p.docid),
        `term ${meta.term} docids strictly ascending`);
}

/* Query tracing must reproduce the engine's top-k docids and scores. */
for (const q of expected.queries) {
  const got = idx.search(q.q, 10);
  check(got.hits.length === q.hits.length,
        `query "${q.q}" hit count (got ${got.hits.length}, want ${q.hits.length})`);
  for (let i = 0; i < Math.min(got.hits.length, q.hits.length); i++) {
    check(got.hits[i].docid === q.hits[i].docid,
          `query "${q.q}" hit ${i} docid (got ${got.hits[i].docid}, want ${q.hits[i].docid})`);
    const d = Math.abs(got.hits[i].score - q.hits[i].score);
    check(d <= 1e-4 * Math.max(1, Math.abs(q.hits[i].score)),
          `query "${q.q}" hit ${i} score (got ${got.hits[i].score}, want ${q.hits[i].score})`);
  }
}

/* Query terms follow the v0.23 rule. */
check(JSON.stringify(queryTerms("compute_magic")) === JSON.stringify(["compute_magic"]),
      "query terms keep the raw token only");
check(JSON.stringify(queryTerms("alpha beta")) === JSON.stringify(["alpha", "beta"]),
      "query terms split on whitespace");
check(queryTerms("a x").length === 0, "query terms drop tokens below the minimum length");

const crc = crc32c(new Uint8Array(buf.buffer, buf.byteOffset, buf.byteOffset + buf.byteLength === 0 ? 0 : buf.byteLength));
check(typeof crc === "number", "crc32c runs");

if (failures) {
  console.error(`${failures} failure(s)`);
  process.exit(1);
}
console.log(`explorer parser ok: ${idx.terms.length} terms, ${idx.docCount} docs, ` +
            `${expected.queries.length} traced queries`);
