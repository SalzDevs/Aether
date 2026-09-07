use aether::config::{load_registry, AETHER_SOURCES_FILE};
use aether::dashboard::{Dashboard, FrameInput};
use aether::history::SensorHistory;
use aether::http::{spawn_poller, MetricBinding, PollOutcome};
use aether::sensor::SensorData;
use aether::source::{unix_secs, Reading};
use raylib::prelude::*;
use std::sync::mpsc;

/// One reading history per sensor, seeded with the config snapshot until
/// live HTTP readings arrive.
const HISTORY_CAPACITY: usize = 64;

/// Applies one poll outcome: samples update their metrics (and push a new
/// history entry per touched sensor), failures mark metrics without ever
/// fabricating values.
fn apply_outcome(
    sensors: &mut [SensorData],
    histories: &mut [SensorHistory],
    outcome: &PollOutcome,
) {
    debug_assert_eq!(sensors.len(), histories.len());
    for (sensor, history) in sensors.iter_mut().zip(histories.iter_mut()) {
        let mut touched = false;
        for sample in &outcome.samples {
            let Some(m) = sensor
                .metrics
                .iter_mut()
                .find(|m| m.source == outcome.source && m.name == sample.name)
            else {
                continue;
            };
            let reading = Reading::new(
                outcome.source.clone(),
                sample.name.clone(),
                sample.value,
                outcome.fetched_at,
            );
            if m.apply_reading(&reading) {
                touched = true;
            }
        }
        for failure in &outcome.failures {
            match &failure.metric {
                // source-wide failure: every metric bound to this source
                None => {
                    for m in sensor
                        .metrics
                        .iter_mut()
                        .filter(|m| m.source == outcome.source)
                    {
                        m.record_error(failure.reason.clone());
                    }
                }
                // one bad path: only that metric
                Some(name) => {
                    if let Some(m) = sensor
                        .metrics
                        .iter_mut()
                        .find(|m| m.source == outcome.source && m.name == *name)
                    {
                        m.record_error(failure.reason.clone());
                    }
                }
            }
        }
        if touched {
            history.push(sensor.clone());
        }
    }
}

fn main() {
    const INITIAL_WIDTH: i32 = 800;
    const INITIAL_HEIGHT: i32 = 450;

    let (mut rl, thread) = init()
        .width(INITIAL_WIDTH)
        .height(INITIAL_HEIGHT)
        .title("Aether")
        .resizable()
        .build();

    // Window icon: prefer the working directory, fall back to the
    // application directory (mirrors main.c).
    let icon_path = if std::path::Path::new("logo.png").exists() {
        "logo.png".to_string()
    } else {
        format!("{}logo.png", rl.application_directory())
    };
    if let Ok(icon) = Image::load_image(&icon_path) {
        rl.set_window_icon(&icon);
    }

    rl.set_window_min_size(480, 320);
    rl.set_target_fps(60);

    // Load the registry and bind metrics to their sources. A missing
    // sources file means seed-only mode; a malformed one is fatal.
    let (mut sensors, sources) = match load_registry("config/sensors.yaml", AETHER_SOURCES_FILE) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("AETHER: {e}");
            return;
        }
    };

    let mut dashboard = Dashboard::new(&thread, &mut rl, &sensors);

    // One reading history per sensor, seeded with the config snapshot
    let mut histories: Vec<SensorHistory> = sensors
        .iter()
        .map(|s| {
            let mut h = SensorHistory::new(HISTORY_CAPACITY);
            h.push(s.clone());
            h
        })
        .collect();

    // One poll worker per source with at least one bound metric. Workers
    // push outcomes over a channel; the UI thread below applies them, so
    // slow or dead endpoints can never freeze rendering.
    let (tx, rx) = mpsc::channel::<PollOutcome>();
    for source in &sources {
        let bindings: Vec<MetricBinding> = sensors
            .iter()
            .flat_map(|s| s.metrics.iter())
            .filter(|m| m.source == source.id && !m.query.path.is_empty())
            .map(|m| MetricBinding::new(m.name.clone(), m.query.path.clone()))
            .collect();
        if bindings.is_empty() {
            eprintln!("AETHER: source '{}' has no bound metrics, not polling", source.id);
            continue;
        }
        spawn_poller(source.clone(), bindings, tx.clone());
    }
    drop(tx);

    while !rl.window_should_close() {
        // Drain every outcome produced since the last frame.
        while let Ok(outcome) = rx.try_recv() {
            apply_outcome(&mut sensors, &mut histories, &outcome);
        }
        // Age Online metrics into Stale when their source goes quiet.
        let now = unix_secs();
        for sensor in &mut sensors {
            for metric in &mut sensor.metrics {
                metric.refresh(now);
            }
        }

        let (screen_w, screen_h) = (rl.get_screen_width(), rl.get_screen_height());
        let input = FrameInput::gather(&rl);

        let mut d = rl.begin_drawing(&thread);
        dashboard.draw(&mut d, &sensors, &histories, screen_w, screen_h, &input);
    }
}
