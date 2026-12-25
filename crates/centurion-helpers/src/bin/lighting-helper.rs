//! Keyboard lighting helper (Spectrum per-key RGB; 4-zone RGB keyboards).
//! Protocol and access model: see centurion_helpers::lighting. Writes and live
//! streams open the device as root. The GUI launches them through pkexec.

use centurion_helpers::*;
use serde_json::json;
use std::io::Read;

fn main() {
    init();
    // Long-running: frames on stdin until EOF (see lighting::stream), not one request.
    let mut args = std::env::args().skip(1);
    let command = args.next();
    let root = unsafe { libc::geteuid() } == 0;
    if command.as_deref() == Some("stream") {
        if !root {
            std::process::exit(finish(lighting::administrator_required()));
        }
        if let Some(error) = machine::rgb_firmware_controlled(machine::info()) {
            std::process::exit(finish(json!({"ok":false,"error":error})));
        }
        let options: Vec<String> = args.collect();
        let has = |name: &str| options.iter().any(|o| o == name);
        if has("--wait-start") {
            emit(&json!({"ready": true}));
            let mut start = [0; 6];
            if std::io::stdin().lock().read_exact(&mut start).is_err() || &start != b"start\n" {
                std::process::exit(finish(json!({"ok": true, "started": false})));
            }
        }
        std::process::exit(finish(lighting::stream(has("--layout"), has("--pace"))));
    }
    // The GUI sends a request only after pkexec has completed and the session is still valid.
    if command.as_deref() == Some("--request") {
        if !root {
            std::process::exit(finish(lighting::administrator_required()));
        }
        emit(&json!({"ready": true}));
    }
    let code = match read_request(lighting::MAX_REQUEST) {
        // A scene's write ("scene": true) carries only values the user approved (unlock.rs).
        Ok(req) => finish(Some(&req).filter(|r| r["scene"] == true).and_then(unlock::refuse)
            .unwrap_or_else(|| lighting::handle(&req))),
        Err(e) => finish(e),
    };
    std::process::exit(code);
}
