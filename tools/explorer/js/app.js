/* pidx format explorer: rendering + query tracing, all client-side. */
import { PidxIndex, queryTerms, crc32c, PX_POST_BLOCK, FormatError } from "./core.js";

const SECTION_COLORS = {
  STRN: "#7aa2f7",
  DOCS: "#9ece6a",
  POST: "#e0af68",
  POSI: "#bb9af7",
  LIDX: "#7dcfff",
  TERM: "#f7768e",
  DELE: "#db4b4b",
};

const $ = (id) => document.getElementById(id);
let index = null;
let selectedTerm = null;
let filterText = "";

function fmtBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / 1048576).toFixed(2)} MiB`;
}

function pct(part, whole) {
  return whole ? `${((100 * part) / whole).toFixed(1)}%` : "—";
}

function load(buffer, name) {
  try {
    index = new PidxIndex(buffer);
  } catch (err) {
    alert(`Cannot parse ${name}:\n${err instanceof FormatError ? err.message : err}`);
    return;
  }
  selectedTerm = null;
  filterText = "";
  $("empty").hidden = true;
  $("file-view").hidden = false;
  $("brand-version").textContent = `format ${index.version}`;
  $("btn-crc").disabled = false;
  $("term-search").value = "";
  renderOverview(name);
  renderSections();
  renderTermList();
  $("term-hint").hidden = false;
  $("term-body").hidden = true;
  $("term-hint").textContent = "Pick a term from the dictionary.";
  $("trace-out").innerHTML = "";
}

function renderOverview(name) {
  const kv = [
    ["file", name],
    ["format", `v${index.version}${index.flags ? ` flags ${index.flags}` : ""}`],
    ["size", fmtBytes(index.buffer.byteLength)],
    ["docs", index.docCount.toLocaleString()],
    ["terms", index.terms.length.toLocaleString()],
    ["avg doc length", index.avgDocLen.toFixed(1)],
    ["tokens", index.totalTokens.toLocaleString()],
    ["sections", String(index.sections.length)],
  ];
  $("overview-kv").innerHTML = kv
    .map(([k, v]) => `<div><b>${k}</b><span>${v}</span></div>`)
    .join("");

  const total = index.buffer.byteLength;
  const map = index.sections
    .map((s) => {
      const color = SECTION_COLORS[s.name] || "#666";
      return `<div style="width:${(100 * s.len) / total}%;background:${color}"
                   title="${s.name}: ${fmtBytes(s.len)} (${pct(s.len, total)})"></div>`;
    })
    .join("");
  $("spacemap").innerHTML = map;
  $("spacemap-legend").innerHTML = index.sections
    .map((s) => {
      const color = SECTION_COLORS[s.name] || "#666";
      return `<span><i style="background:${color}"></i>${s.name} ${fmtBytes(s.len)} (${pct(
        s.len,
        total,
      )})</span>`;
    })
    .join("");
}

function renderSections() {
  const total = index.buffer.byteLength;
  const rows = index.sections
    .map(
      (s) =>
        `<tr><td>${s.name}</td><td>${s.offset.toLocaleString()}</td>` +
        `<td>${fmtBytes(s.len)}</td><td>${pct(s.len, total)}</td></tr>`,
    )
    .join("");
  $("sections-table").innerHTML =
    `<thead><tr><th>section</th><th>offset</th><th>length</th><th>share</th></tr></thead>` +
    `<tbody>${rows}</tbody>`;
}

function matches(term) {
  if (!filterText) return true;
  if (filterText.startsWith("^")) return term.startsWith(filterText.slice(1));
  return term.includes(filterText);
}

function renderTermList() {
  const hits = index.terms.filter((t) => matches(t.term));
  const shown = hits.slice(0, 400);
  $("term-count").textContent =
    `${hits.length.toLocaleString()} term(s)` +
    (hits.length > shown.length ? ` — showing ${shown.length}` : "");
  $("term-list").innerHTML = shown
    .map(
      (t) =>
        `<button data-term="${t.term}" class="${t.term === selectedTerm ? "sel" : ""}">` +
        `<span>${t.term}</span><span class="df">df ${t.df}</span></button>`,
    )
    .join("");
}

function selectTerm(term) {
  selectedTerm = term;
  renderTermList();
  const meta = index.lookup(term);
  if (!meta) return;
  $("term-hint").hidden = true;
  $("term-body").hidden = false;
  const idf = Math.log(1 + (index.docCount - meta.df + 0.5) / (meta.df + 0.5));
  const blocks = Math.max(1, Math.ceil(meta.df / PX_POST_BLOCK));
  $("term-kv").innerHTML = [
    ["term", meta.term],
    ["df", String(meta.df)],
    ["idf", idf.toFixed(4)],
    ["encoding", meta.inline ? "inline varint" : `${blocks} block(s) of 64`],
    ["posting range", `${meta.postOff.toLocaleString()} + ${meta.postLen.toLocaleString()}`],
    ["occ base", meta.occBase.toLocaleString()],
  ]
    .map(([k, v]) => `<div><b>${k}</b><span>${v}</span></div>`)
    .join("");

  if (meta.inline) {
    $("block-table").innerHTML = "";
  } else {
    const rows = [];
    for (let b = 0; b < blocks; b++) {
      const hdr = index.blockHeader(meta.postOff + b * 0, b, meta.df);
      void hdr;
      break;
    }
    /* walk real block offsets: each block sits at the previous block's end */
    let off = meta.postOff;
    const end = meta.postOff + meta.postLen;
    for (let b = 0; off + 16 <= end; b++) {
      const hdr = index.blockHeader(off, b, meta.df);
      const widths = index.blockWidths(hdr, meta.df);
      const bound = idf * hdr.maxNorm;
      rows.push(
        `<tr><td>${b}</td><td>${hdr.first}–${hdr.last}</td><td>${hdr.n}</td>` +
          `<td>${widths.gapWidth}/${widths.tfWidth}</td>` +
          `<td>${hdr.maxNorm.toFixed(3)}</td><td>${bound.toFixed(3)}</td></tr>`,
      );
      off += 16 + hdr.entryLen;
    }
    $("block-table").innerHTML =
      `<thead><tr><th>#</th><th>docids</th><th>n</th><th>gap/tf bits</th>` +
      `<th>max_norm</th><th>bound = idf·max_norm</th></tr></thead><tbody>${rows.join("")}</tbody>`;
  }

  const posts = index.postings(meta).slice(0, 16);
  const rows = posts
    .map((p) => {
      const path = index.docs[p.docid] ? index.docs[p.docid].path : `doc ${p.docid}`;
      const lines = index.lines(p.docid, p.occs).join(", ");
      return `<tr><td>${p.docid}</td><td>${path}</td><td>${p.tf}</td>` +
             `<td>${p.occs.join(", ")}</td><td>${lines}</td></tr>`;
    })
    .join("");
  $("posting-table").innerHTML =
    `<thead><tr><th>docid</th><th>path</th><th>tf</th><th>seqs</th><th>lines</th></tr></thead>` +
    `<tbody>${rows}</tbody>`;
}

