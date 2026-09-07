//! A minimal sensor identity plus an open-ended list of metrics.
//! Nothing outside the data sources knows which metrics exist.

use crate::source::{MetricQuery, Reading, SourceId, SourceStatus, DEFAULT_STALE_AFTER_S};
use std::fmt;

/// Maximum number of metrics a single sensor can carry.
pub const MAX_METRICS: usize = 8;

/// Maximum stored length (excluding the C null terminator) of names/units.
/// The original C code used fixed char buffers, so strings were truncated
/// one byte early; the same limit is applied here for identical behavior.
pub const SENSOR_NAME_MAX: usize = 31;
pub const METRIC_NAME_MAX: usize = 31;
pub const METRIC_UNIT_MAX: usize = 15;

/// Truncates a string to at most `max` bytes without splitting UTF-8.
pub fn truncate_bytes(s: &str, max: usize) -> String {
    if s.len() <= max {
        return s.to_string();
    }
    let mut end = max;
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    s[..end].to_string()
}

/// A single named measurement of a sensor, e.g. ("temperature", "C", 22.5).
/// The value only changes through [`Metric::apply_reading`]; nothing here
/// fabricates data.
#[derive(Clone, Debug, PartialEq)]
pub struct Metric {
    pub name: String,
    pub unit: String,
    pub value: f32,
    /// Source feeding this metric; empty until bound (Phase 3 binds it
    /// from `config/sources.yaml`).
    pub source: SourceId,
    /// Query locating the value inside the source payload.
    pub query: MetricQuery,
    /// Liveness of this binding.
    pub status: SourceStatus,
    /// When the last good reading arrived, if any.
    pub last_ok: Option<u64>,
    /// Reason for the last failure, if any (cleared on success).
    pub last_error: Option<String>,
}

/// A sensor is an identity plus an open-ended list of metrics.
#[derive(Clone, Debug, PartialEq)]
pub struct SensorData {
    pub id: i32,
    pub name: String,
    pub metrics: Vec<Metric>,
}

/// A minimal sensor identity (kept for parity with the C `sensor` type).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Sensor {
    pub id: i32,
}

impl Sensor {
    pub fn new(id: i32) -> Self {
        Sensor { id }
    }
}

impl SensorData {
    pub fn new() -> Self {
        SensorData {
            id: 0,
            name: String::new(),
            metrics: Vec::new(),
        }
    }

    /// Adds a metric with the given name, unit and value.
    /// Returns false if the sensor is full or the name is missing/empty.
    pub fn add_metric(&mut self, name: &str, unit: Option<&str>, value: f32) -> bool {
        if name.is_empty() {
            return false;
        }
        if self.metrics.len() >= MAX_METRICS {
            return false;
        }
        self.metrics.push(Metric {
            name: truncate_bytes(name, METRIC_NAME_MAX),
            unit: truncate_bytes(unit.unwrap_or(""), METRIC_UNIT_MAX),
            value,
            source: SourceId::new(),
            query: MetricQuery::default(),
            status: SourceStatus::Offline,
            last_ok: None,
            last_error: None,
        });
        true
    }

    /// Returns the metric with the given name, if present.
    pub fn find_metric(&self, name: &str) -> Option<&Metric> {
        self.metrics.iter().find(|m| m.name == name)
    }

    pub fn find_metric_mut(&mut self, name: &str) -> Option<&mut Metric> {
        self.metrics.iter_mut().find(|m| m.name == name)
    }

    /// Applies a validated reading to the metric with a matching name.
    /// Returns false when no metric matches; per-metric validation (and
    /// error recording) happens in [`Metric::apply_reading`].
    pub fn apply_reading(&mut self, reading: &Reading) -> bool {
        let Some(m) = self.find_metric_mut(&reading.metric) else {
            return false;
        };
        m.apply_reading(reading)
    }
}

impl Metric {
    /// Binds this metric to a data source and query. Called from config
    /// loading in Phase 3; until then metrics stay unbound (`Offline`).
    pub fn bind(&mut self, source: SourceId, query: MetricQuery) {
        self.source = source;
        self.query = query;
    }

    /// Applies a validated reading addressed to this metric.
    /// Non-finite values are rejected and recorded as errors; the last
    /// good value is always kept. On success the metric goes `Online`
    /// and the error state is cleared.
    pub fn apply_reading(&mut self, reading: &Reading) -> bool {
        if reading.metric != self.name {
            return false;
        }
        if !reading.value.is_finite() {
            self.record_error("non-finite value");
            return false;
        }
        self.value = reading.value;
        self.last_ok = Some(reading.fetched_at);
        self.last_error = None;
        self.status = SourceStatus::Online;
        true
    }

