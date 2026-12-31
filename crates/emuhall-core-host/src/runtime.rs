//! Narrow C callbacks into the portable runtime. No SDL/Win32 types cross here.
use emuhall_player_runtime::{
    input::{Pad, Profile},
    snapshots::{self, Identity},
    rewind::{Cost, Pace, Room},
    timeline::{words_for, Moment, Timeline},
};
use std::{
    ffi::{c_char, c_void, CStr},
    path::{Path, PathBuf},
    sync::{Condvar, Mutex, MutexGuard, OnceLock},
};

static IDENTITY: OnceLock<Identity> = OnceLock::new();
/// The session's save-state identity, once the session started.
pub fn identity() -> Option<&'static Identity> {
    IDENTITY.get()
}
/// File hashes of other builds of the running engine made from the same upstream source, whose states this session
/// restores (EMUHALL_STATE_SAME_SOURCE, a JSON list from the player). Empty: only this exact build.
static SAME_SOURCE: OnceLock<Vec<String>> = OnceLock::new();
fn same_source() -> &'static [String] {
    SAME_SOURCE.get_or_init(|| {
        std::env::var("EMUHALL_STATE_SAME_SOURCE")
            .ok()
            .and_then(|json| serde_json::from_str::<Vec<String>>(&json).ok())
            .unwrap_or_default()
            .into_iter()
            .filter(|core| core.len() == 64 && core.bytes().all(|b| b.is_ascii_hexdigit()))
            .collect()
    })
}
static PROFILES: Mutex<Vec<Profile>> = Mutex::new(Vec::new());
pub fn initialize(core: &Path, content: &Path, save: &Path) -> anyhow::Result<()> {
    let identity = match std::env::var("EMUHALL_STATE_IDENTITY") {
        Ok(json) => serde_json::from_str::<Identity>(&json)?,
        Err(_) => Identity::local(
            snapshots::file_digest(content)?,
            snapshots::file_digest(core)?,
            snapshots::digest(
                &std::fs::read(
                    save.parent()
                        .unwrap_or(Path::new("."))
                        .join("core-options.cfg"),
                )
                .unwrap_or_default(),
            ),
        ),
    };
    identity.validate()?;
    IDENTITY
        .set(identity)
        .map_err(|_| anyhow::anyhow!("Runtime identity already initialized"))?;
    initialize_profiles()
}
pub fn initialize_profiles() -> anyhow::Result<()> {
    if let Ok(raw) = std::env::var("EMUHALL_INPUT_PROFILES") {
        let profiles: Vec<Profile> = serde_json::from_str(&raw)?;
        emuhall_player_runtime::input::validate_profiles(&profiles)?;
        *PROFILES.lock().unwrap() = profiles;
    }
    Ok(())
}
#[no_mangle]
unsafe extern "C" fn eh_controller_key(
    guid: *const c_char,
    serial: *const c_char,
    ordinal: u32,
    out: *mut c_char,
    cap: usize,
) {
    if guid.is_null() || out.is_null() || cap < 2 {
        return;
    }
    let guid = CStr::from_ptr(guid).to_string_lossy();
    let serial = if serial.is_null() {
        None
    } else {
        CStr::from_ptr(serial)
            .to_str()
            .ok()
            .filter(|s| !s.is_empty())
    };
    let key = if let Some(serial) = serial {
        format!(
            "{guid}:{}:{ordinal}",
            &snapshots::digest(serial.as_bytes())[..16]
        )
    } else {
        format!("{guid}:{ordinal}")
    };
    if key.len() >= cap {
        *out = 0;
        return;
    }
    std::ptr::copy_nonoverlapping(key.as_ptr(), out.cast(), key.len());
    *out.add(key.len()) = 0;
}
#[no_mangle]
unsafe extern "C" fn eh_controller_assignment(id: *const c_char) -> i32 {
    if id.is_null() {
        return -1;
    }
    let Ok(id) = CStr::from_ptr(id).to_str() else {
        return -1;
    };
    PROFILES
        .lock()
        .unwrap()
        .iter()
        .find(|p| p.id == id)
        .map_or(-2, |p| {
            p.player
                .map_or(-1, |n| if n == 0 { -2 } else { n as i32 - 1 })
        })
}
unsafe fn path(ptr: *const c_char) -> Option<PathBuf> {
    if ptr.is_null() {
        None
    } else {
        CStr::from_ptr(ptr).to_str().ok().map(PathBuf::from)
    }
}
#[no_mangle]
unsafe extern "C" fn eh_atomic_write(
    file: *const c_char,
    bytes: *const u8,
    len: usize,
    backup: i32,
) -> i32 {
    if bytes.is_null() || len > snapshots::MAX_STATE {
        return 0;
    }
    let Some(file) = path(file) else {
        return 0;
    };
    match snapshots::atomic_write(&file, std::slice::from_raw_parts(bytes, len), backup != 0) {
        Ok(()) => 1,
        Err(e) => {
            eprintln!("Save commit: {e}");
            0
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_snapshot_save(file: *const c_char, bytes: *const u8, len: usize) -> i32 {
    if bytes.is_null() || len == 0 || len > snapshots::MAX_STATE {
        return 0;
    }
    let Some(file) = path(file) else {
        return 0;
    };
    let Some(id) = IDENTITY.get() else {
        return 0;
    };
    match snapshots::save(&file, id, std::slice::from_raw_parts(bytes, len)) {
        Ok(()) => 1,
        Err(e) => {
            eprintln!("Snapshot save: {e}");
            0
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_snapshot_size(file: *const c_char) -> usize {
    let Some(file) = path(file) else {
        return 0;
    };
    let Some(id) = IDENTITY.get() else {
        return 0;
    };
    snapshots::inspect(&file)
        .ok()
        .filter(|h| h.identity.restores_with(id, same_source()))
        .map_or(0, |h| h.size)
}
/// 1 when a restorable state was saved under different engine settings: the likely reason an engine refuses it.
#[no_mangle]
unsafe extern "C" fn eh_snapshot_settings_differ(file: *const c_char) -> i32 {
    let (Some(file), Some(id)) = (path(file), IDENTITY.get()) else {
        return 0;
    };
    snapshots::inspect(&file).is_ok_and(|h| {
        h.identity.restores_with(id, same_source()) && h.identity.options != id.options
    }) as i32
}
#[no_mangle]
unsafe extern "C" fn eh_snapshot_load(
    file: *const c_char,
    bytes: *mut u8,
    capacity: usize,
) -> usize {
    if bytes.is_null() || capacity > snapshots::MAX_STATE {
        return 0;
    }
    let Some(file) = path(file) else {
        return 0;
    };
    let Some(id) = IDENTITY.get() else {
        return 0;
    };
    match snapshots::load_into_with(
        &file,
        id,
        same_source(),
        std::slice::from_raw_parts_mut(bytes, capacity),
    ) {
        Ok(len) => len,
        Err(e) => {
            eprintln!("Snapshot restore: {e}");
            0
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_controller_profile(raw: *const c_char) -> i32 {
    if raw.is_null() {
        return 0;
    }
    let Ok(raw) = CStr::from_ptr(raw).to_str() else {
        return 0;
    };
    if raw.len() > 1024 {
        return 0;
    }
    let Ok(profile) = serde_json::from_str::<Profile>(raw) else {
        return 0;
    };
    if profile.validate().is_err() {
        return 0;
    }
    let mut profiles = PROFILES.lock().unwrap();
    let mut next = profiles.clone();
    if let Some(old) = next.iter_mut().find(|p| p.id == profile.id) {
        *old = profile;
    } else {
        next.push(profile);
    }
    if emuhall_player_runtime::input::validate_profiles(&next).is_err() {
        return 0;
    }
    *profiles = next;
    1
}
#[no_mangle]
unsafe extern "C" fn eh_controller_forget(id: *const c_char) {
    if !id.is_null() {
        if let Ok(id) = CStr::from_ptr(id).to_str() {
            PROFILES.lock().unwrap().retain(|p| p.id != id);
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_controller_route(
    id: *const c_char,
    default_port: u32,
    pad: *mut Pad,
) -> i32 {
    if id.is_null() || pad.is_null() {
        return -1;
    }
    let Ok(id) = CStr::from_ptr(id).to_str() else {
        return -1;
    };
    let profiles = PROFILES.lock().unwrap();
    if let Some(profile) = profiles.iter().find(|p| p.id == id) {
        *pad = profile.apply(*pad);
        profile.player.map_or(-1, |p| {
            if p == 0 && default_port < 4 {
                default_port as i32
            } else {
                p as i32 - 1
            }
        })
    } else {
        ((*pad).lx, (*pad).ly) = emuhall_player_runtime::input::deadzone((*pad).lx, (*pad).ly, 24);
        ((*pad).rx, (*pad).ry) = emuhall_player_runtime::input::deadzone((*pad).rx, (*pad).ry, 26);
        if default_port < 4 {
            default_port as i32
        } else {
            -1
        }
    }
}
/// The rewind history and the thread that packs it. The game's thread only fills a buffer and hands it over, so keeping
/// a moment costs it the engine's own save and nothing else.
#[derive(Default)]
struct Recorder {
    timeline: Option<Timeline>, // None while the packing thread has it
    pending: Option<Moment>,
    spare: Vec<u64>,
    started: bool,
    pace: Pace,
    room: Room,
}
const HISTORY_BYTES: usize = 64 * 1024 * 1024;
/// A minute at 60 frames a second.
const HISTORY_FRAMES: u64 = 3600;
static RECORDER: Mutex<Option<Recorder>> = Mutex::new(None);
static RECORDER_CHANGED: Condvar = Condvar::new();
fn recorder() -> MutexGuard<'static, Option<Recorder>> {
    let mut guard = RECORDER.lock().unwrap();
    guard.get_or_insert_with(|| Recorder {
        timeline: Some(Timeline::new(HISTORY_BYTES, HISTORY_FRAMES)),
        ..Default::default()
    });
    guard
}
/// The history, once the packing thread is done with the last moment.
fn history<T>(with: impl FnOnce(&mut Timeline) -> T) -> T {
    let mut guard = RECORDER_CHANGED
        .wait_while(recorder(), |r| {
            r.as_ref()
                .is_some_and(|r| r.timeline.is_none() || r.pending.is_some())
        })
        .unwrap();
    with(guard.as_mut().unwrap().timeline.as_mut().unwrap())
}
fn pack_moments() {
    loop {
        let mut guard = RECORDER_CHANGED
            .wait_while(recorder(), |r| {
                r.as_ref().is_some_and(|r| r.pending.is_none())
            })
            .unwrap();
        let r = guard.as_mut().unwrap();
        let (Some(moment), Some(mut timeline)) = (r.pending.take(), r.timeline.take()) else {
            continue;
        };
        drop(guard);
        let spare = timeline.push(moment);
        let mut guard = recorder();
        let r = guard.as_mut().unwrap();
        r.timeline = Some(timeline);
        r.spare = spare;
        drop(guard);
        RECORDER_CHANGED.notify_all();
    }
}
/// Room for the next moment, or null when it does not fit in the history (`*fits` is then 0) or the last one is still
/// being packed (this moment is skipped). The buffer stays valid until the next call into the history.
#[no_mangle]
unsafe extern "C" fn eh_history_buffer(
    bytes: usize,
    budget: usize,
    fps: f64,
    fits: *mut i32,
) -> *mut c_void {
    let mut guard = recorder();
    let r = guard.as_mut().unwrap();
    let Some(timeline) = r.timeline.as_mut().filter(|_| r.pending.is_none()) else {
        *fits = 1;
        return std::ptr::null_mut();
    };
    timeline.set_budget(budget);
    timeline.set_max_age(r.pace.reach(fps), r.pace.least(fps));
    r.room = timeline.room();
    *fits = timeline.fits(bytes) as i32;
    if *fits == 0 {
        return std::ptr::null_mut();
    }
    if r.spare.is_empty() {
        r.spare = vec![0; words_for(bytes)];
    } else {
        r.spare.resize(words_for(bytes), 0);
    }
    r.spare.as_mut_ptr().cast()
}
/// Keeps what was written into the buffer: `state` bytes of the engine's and `total` with what follows them.
#[no_mangle]
extern "C" fn eh_history_commit(state: usize, total: usize, frame: u64) {
    let mut guard = recorder();
    let r = guard.as_mut().unwrap();
    let words = std::mem::take(&mut r.spare);
    if state == 0 || state > total || words.len() < words_for(total) {
        return;
    }
    let moment = Moment {
        words,
        state_len: state,
        total_len: total,
        frame,
    };
    if !r.started {
        r.started = std::thread::Builder::new()
            .name("rewind".into())
            .spawn(pack_moments)
            .is_ok();
    }
    if r.started {
        r.pending = Some(moment);
        drop(guard);
        RECORDER_CHANGED.notify_all();
    } else if let Some(timeline) = r.timeline.as_mut() {
        r.spare = timeline.push(moment);
    }
}
/// What keeping the last moment cost: in all, the most inside one frame, and the game's own work on that frame. Returns
/// how many frames to wait for the next one, or 0 when the game stops for too long at each; `*reach` gets the seconds the history now reaches back, when that changed.
#[no_mangle]
unsafe extern "C" fn eh_history_cost(
    total_ms: f64,
    hold_ms: f64,
    run_ms: f64,
    frame_ms: f64,
    timed: i32,
    reach: *mut u32,
) -> i32 {
    let mut guard = recorder();
    let r = guard.as_mut().unwrap();
    let cost = Cost {
        total_ms,
        hold_ms,
        run_ms,
        frame_ms,
        timed: timed != 0,
    };
    if r.pace.note(cost, r.room) {
        *reach = r.pace.reach_s();
    }
    if r.pace.hopeless() {
        // Turning rewind on again measures anew.
        r.pace = Pace::default();
        return 0;
    }
    r.pace.gap() as i32
}
/// Forgets everything and gives the memory back.
#[no_mangle]
extern "C" fn eh_history_clear() {
    history(|t| t.clear());
    recorder().as_mut().unwrap().spare = Vec::new();
}
#[no_mangle]
extern "C" fn eh_history_size() -> usize {
    history(|t| t.count())
}
/// Frames between the oldest moment kept and the newest.
#[no_mangle]
extern "C" fn eh_history_span() -> u64 {
    history(|t| t.span())
}
/// The frame of the moment before the newest; 0 when there is none.
#[no_mangle]
unsafe extern "C" fn eh_history_before(frame: *mut u64) -> i32 {
    history(|t| t.before()).map(|f| *frame = f).is_some() as i32
}
/// Drops the newest moment for the one before it; 0 at the beginning of the history.
#[no_mangle]
extern "C" fn eh_history_step() -> i32 {
    history(|t| t.step_back()) as i32
}
/// The newest moment, valid until the next call into the history; null when there is none.
#[no_mangle]
unsafe extern "C" fn eh_history_newest(
    state: *mut usize,
    total: *mut usize,
    frame: *mut u64,
) -> *const c_void {
    history(|t| {
        t.newest().map_or(std::ptr::null(), |m| {
            *state = m.state_len;
            *total = m.total_len;
            *frame = m.frame;
            m.words.as_ptr().cast()
        })
    })
}

#[no_mangle]
unsafe extern "C" fn eh_video_filter(pixels: *mut u32, w: u32, h: u32, mode: u32) -> i32 {
    if pixels.is_null() || w == 0 || h == 0 || w > 2048 || h > 2048 {
        return 0;
    }
    emuhall_player_runtime::video::filter(
        std::slice::from_raw_parts_mut(pixels, (w * h) as usize),
        w as usize,
        h as usize,
        mode,
    ) as i32
}

#[no_mangle]
unsafe extern "C" fn eh_snapshot_legacy_size(file: *const c_char) -> usize {
    path(file)
        .and_then(|p| snapshots::legacy_size(&p).ok())
        .unwrap_or(0)
}
#[no_mangle]
unsafe extern "C" fn eh_snapshot_legacy_load(
    file: *const c_char,
    bytes: *mut u8,
    capacity: usize,
) -> usize {
    if bytes.is_null() || capacity > snapshots::MAX_STATE {
        return 0;
    }
    let Some(file) = path(file) else {
        return 0;
    };
    snapshots::load_legacy_into(&file, std::slice::from_raw_parts_mut(bytes, capacity)).unwrap_or(0)
}

static MEMORY_CHEATS_ACTIVE: std::sync::atomic::AtomicBool =
    std::sync::atomic::AtomicBool::new(false);
#[no_mangle]
pub extern "C" fn eh_memory_cheat_active() -> i32 {
    MEMORY_CHEATS_ACTIVE.load(std::sync::atomic::Ordering::Relaxed) as i32
}
static MEMORY_CHEATS: Mutex<Vec<Option<emuhall_player_runtime::cheats::Program>>> =
    Mutex::new(Vec::new());
#[no_mangle]
pub unsafe extern "C" fn eh_memory_cheat_set(
    index: u32,
    kind: u32,
    code: *const c_char,
    size: usize,
) -> i32 {
    if index >= 32 || code.is_null() {
        return 0;
    }
    let Ok(code) = CStr::from_ptr(code).to_str() else {
        return 0;
    };
    let Ok(program) = emuhall_player_runtime::cheats::Program::parse(kind, code) else {
        return 0;
    };
    if !program.fits(size) {
        return 0;
    }
    let mut list = MEMORY_CHEATS.lock().unwrap();
    list.resize_with(32, || None);
    list[index as usize] = Some(program);
    MEMORY_CHEATS_ACTIVE.store(true, std::sync::atomic::Ordering::Relaxed);
    1
}
#[no_mangle]
pub extern "C" fn eh_memory_cheat_reset() {
    MEMORY_CHEATS_ACTIVE.store(false, std::sync::atomic::Ordering::Relaxed);
    MEMORY_CHEATS.lock().unwrap().clear();
}
#[no_mangle]
pub unsafe extern "C" fn eh_memory_cheat_apply(pointer: *mut u8, size: usize) {
    if pointer.is_null() || size == 0 || size > 512 * 1024 * 1024 {
        return;
    }
    let list = MEMORY_CHEATS.lock().unwrap();
    if list.is_empty() {
        return;
    }
    let ram = std::slice::from_raw_parts_mut(pointer, size);
    for program in list.iter().flatten() {
        program.apply(ram);
    }
}
