//! nvcurve core — Rust port of the Python `nvcurve` package (nvapi/, hal/,
//! safety, atomicio, config, profiles/).
//!
//! NvAPI (`libnvidia-api.so`) and NVML (`libnvidia-ml.so.1`) are loaded with
//! dlopen at first use, so linking this crate never requires the NVIDIA
//! driver, and a missing driver is an ordinary error, not a crash.

pub mod atomicio;
pub mod config;
pub mod hal;
pub mod logging;
pub mod ops;
pub mod nvapi;
pub mod nvml;
pub mod ocjournal;
pub mod proc;
pub mod profiles;
pub mod safety;
#[cfg(test)]
mod audit_tests;
#[cfg(test)]
mod sim;
#[cfg(test)]
mod sim_tests;
pub mod timefmt;
pub mod trial;
pub mod types;

pub use nvapi::{Gpu, NvError};
pub use types::*;
