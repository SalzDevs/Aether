# Aether
<p align="center">
  <img src="logo.png" width="180" alt="logo">
</p>

[![Aether CI](https://github.com/SalzDevs/Aether/actions/workflows/ci.yml/badge.svg)](https://github.com/SalzDevs/Aether/actions/workflows/ci.yml)

Aether is a small Rust application that displays sensor readings from configured HTTP data sources in a real-time Raylib dashboard.

<p align="center">
  <img src="docs/screenshot.png" width="720" alt="Aether dashboard">
</p>

## Features

- Load any number of sensors from a YAML config, each with an arbitrary
  list of named metrics carrying units (`temperature (C)`, `pressure (hPa)`, ...)
- Adaptive card grid: each metric renders as a chip with its value,
  sparkline, and up/down change indicator
- Card detail view with large trend lines and min/avg/max stats per metric
- Tabbed navigation: a tab holds as many cards as fit the window;
  overflow goes to numbered tabs (`1 2 ... N`), clickable and bound to
  `Alt/Cmd + 1..9`
- Settings modal to toggle trend lines, value animation, and change
  indicators at runtime
- Fixed-slot task scheduler decoupled from data handling
- Bounded per-sensor reading history (ring buffers)
- Unit tests for configuration, history, scheduler, sensor, and
  dashboard layout modules

## Demo

<p align="center">
  <img src="docs/demo.gif" width="720" alt="Aether demo">
</p>

## Requirements

- Rust toolchain ([rustup](https://rustup.io))

Raylib and serde-yaml are pulled in automatically by Cargo. On Linux the
raylib build additionally needs the X11/OpenGL development headers, e.g.:

```sh
sudo apt-get install cmake libx11-dev libxrandr-dev libxi-dev \
  libxcursor-dev libxinerama-dev libgl1-mesa-dev libglu1-mesa-dev \
  libasound2-dev
```

macOS needs nothing beyond the Xcode command-line tools.

## Build and run

Build the application:

```sh
cargo build --release
```

Run it:

```sh
cargo run
```

## Run tests

Build and run all unit tests:

```sh
cargo test
```

The test suite covers:

- sensor initialization and metric storage;
- reading history ordering, oldest-entry eviction, and metric statistics;
- task scheduling;
- YAML configuration loading, including malformed input, unknown keys,
  missing ids, and growing registries;
- dashboard layout math: tab capacity, pagination limits, and range mapping.

## Configuration

Sensor data is loaded from:

```text
config/sensors.yaml
```

Example:

```yaml
sensors:
  - id: 1
    name: temperature_sensor
    metrics:
      - name: temperature
        unit: C
        value: 22.5
      - name: humidity
        unit: "%"
        value: 45
```

Each sensor requires:

| Field | Description |
| --- | --- |
| `id` | Unique numeric sensor identifier |
| `name` | Readable sensor name |
| `metrics` | List of metrics, each with `name`, `unit` and `value` |

Note: a `%` unit must be quoted (`"%"`) because YAML reserves the percent sign.

## Data sources

Live values come from HTTP endpoints declared in:

```text
config/sources.yaml
```

Example:

```yaml
sources:
  - id: weather_api
    name: Weather API
    url: https://example.com/metrics.json
    poll_interval_s: 10
    timeout_s: 5
    headers:
      Authorization: Bearer TOKEN
```

Metrics opt into live polling from `config/sensors.yaml`:

```yaml
metrics:
  - name: temperature
    unit: C
    value: 22.5          # initial display value until live data arrives
    source: weather_api  # id from sources.yaml
    path: current.temperature_2m  # dot-separated JSON path
```

Each source is polled on a background thread, so slow or unreachable
endpoints never freeze the dashboard. Metrics without a `source` keep
their configured `value` statically.


## Controls

| Input | Action |
| --- | --- |
| Click the cogwheel (top right) | Open/close the settings modal |
| Click a card | Open that sensor's detail view |
| Click a numbered tab (bottom) | Jump to that tab |
| `Alt/Cmd` + `1..9` | Jump directly to tab N |
| `←` / `→` | Previous / next tab |
| `Esc` | Close the detail view or settings modal |

## Project structure

```text
.
├── assets/fonts/    Bundled font (JetBrains Mono, SIL OFL)
├── config/          Sensor configuration YAML
├── docs/            Screenshots and demo media
├── src/config.rs    YAML config parsing (sensor registry and settings)
├── src/sensor.rs    Sensor data types and simulation
├── src/history.rs   Bounded per-sensor reading history (ring buffer)
├── src/scheduler.rs Periodic task scheduling
├── src/layout.rs    Raylib-free layout and formatting math
├── src/theme.rs     Theme tokens and presets
├── src/dashboard.rs Dashboard rendering (Raylib)
├── src/main.rs      Application entry point
└── Cargo.toml       Build and dependency manifest
```

## Architecture

```text
sensors.yaml
     │
     ▼
configuration parser
     │
     ▼
sensor registry ◄── scheduled sensor tasks (update in place)
     │                    │
     ▼                    ▼
Raylib dashboard     per-sensor reading history (ring buffers)
```

## License

This project is licensed under the [MIT License](LICENSE).
