//! Generic HTTP data-source integration.
//!
//! Each [`HttpSource`] is polled on its own worker thread so slow or dead
//! endpoints can never freeze the Raylib UI. Workers send [`PollOutcome`]s
//! to the main thread over an `mpsc` channel; the main loop applies them
//! to the registry (see `main.rs`).
//!
//! Payload mapping is deliberately small: dot-separated object paths with
//! optional numeric array indexes (e.g. `current.temperature_2m`,
//! `items.0.value`). Anything richer belongs in a future query language.

use crate::source::{unix_secs, HttpSource, SourceId};
use std::sync::mpsc;
use std::thread;
use std::time::Duration;

/// Refuse bodies larger than this; sources are small JSON documents.
pub const MAX_BODY_BYTES: usize = 1024 * 1024;

/// One metric to extract from a source payload.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MetricBinding {
    pub name: String,
    pub path: String,
}

impl MetricBinding {
    pub fn new(name: impl Into<String>, path: impl Into<String>) -> Self {
        MetricBinding {
            name: name.into(),
            path: path.into(),
        }
    }
}

/// One successfully extracted measurement.
#[derive(Clone, Debug, PartialEq)]
pub struct MetricSample {
    pub name: String,
    pub value: f32,
}

/// One extraction or fetch problem. `metric` is `None` for source-wide
/// failures (network, timeout, non-2xx, malformed body); otherwise it
/// names the metric whose path was missing or not numeric.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MetricFailure {
    pub metric: Option<String>,
    pub reason: String,
}

/// Everything one poll produced.
#[derive(Clone, Debug, PartialEq)]
pub struct PollOutcome {
    pub source: SourceId,
    pub fetched_at: u64,
    pub samples: Vec<MetricSample>,
    pub failures: Vec<MetricFailure>,
}

impl PollOutcome {
    /// True when nothing usable came back (drives backoff in the worker).
    pub fn is_empty(&self) -> bool {
        self.samples.is_empty()
    }
}

/// Resolves `path` against a JSON document. Segments index objects by key;
/// a segment that parses as `usize` indexes into arrays. Returns the
/// number when the resolved value is numeric, `None` otherwise.
pub fn resolve_path(doc: &serde_json::Value, path: &str) -> Option<f64> {
    if path.is_empty() {
        return None;
    }
    let mut cur = doc;
    for seg in path.split('.') {
        if seg.is_empty() {
            return None;
        }
        cur = match cur {
            serde_json::Value::Object(map) => map.get(seg)?,
            serde_json::Value::Array(items) => {
                let idx: usize = seg.parse().ok()?;
                items.get(idx)?
            }
            _ => return None,
        };
    }
    cur.as_f64()
}

/// Validates configured header pairs (checked at config load, not per
/// poll): names must be RFC token strings, values must not contain
/// carriage returns or line feeds.
pub fn headers_from_pairs(pairs: &[(String, String)]) -> Result<(), String> {
    fn is_token_char(b: u8) -> bool {
        matches!(b,
            b'!' | b'#' | b'$' | b'%' | b'&' | b'\'' | b'*' | b'+' | b'-' | b'.' |
            b'^' | b'_' | b'`' | b'|' | b'~' | b'0'..=b'9' | b'A'..=b'Z' | b'a'..=b'z')
    }
    for (name, value) in pairs {
        if name.is_empty() || !name.bytes().all(is_token_char) {
            return Err(format!("invalid header name: {name}"));
        }
        if value.bytes().any(|b| b == b'\r' || b == b'\n') {
            return Err(format!("invalid header value for {name}"));
        }
    }
    Ok(())
}

/// Builds a polling agent with a global per-request timeout.
pub fn build_agent(timeout_s: u64) -> ureq::Agent {
    ureq::Agent::config_builder()
        .timeout_global(Some(Duration::from_secs(timeout_s)))
        // 4xx/5xx are handled explicitly below so the reason always
        // carries the status code in a stable format.
        .http_status_as_error(false)
        .build()
        .into()
}

fn fetch_json(agent: &ureq::Agent, source: &HttpSource) -> Result<serde_json::Value, String> {
    let mut req = agent.get(&source.url);
    for (name, value) in &source.headers {
        req = req.header(name.as_str(), value.as_str());
    }
    let mut resp = req.call().map_err(short_error)?;

    let status = resp.status();
    if !status.is_success() {
        return Err(format!("http {status}"));
    }
    let bytes = resp
        .body_mut()
        .with_config()
        .limit(MAX_BODY_BYTES as u64)
        .read_to_vec()
        .map_err(short_error)?;
    serde_json::from_slice(&bytes).map_err(|e| format!("invalid json: {e}"))
}

