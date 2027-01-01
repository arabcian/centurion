//! Live monitoring: voltage via NvAPI, everything else via NVML.

use crate::nvapi::{fid, nvcall, Gpu, VOLT_SIZE};
use crate::nvml;

pub fn init_nvml() -> bool { nvml::ready().is_ok() }

pub fn shutdown_nvml() {
    if let Some(n) = nvml::get() { n.shutdown(); }
}

pub fn get_driver_version() -> Option<String> {
    nvml::ready().ok()?.driver_version().ok()
}

/// Current core voltage in µV.
pub fn read_voltage(gpu: Gpu) -> Result<u32, String> {
    Ok(nvcall(fid::GET_CURRENT_VOLTAGE, gpu, VOLT_SIZE, 1, |_| {})?.u32_at(0x28))
}

