// Tantivy comparison bench: same corpus, same analyzer views as pidx
// (full/snake/camel lowercase), BM25 AND queries, single writer thread.
// Emits a JSON receipt fragment consumed by run_compare.py.
use std::collections::HashSet;
use std::fs;
use std::path::PathBuf;
use std::time::Instant;

use tantivy::collector::TopDocs;
use tantivy::query::{BooleanQuery, Occur, Query, TermQuery};
use tantivy::schema::*;
use tantivy::tokenizer::{TextAnalyzer, Token, TokenStream, Tokenizer};
use tantivy::{doc, Index, IndexWriter};

mod prof;

struct Prof;
impl Prof {
    fn new() -> Self { Prof }
    fn start(&self) { prof::start(997) }
    fn stop(&self) { prof::stop() }
    fn dump(&self, p: &str) { prof::dump(p) }
}

// ---------------------------------------------------------------- views

fn is_tok_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_' || !c.is_ascii()
}

fn camel_starts(s: &str) -> Vec<usize> {
    let b: Vec<char> = s.chars().collect();
    let mut starts = vec![0usize];
    for i in 1..b.len() {
        let prev = b[i - 1];
        let cur = b[i];
        let next_lower = i + 1 < b.len() && b[i + 1].is_ascii_lowercase();
        let boundary = (prev.is_ascii_lowercase() || prev.is_ascii_digit())
            && cur.is_ascii_uppercase()
            || (prev.is_ascii_uppercase()
                && cur.is_ascii_uppercase()
                && next_lower);
        if boundary {
            starts.push(i);
        }
    }
    starts
}

fn views_of(raw: &str) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let push = |v: String, out: &mut Vec<String>| {
        let n = v.chars().count();
        if (2..=64).contains(&n) && !out.contains(&v) {
            out.push(v);
        }
    };
    push(raw.to_lowercase(), &mut out);
    let parts: Vec<&str> = raw.split('_').collect();
    for (idx, part) in parts.iter().enumerate() {
        if part.is_empty() {
            continue;
        }
        let whole = idx == 0 && parts.len() == 1;
        if !whole {
            push(part.to_lowercase(), &mut out);
        }
        let b: Vec<char> = part.chars().collect();
        let starts = camel_starts(part);
        if starts.len() > 1 {
            for (k, &st) in starts.iter().enumerate() {
                let en = if k + 1 < starts.len() {
                    starts[k + 1]
                } else {
                    b.len()
                };
                push(b[st..en].iter().collect::<String>().to_lowercase(), &mut out);
            }
        }
    }
    out
}

// Query path alignment: pidx v0.23 resolves a query to raw tokens only
// (lowercased, deduped, 2..=64 chars); index-side views stay a recall aid.
// Comparing against a view-expanded query would measure different work.
fn query_terms(query: &str) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let mut cur = String::new();
    for c in query.chars().chain(std::iter::once(' ')) {
        if is_tok_char(c) {
            cur.push(c);
        } else if !cur.is_empty() {
            let low = cur.to_lowercase();
            let n = low.chars().count();
            if (2..=64).contains(&n) && !out.contains(&low) {
                out.push(low);
            }
            cur.clear();
        }
    }
    out
}

#[allow(dead_code)]
fn query_views(query: &str) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let mut cur = String::new();
    for c in query.chars().chain(std::iter::once(' ')) {
        if is_tok_char(c) {
            cur.push(c);
        } else if !cur.is_empty() {
            for v in views_of(&cur) {
                if !out.contains(&v) {
                    out.push(v);
                }
            }
            cur.clear();
        }
    }
    out
}

// ---------------------------------------------------------------- tokenizer

#[derive(Clone, Default)]
struct PidxViewsTokenizer;

struct PidxViewsStream {
    tokens: Vec<Token>,
    idx: usize,
    cur: Token,
}

impl Tokenizer for PidxViewsTokenizer {
    type TokenStream<'a> = PidxViewsStream;

    fn token_stream<'a>(&'a mut self, text: &'a str) -> Self::TokenStream<'a> {
        let mut tokens: Vec<Token> = Vec::new();
        let mut seq: usize = 0;
        let mut raw = String::new();
        let mut raw_start = 0usize;
        let flush = |raw: &mut String, raw_start: usize, seq: usize,
                     tokens: &mut Vec<Token>| {
            if raw.is_empty() {
                return;
            }
            for v in views_of(raw) {
                tokens.push(Token {
                    offset_from: raw_start,
                    offset_to: raw_start + raw.len(),
                    position: seq,
                    text: v,
                    position_length: 0,
                });
            }
            raw.clear();
        };
        for (bi, c) in text.char_indices() {
            if is_tok_char(c) {
                if raw.is_empty() {
                    raw_start = bi;
                }
                raw.push(c);
            } else if !raw.is_empty() {
                flush(&mut raw, raw_start, seq, &mut tokens);
                seq += 1;
            }
        }
        if !raw.is_empty() {
            flush(&mut raw, raw_start, seq, &mut tokens);
        }
        PidxViewsStream {
            tokens,
            idx: 0,
            cur: Token::default(),
        }
    }
}

