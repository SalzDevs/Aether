//! Aether — a real-time sensor dashboard.
//!
//! Data modules (sensor model, history, scheduler, config, layout math) are
//! pure and unit-tested; the dashboard is rendered with raylib. Values come
//! from configured data sources, never from a local simulation.

pub mod config;
pub mod dashboard;
pub mod history;
pub mod http;
pub mod layout;
pub mod scheduler;
pub mod sensor;
pub mod source;
pub mod theme;
