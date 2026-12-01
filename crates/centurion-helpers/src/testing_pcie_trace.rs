//! Opt-in PCIe link observations using a private tracefs instance.
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::sync::mpsc;
use std::time::Duration;

const EVENT: &str = "events/pci/pcie_link_event";
const TRACE_ROOTS: &[&str] = &["/sys/kernel/tracing", "/sys/kernel/debug/tracing"];

pub struct LinkTrace {
    path: PathBuf,
    stop: Option<mpsc::Sender<()>>,
}

fn trace_root() -> Option<&'static Path> {
    TRACE_ROOTS.iter().map(Path::new)
        .find(|path| path.join(EVENT).is_dir() && path.join("instances").is_dir())
}

impl LinkTrace {
    pub fn available() -> bool { trace_root().is_some() }

    pub fn start(port: &str) -> io::Result<Self> {
        if !crate::sysadmin::pci_bdf_ok(port) {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "Invalid PCIe trace port"));
        }
        let base = trace_root().ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "PCIe link event is unavailable in tracefs"))?;
        let path = base.join("instances").join(format!("centurion-pcie-{}", std::process::id()));
        fs::create_dir(&path)?;
        let mut trace = Self { path, stop: None };
        fs::write(trace.path.join("tracing_on"), "0")?;
        fs::write(trace.path.join("buffer_size_kb"), "16")?;
        fs::write(trace.path.join(EVENT).join("filter"), format!("port_name == \"{port}\""))?;
        fs::write(trace.path.join(EVENT).join("enable"), "1")?;

        let (tx, rx) = mpsc::channel();
        let deadline_path = trace.path.clone();
        std::thread::Builder::new().spawn(move || {
            // Stop and remove the instance independently if a sysfs call blocks
            // beyond the intended observation interval.
            if matches!(rx.recv_timeout(Duration::from_secs(15)), Err(mpsc::RecvTimeoutError::Timeout)) {
                cleanup(&deadline_path);
            }
        })?;
        trace.stop = Some(tx);
        fs::write(trace.path.join("tracing_on"), "1")?;
        Ok(trace)
    }

    pub fn read(self) -> io::Result<Vec<String>> {
        fs::write(self.path.join("tracing_on"), "0")?;
        let mut contents = Vec::new();
        File::open(self.path.join("trace"))?.take(64 * 1024).read_to_end(&mut contents)?;
        Ok(String::from_utf8_lossy(&contents).lines().filter_map(event_line).take(64).collect())
    }
}

impl Drop for LinkTrace {
    fn drop(&mut self) {
        if let Some(stop) = self.stop.take() { let _ = stop.send(()); }
        cleanup(&self.path);
    }
}

fn cleanup(path: &Path) {
    let _ = fs::write(path.join("tracing_on"), "0");
    let _ = fs::write(path.join(EVENT).join("enable"), "0");
    let _ = fs::remove_dir(path);
}

fn event_line(line: &str) -> Option<String> {
    let (prefix, data) = line.split_once(": pcie_link_event: ")?;
    let time = prefix.split_whitespace().last()?;
    // The instance is filtered to the requested port. Strip task and CPU
    // metadata and keep the trace clock and the event itself.
    Some(format!("{time} {data}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn trace_extracts_event_without_task_metadata() {
        let row = "kworker/u64:3-901 [007] ...2. 67.568: pcie_link_event: 0000:00:08.1 type:4";
        assert_eq!(event_line(row).as_deref(), Some("67.568 0000:00:08.1 type:4"));
        assert!(event_line("unrelated-100 [001] ... 43.040: device_pm_callback_start: something").is_none());
    }
}