function renderTrace(query, k) {
  const out = $("trace-out");
  if (!index) {
    out.textContent = "Open a .pidx file first.";
    return;
  }
  const stats = index.search(query, k);
  const parts = [];
  parts.push(
    `<div class="step">query <b>${escapeHtml(query)}</b> → raw tokens ` +
      `[${stats.terms.map((t) => `${escapeHtml(t.term)} (df ${t.df})`).join(", ") || "none"}]</div>`,
  );
  for (const step of stats.steps) parts.push(`<div class="step">${escapeHtml(step)}</div>`);
  if (stats.hits.length === 0 && stats.terms.some((t) => !t.found)) return void (out.innerHTML = parts.join(""));
  parts.push(
    `<div class="step">counters: postings visited <b>${stats.postings}</b>, ` +
      `docs scored <b>${stats.scored}</b>, blocks ${stats.blocksDecoded}/${stats.blocksSeen} decoded</div>`,
  );
  const rows = stats.hits
    .map((h, i) => {
      const path = index.docs[h.docid] ? index.docs[h.docid].path : "";
      const dl = index.docs[h.docid] ? index.docs[h.docid].tokenLen : 0;
      return `<tr><td>${i + 1}</td><td>${h.docid}</td><td>${path}</td>` +
             `<td>${dl}</td><td>${h.score.toFixed(6)}</td></tr>`;
    })
    .join("");
  parts.push(
    `<table class="tbl"><thead><tr><th>#</th><th>docid</th><th>path</th>` +
      `<th>tokens</th><th>score</th></tr></thead><tbody>${rows}</tbody></table>`,
  );
  out.innerHTML = parts.join("");
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
}

function wire() {
  $("file-input").addEventListener("change", async (e) => {
    const file = e.target.files[0];
    if (!file) return;
    load(await file.arrayBuffer(), file.name);
  });
  const zone = $("dropzone");
  for (const ev of ["dragenter", "dragover"]) {
    zone.addEventListener(ev, (e) => {
      e.preventDefault();
      zone.classList.add("drag");
    });
  }
  for (const ev of ["dragleave", "drop"]) {
    zone.addEventListener(ev, (e) => {
      e.preventDefault();
      zone.classList.remove("drag");
    });
  }
  zone.addEventListener("drop", async (e) => {
    const file = e.dataTransfer.files[0];
    if (file) load(await file.arrayBuffer(), file.name);
  });

  $("term-search").addEventListener("input", (e) => {
    filterText = e.target.value.trim();
    renderTermList();
  });
  $("term-list").addEventListener("click", (e) => {
    const btn = e.target.closest("button[data-term]");
    if (btn) selectTerm(btn.dataset.term);
  });
  $("btn-trace").addEventListener("click", () => {
    const k = Math.max(1, Math.min(50, Number($("k-input").value) || 10));
    renderTrace($("query-input").value, k);
  });
  $("query-input").addEventListener("keydown", (e) => {
    if (e.key === "Enter") $("btn-trace").click();
  });
  $("btn-crc").addEventListener("click", () => {
    if (!index) return;
    const bytes = new Uint8Array(index.buffer);
    const stored = new DataView(index.buffer).getUint32(bytes.length - 4, true);
    const computed = crc32c(bytes.subarray(0, bytes.length - 4));
    alert(
      stored === computed
        ? `CRC32C ok (0x${computed.toString(16)})`
        : `CRC32C MISMATCH\nstored   0x${stored.toString(16)}\ncomputed 0x${computed.toString(16)}`,
    );
  });
  $("btn-demo").addEventListener("click", async () => {
    const note = $("demo-note");
    try {
      const res = await fetch("./demo.pidx", { cache: "no-store" });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      load(await res.arrayBuffer(), "sample.pidx");
      note.hidden = true;
    } catch (err) {
      note.hidden = false;
      note.textContent =
        `No sample index served here (${err.message}) — open a .pidx file instead.`;
    }
  });
  $("btn-theme").addEventListener("click", () => {
    const root = document.documentElement;
    root.dataset.theme = root.dataset.theme === "dark" ? "light" : "dark";
  });
}

wire();
export { load };