    /// Records a poll failure without touching the last good value.
    pub fn record_error(&mut self, reason: impl Into<String>) {
        let reason = reason.into();
        self.last_error = Some(reason.clone());
        self.status = SourceStatus::Error(reason);
    }

    /// Ages an `Online` metric into `Stale` when its last good reading is
    /// older than `stale_after_s`. `Error` and `Offline` are left alone:
    /// they clear only on the next successful reading.
    pub fn refresh_status(&mut self, now: u64, stale_after_s: u64) {
        if self.status != SourceStatus::Online {
            return;
        }
        let stale = self
            .last_ok
            .map(|t| now.saturating_sub(t) > stale_after_s)
            .unwrap_or(true);
        if stale {
            self.status = SourceStatus::Stale;
        }
    }

    /// Ages with the default stale threshold.
    pub fn refresh(&mut self, now: u64) {
        self.refresh_status(now, DEFAULT_STALE_AFTER_S);
    }
}

impl Default for SensorData {
    fn default() -> Self {
        Self::new()
    }
}

impl fmt::Display for SensorData {
    /// Mirrors the C `sensorDataToString` format:
    /// `Sensor 7 | temperature(C):20 humidity(%):50`
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Sensor {} |", self.id)?;
        for m in &self.metrics {
            write!(f, " {}({}):{}", m.name, m.unit, fmt_g(m.value))?;
        }
        Ok(())
    }
}

