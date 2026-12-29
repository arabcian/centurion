//! AMD GPU tuning helper. Apply arms a per-device rollback worker before
//! writing. Keep and revert address the resulting trial by its ID.

use centurion_helpers::*;
use serde_json::json;

fn main() {
    init();
    let args: Vec<_> = std::env::args().skip(1).collect();
    if let [flag, slot, id, deadline] = args.as_slice() {
        if flag == "--trial-worker" {
            if let Err(error) = amdgpu::run_worker(slot, id, deadline) {
                wlog::log("amdgpu trial", &error);
                std::process::exit(1);
            }
            return;
        }
    }
    if let [flag] = args.as_slice() {
        if matches!(flag.as_str(), "--sleep-pre" | "--sleep-post") {
            watchdog(120);
            if let Err(error) = amdgpu::sleep(flag == "--sleep-pre") {
                wlog::log("amdgpu sleep", &error);
                std::process::exit(1);
            }
            return;
        }
    }
    if !args.is_empty() || unsafe { libc::geteuid() } != 0 {
        std::process::exit(finish(json!({"ok": false, "error": "invalid AMD GPU helper invocation"})));
    }

    watchdog(120);
    let result = match read_request(amdgpu::MAX_REQUEST) {
        Ok(req) => {
            let op = req["op"].as_str();
            let locked = matches!(op, Some("apply" | "keep")).then(|| unlock::refuse(&req)).flatten();
            let calibration = || {
                // Restoring an already armed trial must remain possible.
                if matches!(op, Some("apply" | "reset" | "stock_all")) { refuse_during_calibration() } else { None }
            };
            locked.or_else(calibration).unwrap_or_else(|| amdgpu::handle(&req))
        }
        Err(error) => error,
    };
    std::process::exit(finish(result));
}
