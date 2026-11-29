//! Child-process execution with a hard timeout and bounded output capture.

use std::ffi::OsStr;
use std::io::{self, Read};
use std::path::Path;
use std::os::fd::AsRawFd;
use std::process::{Command, Stdio};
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

/// Drain a bounded batch so a busy stream cannot starve the other stream or the timeout check.
fn drain(pipe: &mut Option<impl Read>, out: &mut Vec<u8>, max_output: usize) -> bool {
    let Some(reader) = pipe.as_mut() else { return false };
    let mut chunk = [0u8; 4096];
    for _ in 0..16 {
        match reader.read(&mut chunk) {
            Ok(0) => { *pipe = None; return false; }
            Ok(n) => {
                let room = max_output.saturating_sub(out.len());
                out.extend_from_slice(&chunk[..n.min(room)]);
            }
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return false,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(_) => { *pipe = None; return false; }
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
    let mut child = Command::new(bin)
        .args(args)
        .env_clear()
        .env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
        .env("LC_ALL", "C")
        .current_dir("/")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| if e.kind() == std::io::ErrorKind::NotFound { RunError::NotFound } else { RunError::Spawn(e) })?;
    let (mut stdout, mut stderr) = (child.stdout.take(), child.stderr.take());
    let setup = make_nonblocking(stdout.as_ref().expect("stdout was piped"))
        .and_then(|()| make_nonblocking(stderr.as_ref().expect("stderr was piped")));
    if let Err(e) = setup {
        crate::kill_reap(&mut child);
        return Err(RunError::Spawn(e));
    }

    let (mut out, mut err) = (Vec::new(), Vec::new());
    let start = Instant::now();
    let status = loop {
        let busy = drain(&mut stdout, &mut out, max_output) | drain(&mut stderr, &mut err, max_output);
        match child.try_wait() {
            Ok(Some(s)) => break s,
            Ok(None) if start.elapsed() >= timeout => {
                // A GPU that fell off the bus can leave nvidia-smi in uninterruptible sleep.
                crate::kill_reap(&mut child);
                return Err(RunError::Timeout);
            }
            Ok(None) if !busy => wait_for_output(stdout.as_ref(), stderr.as_ref(), timeout.saturating_sub(start.elapsed())),
            Ok(None) => {}
            Err(e) => {
                crate::kill_reap(&mut child);
                return Err(RunError::Spawn(e));
            }
        }
    };
    let deadline = Instant::now() + Duration::from_millis(500);
    while (stdout.is_some() || stderr.is_some()) && Instant::now() < deadline {
        let busy = drain(&mut stdout, &mut out, max_output) | drain(&mut stderr, &mut err, max_output);
        if !busy && (stdout.is_some() || stderr.is_some()) {
            wait_for_output(stdout.as_ref(), stderr.as_ref(), deadline.saturating_duration_since(Instant::now()));
        }
    }
    // Both read ends are dropped here even if a descendant keeps its write end open.
    Ok(Output {
        code: status.code(),
        stdout: String::from_utf8_lossy(&out).trim().to_owned(),
        stderr: String::from_utf8_lossy(&err).trim().to_owned(),
    })
}
