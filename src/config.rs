//! YAML configuration loading: sensor registry and persisted settings.

use crate::http::headers_from_pairs;
use crate::sensor::{truncate_bytes, SensorData, MAX_METRICS, SENSOR_NAME_MAX};
use crate::source::{HttpSource, MetricQuery};
use serde::Deserialize;
use std::collections::HashMap;
use std::fs;

pub const AETHER_SETTINGS_FILE: &str = "config/settings.yaml";
pub const AETHER_SOURCES_FILE: &str = "config/sources.yaml";

// Intermediate representation of one metric entry in the YAML file.
#[derive(Deserialize)]
struct MetricSpec {
    name: Option<String>,
    unit: Option<String>,
    value: Option<f32>,
    /// Id of the source feeding this metric (unbound when absent).
    source: Option<String>,
    /// Path locating the value inside the source payload.
    path: Option<String>,
}

// Intermediate representation of one sensor entry in the YAML file.
// Unknown keys are ignored (serde's default), mirroring the C parser's
// `skipNode` behavior.
#[derive(Deserialize)]
struct SensorSpec {
    id: Option<i32>,
    name: Option<String>,
    metrics: Option<Vec<MetricSpec>>,
}

#[derive(Deserialize)]
struct SensorRoot {
    sensors: Option<Vec<SensorSpec>>,
}

/// Loads the sensor registry from a YAML file of the form:
///
/// ```yaml
/// sensors:
///   - id: 1
///     name: temperature_sensor
///     metrics:
///       - name: temperature
///         unit: C
///         value: 22.5
/// ```
///
/// Returns an error when the file is missing, malformed, has no `sensors`
/// key, or yields no usable sensors. Sensors without an id are parsed and
/// dropped; metrics beyond [`MAX_METRICS`] are parsed and dropped.
pub fn load_sensor_config(file_name: &str) -> Result<Vec<SensorData>, String> {
    let text = fs::read_to_string(file_name)
        .map_err(|_| format!("cannot open {file_name}"))?;
    file_to_sensors(&text)
}

pub fn file_to_sensors(yaml: &str) -> Result<Vec<SensorData>, String> {
    let root: SensorRoot =
        serde_yaml::from_str(yaml).map_err(|e| format!("invalid yaml: {e}"))?;
    sensors_from_root(&root).map(|(sensors, _)| sensors)
}

/// Parses sensors, keeping each metric's optional source binding alongside
/// so [`load_registry`] can resolve it against the loaded sources.
fn sensors_from_root(root: &SensorRoot) -> Result<(Vec<SensorData>, Vec<SourceBinding>), String> {
    let specs = root.sensors.as_ref().ok_or("no sensors key")?;
    if specs.is_empty() {
        return Err("no sensors".into());
    }

    let mut sensors = Vec::new();
    // (sensor id, metric name, source id, path) for metrics naming a source
    let mut bindings = Vec::new();
    for spec in specs {
        // a sensor without an id is not usable
        let Some(id) = spec.id else { continue };
        let mut s = SensorData::new();
        s.id = id;
        s.name = truncate_bytes(spec.name.as_deref().unwrap_or(""), SENSOR_NAME_MAX);
        for metric in spec.metrics.as_deref().unwrap_or_default().iter().take(MAX_METRICS) {
            // metrics with a missing/empty name are rejected by add_metric
            let name = metric.name.as_deref().unwrap_or("");
            if !s.add_metric(
                name,
                metric.unit.as_deref(),
                metric.value.unwrap_or(0.0),
            ) {
                continue;
            }
            if let Some(source_id) = metric.source.as_deref() {
                let Some(path) = metric.path.as_deref().filter(|p| !p.is_empty()) else {
                    return Err(format!(
                        "metric '{name}' names source '{source_id}' but has no path"
                    ));
                };
                bindings.push(SourceBinding {
                    sensor_id: id,
                    metric: name.to_string(),
                    source: source_id.to_string(),
                    path: path.to_string(),
                });
            }
        }
        sensors.push(s);
    }

    if sensors.is_empty() {
        return Err("no usable sensors".into());
    }
    Ok((sensors, bindings))
}

