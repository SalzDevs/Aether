# Contributing to Aether

Thanks for your interest in contributing! Aether is a small, intentionally
simple C99 project — the goal is a readable, dependency-light codebase.

## Getting started

Requirements: a C99 compiler, `make`, `pkg-config`, [raylib](https://www.raylib.com/),
libyaml, and OpenSSL.

```sh
git clone https://github.com/SalzDevs/Aether.git
cd Aether
make        # build the app
make test   # build and run the unit tests
./main      # run the dashboard
```

On macOS: `brew install raylib libyaml openssl pkg-config`
On Linux: install `libraylib-dev`, `libyaml-dev` and `libssl-dev` (names vary
by distro), plus the X11/OpenGL headers raylib needs (see README).

CivetWeb (HTTP client) and cJSON (JSON parsing) are vendored under
`third_party/` — both MIT licensed, no installation needed.

## Where things live

| Path | Responsibility |
| --- | --- |
| `config/` | YAML config parsing: sensors, sources, settings (libyaml event API) |
| `sensor/` | The data model: a sensor is an id, a name, and a list of `{name, unit, value}` metrics bound to sources |
| `source/` | Data-source types, liveness model (`live/stale/offline/error`), validation |
| `history/` | Bounded per-sensor reading history (ring buffers) |
| `scheduler/` | Periodic task scheduling — decides *when*, never touches data structures |
| `http/` | HTTP polling workers (CivetWeb + cJSON + pthreads), JSON path mapping |
| `ui/` | Dashboard rendering (Raylib), theme tokens, and Raylib-free layout math |
| `tests/` | One executable per module (`make test` runs them all) |

## Ground rules

- **C99, no warnings.** The build uses `-Wall -Wextra`; PRs with warnings won't pass CI.
  (Third-party sources under `third_party/` are exempt.)
- **Keep modules in their lane.** The scheduler must not touch data structures,
  the UI must not mutate sensor state, and nothing outside `sensor/` should
  know which metrics exist. The UI never fabricates values: every value
  arrives as a validated reading or stays at its configured seed. When in
  doubt, look at how existing modules exchange data (registries, ring buffers,
  outcome queues).
- **Tests for logic.** Pure functions belong in `ui/layout.c` or the module
  they extend, with tests in `tests/test_*.c`. Rendering code and live
  network access are exempt (HTTP tests use loopback mock servers).
- **Match the existing style**: 2-space indent, `snake_case` functions,
  `camelCase` locals, comments explain *why*.

## Submitting changes

1. Open or comment on an issue first if the change is architectural.
2. Create a feature branch.
3. Make sure `make test` passes and `make` builds without warnings.
4. Open a pull request with a short description of *what* and *why*.

Small, focused PRs get merged fastest.

## Good first issues

Check the [good first issue](https://github.com/SalzDevs/Aether/issues?q=is%3Aissue+is%3Aopen+label%3A%22good+first+issue%22)
label — those are scoped to be small and self-contained.
