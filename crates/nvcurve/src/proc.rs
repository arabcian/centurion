//! Child-process execution with a hard timeout and bounded output capture.

use centurion_helpers::child_output::{self, Output};
pub use centurion_helpers::child_output::RunError;
use std::path::Path;
use std::time::Duration;

const MAX_OUTPUT: usize = 64 * 1024;

pub fn run(bin: &str, args: &[String], timeout: Duration) -> Result<Output, RunError> {
    child_output::run(Path::new(bin), args, timeout, MAX_OUTPUT)
}

/// First existing candidate that is root-owned, executable, not setuid and not
/// group/world-writable — and the same for every directory above the real path.
/// A user-owned directory would let the caller swap the binary after this check.
pub fn find_trusted(candidates: &[&'static str]) -> Option<&'static str> {
    use std::os::unix::fs::MetadataExt;
    candidates.iter().copied().find(|p| {
        let Ok(real) = std::fs::canonicalize(p) else { return false };
        let Ok(md) = std::fs::metadata(&real) else { return false };
        if !md.is_file() || md.uid() != 0 || md.mode() & 0o6022 != 0 || md.mode() & 0o111 == 0 {
            return false;
        }
        let mut dir = real.parent();
        while let Some(d) = dir {
            match std::fs::metadata(d) {
                Ok(m) if m.is_dir() && m.uid() == 0 && m.mode() & 0o022 == 0 => {}
                _ => return false,
            }
            dir = d.parent();
        }
        true
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;
    /// A tool that exits while one of its own children still holds the output pipe: the result (and what it
    /// printed) must come back at once, not when that child lets go of the pipe.
    #[test]
    fn exit_is_not_held_up_by_an_inherited_pipe() {
        let t = Instant::now();
        let args = ["-c".to_owned(), "sleep 5 & echo hi; exit 3".to_owned()];
        let Ok(o) = run("/bin/sh", &args, Duration::from_secs(10)) else { panic!("sh did not run") };
        assert!(t.elapsed() < Duration::from_secs(3), "took {:?}", t.elapsed());
        assert_eq!(o.code, Some(3));
        assert_eq!(o.stdout, "hi");
    }
    #[test]
    fn inherited_stdout_is_closed_when_run_returns() {
        let args = ["-c".to_owned(), "sleep 5 & readlink /proc/$$/fd/1".to_owned()];
        let Ok(o) = run("/bin/sh", &args, Duration::from_secs(10)) else { panic!("sh did not run") };
        assert!(o.stdout.starts_with("pipe:["), "unexpected link: {}", o.stdout);
        let pipe = std::path::Path::new(&o.stdout);
        assert!(!std::fs::read_dir("/proc/self/fd").unwrap().flatten()
            .any(|entry| std::fs::read_link(entry.path()).is_ok_and(|target| target == pipe)));
    }

    #[test]
    fn busy_pipes_are_drained_with_bounded_capture() {
        let args = ["-c".to_owned(), "head -c 200000 /dev/zero; head -c 200000 /dev/zero >&2".to_owned()];
        let Ok(o) = run("/bin/sh", &args, Duration::from_secs(10)) else { panic!("sh did not run") };
        assert_eq!(o.code, Some(0));
        assert_eq!(o.stdout.len(), MAX_OUTPUT);
        assert_eq!(o.stderr.len(), MAX_OUTPUT);
    }
}