// ---------------------------------------------------------------------------
// Sources
// ---------------------------------------------------------------------------

/// One metric's binding to a source, resolved against loaded sources by
/// [`load_registry`].
struct SourceBinding {
    sensor_id: i32,
    metric: String,
    source: String,
    path: String,
}

#[derive(Deserialize)]
struct SourceSpec {
    id: Option<String>,
    name: Option<String>,
    url: Option<String>,
    poll_interval_s: Option<u64>,
    timeout_s: Option<u64>,
    headers: Option<HashMap<String, String>>,
}

#[derive(Deserialize)]
struct SourceRoot {
    sources: Option<Vec<SourceSpec>>,
}

/// Loads data sources from a YAML file of the form:
///
/// ```yaml
/// sources:
///   - id: weather_api
///     name: Weather API
///     url: https://example.com/metrics.json
///     poll_interval_s: 10
///     timeout_s: 5
///     headers:
///       Authorization: Bearer ${TOKEN}
/// ```
///
/// `poll_interval_s` defaults to 60 and `timeout_s` to 10. Every source is
/// validated (id, http(s) URL, positive intervals, well-formed headers)
/// and duplicate ids are rejected.
pub fn load_sources(file_name: &str) -> Result<Vec<HttpSource>, String> {
    let text = fs::read_to_string(file_name)
        .map_err(|_| format!("cannot open {file_name}"))?;
    sources_from_str(&text)
}

pub fn sources_from_str(yaml: &str) -> Result<Vec<HttpSource>, String> {
    let root: SourceRoot =
        serde_yaml::from_str(yaml).map_err(|e| format!("invalid yaml: {e}"))?;
    let specs = root.sources.ok_or("no sources key")?;

    let mut sources = Vec::new();
    for spec in specs {
        let id = spec.id.unwrap_or_default();
        let source = HttpSource {
            id,
            name: spec.name.unwrap_or_default(),
            url: spec.url.unwrap_or_default(),
            poll_interval_s: spec.poll_interval_s.unwrap_or(60),
            timeout_s: spec.timeout_s.unwrap_or(10),
            headers: spec
                .headers
                .unwrap_or_default()
                .into_iter()
                .collect(),
        };
        source.validate()?;
        headers_from_pairs(&source.headers)?;
        if sources.iter().any(|s: &HttpSource| s.id == source.id) {
            return Err(format!("duplicate source id '{}'", source.id));
        }
        sources.push(source);
    }
    Ok(sources)
}

/// Like [`load_sources`], but a missing file means "no sources" rather
/// than an error, so seed-only setups keep working. Malformed files are
/// still errors.
pub fn load_sources_or_empty(file_name: &str) -> Result<Vec<HttpSource>, String> {
    match fs::read_to_string(file_name) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(_) => Err(format!("cannot open {file_name}")),
        Ok(text) => sources_from_str(&text),
    }
}

/// Loads the sensor registry and binds metrics to their sources.
/// A metric naming an unknown source, or naming a source without a path,
/// is a loud error: silent misconfiguration would show stale seeds as if
/// they were live. Metrics without a `source` stay unbound (`Offline`)
/// and keep their configured `value` as the initial display value.
pub fn load_registry(
    sensors_file: &str,
    sources_file: &str,
) -> Result<(Vec<SensorData>, Vec<HttpSource>), String> {
    let sources = load_sources_or_empty(sources_file)?;
    let text = fs::read_to_string(sensors_file)
        .map_err(|_| format!("cannot open {sensors_file}"))?;
    let root: SensorRoot =
        serde_yaml::from_str(&text).map_err(|e| format!("invalid yaml: {e}"))?;
    let (mut sensors, bindings) = sensors_from_root(&root)?;

    for binding in bindings {
        if !sources.iter().any(|src| src.id == binding.source) {
            return Err(format!(
                "metric '{}' references unknown source '{}'",
                binding.metric, binding.source
            ));
        }
        let sensor = sensors
            .iter_mut()
            .find(|s| s.id == binding.sensor_id)
            .expect("binding names a sensor that was just parsed");
        if let Some(m) = sensor.find_metric_mut(&binding.metric) {
            m.bind(binding.source, MetricQuery::new(binding.path));
        }
    }
    Ok((sensors, sources))
}


