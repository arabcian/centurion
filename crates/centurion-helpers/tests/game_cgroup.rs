//! What reaches the game's cgroup (isolate.rs) and what is undone, on a made-up /sys/fs/cgroup in a mount namespace of
//! its own: plain files, so the kernel's own answers (a refused partition) are not part of it.

mod common;

use centurion_helpers::isolate;
use serde_json::json;

const SETUP: &str = r#"set -e
mount -t tmpfs -o mode=755 tmpfs /run
mount -t tmpfs -o mode=755 tmpfs /sys
cg=/sys/fs/cgroup; mkdir -p /run/centurion/tune $cg/centurion-game $cg/session
echo "cpuset cpu memory" > $cg/cgroup.controllers
echo cpu > $cg/cgroup.subtree_control
for f in cgroup.procs centurion-game/cgroup.procs session/cgroup.procs; do : > $cg/$f; done
for f in cpu.weight cpu.uclamp.min cpu.uclamp.max memory.low; do : > $cg/centurion-game/$f; done
exec "$@"
"#;
const STATE: &str = "/run/centurion/tune/isolate.json";

fn value(file: &str) -> String { std::fs::read_to_string(format!("/sys/fs/cgroup/{file}")).unwrap() }
fn state() -> serde_json::Value { serde_json::from_str(&std::fs::read_to_string(STATE).unwrap()).unwrap() }

#[test]
fn a_policy_is_written_in_the_kernels_units_and_only_own_controllers_are_taken_back() {
    common::isolated(SETUP, "a_policy_is_written_in_the_kernels_units_and_only_own_controllers_are_taken_back", &[("test", &[], || {
        isolate::setup(&[], Some(300), Some(512), None, Some(1 << 30)).unwrap();
        let game = |f: &str| value(&format!("centurion-game/{f}"));
        assert_eq!((game("cpu.weight"), game("cpu.uclamp.max"), game("memory.low")), ("300".into(), "max".into(), "1073741824".into()));
        // The floor is cleared before the cap is written: a real file would hold 50.00 alone.
        assert_eq!(game("cpu.uclamp.min"), "50.00");
        // "cpu" was on before, "memory" was not.
        assert_eq!(value("cgroup.subtree_control"), "+memory");
        assert_eq!(state(), json!({"added_cpu": false, "added_memory": true}));

        // The game goes back to the group it came from. The kernel would empty the list and let the directory go.
        std::fs::write(STATE, json!({"added_cpu": false, "added_memory": true, "origin": "/sys/fs/cgroup/session"}).to_string()).unwrap();
        std::fs::write("/sys/fs/cgroup/centurion-game/cgroup.procs", "42\n").unwrap();
        assert!(isolate::teardown().unwrap_err().contains("could not be removed"));
        assert_eq!(value("session/cgroup.procs"), "42");
        assert!(std::path::Path::new(STATE).exists(), "kept for the next try");

        std::fs::remove_dir_all("/sys/fs/cgroup/centurion-game").unwrap();
        std::fs::write("/sys/fs/cgroup/cgroup.subtree_control", "").unwrap();
        assert_eq!(isolate::teardown(), Ok(false), "nothing left to remove");
        assert_eq!(value("cgroup.subtree_control"), "-memory");
        assert!(!std::path::Path::new(STATE).exists());
    })]);
}

#[test]
fn a_policy_that_makes_no_sense_changes_nothing() {
    common::isolated(SETUP, "a_policy_that_makes_no_sense_changes_nothing", &[("test", &[], || {
        for (weight, min, max, low) in [(None, None, None, None), (None, Some(1025), None, None), (None, Some(600), Some(500), None),
                                        (Some(100), None, None, Some((64 << 30) + 1))] {
            assert!(isolate::setup(&[], weight, min, max, low).is_err(), "{weight:?} {min:?} {max:?} {low:?}");
        }
        std::fs::write("/sys/fs/cgroup/cgroup.controllers", "cpu").unwrap();
        assert_eq!(isolate::setup(&[], None, None, None, Some(1)).unwrap_err(), "the memory controller is not available in cgroup v2");
        assert_eq!((value("cgroup.subtree_control"), std::path::Path::new(STATE).exists()), ("cpu\n".into(), false));
    })]);
}
