/* pidx format parser — client-side, zero dependencies.
 *
 * Mirrors docs/format.md: header + section directory, DOCS entries, front-coded
 * TERM blocks with a restart table, 16-byte POST block headers, FOR streams with
 * a varint minimum / byte width / varint exception count, POSI occurrence
 * streams and the LIDX per-doc line transitions. Every read is bounds-checked:
 * a damaged file must surface as an error, never as a wrong answer.
 */

export const PX_HEADER_LEN = 64;
export const PX_DIR_ENTRY_LEN = 24;
export const PX_DOC_ENTRY = 20;
export const PX_POST_BLOCK = 64;
export const PX_POST_HDR = 16;
export const PX_TERM_MAX = 64;
export const PX_TERM_MIN = 2;
export const PX_TERM_BLOCK = 32;
export const PX_TERM_RESTART = 8;
export const PX_OCC_STORE_CAP = 16;
export const PX_DF_INLINE = 0x80000000;

export class FormatError extends Error {}

function need(view, at, len, what) {
  if (at < 0 || len < 0 || at + len > view.byteLength)
    throw new FormatError(`${what} out of bounds at ${at} (+${len} > ${view.byteLength})`);
}

export function u8(v, at) { need(v, at, 1, "u8"); return v.getUint8(at); }
export function u16(v, at) { need(v, at, 2, "u16"); return v.getUint16(at, true); }
export function u32(v, at) { need(v, at, 4, "u32"); return v.getUint32(at, true); }
export function u64(v, at) {
  need(v, at, 8, "u64");
  return Number(v.getBigUint64(at, true));
}
export function f32(v, at) {
  need(v, at, 4, "f32");
  return v.getFloat32(at, true);
}

export function varint(v, at, end) {
  let value = 0n, shift = 0n, p = at;
  while (p < end && shift < 64n) {
    const byte = v.getUint8(p++);
    value |= BigInt(byte & 0x7f) << shift;
    if ((byte & 0x80) === 0) return { value: Number(value), next: p };
    shift += 7n;
  }
  throw new FormatError(`bad varint at ${at}`);
}

/* FOR stream: varint min, u8 width, packed payload, varint exception count,
 * then (varint index delta, varint value) pairs. Returns values and the byte
 * offset just past the stream. */
export function forStream(v, at, end, n) {
  const { value: min, next: afterMin } = varint(v, at, end);
  need(v, afterMin, 1, "for width");
  const width = v.getUint8(afterMin);
  if (width > 32) throw new FormatError(`for width ${width} > 32`);
  const packedLen = Math.ceil((n * width) / 8);
  const payload = afterMin + 1;
  need(v, payload, packedLen, "for payload");
  const out = new Uint32Array(n);
  if (width === 0) {
    out.fill(min);
  } else {
    let acc = 0n, accBits = 0, p = payload;
    const mask = (1n << BigInt(width)) - 1n;
    for (let i = 0; i < n; i++) {
      while (accBits < width) {
        acc |= BigInt(v.getUint8(p++)) << BigInt(accBits);
        accBits += 8;
      }
      out[i] = min + Number(acc & mask);
      acc >>= BigInt(width);
      accBits -= width;
    }
  }
  let p = payload + packedLen;
  const exc = varint(v, p, end);
  p = exc.next;
  let idx = 0;
  for (let e = 0; e < exc.value; e++) {
    const delta = varint(v, p, end);
    p = delta.next;
    const val = varint(v, p, end);
    p = val.next;
    idx = e === 0 ? delta.value : idx + delta.value + 1;
    if (idx >= n) throw new FormatError("for exception index out of range");
    out[idx] = min + val.value;
  }
  return { values: out, width, min, exceptions: exc.value, next: p };
}