/// One line of a ureq error; full chains are noise in the UI.
fn short_error(e: ureq::Error) -> String {
    let s = e.to_string();
    s.lines().next().unwrap_or("request failed").to_string()
}

/// Polls once and extracts every bound metric. Never panics, never
/// fabricates values: failures are reported, not filled in.
pub fn poll_once(
    agent: &ureq::Agent,
    source: &HttpSource,
    bindings: &[MetricBinding],
) -> PollOutcome {
    let fetched_at = unix_secs();
    let doc = match fetch_json(agent, source) {
        Ok(doc) => doc,
        Err(reason) => {
            return PollOutcome {
                source: source.id.clone(),
                fetched_at,
                samples: Vec::new(),
                failures: vec![MetricFailure {
                    metric: None,
                    reason,
                }],
            };
        }
    };

    let mut samples = Vec::new();
    let mut failures = Vec::new();
    for b in bindings {
        match resolve_path(&doc, &b.path) {
            Some(v) if (v as f32).is_finite() => samples.push(MetricSample {
                name: b.name.clone(),
                value: v as f32,
            }),
            _ => failures.push(MetricFailure {
                metric: Some(b.name.clone()),
                reason: format!("path '{}' missing or not a number", b.path),
            }),
        }
    }
    PollOutcome {
        source: source.id.clone(),
        fetched_at,
        samples,
        failures,
    }
}

/// Poll delay with exponential backoff on consecutive empty outcomes:
/// `interval * 2^n` (n capped at 5), capped at 300 s total.
pub fn backoff_delay(poll_interval_s: u64, consecutive_empty: u32) -> u64 {
    let factor = 2u64.saturating_pow(consecutive_empty.min(5));
    poll_interval_s.saturating_mul(factor).min(300)
}