#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Settings {
    pub theme: i32,
    pub show_sparklines: bool,
    pub animate_values: bool,
    pub show_indicators: bool,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            theme: 0,
            show_sparklines: true,
            animate_values: true,
            show_indicators: true,
        }
    }
}

/// Reads a scalar that must be a strict boolean: `true`/`1` or `false`/`0`.
/// YAML 1.1 spellings like `yes`/`no` are rejected, mirroring the C parser.
fn read_strict_bool(value: &serde_yaml::Value) -> Result<bool, String> {
    match value {
        serde_yaml::Value::Bool(b) => Ok(*b),
        serde_yaml::Value::Number(n) if n.as_u64() == Some(1) => Ok(true),
        serde_yaml::Value::Number(n) if n.as_u64() == Some(0) => Ok(false),
        serde_yaml::Value::String(s) => match s.as_str() {
            "true" | "1" => Ok(true),
            "false" | "0" => Ok(false),
            _ => Err(format!("not a recognized boolean: {s}")),
        },
        _ => Err("not a recognized boolean".into()),
    }
}

/// Loads settings from a YAML mapping. Unknown keys are tolerated; missing
/// keys keep their defaults. Returns an error when the file is missing or
/// malformed (the caller then falls back to defaults).
pub fn load_settings(file_name: &str) -> Result<Settings, String> {
    let text = fs::read_to_string(file_name)
        .map_err(|_| format!("cannot open {file_name}"))?;
    settings_from_str(&text)
}

pub fn settings_from_str(yaml: &str) -> Result<Settings, String> {
    // start from defaults so missing keys fall back gracefully
    let mut out = Settings::default();

    let value: serde_yaml::Value =
        serde_yaml::from_str(yaml).map_err(|e| format!("invalid yaml: {e}"))?;
    let mapping = value.as_mapping().ok_or("not a mapping")?;

    for (key, val) in mapping {
        let key = key.as_str().unwrap_or("");
        match key {
            "theme" => {
                out.theme = val
                    .as_i64()
                    .map(|v| v as i32)
                    .or_else(|| val.as_str().and_then(|s| s.parse().ok()))
                    .ok_or("invalid theme value")?;
            }
            "trend_lines" => out.show_sparklines = read_strict_bool(val)?,
            "animated_values" => out.animate_values = read_strict_bool(val)?,
            "change_indicators" => out.show_indicators = read_strict_bool(val)?,
            _ => {} // tolerate unknown keys
        }
    }
    Ok(out)
}