impl TokenStream for PidxViewsStream {
    fn advance(&mut self) -> bool {
        if self.idx < self.tokens.len() {
            self.cur = self.tokens[self.idx].clone();
            self.idx += 1;
            true
        } else {
            false
        }
    }
    fn token(&self) -> &Token {
        &self.cur
    }
    fn token_mut(&mut self) -> &mut Token {
        &mut self.cur
    }
}

// ---------------------------------------------------------------- helpers

fn median(mut v: Vec<f64>) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let n = v.len();
    if n % 2 == 1 {
        v[n / 2]
    } else {
        0.5 * (v[n / 2 - 1] + v[n / 2])
    }
}

fn percentile(sorted: &[f64], p: f64) -> f64 {
    if sorted.is_empty() {
        return 0.0;
    }
    let rank = p * (sorted.len() - 1) as f64;
    let lo = rank.floor() as usize;
    let hi = (lo + 1).min(sorted.len() - 1);
    let frac = rank - lo as f64;
    sorted[lo] * (1.0 - frac) + sorted[hi] * frac
}

fn dir_size(path: &std::path::Path) -> u64 {
    let mut total = 0u64;
    if let Ok(rd) = fs::read_dir(path) {
        for e in rd.flatten() {
            let p = e.path();
            if p.is_dir() {
                total += dir_size(&p);
            } else if let Ok(m) = e.metadata() {
                total += m.len();
            }
        }
    }
    total
}

