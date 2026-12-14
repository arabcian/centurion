//! Child-process execution with a hard timeout and bounded output capture.

use std::ffi::OsStr;
use std::io::{self, Read};
use std::path::Path;
use std::os::fd::AsRawFd;
use std::process::{Command, ExitStatus, Stdio};
use std::time::{Duration, Instant};

pub struct Output {
    pub code: Option<i32>,
    pub stdout: String,
    pub stderr: String,
}

pub enum RunError {
    NotFound,
    Spawn(std::io::Error),
    Timeout,
}

fn make_nonblocking(pipe: &impl AsRawFd) -> io::Result<()> {
    let fd = pipe.as_raw_fd();
    let flags = unsafe { libc::fcntl(fd, libc::F_GETFL) };
    if flags < 0 || unsafe { libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK) } < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

/// Diagnostics may display a prefix. Parsers must require a complete stream.
#[derive(Default)]
pub(crate) struct Stream {
    pub bytes: Vec<u8>,
    pub incomplete: bool,
}

pub(crate) struct Capture {
    /// None means the execution deadline expired, distinct from a signal exit.
    pub status: Option<ExitStatus>,
    pub stdout: Stream,
    pub stderr: Stream,
}

/// Drain a bounded batch so a busy stream cannot starve the other stream or the timeout check.
fn drain(pipe: &mut Option<impl Read>, out: &mut Stream, max_output: usize) -> bool {
    let Some(reader) = pipe.as_mut() else { return false };
    let mut chunk = [0u8; 4096];
    for _ in 0..16 {
        match reader.read(&mut chunk) {
            Ok(0) => { *pipe = None; return false; }
            Ok(n) => {
                let room = max_output.saturating_sub(out.bytes.len());
                out.incomplete |= n > room;
                out.bytes.extend_from_slice(&chunk[..n.min(room)]);
            }
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return false,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(_) => { out.incomplete = true; *pipe = None; return false; }
        }
    }
    true
}

fn wait_for_output(stdout: Option<&impl AsRawFd>, stderr: Option<&impl AsRawFd>, remaining: Duration) {
    let mut fds = [
        libc::pollfd { fd: stdout.map_or(-1, AsRawFd::as_raw_fd), events: libc::POLLIN, revents: 0 },
        libc::pollfd { fd: stderr.map_or(-1, AsRawFd::as_raw_fd), events: libc::POLLIN, revents: 0 },
    ];
    // Wake periodically to observe child exit even if a descendant still owns a pipe.
    let delay = remaining.as_millis().clamp(1, 20) as libc::c_int;
    unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, delay); }
}

/// Runs `bin args...` with a minimal fixed environment. Never uses a shell.
pub fn run(bin: &Path, args: &[impl AsRef<OsStr>], timeout: Duration, max_output: usize) -> Result<Output, RunError> {
    let captured = capture(bin, args, timeout, max_output, max_output)
        .map_err(|e| if e.kind() == io::ErrorKind::NotFound { RunError::NotFound } else { RunError::Spawn(e) })?;
    let status = captured.status.ok_or(RunError::Timeout)?;
    Ok(Output {
        code: status.code(),
        stdout: String::from_utf8_lossy(&captured.stdout.bytes).trim().to_owned(),
        stderr: String::from_utf8_lossy(&captured.stderr.bytes).trim().to_owned(),
    })
}

/// Keep the original bytes, including whitespace. Drain both pipes even
/// beyond their individual caps, so excess diagnostics cannot block stdout.
pub(crate) fn capture(bin: &Path, args: &[impl AsRef<OsStr>], timeout: Duration,
                      stdout_limit: usize, stderr_limit: usize) -> io::Result<Capture> {
    let mut child = Command::new(bin)
        .args(args)
        .env_clear()
        .env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
        .env("LC_ALL", "C")
        .current_dir("/")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let (mut stdout, mut stderr) = (child.stdout.take(), child.stderr.take());
    let setup = make_nonblocking(stdout.as_ref().expect("stdout was piped"))
        .and_then(|()| make_nonblocking(stderr.as_ref().expect("stderr was piped")));
    if let Err(e) = setup {
        crate::kill_reap(&mut child);
        return Err(e);
    }

    let (mut out, mut err) = (Stream::default(), Stream::default());
    let start = Instant::now();
    let status = loop {
        let busy = drain(&mut stdout, &mut out, stdout_limit) | drain(&mut stderr, &mut err, stderr_limit);
        match child.try_wait() {
            Ok(Some(s)) => break Some(s),
            Ok(None) if start.elapsed() >= timeout => {
                // A GPU that fell off the bus can leave nvidia-smi in uninterruptible sleep.
                crate::kill_reap(&mut child);
                break None;
            }
            Ok(None) if !busy => wait_for_output(stdout.as_ref(), stderr.as_ref(), timeout.saturating_sub(start.elapsed())),
            Ok(None) => {}
            Err(e) => {
                crate::kill_reap(&mut child);
                return Err(e);
            }
        }
    };
    let deadline = Instant::now() + Duration::from_millis(500);
    while status.is_some() && (stdout.is_some() || stderr.is_some()) && Instant::now() < deadline {
        let busy = drain(&mut stdout, &mut out, stdout_limit) | drain(&mut stderr, &mut err, stderr_limit);
        if !busy && (stdout.is_some() || stderr.is_some()) {
            wait_for_output(stdout.as_ref(), stderr.as_ref(), deadline.saturating_duration_since(Instant::now()));
        }
    }
    // Descendants can keep descriptors open after the direct child exits.
    out.incomplete |= stdout.is_some();
    err.incomplete |= stderr.is_some();
    Ok(Capture { status, stdout: out, stderr: err })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn independent_caps_do_not_block_or_strip_output() {
        let cmd = "head -c 262144 /dev/zero >&2; printf '  abc  '; exit 7";
        let c = capture(Path::new("/bin/sh"), &["-c", cmd], Duration::from_secs(3), 7, 19).unwrap();
        assert_eq!(c.status.unwrap().code(), Some(7));
        assert_eq!(c.stdout.bytes, b"  abc  ");
        assert!(!c.stdout.incomplete);
        assert_eq!(c.stderr.bytes.len(), 19);
        assert!(c.stderr.incomplete);
    }

    #[test]
    fn valid_prefix_is_not_a_complete_document() {
        let c = capture(Path::new("/bin/printf"), &["{}extra"], Duration::from_secs(2), 2, 0).unwrap();
        assert_eq!(c.stdout.bytes, b"{}");
        assert!(c.stdout.incomplete);
    }

    #[test]
    fn inherited_pipe_is_bounded_and_marked_incomplete() {
        let start = Instant::now();
        let c = capture(Path::new("/bin/sh"), &["-c", "sleep 4 & printf ready"], Duration::from_secs(2), 32, 0).unwrap();
        assert!(start.elapsed() < Duration::from_secs(3));
        assert!(c.status.unwrap().success());
        assert_eq!(c.stdout.bytes, b"ready");
        assert!(c.stdout.incomplete);
    }

    #[test]
    fn busy_writer_cannot_postpone_timeout() {
        let start = Instant::now();
        let c = capture(Path::new("/bin/cat"), &["/dev/zero"], Duration::from_millis(100), 8, 0).unwrap();
        assert!(c.status.is_none());
        assert!(start.elapsed() < Duration::from_secs(3));
        assert!(c.stdout.bytes.len() <= 8);
    }
}
