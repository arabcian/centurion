//! Runs a test again inside its own mount namespace, on a made-up machine.

use std::process::Command;

/// Its name, the variables that change the machine, and the test itself.
pub type Part<'a> = (&'a str, &'a [(&'a str, &'a str)], fn());

const PART: &str = "CENTURION_LAB_PART";

/// Runs each part of `test` in a process and a namespace of its own, which the shell script `setup` prepares before it
/// ends in `exec "$@"`. That needs root or unprivileged user namespaces. Without either the test says so and passes,
/// unless CENTURION_REQUIRE_NAMESPACE is set (CI does).
pub fn isolated(setup: &str, test: &str, parts: &[Part]) {
    if let Ok(part) = std::env::var(PART) { return parts.iter().find(|p| p.0 == part).unwrap().2(); }
    let root = unsafe { libc::geteuid() } == 0;
    let enter = |command: &[&std::ffi::OsStr]| {
        let mut c = Command::new("unshare");
        c.args(["--mount", "--propagation", "private"]).args((!root).then_some("--map-root-user"))
            .args(["sh", "-c", setup, "sh"]).args(command).env_remove("PKEXEC_UID");
        c
    };
    let probe = enter(&["true".as_ref()]).output();
    if !probe.as_ref().is_ok_and(|o| o.status.success()) {
        assert!(std::env::var_os("CENTURION_REQUIRE_NAMESPACE").is_none(), "no private mount namespace: {probe:?}");
        eprintln!("{test}: skipped, no private mount namespace here: {probe:?}");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    for (part, env, _) in parts {
        let out = enter(&[exe.as_os_str(), "--exact".as_ref(), test.as_ref(), "--nocapture".as_ref()])
            .envs(env.iter().copied()).env(PART, part).output().unwrap();
        let text = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
        assert!(out.status.success() && text.contains("1 passed"), "{part}: {text}");
    }
}
