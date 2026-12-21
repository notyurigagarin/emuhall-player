//! Files the player writes while a game runs (save states with their preview and achievement progress, screenshots,
//! the pause menu's picture) are written here, on one background thread, in the order they were asked for.
//!
//! Writing a state compresses it and waits for the drive to confirm the file (so a power cut cannot leave half a
//! state). On a busy or external drive that wait can take many seconds; done on the game's thread, the game froze for
//! it and the watchdog ended the session as a hang. The game's thread now only copies the bytes and carries on; it
//! asks for the outcome between frames.
use emuhall_player_runtime::snapshots;
use std::{
    collections::HashMap,
    ffi::{c_char, CStr},
    path::PathBuf,
    sync::{
        atomic::{AtomicU32, Ordering},
        mpsc::{channel, Sender},
        Condvar, Mutex, OnceLock,
    },
    time::Duration,
};

enum Kind {
    /// A save state, written with the session's identity.
    State,
    /// Any other file, written whole and confirmed.
    File,
    /// A file that must not stay beside a newer one (an old preview or progress file).
    Remove,
    /// A part the caller could not describe (no path, no bytes): the job fails there.
    Broken,
}
struct Part {
    kind: Kind,
    path: PathBuf,
    bytes: Vec<u8>,
    /// Without this file the job failed; the parts after it are not written.
    required: bool,
}
#[derive(Default)]
pub struct Job {
    parts: Vec<Part>,
}
/// 0 waiting, 1 done, 2 done but an optional file could not be written, -1 failed.
static OUTCOMES: Mutex<Option<HashMap<u32, i32>>> = Mutex::new(None);
static IDLE: Condvar = Condvar::new();
static NEXT: AtomicU32 = AtomicU32::new(1);
static QUEUE: OnceLock<Mutex<Sender<(u32, Job)>>> = OnceLock::new();

fn set(ticket: u32, outcome: i32) {
    let mut outcomes = OUTCOMES.lock().unwrap();
    outcomes
        .get_or_insert_with(HashMap::new)
        .insert(ticket, outcome);
    IDLE.notify_all();
}
fn run(job: Job) -> i32 {
    let mut outcome = 1;
    for part in job.parts {
        let written = match part.kind {
            Kind::State => match super::runtime::identity() {
                Some(id) => snapshots::save(&part.path, id, &part.bytes),
                None => Err(anyhow::anyhow!("No session identity")),
            },
            Kind::File => snapshots::atomic_write(&part.path, &part.bytes, false),
            Kind::Remove => match std::fs::remove_file(&part.path) {
                Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e.into()),
                _ => Ok(()),
            },
            Kind::Broken => return -1,
        };
        if let Err(error) = written {
            eprintln!("Could not write {}: {error}", part.path.display());
            if part.required {
                return -1;
            }
            // Never leave an older optional file (a state's preview) beside the newer state.
            let _ = std::fs::remove_file(&part.path);
            outcome = 2;
        }
    }
    outcome
}
fn queue() -> &'static Mutex<Sender<(u32, Job)>> {
    QUEUE.get_or_init(|| {
        let (send, receive) = channel::<(u32, Job)>();
        std::thread::Builder::new()
            .name("emuhall-writer".into())
            .spawn(move || {
                for (ticket, job) in receive {
                    set(ticket, run(job));
                }
            })
            .expect("writer thread");
        Mutex::new(send)
    })
}

unsafe fn text(ptr: *const c_char) -> Option<PathBuf> {
    (!ptr.is_null())
        .then(|| CStr::from_ptr(ptr).to_str().ok().map(PathBuf::from))
        .flatten()
}