/// Saves settings as a YAML mapping with the same keys the C emitter wrote.
pub fn save_settings(file_name: &str, s: &Settings) -> Result<(), String> {
    let content = format!(
        "theme: {}\ntrend_lines: {}\nanimated_values: {}\nchange_indicators: {}\n",
        s.theme, s.show_sparklines, s.animate_values, s.show_indicators
    );
    fs::write(file_name, content)
        .map_err(|e| format!("cannot write {file_name}: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sensor::SENSOR_NAME_MAX;

    fn value_of(s: &SensorData, name: &str) -> f32 {
        s.find_metric(name).unwrap().value
    }

    const SAMPLE_YAML: &str = r#"
sensors:
  - id: 1
    name: temperature_sensor
    metrics:
      - name: temperature
        unit: C
        value: 22.5
      - name: humidity
        unit: "%"
        value: 45.0
  - id: 2
    name: barometric_sensor
    metrics:
      - name: pressure
        unit: hPa
        value: 1013.25
  - id: 3
    name: power_sensor
    metrics:
      - name: voltage
        unit: V
        value: 12.0
      - name: current
        unit: A
        value: 3.5
  - id: 4
    name: audio_sensor
    metrics:
      - name: loudness
        unit: dB
        value: 65.0
  - id: 5
    name: motion_sensor
    metrics:
      - name: acceleration
        unit: m/s2
        value: 9.81
      - name: frequency
        unit: Hz
        value: 50.0
"#;

    #[test]
    fn file_to_sensors_parses_sample() {
        let sensors = file_to_sensors(SAMPLE_YAML).unwrap();
        assert_eq!(sensors.len(), 5);

        assert_eq!(sensors[0].id, 1);
        assert_eq!(sensors[0].name, "temperature_sensor");
        assert_eq!(value_of(&sensors[0], "temperature"), 22.5);
        assert_eq!(value_of(&sensors[0], "humidity"), 45.0);

        let humidity = sensors[0].find_metric("humidity").unwrap();
        assert_eq!(humidity.unit, "%");

        let pressure = sensors[1].find_metric("pressure").unwrap();
        assert_eq!(pressure.value, 1013.25);
        assert_eq!(pressure.unit, "hPa");

        assert_eq!(sensors[2].id, 3);
        assert_eq!(value_of(&sensors[2], "voltage"), 12.0);
        assert_eq!(value_of(&sensors[2], "current"), 3.5);

        assert_eq!(sensors[4].id, 5);
        assert_eq!(value_of(&sensors[4], "acceleration"), 9.81);
        assert_eq!(value_of(&sensors[4], "frequency"), 50.0);
    }

    #[test]
    fn many_sensors_grow_registry() {
        // The old parser silently dropped sensors past a hard cap (32).
        // Generate 40 and make sure every one of them is loaded.
        let mut yaml = String::from("sensors:\n");
        for i in 1..=40 {
            yaml.push_str(&format!(
                "  - id: {i}\n    name: sensor_{i}\n    metrics:\n      - name: value\n        unit: u\n        value: {}\n",
                i * 10
            ));
        }

        let sensors = file_to_sensors(&yaml).unwrap();
        assert_eq!(sensors.len(), 40);
        assert_eq!(sensors[0].id, 1);
        assert_eq!(value_of(&sensors[0], "value"), 10.0);
        assert_eq!(sensors[39].id, 40);
        assert_eq!(value_of(&sensors[39], "value"), 400.0);
    }

    #[test]
    fn sensors_without_id_are_skipped() {
        let yaml = r#"
sensors:
  - name: no_id_here
  - id: 7
    name: valid
"#;
        let sensors = file_to_sensors(yaml).unwrap();
        assert_eq!(sensors.len(), 1);
        assert_eq!(sensors[0].id, 7);
    }

    #[test]
    fn sensor_without_metrics_is_accepted() {
        let yaml = "sensors:\n  - id: 1\n    name: bare_sensor\n";
        let sensors = file_to_sensors(yaml).unwrap();
        assert_eq!(sensors.len(), 1);
        assert!(sensors[0].metrics.is_empty());
    }

    #[test]
    fn long_names_are_truncated_safely() {
        let yaml = "sensors:\n  - id: 1\n    name: a_very_long_sensor_name_well_past_the_limit_for_testing\n";
        let sensors = file_to_sensors(yaml).unwrap();
        assert_eq!(sensors.len(), 1);
        assert_eq!(sensors[0].name.len(), SENSOR_NAME_MAX);
    }

    #[test]
    fn unknown_keys_are_ignored() {
        let yaml = r#"
version: 2
sensors:
  - id: 1
    name: weird
    location: basement
    tags: [a, b]
    metrics:
      - name: v
        unit: u
        value: 1
        calibration: 0.98
"#;
        let sensors = file_to_sensors(yaml).unwrap();
        assert_eq!(sensors.len(), 1);
        assert_eq!(value_of(&sensors[0], "v"), 1.0);
        assert!(sensors[0].find_metric("calibration").is_none());
    }

    #[test]
    fn malformed_yaml_fails_cleanly() {
        let yaml = "sensors:\n  - id: %%%not valid yaml at all[[[\n";
        assert!(file_to_sensors(yaml).is_err());
    }

    #[test]
    fn header_only_yields_no_sensors() {
        assert!(file_to_sensors("sensors:\n").is_err());
    }

    #[test]
    fn load_sensor_config_missing_file() {
        assert!(load_sensor_config("config/does_not_exist.yaml").is_err());
    }

    #[test]
    fn load_sensor_config_from_real_file() {
        let sensors = load_sensor_config("config/sensors.yaml").unwrap();
        assert_eq!(sensors.len(), 5);
        assert_eq!(sensors[0].id, 1);
    }

    const SOURCES_YAML: &str = r#"
sources:
  - id: weather_api
    name: Weather API
    url: https://example.com/metrics.json
    poll_interval_s: 10
    timeout_s: 5
    headers:
      Authorization: Bearer TOKEN
  - id: minimal
    url: http://localhost:8080/m.json
"#;

    #[test]
    fn sources_parse_with_defaults() {
        let sources = sources_from_str(SOURCES_YAML).unwrap();
        assert_eq!(sources.len(), 2);

        assert_eq!(sources[0].id, "weather_api");
        assert_eq!(sources[0].poll_interval_s, 10);
        assert_eq!(sources[0].timeout_s, 5);
        assert_eq!(
            sources[0].headers,
            vec![("Authorization".to_string(), "Bearer TOKEN".to_string())]
        );

        // absent intervals and headers fall back to defaults
        assert_eq!(sources[1].poll_interval_s, 60);
        assert_eq!(sources[1].timeout_s, 10);
        assert!(sources[1].headers.is_empty());
    }

    #[test]
    fn sources_reject_bad_entries() {
        // missing url
        assert!(sources_from_str("sources:\n  - id: x\n").is_err());
        // non-http url
        assert!(sources_from_str(
            "sources:\n  - id: x\n    url: ftp://example.com/m\n"
        )
        .is_err());
        // zero interval
        assert!(sources_from_str(
            "sources:\n  - id: x\n    url: http://example.com/m\n    poll_interval_s: 0\n"
        )
        .is_err());
        // duplicate ids
        assert!(sources_from_str(
            "sources:\n  - id: x\n    url: http://a.example/m\n  - id: x\n    url: http://b.example/m\n"
        )
        .is_err());
        // invalid header
        assert!(sources_from_str(
            "sources:\n  - id: x\n    url: http://example.com/m\n    headers:\n      'bad name': v\n"
        )
        .is_err());
        // missing key and garbage
        assert!(sources_from_str("other: 1\n").is_err());
        assert!(sources_from_str("sources:\n  - id: %%%\n").is_err());
    }

    #[test]
    fn load_sources_missing_file_fails() {
        assert!(load_sources("config/does_not_exist.yaml").is_err());
    }

    #[test]
    fn load_sources_or_empty_tolerates_missing_file() {
        let sources = load_sources_or_empty("config/does_not_exist.yaml").unwrap();
        assert!(sources.is_empty());
    }

    const REGISTRY_YAML: &str = r#"
sensors:
  - id: 1
    name: weather_station
    metrics:
      - name: temperature
        unit: C
        value: 20.0
        source: weather_api
        path: current.temperature_2m
      - name: note
        unit: ""
        value: 1.0
"#;

    fn write_temp(name: &str, content: &str) -> String {
        let path = std::env::temp_dir().join(name);
        std::fs::write(&path, content).unwrap();
        path.to_str().unwrap().to_string()
    }

    #[test]
    fn load_registry_binds_metrics_to_sources() {
        let sensors_path = write_temp("aether_registry_sensors.yaml", REGISTRY_YAML);
        let sources_path = write_temp("aether_registry_sources.yaml", SOURCES_YAML);

        let (sensors, sources) = load_registry(&sensors_path, &sources_path).unwrap();
        assert_eq!(sources.len(), 2);
        assert_eq!(sensors.len(), 1);

        let t = sensors[0].find_metric("temperature").unwrap();
        assert_eq!(t.source, "weather_api");
        assert_eq!(t.query.path, "current.temperature_2m");
        assert_eq!(t.value, 20.0); // seed kept as initial display value

        // unbound metric stays offline with its seed
        let n = sensors[0].find_metric("note").unwrap();
        assert!(n.source.is_empty());
        assert_eq!(n.status, crate::source::SourceStatus::Offline);
    }

    #[test]
    fn load_registry_rejects_unknown_source() {
        let sensors = REGISTRY_YAML.replace("weather_api", "nope");
        let sensors_path = write_temp("aether_registry_bad_src.yaml", &sensors);
        let sources_path = write_temp("aether_registry_bad_src_src.yaml", SOURCES_YAML);

        let err = load_registry(&sensors_path, &sources_path).unwrap_err();
        assert!(err.contains("unknown source"), "unexpected: {err}");
    }

    #[test]
    fn load_registry_rejects_source_without_path() {
        let sensors = REGISTRY_YAML.replace("path: current.temperature_2m", "path: ''");
        let sensors_path = write_temp("aether_registry_no_path.yaml", &sensors);
        let sources_path = write_temp("aether_registry_no_path_src.yaml", SOURCES_YAML);

        let err = load_registry(&sensors_path, &sources_path).unwrap_err();
        assert!(err.contains("no path"), "unexpected: {err}");
    }

    #[test]
    fn load_registry_missing_sources_file_means_unresolvable() {
        // no sources file: metrics naming a source cannot resolve
        let sensors_path = write_temp("aether_registry_nosrc.yaml", REGISTRY_YAML);
        let err = load_registry(&sensors_path, "config/does_not_exist.yaml").unwrap_err();
        assert!(err.contains("unknown source"), "unexpected: {err}");
    }

    #[test]
    fn load_registry_seed_only_when_nothing_bound() {
        // metrics without a `source` load fine with no sources file
        let sensors_path = write_temp(
            "aether_registry_seed.yaml",
            "sensors:\n  - id: 1\n    name: bare\n    metrics:\n      - name: v\n        value: 3.0\n",
        );
        let (sensors, sources) =
            load_registry(&sensors_path, "config/does_not_exist.yaml").unwrap();
        assert!(sources.is_empty());
        assert_eq!(sensors[0].find_metric("v").unwrap().value, 3.0);
    }

    #[test]
    fn load_settings_missing_file_returns_err() {
        assert!(load_settings("settings_test_missing.yaml").is_err());
    }

    #[test]
    fn settings_roundtrip_preserves_all_fields() {
        for theme in 0..=4i32 {
            for bits in 0..8u8 {
                let s = Settings {
                    theme,
                    show_sparklines: bits & 1 != 0,
                    animate_values: bits & 2 != 0,
                    show_indicators: bits & 4 != 0,
                };
                let yaml = {
                    let path = std::env::temp_dir().join("aether_settings_roundtrip.yaml");
                    save_settings(path.to_str().unwrap(), &s).unwrap();
                    std::fs::read_to_string(&path).unwrap()
                };
                let out = settings_from_str(&yaml).unwrap();
                assert_eq!(out.theme, s.theme);
                assert_eq!(out.show_sparklines, s.show_sparklines);
                assert_eq!(out.animate_values, s.animate_values);
                assert_eq!(out.show_indicators, s.show_indicators);
            }
        }
    }

    #[test]
    fn backward_compat_theme_only() {
        let out = settings_from_str("theme: 4\n").unwrap();
        assert_eq!(out.theme, 4);
        assert!(out.show_sparklines);
        assert!(out.animate_values);
        assert!(out.show_indicators);
    }

    #[test]
    fn tolerates_unknown_keys() {
        let yaml = "theme: 1\nfoo: bar\nanimated_values: false\nnested:\n  a: 1\n  b: 2\n";
        let out = settings_from_str(yaml).unwrap();
        assert_eq!(out.theme, 1);
        assert!(out.show_sparklines); // unknown keys ignored, defaults kept
        assert!(!out.animate_values);
        assert!(out.show_indicators);
    }

    #[test]
    fn read_bool_accepts_1_and_0() {
        let yaml = "theme: 0\nanimated_values: 0\nchange_indicators: 1\n";
        let out = settings_from_str(yaml).unwrap();
        assert!(!out.animate_values);
        assert!(out.show_indicators);
    }

    #[test]
    fn invalid_bool_value_fails() {
        let yaml = "theme: 0\ntrend_lines: yes\n";
        assert!(settings_from_str(yaml).is_err());
    }

    #[test]
    fn corrupt_yaml_fails() {
        assert!(settings_from_str("just a scalar, not a mapping\n").is_err());
    }

    #[test]
    fn save_unwritable_path_returns_err() {
        let s = Settings::default();
        assert!(save_settings("/no_such_dir_x7y9/settings.yaml", &s).is_err());
    }
}