/// Formats a float the way C's `%g` does for the value ranges used here:
/// shortest representation without trailing zeros.
pub fn fmt_g(v: f32) -> String {
    if v == v.trunc() && v.abs() < 1e9 {
        format!("{}", v.trunc() as i64)
    } else {
        format!("{}", v)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_default_sensor() -> SensorData {
        let mut d = SensorData::new();
        d.add_metric("temperature", Some("C"), 20.0);
        d.add_metric("humidity", Some("%"), 50.0);
        d
    }

    #[test]
    fn sensor_init() {
        let s = Sensor::new(42);
        assert_eq!(s.id, 42);
    }

    #[test]
    fn sensor_data_init() {
        let d = SensorData::new();
        assert_eq!(d.id, 0);
        assert!(d.metrics.is_empty());
    }

    #[test]
    fn add_metric_stores_name_unit_and_value() {
        let mut d = SensorData::new();
        assert!(d.add_metric("temperature", Some("C"), 22.5));
        assert_eq!(d.metrics.len(), 1);

        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.name, "temperature");
        assert_eq!(m.unit, "C");
        assert_eq!(m.value, 22.5);
    }

    #[test]
    fn add_metric_rejects_full_sensor() {
        let mut d = SensorData::new();
        for i in 0..MAX_METRICS {
            assert!(d.add_metric(&format!("m{i}"), Some(""), 1.0));
        }
        assert!(!d.add_metric("overflow", Some(""), 1.0));
        assert_eq!(d.metrics.len(), MAX_METRICS);
    }

    #[test]
    fn add_metric_rejects_empty_name() {
        let mut d = SensorData::new();
        assert!(!d.add_metric("", Some(""), 1.0));
        assert_eq!(d.metrics.len(), 0);
    }

    #[test]
    fn find_metric_missing_returns_none() {
        let mut d = SensorData::new();
        d.add_metric("a", Some(""), 1.0);
        assert!(d.find_metric("a").is_some());
        assert!(d.find_metric("b").is_none());
    }

    #[test]
    fn to_string_contains_sensor_id_and_metrics() {
        let mut d = make_default_sensor();
        d.id = 7;

        let s = d.to_string();
        assert!(s.contains("Sensor 7"));
        assert!(s.contains("temperature(C):20"));
        assert!(s.contains("humidity(%):50"));
    }

    #[test]
    fn truncate_bytes_never_splits_utf8() {
        assert_eq!(truncate_bytes("hello", 3), "hel");
        assert_eq!(truncate_bytes("héllo", 2), "h"); // é is 2 bytes
        assert_eq!(truncate_bytes("hi", 10), "hi");
    }

    #[test]
    fn new_metric_starts_unbound_and_offline() {
        let mut d = SensorData::new();
        d.add_metric("temperature", Some("C"), 20.0);

        let m = d.find_metric("temperature").unwrap();
        assert!(m.source.is_empty());
        assert_eq!(m.status, SourceStatus::Offline);
        assert_eq!(m.last_ok, None);
        assert_eq!(m.last_error, None);
    }

    #[test]
    fn bind_records_source_and_query() {
        let mut d = make_default_sensor();
        let m = d.find_metric_mut("temperature").unwrap();
        m.bind("weather_api".into(), MetricQuery::new("current.temperature"));

        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.source, "weather_api");
        assert_eq!(m.query.path, "current.temperature");
        // binding alone does not change liveness
        assert_eq!(m.status, SourceStatus::Offline);
    }

    #[test]
    fn apply_reading_updates_value_and_goes_online() {
        let mut d = make_default_sensor();

        let reading = Reading::new("weather_api".into(), "temperature", 23.5, 1_700_000_000);
        assert!(d.apply_reading(&reading));

        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.value, 23.5);
        assert_eq!(m.status, SourceStatus::Online);
        assert_eq!(m.last_ok, Some(1_700_000_000));
        assert_eq!(m.last_error, None);
        // untouched sibling keeps its value and stays offline
        let h = d.find_metric("humidity").unwrap();
        assert_eq!(h.value, 50.0);
        assert_eq!(h.status, SourceStatus::Offline);
    }

    #[test]
    fn apply_reading_rejects_unknown_metric() {
        let mut d = make_default_sensor();
        let reading = Reading::new("weather_api".into(), "pressure", 1013.0, 1_700_000_000);
        assert!(!d.apply_reading(&reading));
    }

    #[test]
    fn apply_reading_rejects_non_finite_and_keeps_last_good() {
        let mut d = make_default_sensor();
        assert!(d.apply_reading(&Reading::new("s".into(), "temperature", 23.5, 100)));

        assert!(!d.apply_reading(&Reading::new("s".into(), "temperature", f32::NAN, 200)));
        assert!(!d.apply_reading(&Reading::new("s".into(), "temperature", f32::INFINITY, 300)));

        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.value, 23.5); // last good value kept
        assert_eq!(m.last_ok, Some(100));
        assert!(matches!(m.status, SourceStatus::Error(_)));
        assert!(m.last_error.is_some());

        // a later good reading recovers and clears the error
        assert!(d.apply_reading(&Reading::new("s".into(), "temperature", 24.0, 400)));
        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.value, 24.0);
        assert_eq!(m.status, SourceStatus::Online);
        assert_eq!(m.last_error, None);
    }

    #[test]
    fn record_error_keeps_value_and_sets_reason() {
        let mut d = make_default_sensor();
        d.find_metric_mut("temperature")
            .unwrap()
            .record_error("connection refused");

        let m = d.find_metric("temperature").unwrap();
        assert_eq!(m.value, 20.0);
        assert_eq!(m.status, SourceStatus::Error("connection refused".into()));
        assert_eq!(m.last_error.as_deref(), Some("connection refused"));
    }

    #[test]
    fn refresh_ages_online_into_stale() {
        let mut d = make_default_sensor();
        assert!(d.apply_reading(&Reading::new("s".into(), "temperature", 23.5, 1000)));

        let m = d.find_metric_mut("temperature").unwrap();
        m.refresh_status(1000 + DEFAULT_STALE_AFTER_S, DEFAULT_STALE_AFTER_S);
        assert_eq!(d.find_metric("temperature").unwrap().status, SourceStatus::Online);

        let m = d.find_metric_mut("temperature").unwrap();
        m.refresh_status(1000 + DEFAULT_STALE_AFTER_S + 1, DEFAULT_STALE_AFTER_S);
        assert_eq!(d.find_metric("temperature").unwrap().status, SourceStatus::Stale);

        // stale recovers on the next good reading
        assert!(d.apply_reading(&Reading::new("s".into(), "temperature", 23.0, 2000)));
        assert_eq!(d.find_metric("temperature").unwrap().status, SourceStatus::Online);
    }

    #[test]
    fn refresh_leaves_error_and_offline_alone() {
        let mut d = make_default_sensor();

        let m = d.find_metric_mut("temperature").unwrap();
        m.refresh(u64::MAX); // never had a reading: stays offline
        assert_eq!(d.find_metric("temperature").unwrap().status, SourceStatus::Offline);

        let m = d.find_metric_mut("humidity").unwrap();
        m.record_error("timeout");
        m.refresh(u64::MAX); // errors clear only on success, not by aging
        assert!(matches!(
            d.find_metric("humidity").unwrap().status,
            SourceStatus::Error(_)
        ));
    }
}