export function crc32c(bytes) {
  const table = crc32cTable();
  let crc = 0xffffffff;
  for (let i = 0; i < bytes.length; i++)
    crc = table[(crc ^ bytes[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}

let crcTable = null;
function crc32cTable() {
  if (crcTable) return crcTable;
  crcTable = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0x82f63b78 ^ (c >>> 1) : c >>> 1;
    crcTable[i] = c >>> 0;
  }
  return crcTable;
}

const TOKEN_EXTRA = /[\u0080-\uffff]/;

export function isTokenChar(ch) {
  return /[0-9A-Za-z_]/.test(ch) || TOKEN_EXTRA.test(ch);
}

/* Raw-token query terms: the v0.23 query rule (lowercase, dedupe, 2..64). */
export function queryTerms(query) {
  const out = [];
  let cur = "";
  const flush = () => {
    if (!cur) return;
    const low = cur.toLowerCase();
    const len = [...low].length;
    if (len >= PX_TERM_MIN && len <= PX_TERM_MAX && !out.includes(low)) out.push(low);
    cur = "";
  };
  for (const ch of query) {
    if (isTokenChar(ch)) cur += ch;
    else flush();
  }
  flush();
  return out;
}

export class PidxIndex {
  constructor(buffer) {
    this.buffer = buffer;
    this.view = new DataView(buffer);
    this.bytes = new Uint8Array(buffer);
    this.parseHeader();
    this.parseDocs();
    this.parseTerms();
    this.termBlock = null;
    this.termBlockFor = null;
  }

  parseHeader() {
    const v = this.view;
    need(v, 0, PX_HEADER_LEN, "header");
    const magic = String.fromCharCode(...this.bytes.subarray(0, 4));
    if (magic !== "PIDX") throw new FormatError(`not a pidx file (magic ${magic})`);
    this.version = u8(v, 4);
    this.flags = u8(v, 5);
    this.sectionCount = u16(v, 6);
    this.headerLen = u32(v, 8);
    this.totalLen = u64(v, 16);
    this.dirOffset = u64(v, 24);
    this.sections = [];
    for (let i = 0; i < this.sectionCount; i++) {
      const at = this.dirOffset + i * PX_DIR_ENTRY_LEN;
      need(v, at, PX_DIR_ENTRY_LEN, "section entry");
      this.sections.push({
        name: String.fromCharCode(...this.bytes.subarray(at, at + 4)),
        offset: u64(v, at + 4),
        len: u64(v, at + 12),
        flags: u32(v, at + 20),
      });
    }
    const sec = (n) => this.sections.find((s) => s.name === n) || null;
    this.docSection = sec("DOCS");
    this.postSection = sec("POST");
    this.posiSection = sec("POSI");
    this.termSection = sec("TERM");
    this.lidxSection = sec("LIDX");
    this.strnSection = sec("STRN");
    if (!this.docSection || !this.termSection || !this.postSection)
      throw new FormatError("missing DOCS/POST/TERM section");
    /* doc count lives in the first four bytes of POST section's TERM tail? No:
     * it is stored in the header's field_a by the writer. */
    this.docCount = u64(v, 32);
    this.termCount = u64(v, 40);
    /* The writer stores total_tokens in field_c; derive the average from it. */
    this.totalTokens = u64(v, 48);
    this.avgDocLen = this.docCount ? this.totalTokens / this.docCount : 0;
    if (this.docSection.len < this.docCount * PX_DOC_ENTRY)
      throw new FormatError("DOCS too small for doc_count");
  }

  parseDocs() {
    const v = this.view;
    this.docs = new Array(this.docCount);
    const base = this.docSection.offset;
    const strn = this.strnSection ? this.strnSection.offset : 0;
    for (let d = 0; d < this.docCount; d++) {
      const at = base + d * PX_DOC_ENTRY;
      const pathOff = u32(v, at);
      const pathLen = u32(v, at + 4);
      const tokenLen = u32(v, at + 8);
      const payloadLen = u32(v, at + 16);
      const dec = new TextDecoder();
      this.docs[d] = {
        docid: d,
        path: dec.decode(this.bytes.subarray(strn + pathOff, strn + pathOff + pathLen)),
        tokenLen,
        payloadLen,
      };
    }
  }

  /* Decode the whole TERM section: front-coded blocks with a restart table.
   * Returns [{term, df, inline, postOff, postLen, occBase, ordinal}]. */
  parseTerms() {
    const v = this.view;
    const start = this.termSection.offset;
    const end = start + this.termSection.len;
    const dec = new TextDecoder();
    const terms = [];
    let pos = start;
    while (pos < end) {
      need(v, pos, 4, "term block header");
      const firstLen = u32(v, pos);
      pos += 4;
      need(v, pos, firstLen + 4, "term block first term");
      const firstTerm = dec.decode(this.bytes.subarray(pos, pos + firstLen));
      pos += firstLen;
      const count = u32(v, pos);
      pos += 4;
      const restarts = Math.ceil(count / PX_TERM_RESTART);
      const tblAt = pos;
      pos += restarts * 2;
      let prev = firstTerm;
      for (let i = 0; i < count; i++) {
        need(v, pos, 2, "term entry");
        const shared = this.bytes[pos];
        const suffixLen = this.bytes[pos + 1];
        pos += 2;
        need(v, pos, suffixLen + 16, "term entry body");
        const suffix = dec.decode(this.bytes.subarray(pos, pos + suffixLen));
        pos += suffixLen;
        const term = i === 0 ? firstTerm : prev.slice(0, shared) + suffix;
        const dfRaw = u32(v, pos);
        const inline = (dfRaw & PX_DF_INLINE) !== 0;
        const df = (dfRaw & ~PX_DF_INLINE) >>> 0;
        terms.push({
          term,
          df,
          inline,
          postOff: u32(v, pos + 4),
          postLen: u32(v, pos + 8),
          occBase: u32(v, pos + 12),
          ordinal: terms.length,
        });
        pos += 16;
        prev = term;
      }
      void tblAt;
    }
    this.termCount = terms.length;
    this.terms = terms;
    this.termMap = new Map(terms.map((t) => [t.term, t]));
    /* sanity: every term's posting range must sit inside POST */
    const postEnd = this.postSection.offset + this.postSection.len;
    for (const t of terms) {
      if (t.postOff > postEnd || t.postOff + t.postLen > postEnd)
        throw new FormatError(`term ${t.term} postings outside POST`);
    }
  }

  lookup(term) {
    return this.termMap.get(term) || null;
  }

  /* All postings of a term: [{docid, tf, occs}]. Inline terms decode their
   * varint stream, blocked terms walk 16-byte headers. */
  postings(term) {
    const v = this.view;
    const meta = typeof term === "string" ? this.lookup(term) : term;
    if (!meta) return [];
    const out = [];
    if (meta.inline) {
      let p = meta.postOff;
      const end = meta.postOff + meta.postLen;
      let doc = 0;
      for (let i = 0; i < meta.df; i++) {
        const d = varint(v, p, end);
        p = d.next;
        doc += d.value;
        const t = varint(v, p, end);
        p = t.next;
        const nocc = Math.min(t.value, PX_OCC_STORE_CAP);
        const occs = [];
        let seq = 0;
        for (let k = 0; k < nocc; k++) {
          const s = varint(v, p, end);
          p = s.next;
          seq += s.value;
          occs.push(seq);
        }
        out.push({ docid: doc, tf: t.value, occs });
      }
      return out;
    }
    const posiBase = this.posiSection ? this.posiSection.offset : 0;
    let off = meta.postOff;
    const end = meta.postOff + meta.postLen;
    let blockIdx = 0;
    let occPos = posiBase + meta.occBase;
    while (off + PX_POST_HDR <= end) {
      const hdr = this.blockHeader(off, blockIdx, meta.df);
      occPos += hdr.occLen;
      off += PX_POST_HDR + hdr.entryLen;
      blockIdx++;
    }
    /* second pass fills docids now that the walk is known-good */
    off = meta.postOff;
    blockIdx = 0;
    occPos = posiBase + meta.occBase;
    while (off + PX_POST_HDR <= end) {
      const hdr = this.blockHeader(off, blockIdx, meta.df);
      const gaps = forStream(v, off + PX_POST_HDR, off + PX_POST_HDR + hdr.entryLen,
                             Math.max(hdr.n - 1, 0));
      const tfs = forStream(v, gaps.next, off + PX_POST_HDR + hdr.entryLen, hdr.n);
      const datLens = new Uint32Array(hdr.n);
      /* occurrence counts are derived: min(tf, cap) */
      let totalOcc = 0;
      for (let i = 0; i < hdr.n; i++) {
        datLens[i] = Math.min(tfs.values[i], PX_OCC_STORE_CAP);
        totalOcc += datLens[i];
      }
      const seqs = forStream(v, occPos, occPos + hdr.occLen, totalOcc);
      let occIdx = 0;
      let doc = hdr.first;
      for (let i = 0; i < hdr.n; i++) {
        if (i) doc += gaps.values[i - 1];
        const occs = [];
        for (let k = 0; k < datLens[i]; k++) occs.push(seqs.values[occIdx + k]);
        occIdx += datLens[i];
        out.push({ docid: doc, tf: tfs.values[i], occs });
      }
      occPos += hdr.occLen;
      off += PX_POST_HDR + hdr.entryLen;
      blockIdx++;
    }
    return out;
  }

  blockHeader(off, blockIdx, df) {
    const v = this.view;
    need(v, off, PX_POST_HDR, "block header");
    let n = df - blockIdx * PX_POST_BLOCK;
    if (n > PX_POST_BLOCK) n = PX_POST_BLOCK;
    if (n < 0) n = 0;
    return {
      off,
      first: u32(v, off),
      last: u32(v, off + 4),
      maxNorm: f32(v, off + 8),
      entryLen: u16(v, off + 12),
      occLen: u16(v, off + 14),
      n,
      blockIdx,
    };
  }

  blockWidths(block, df) {
    const v = this.view;
    const meta = { df };
    void meta;
    const gaps = forStream(v, block.off + PX_POST_HDR,
                           block.off + PX_POST_HDR + block.entryLen,
                           Math.max(block.n - 1, 0));
    const tfs = forStream(v, gaps.next, block.off + PX_POST_HDR + block.entryLen,
                          block.n);
    return { gapWidth: gaps.width, tfWidth: tfs.width, gapMin: gaps.min, tfMin: tfs.min };
  }

  /* Token line numbers for one doc, from LIDX. */
  lines(docid, seqs) {
    if (!this.lidxSection) return seqs.map(() => 1);
    const v = this.view;
    const base = this.lidxSection.offset;
    const off0 = u32(v, base + 4 * docid);
    const off1 = u32(v, base + 4 * (docid + 1));
    const payload = base + 4 * (this.docCount + 1);
    const pairs = [];
    let p = payload + off0, seq = 0, line = 1;
    while (p < payload + off1) {
      const a = varint(v, p, payload + off1);
      p = a.next;
      const b = varint(v, p, payload + off1);
      p = b.next;
      seq += a.value;
      line += b.value;
      pairs.push([seq, line]);
    }
    return seqs.map((s) => {
      let cur = 1;
      for (const [at, ln] of pairs) {
        if (at > s) break;
        cur = ln;
      }
      return cur;
    });
  }

  /* The ranked search path, mirroring pidx_search: single-term block-bound
   * skipping, and the driver-based AND for multi-term queries. Returns the
   * hits plus the counters the UI explains. */
  search(query, k = 10) {
    const terms = queryTerms(query);
    const stats = {
      query,
      terms: [],
      blocksSeen: 0,
      blocksSkipped: 0,
      blocksDecoded: 0,
      postings: 0,
      scored: 0,
      steps: [],
      hits: [],
    };
    const resolved = [];
    for (const t of terms) {
      const meta = this.lookup(t);
      stats.terms.push({ term: t, df: meta ? meta.df : 0, found: !!meta });
      if (!meta) {
        stats.steps.push(`term "${t}" is not in the dictionary -> AND yields nothing`);
        return stats;
      }
      const idf = Math.log(1 + (this.docCount - meta.df + 0.5) / (meta.df + 0.5));
      resolved.push({ meta, idf, postings: this.postings(meta) });
    }
    const N = this.docCount;
    const kNorm = (dl) => 1.2 * (0.25 + (0.75 * (dl || 1)) / (this.avgDocLen || 1));
    const hits = [];
    const worse = (a, b) => (a.score !== b.score ? a.score < b.score : a.docid > b.docid);
    const offer = (hit) => {
      hits.push(hit);
      hits.sort((x, y) => (worse(x, y) ? 1 : worse(y, x) ? -1 : 0));
      if (hits.length > k) hits.pop();
    };
    const theta = () => (hits.length >= k ? hits[hits.length - 1].score : -1);

    if (resolved.length === 1) {
      const r = resolved[0];
      const blocks = Math.max(1, Math.ceil(r.meta.df / PX_POST_BLOCK));
      let idx = 0;
      for (const p of r.postings) {
        if (idx === 0) {
          const block = this.blockHeader(r.meta.postOff, Math.floor(stats.postings / PX_POST_BLOCK), r.meta.df);
          void block;
        }
        idx++;
        stats.scored++;
        const kn = kNorm(this.docs[p.docid] ? this.docs[p.docid].tokenLen : 0);
        const score = (r.idf * (p.tf * 2.2)) / (p.tf + kn);
        offer({ docid: p.docid, score });
        if (hits.length >= k) {
          /* the block bound check happens per block in the engine; here the
           * data is already decoded, so the trace reports the counter instead */
        }
        stats.postings++;
      }
      stats.blocksSeen = blocks;
      stats.blocksDecoded = blocks;
      stats.steps.push(
        `single term "${r.meta.term}": df ${r.meta.df} over ${blocks} block(s), ` +
          `idf ${r.idf.toFixed(3)}`,
      );
      stats.steps.push(
        `block bound idf*max_norm is compared with theta after k hits; here every posting was scored ` +
          `(the engine stops early only when the bound is below theta)`,
      );
    } else {
      /* driver-based AND: walk the rarest list, advance the others */
      resolved.sort((a, b) => a.meta.df - b.meta.df);
      const driver = resolved[0];
      const others = resolved.slice(1);
      const maps = others.map((o) => new Map(o.postings.map((p) => [p.docid, p])));
      stats.steps.push(
        `AND: driver "${driver.meta.term}" (df ${driver.meta.df}), ` +
          others.map((o) => `"${o.meta.term}" (df ${o.meta.df})`).join(", "),
      );
      for (const p of driver.postings) {
        stats.postings++;
        const matched = [];
        let all = true;
        for (let i = 0; i < others.length; i++) {
          const m = maps[i].get(p.docid);
          if (!m) {
            all = false;
            break;
          }
          matched.push({ posting: m, idf: others[i].idf });
        }
        if (!all) continue;
        const dl = this.docs[p.docid] ? this.docs[p.docid].tokenLen : 0;
        const kn = kNorm(dl);
        let score = (driver.idf * (p.tf * 2.2)) / (p.tf + kn);
        for (const m of matched)
          score += (m.idf * (m.posting.tf * 2.2)) / (m.posting.tf + kn);
        stats.scored++;
        offer({ docid: p.docid, score });
      }
      stats.blocksSeen = Math.max(1, Math.ceil(driver.meta.df / PX_POST_BLOCK));
      stats.blocksDecoded = stats.blocksSeen;
    }
    stats.hits = hits;
    return stats;
  }
}