#[no_mangle]
extern "C" fn eh_write_begin() -> *mut Job {
    Box::into_raw(Box::default())
}
/// Adds a file to the job; the bytes are copied, so the caller frees its buffer at once. kind: 0 file, 1 save state,
/// 2 remove. Returns 0 when the part is unusable (the job then fails when submitted).
#[no_mangle]
unsafe extern "C" fn eh_write_add(
    job: *mut Job,
    kind: i32,
    path: *const c_char,
    bytes: *const u8,
    len: usize,
    required: i32,
) -> i32 {
    let Some(job) = job.as_mut() else { return 0 };
    let kind = match kind {
        0 => Kind::File,
        1 => Kind::State,
        _ => Kind::Remove,
    };
    let path = text(path);
    let usable = path.is_some()
        && (matches!(kind, Kind::Remove)
            || (!bytes.is_null() && len > 0 && len <= snapshots::MAX_STATE));
    if !usable {
        // The job fails where it stands: nothing after an unusable part is written.
        job.parts.push(Part {
            kind: Kind::Broken,
            path: PathBuf::new(),
            bytes: Vec::new(),
            required: true,
        });
        return 0;
    }
    let bytes = if bytes.is_null() {
        Vec::new()
    } else {
        std::slice::from_raw_parts(bytes, len).to_vec()
    };
    job.parts.push(Part {
        kind,
        path: path.unwrap_or_default(),
        bytes,
        required: required != 0,
    });
    1
}
/// Queues the job and returns its ticket for [`eh_write_status`].
#[no_mangle]
unsafe extern "C" fn eh_write_submit(job: *mut Job) -> u32 {
    if job.is_null() {
        return 0;
    }
    let job = *Box::from_raw(job);
    let ticket = NEXT.fetch_add(1, Ordering::SeqCst);
    set(ticket, 0);
    if queue().lock().unwrap().send((ticket, job)).is_err() {
        set(ticket, -1);
    }
    ticket
}
/// The job's outcome (0 still writing, 1 done, 2 done without an optional file, -1 failed); a finished outcome is
/// reported once and then forgotten.
#[no_mangle]
extern "C" fn eh_write_status(ticket: u32) -> i32 {
    let mut outcomes = OUTCOMES.lock().unwrap();
    let outcomes = outcomes.get_or_insert_with(HashMap::new);
    match outcomes.get(&ticket).copied() {
        Some(0) => 0,
        Some(outcome) => {
            outcomes.remove(&ticket);
            outcome
        }
        None => -1,
    }
}
/// Jobs not yet written.
#[no_mangle]
extern "C" fn eh_write_pending() -> u32 {
    OUTCOMES
        .lock()
        .unwrap()
        .as_ref()
        .map_or(0, |o| o.values().filter(|v| **v == 0).count() as u32)
}
/// Waits up to `ms` for every queued job to be written; 1 when none is left.
#[no_mangle]
extern "C" fn eh_write_wait(ms: u32) -> i32 {
    let outcomes = OUTCOMES.lock().unwrap();
    let (outcomes, _) = IDLE
        .wait_timeout_while(outcomes, Duration::from_millis(ms as u64), |o| {
            o.as_ref().is_some_and(|o| o.values().any(|v| *v == 0))
        })
        .unwrap();
    outcomes
        .as_ref()
        .is_none_or(|o| !o.values().any(|v| *v == 0)) as i32
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CString;

    #[test]
    fn jobs_write_in_order_and_report_once() {
        let dir = tempfile::tempdir().unwrap();
        let first = CString::new(dir.path().join("a.bin").to_str().unwrap()).unwrap();
        let gone = dir.path().join("old.bmp");
        std::fs::write(&gone, b"old").unwrap();
        let gone_c = CString::new(gone.to_str().unwrap()).unwrap();
        unsafe {
            let job = eh_write_begin();
            assert_eq!(
                eh_write_add(job, 0, first.as_ptr(), b"hello".as_ptr(), 5, 1),
                1
            );
            assert_eq!(
                eh_write_add(job, 2, gone_c.as_ptr(), std::ptr::null(), 0, 0),
                1
            );
            let ticket = eh_write_submit(job);
            assert_eq!(eh_write_wait(10_000), 1);
            assert_eq!(eh_write_status(ticket), 1);
            assert_eq!(eh_write_status(ticket), -1, "reported once");
        }
        assert_eq!(std::fs::read(dir.path().join("a.bin")).unwrap(), b"hello");
        assert!(!gone.exists());
    }

    #[test]
    fn a_failed_required_file_fails_the_job_and_stops_it() {
        let dir = tempfile::tempdir().unwrap();
        // A folder where the file should go cannot be replaced by a file.
        let blocked = dir.path().join("blocked");
        std::fs::create_dir(&blocked).unwrap();
        std::fs::write(blocked.join("x"), b"x").unwrap();
        let blocked_c = CString::new(blocked.to_str().unwrap()).unwrap();
        let after = dir.path().join("after.bin");
        let after_c = CString::new(after.to_str().unwrap()).unwrap();
        unsafe {
            let job = eh_write_begin();
            eh_write_add(job, 0, blocked_c.as_ptr(), b"data".as_ptr(), 4, 1);
            eh_write_add(job, 0, after_c.as_ptr(), b"data".as_ptr(), 4, 0);
            let ticket = eh_write_submit(job);
            assert_eq!(eh_write_wait(10_000), 1);
            assert_eq!(eh_write_status(ticket), -1);
        }
        assert!(!after.exists());
    }
}
