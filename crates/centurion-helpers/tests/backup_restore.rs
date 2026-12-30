//! Restoring a configuration as root, with the real backup-helper. Like tune_trial.rs, the test runs again in its own
//! mount namespace, where /etc is a tmpfs of links, /run and /var/lib are empty and /sys
//! holds only a supported model's name: nothing reaches this machine.

use serde_json::{json, Value};
use std::io::Write;
use std::process::{Command, Stdio};

const SETUP: &str = r#"set -e
mount -t tmpfs -o mode=755 tmpfs /run
mount -t tmpfs -o mode=755 tmpfs /var/lib
mkdir /run/etc
mount --rbind /etc /run/etc
mount -t tmpfs -o mode=755 tmpfs /etc
for entry in /run/etc/*; do ln -s "$entry" /etc/; done
rm -f /etc/centurion /etc/nvcurve
mount -t tmpfs -o mode=755 tmpfs /sys
mkdir -p /sys/class/dmi/id
echo LENOVO > /sys/class/dmi/id/sys_vendor
echo 83RU > /sys/class/dmi/id/product_name
echo 'Legion Pro 7 16AFR10H' > /sys/class/dmi/id/product_version
exec "$@"
"#;

fn isolated(test: &str, body: fn()) {
    if std::env::var_os("CENTURION_RESTORE_LAB").is_some() { return body(); }
    let mut unshare = vec!["--mount", "--propagation", "private"];
    if unsafe { libc::geteuid() } != 0 { unshare.push("--map-root-user"); }
    let enter = |command: &[&std::ffi::OsStr]| {
        let mut c = Command::new("unshare");
        c.args(&unshare).args(["sh", "-c", SETUP, "sh"]).args(command).env("CENTURION_RESTORE_LAB", "1").env_remove("PKEXEC_UID");
        c
    };
    let probe = enter(&["true".as_ref()]).output();
    if !probe.as_ref().is_ok_and(|o| o.status.success()) {
        assert!(std::env::var_os("CENTURION_REQUIRE_NAMESPACE").is_none(), "no private mount namespace: {probe:?}");
        eprintln!("{test}: skipped, no private mount namespace here: {probe:?}");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    let out = enter(&[exe.as_os_str(), "--exact".as_ref(), test.as_ref(), "--nocapture".as_ref()]).output().unwrap();
    let text = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
    assert!(out.status.success() && text.contains("1 passed"), "{text}");
}

/// Stdin stays open until the answer is there: closing it cancels.
fn helper(request: Value) -> Value {
    let mut child = Command::new(env!("CARGO_BIN_EXE_backup-helper"))
        .stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    let mut stdin = child.stdin.take().unwrap();
    stdin.write_all(format!("{request}\n").as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    drop(stdin);
    let text = String::from_utf8_lossy(&out.stdout).into_owned();
    serde_json::from_str(text.lines().last().unwrap_or("")).unwrap_or_else(|e| panic!("{request}: {e}: {text}"))
}

#[test]
fn a_restore_that_stops_halfway_names_what_it_changed() {
    isolated("a_restore_that_stops_halfway_names_what_it_changed", || {
        let stage = "/run/stage";
        for d in ["system/etc/centurion", "system/etc/nvcurve"] { std::fs::create_dir_all(format!("{stage}/{d}")).unwrap(); }
        std::fs::write(format!("{stage}/Centurion-BACKUP.json"), r#"{"format":"centurion-config-backup","version":1,"contents":{"system":2}}"#).unwrap();
        std::fs::write(format!("{stage}/system/etc/centurion/wakeup.json"), "{}").unwrap();
        std::fs::write(format!("{stage}/system/etc/nvcurve/config.json"), "{}").unwrap();
        let archive = "/run/centurion-config-2026-12-30_120000.tar.gz";
        assert!(Command::new("tar").args(["-czf", archive, "-C", stage, "Centurion-BACKUP.json", "system"]).status().unwrap().success());

        // Something else is where the directory of the second group should be.
        std::fs::write("/etc/nvcurve", "").unwrap();
        let r = helper(json!({"op": "config_restore_root", "archive": archive}));
        assert_eq!(r["ok"], false, "{r}");
        assert_eq!(r["restored"], json!(["/etc/centurion/wakeup.json"]), "{r}");
        assert!(std::path::Path::new("/etc/centurion/wakeup.json").exists());

        std::fs::remove_file("/etc/nvcurve").unwrap();
        let r = helper(json!({"op": "config_restore_root", "archive": archive}));
        assert_eq!((r["ok"].as_bool(), r["files"].as_u64()), (Some(true), Some(2)), "{r}");
    });
}
