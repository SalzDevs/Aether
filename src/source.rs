//! Data-source abstraction: where metric values come from.
//!
//! The UI never fabricates values. Every value arrives as a validated
//! [`Reading`] produced by a data source (Phase 3 resolves sources over
//! HTTP); until then a metric keeps its last good value and reports its
//! [`SourceStatus`].

use std::time::{SystemTime, UNIX_EPOCH};

/// Identifies one configured data source, e.g. `"weather_api"`.
pub type SourceId = String;

/// After how many seconds without a fresh reading an `Online` metric is
/// considered stale.
pub const DEFAULT_STALE_AFTER_S: u64 = 30;

/// Liveness of one metric binding.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SourceStatus {
    /// Fresh readings are arriving on schedule.
    Online,
    /// No fresh reading within the stale threshold; the last good value
    /// is kept and shown as stale.
    Stale,
    /// No good reading has ever arrived and no error is recorded.
    Offline,
    /// The last poll failed; carries a short human-readable reason.
    Error(String),
}

/// How to locate one metric value inside a source payload.
/// Phase 3 resolves this against JSON using dot-separated object paths
/// with optional numeric array indexes (e.g. `current.temperature`).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct MetricQuery {
    pub path: String,
}

impl MetricQuery {
    pub fn new(path: impl Into<String>) -> Self {
        MetricQuery { path: path.into() }
    }
}

/// One validated measurement from a data source.
#[derive(Clone, Debug, PartialEq)]
pub struct Reading {
    pub source: SourceId,
    pub metric: String,
    pub value: f32,
    pub fetched_at: u64,
}

impl Reading {
    pub fn new(source: SourceId, metric: impl Into<String>, value: f32, fetched_at: u64) -> Self {
        Reading {
            source,
            metric: metric.into(),
            value,
            fetched_at,
        }
    }
}

/// A remote HTTP endpoint polled for metric values.
/// Parsing from `config/sources.yaml` arrives in Phase 3.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HttpSource {
    pub id: SourceId,
    pub name: String,
    pub url: String,
    pub poll_interval_s: u64,
    pub timeout_s: u64,
    pub headers: Vec<(String, String)>,
}

impl HttpSource {
    /// Minimal validation: an id, an http(s) URL and a non-zero poll
    /// interval are required. Returns a reason when invalid.
    pub fn validate(&self) -> Result<(), String> {
        if self.id.trim().is_empty() {
            return Err("source id must not be empty".into());
        }
        if !(self.url.starts_with("http://") || self.url.starts_with("https://")) {
            return Err(format!("source '{}' has an invalid url", self.id));
        }
        if self.poll_interval_s == 0 {
            return Err(format!("source '{}' needs poll_interval_s > 0", self.id));
        }
        if self.timeout_s == 0 {
            return Err(format!("source '{}' needs timeout_s > 0", self.id));
        }
        Ok(())
    }
}

/// Whole seconds since the Unix epoch.
pub fn unix_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validate_accepts_well_formed_source() {
        let s = HttpSource {
            id: "weather_api".into(),
            name: "Weather API".into(),
            url: "https://example.com/metrics.json".into(),
            poll_interval_s: 10,
            timeout_s: 5,
            headers: vec![],
        };
        assert!(s.validate().is_ok());
    }

    #[test]
    fn validate_rejects_bad_sources() {
        let base = HttpSource {
            id: "s".into(),
            name: "S".into(),
            url: "https://example.com/m.json".into(),
            poll_interval_s: 10,
            timeout_s: 5,
            headers: vec![],
        };

        let mut bad = base.clone();
        bad.id = "  ".into();
        assert!(bad.validate().is_err());

        let mut bad = base.clone();
        bad.url = "ftp://example.com/m.json".into();
        assert!(bad.validate().is_err());

        let mut bad = base.clone();
        bad.poll_interval_s = 0;
        assert!(bad.validate().is_err());

        let mut bad = base.clone();
        bad.timeout_s = 0;
        assert!(bad.validate().is_err());
    }

    #[test]
    fn unix_secs_is_plausible() {
        // must be past 2020-01-01 and not absurdly far in the future
        let now = unix_secs();
        assert!(now > 1_577_836_800);
    }
}