// ---------------------------------------------------------------- main

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 3 {
        eprintln!("usage: tantivy-bench <corpus_dir> <out_json> [index_dir]");
        std::process::exit(2);
    }
    let corpus_dir = PathBuf::from(&args[1]);
    let out_json = &args[2];
    let index_dir: PathBuf = if args.len() > 3 {
        PathBuf::from(&args[3])
    } else {
        std::env::temp_dir().join("pidx-compare-tantivy-index")
    };
    let _ = fs::remove_dir_all(&index_dir);
    fs::create_dir_all(&index_dir)?;

    let mut files: Vec<PathBuf> = fs::read_dir(&corpus_dir)?
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.extension().map(|x| x == "txt").unwrap_or(false))
        .collect();
    files.sort();

    // schema
    let mut schema_builder = Schema::builder();
    let text_indexing = TextFieldIndexing::default()
        .set_tokenizer("pidxviews")
        .set_index_option(IndexRecordOption::WithFreqsAndPositions);
    let body_opts = TextOptions::default().set_indexing_options(text_indexing);
    let body = schema_builder.add_text_field("body", body_opts);
    let docid = schema_builder.add_u64_field("docid", STORED);
    let schema = schema_builder.build();
    let index = Index::create_in_dir(&index_dir, schema)?;

    let analyzer: TextAnalyzer = TextAnalyzer::builder(PidxViewsTokenizer).build();
    index.tokenizers().register("pidxviews", analyzer);

    // build (single writer thread, declared)
    let t0 = Instant::now();
    let mut writer: IndexWriter = index.writer_with_num_threads(1, 50_000_000)?;
    for (i, f) in files.iter().enumerate() {
        let text = fs::read_to_string(f)?;
        writer.add_document(doc!(body => text, docid => i as u64))?;
    }
    writer.commit()?;
    let build_s = t0.elapsed().as_secs_f64();
    let index_bytes = dir_size(&index_dir);

    if std::env::var("PIDX_BUILD_ONLY").is_ok() {
        let hwm = fs::read_to_string("/proc/self/status")
            .ok()
            .and_then(|s| {
                s.lines()
                    .find(|l| l.starts_with("VmHWM:"))
                    .and_then(|l| l.split_whitespace().nth(1).map(|v| v.to_string()))
            })
            .unwrap_or_else(|| "0".to_string());
        println!(
            "tantivy-build-only docs={} corpus_bytes={} index_bytes={} build_s={:.3} peak_rss_mib={:.1}",
            files.len(),
            files.iter().map(|f| fs::metadata(f).map(|m| m.len()).unwrap_or(0)).sum::<u64>(),
            index_bytes,
            build_s,
            hwm.parse::<f64>().unwrap_or(0.0) / 1024.0
        );
        return Ok(());
    }

    let prof = Prof::new();
    let reader = index.reader()?;
    let searcher = reader.searcher();

    let default_queries = ["term_99", "term100", "term_3", "term_999", "term100 term_99"];
    let queries_file = corpus_dir.join("queries.txt");
    let queries_owned: Vec<String> = if queries_file.exists() {
        fs::read_to_string(&queries_file)
            .unwrap_or_default()
            .lines()
            .map(|l| l.trim().to_string())
            .filter(|l| !l.is_empty())
            .collect()
    } else {
        Vec::new()
    };
    let queries: Vec<&str> = if !queries_owned.is_empty() {
        queries_owned.iter().map(|s| s.as_str()).collect()
    } else {
        default_queries.to_vec()
    };
    let rounds = 3usize;
    let iters = 1000usize;

    let prof_path = std::env::var("PIDX_PROF").ok();
    if prof_path.is_some() {
        prof.start();
    }
    let mut qjson: Vec<String> = Vec::new();
    for q in &queries {
        let view_terms = query_terms(q);
        let mut term_dfs: Vec<String> = Vec::new();
        for t in &view_terms {
            let df = searcher
                .doc_freq(&Term::from_field_text(body, t))
                .unwrap_or(0);
            term_dfs.push(format!("{{\"t\": {:?}, \"df\": {}}}", t, df));
        }
        let term_queries: Vec<(Occur, Box<dyn Query>)> = view_terms
            .iter()
            .map(|t| {
                (
                    Occur::Must,
                    Box::new(TermQuery::new(
                        Term::from_field_text(body, t),
                        IndexRecordOption::WithFreqsAndPositions,
                    )) as Box<dyn Query>,
                )
            })
            .collect();
        let query = BooleanQuery::new(term_queries);

        let mut round_means: Vec<f64> = Vec::new();
        let mut lat0: Vec<f64> = Vec::new();
        let mut top10: Vec<u64> = Vec::new();
        for round in 0..rounds {
            let rt0 = Instant::now();
            for it in 0..iters {
                let tq0 = Instant::now();
                let top = searcher.search(&query, &TopDocs::with_limit(10))?;
                if round == 0 {
                    lat0.push(tq0.elapsed().as_secs_f64() * 1e6);
                    if it == 0 {
                        for (_score, addr) in &top {
                            let retrieved = searcher.doc::<tantivy::TantivyDocument>(*addr)?;
                            let ids: Vec<u64> = retrieved
                                .get_all(docid)
                                .filter_map(|v| v.as_u64())
                                .collect();
                            top10.push(ids.first().copied().unwrap_or(u64::MAX));
                        }
                    }
                }
            }
            round_means.push(rt0.elapsed().as_secs_f64() * 1e6 / iters as f64);
        }
        lat0.sort_by(|a, b| a.partial_cmp(b).unwrap());
        let med = median(round_means.clone());
        let mut devs: Vec<f64> = round_means.iter().map(|m| (m - med).abs()).collect();
        let mad = median(std::mem::take(&mut devs));
        let rel_mad = if med > 0.0 { mad / med } else { 0.0 };
        qjson.push(format!(
            "{{\"query\": {:?}, \"p50_us\": {:.2}, \"p95_us\": {:.2}, \"p99_us\": {:.2}, \"median_us\": {:.2}, \"rel_mad\": {:.4}, \"stable\": {}, \"terms\": [{}], \"top10\": {:?}}}",
            q,
            percentile(&lat0, 0.50),
            percentile(&lat0, 0.95),
            percentile(&lat0, 0.99),
            med,
            rel_mad,
            rel_mad <= 0.10,
            term_dfs.join(", "),
            top10
        ));
    }

    if let Some(p) = &prof_path {
        prof.stop();
        prof.dump(p);
    }
    let distinct: HashSet<String> = files
        .iter()
        .filter_map(|f| fs::read_to_string(f).ok())
        .flat_map(|t| {
            t.split(|c: char| !is_tok_char(c))
                .filter(|s| !s.is_empty())
                .flat_map(|raw| views_of(raw))
                .collect::<Vec<_>>()
        })
        .collect();

    let json = format!(
        "{{\n  \"engine\": \"tantivy\",\n  \"tantivy_version\": \"0.22.1\",\n  \"writer_threads\": 1,\n  \"analyzer\": \"pidxviews (full/snake/camel lowercase, position=raw seq)\",\n  \"docs\": {},\n  \"distinct_terms_approx\": {},\n  \"build_seconds\": {:.3},\n  \"index_bytes\": {},\n  \"queries\": [\n    {}\n  ]\n}}",
        files.len(),
        distinct.len(),
        build_s,
        index_bytes,
        qjson.join(",\n    ")
    );
    fs::write(out_json, json)?;
    println!("tantivy build={build_s:.2}s bytes={index_bytes} -> {out_json}");
    Ok(())
}