/// Spawns a worker that polls `source` forever, sending each outcome to
/// `tx`. The worker exits when the receiver is dropped (app shutdown).
pub fn spawn_poller(
    source: HttpSource,
    bindings: Vec<MetricBinding>,
    tx: mpsc::Sender<PollOutcome>,
) -> thread::JoinHandle<()> {
    thread::Builder::new()
        .name(format!("aether-poll-{}", source.id))
        .spawn(move || {
            let agent = build_agent(source.timeout_s);
            let mut consecutive_empty = 0u32;
            loop {
                let outcome = poll_once(&agent, &source, &bindings);
                consecutive_empty = if outcome.is_empty() {
                    consecutive_empty.saturating_add(1)
                } else {
                    0
                };
                if tx.send(outcome).is_err() {
                    break; // main thread is gone
                }
                thread::sleep(Duration::from_secs(backoff_delay(
                    source.poll_interval_s,
                    consecutive_empty,
                )));
            }
        })
        .expect("spawn poller thread")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};
    use std::net::TcpListener;

    fn doc() -> serde_json::Value {
        serde_json::json!({
            "current": { "temperature_2m": 21.5, "ok": true, "label": "x" },
            "items": [ { "value": 1.0 }, { "value": 2.5 } ],
        })
    }

    #[test]
    fn resolve_path_objects_arrays_and_scalars() {
        let d = doc();
        assert_eq!(resolve_path(&d, "current.temperature_2m"), Some(21.5));
        assert_eq!(resolve_path(&d, "items.0.value"), Some(1.0));
        assert_eq!(resolve_path(&d, "items.1.value"), Some(2.5));
    }

    #[test]
    fn resolve_path_rejects_missing_and_non_numeric() {
        let d = doc();
        assert_eq!(resolve_path(&d, "current.missing"), None);
        assert_eq!(resolve_path(&d, "current.ok"), None); // bool
        assert_eq!(resolve_path(&d, "current.label"), None); // string
        assert_eq!(resolve_path(&d, "items.9.value"), None); // OOB
        assert_eq!(resolve_path(&d, "items.x.value"), None); // bad index
        assert_eq!(resolve_path(&d, "current.temperature_2m.deeper"), None);
        assert_eq!(resolve_path(&d, ""), None);
        assert_eq!(resolve_path(&d, "current..temperature_2m"), None);
    }

    #[test]
    fn backoff_delay_doubles_and_caps() {
        assert_eq!(backoff_delay(10, 0), 10);
        assert_eq!(backoff_delay(10, 1), 20);
        assert_eq!(backoff_delay(10, 2), 40);
        assert_eq!(backoff_delay(10, 5), 300); // capped, not 320
        assert_eq!(backoff_delay(10, 99), 300);
        assert_eq!(backoff_delay(0, 3), 0);
    }

    #[test]
    fn headers_from_pairs_validates() {
        let ok = headers_from_pairs(&[("Authorization".into(), "Bearer x".into())]);
        assert!(ok.is_ok());
        assert!(headers_from_pairs(&[("bad name".into(), "x".into())]).is_err());
        assert!(headers_from_pairs(&[("X-Ok".into(), "bad\nvalue".into())]).is_err());
    }

    /// Serves one canned HTTP response, then exits. Returns the base URL.
    fn mock_server(status: &str, body: Vec<u8>, delay_ms: u64) -> String {
        let status = status.to_string();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        thread::spawn(move || {
            if let Ok((mut stream, _)) = listener.accept() {
                let mut buf = [0u8; 4096];
                let _ = stream.read(&mut buf); // consume the request
                if delay_ms > 0 {
                    thread::sleep(Duration::from_millis(delay_ms));
                }
                let head = format!(
                    "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                );
                let _ = stream.write_all(head.as_bytes());
                let _ = stream.write_all(&body);
            }
        });
        format!("http://{addr}/metrics.json")
    }

    fn test_source(url: String, timeout_s: u64) -> HttpSource {
        HttpSource {
            id: "test".into(),
            name: "Test".into(),
            url,
            poll_interval_s: 60,
            timeout_s,
            headers: vec![],
        }
    }

    fn bindings() -> Vec<MetricBinding> {
        vec![
            MetricBinding::new("temperature", "current.temperature_2m"),
            MetricBinding::new("second", "items.1.value"),
        ]
    }

    #[test]
    fn poll_once_extracts_bound_metrics() {
        let url = mock_server("200 OK", br#"{"current":{"temperature_2m":21.5},"items":[{},{"value":2.5}]}"#.to_vec(), 0);
        let agent = build_agent(5);
        let out = poll_once(&agent, &test_source(url, 5), &bindings());

        assert_eq!(out.source, "test");
        assert_eq!(out.failures, vec![]);
        assert_eq!(
            out.samples,
            vec![
                MetricSample { name: "temperature".into(), value: 21.5 },
                MetricSample { name: "second".into(), value: 2.5 },
            ]
        );
    }

    #[test]
    fn poll_once_reports_partial_failure() {
        let url = mock_server("200 OK", br#"{"current":{"temperature_2m":21.5}}"#.to_vec(), 0);
        let agent = build_agent(5);
        let out = poll_once(&agent, &test_source(url, 5), &bindings());

        assert_eq!(out.samples.len(), 1);
        assert_eq!(out.failures.len(), 1);
        assert_eq!(out.failures[0].metric.as_deref(), Some("second"));
    }

    #[test]
    fn poll_once_reports_http_error() {
        let url = mock_server("500 Internal Server Error", b"boom".to_vec(), 0);
        let agent = build_agent(5);
        let out = poll_once(&agent, &test_source(url, 5), &bindings());

        assert!(out.samples.is_empty());
        assert_eq!(out.failures.len(), 1);
        assert_eq!(out.failures[0].metric, None);
        assert!(out.failures[0].reason.contains("500"));
    }

    #[test]
    fn poll_once_reports_malformed_json() {
        let url = mock_server("200 OK", b"not json{".to_vec(), 0);
        let agent = build_agent(5);
        let out = poll_once(&agent, &test_source(url, 5), &bindings());

        assert!(out.samples.is_empty());
        assert!(out.failures[0].reason.contains("invalid json"));
    }

    #[test]
    fn poll_once_reports_timeout() {
        let url = mock_server("200 OK", b"{}".to_vec(), 3000);
        let agent = build_agent(1);
        let out = poll_once(&agent, &test_source(url, 1), &bindings());

        assert!(out.samples.is_empty());
        assert_eq!(out.failures.len(), 1);
        assert_eq!(out.failures[0].metric, None);
    }

    #[test]
    fn poll_once_reports_unreachable() {
        // port 9 (discard) is near-certainly closed on loopback
        let agent = build_agent(2);
        let out = poll_once(
            &agent,
            &test_source("http://127.0.0.1:9/nope.json".into(), 2),
            &bindings(),
        );

        assert!(out.samples.is_empty());
        assert_eq!(out.failures.len(), 1);
    }
}
