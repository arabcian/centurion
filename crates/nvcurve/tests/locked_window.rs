//! nvcurve-root-helper as pkexec starts it for a program that holds no PIN grant: no new value, and no trial is kept.
//! The gate comes before the GPU is opened, so nothing is read from or written to it. Root only, like the helper.

use serde_json::{json, Value};
use std::io::Write;
use std::process::{Command, Stdio};

#[test]
fn without_the_pin_nothing_new_is_written_or_kept() {
    if unsafe { libc::geteuid() } != 0 { eprintln!("skipped: needs root"); return; }
    for request in [
        json!({"op": "apply_gpu_offsets", "deltas": {"10": 100_000}}), json!({"op": "apply_named_profile", "name": "no such profile"}),
        json!({"op": "run_gpu_autoload"}), json!({"op": "set_powermizer", "mode": "max"}), json!({"op": "set_vram_memlock", "max": 9000}),
        json!({"op": "set_gpu_clocklock", "max": 3000}), json!({"op": "keep_gpu_trial", "trial_request_id": "x", "scene": true, "approve": true}),
    ] {
        let mut child = Command::new(env!("CARGO_BIN_EXE_nvcurve-root-helper")).env("PKEXEC_UID", "1000")
            .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().unwrap();
        child.stdin.take().unwrap().write_all(request.to_string().as_bytes()).unwrap();
        let reply: Value = serde_json::from_slice(&child.wait_with_output().unwrap().stdout).unwrap();
        assert!(reply["ok"] == false && reply["locked"] == true, "{request}: {reply}");
    }
}
