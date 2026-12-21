//! Android: the player runs in its own process (PlayerActivity, ":player"), crash-isolated from the launcher as the
//! worker process is on a computer. SDL's activity loads this library and calls `SDL_main` on its own thread with the
//! arguments the activity passes: the same command line as the desktop player
//! (CORE CONTENT SAVE FRAMES window). The activity sets the environment (EMUHALL_SYSTEM and the like) before loading.
//!
//! There is no parent process to hold pipes, so the launcher opens a loopback socket and passes its port and a one-time
//! token: the player connects, sends the token, and the socket becomes its stdin and stdout. The line protocol the
//! desktop player speaks over pipes is unchanged. Engine messages go to the session log the launcher names.
use std::{
    ffi::{c_char, c_int, c_void, CStr},
    io::Write,
    net::TcpStream,
    os::fd::{AsRawFd, IntoRawFd},
};

extern "C" {
    fn dup2(old: c_int, new: c_int) -> c_int;
    fn fflush(stream: *mut std::ffi::c_void) -> c_int;
    fn _exit(code: c_int) -> !;
    fn eh_android_pad(
        slot: c_int,
        buttons: c_int,
        lx: c_int,
        ly: c_int,
        rx: c_int,
        ry: c_int,
        lt: c_int,
        rt: c_int,
    );
    fn eh_android_pad_device(
        env: *mut c_void,
        slot: c_int,
        name: *mut c_void,
        vendor: c_int,
        product: c_int,
    );
}

// Controllers, as PlayerActivity.kt reads them with Android's input APIs (gamepad.c keeps them). Exported from Rust so
// they survive the library's export list; the C side does the work.

/// # Safety
/// Called by the Java VM (PlayerActivity.nativePad).
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn Java_dev_emuhall_desktop_PlayerActivity_nativePad(
    _env: *mut c_void,
    _class: *mut c_void,
    slot: c_int,
    buttons: c_int,
    lx: c_int,
    ly: c_int,
    rx: c_int,
    ry: c_int,
    lt: c_int,
    rt: c_int,
) {
    eh_android_pad(slot, buttons, lx, ly, rx, ry, lt, rt);
}

/// # Safety
/// Called by the Java VM (PlayerActivity.nativePadDevice) with its JNI environment and a string or null.
#[no_mangle]
pub unsafe extern "C" fn Java_dev_emuhall_desktop_PlayerActivity_nativePadDevice(
    env: *mut c_void,
    _class: *mut c_void,
    slot: c_int,
    name: *mut c_void,
    vendor: c_int,
    product: c_int,
) {
    eh_android_pad_device(env, slot, name, vendor, product);
}

/// The launcher's questions about a game file (`crate::query`), asked in the launcher's own process: `args` is a JSON
/// array of the command line, the answer a JSON object {"code","text"} to give back to `emuhall_host_query_free`.
/// Only file reading runs here (no engine is loaded), so this does not weaken the player's process isolation.
///
/// # Safety
/// `args` is a NUL-terminated string or null.
#[no_mangle]
pub unsafe extern "C" fn emuhall_host_query(args: *const c_char) -> *mut c_char {
    let args = if args.is_null() {
        Vec::new()
    } else {
        serde_json::from_slice::<Vec<String>>(CStr::from_ptr(args).to_bytes()).unwrap_or_default()
    };
    let answer = match crate::query(&args) {
        Some((code, text)) => serde_json::json!({"code": code, "text": text}),
        None => serde_json::json!({"code": 64, "text": "Unknown question"}),
    };
    std::ffi::CString::new(answer.to_string())
        .map_or(std::ptr::null_mut(), std::ffi::CString::into_raw)
}

/// # Safety
/// `answer` came from `emuhall_host_query` and is freed once.
#[no_mangle]
pub unsafe extern "C" fn emuhall_host_query_free(answer: *mut c_char) {
    if !answer.is_null() {
        drop(std::ffi::CString::from_raw(answer));
    }
}

fn connect_launcher() -> Result<(), String> {
    if let Ok(dir) = std::env::var("EMUHALL_WORKING_DIRECTORY") {
        let _ = std::env::set_current_dir(dir);
    }
    if let Ok(path) = std::env::var("EMUHALL_LOG_FILE") {
        if let Ok(log) = std::fs::OpenOptions::new()
            .append(true)
            .create(true)
            .open(path)
        {
            unsafe { dup2(log.into_raw_fd(), 2) };
        }
    }
    let (Ok(port), Ok(token)) = (
        std::env::var("EMUHALL_CONTROL_PORT"),
        std::env::var("EMUHALL_CONTROL_TOKEN"),
    ) else {
        return Ok(()); // Started without a launcher (a test): plain window mode.
    };
    let port: u16 = port.parse().map_err(|_| "Invalid launcher port")?;
    let mut stream = TcpStream::connect(("127.0.0.1", port))
        .map_err(|e| format!("Launcher unreachable: {e}"))?;
    stream
        .write_all(format!("{token}\n").as_bytes())
        .map_err(|e| e.to_string())?;
    let fd = stream.as_raw_fd();
    unsafe {
        dup2(fd, 0);
        dup2(fd, 1);
    }
    std::mem::forget(stream); // fd 0 and 1 now carry it for the rest of the process.
    Ok(())
}

/// The engine settings probe (OptionsProbeService.kt, its own ":probe" process, no window): the player's "inspect"
/// mode only, with the command line (CORE CONTENT SAVE FRAMES inspect) as a JSON array in EMUHALL_PROBE_ARGS. Like a
/// game it connects back to the launcher and reports how it ended; the service then ends the process.
///
/// # Safety
/// Called by the Java VM (OptionsProbeService.nativeInspect).
#[no_mangle]
pub unsafe extern "C" fn Java_dev_emuhall_desktop_OptionsProbeService_nativeInspect(
    _env: *mut c_void,
    _class: *mut c_void,
) -> c_int {
    let mut args = vec!["emuhall-core-host".to_owned()];
    args.extend(
        std::env::var("EMUHALL_PROBE_ARGS")
            .ok()
            .and_then(|text| serde_json::from_str::<Vec<String>>(&text).ok())
            .unwrap_or_default(),
    );
    // Nothing that opens a window or a game: this process has no activity.
    if args.len() != 6 || args[5] != "inspect" {
        return 2;
    }
    if let Err(error) = connect_launcher() {
        eprintln!("{error}");
        return 2;
    }
    finish(super::run(args))
}

/// The launcher learns how the player ended from this line, then from the connection closing.
fn finish(code: i32) -> i32 {
    unsafe { fflush(std::ptr::null_mut()) };
    let mut out = std::io::stdout();
    let _ = writeln!(out, "{{\"event\":\"worker-exit\",\"code\":{code}}}");
    let _ = out.flush();
    code
}

/// # Safety
/// Called by SDL with `argc` valid NUL-terminated strings in `argv`.
#[no_mangle]
pub unsafe extern "C" fn SDL_main(argc: c_int, argv: *mut *mut c_char) -> c_int {
    let args: Vec<String> = (0..argc.max(0) as usize)
        .map(|i| {
            unsafe { CStr::from_ptr(*argv.add(i)) }
                .to_string_lossy()
                .into_owned()
        })
        .collect();
    if let Err(error) = connect_launcher() {
        eprintln!("{error}");
        unsafe { _exit(2) };
    }
    // The process ends here too: the player's C state is set up once per process, so every game gets a fresh one.
    // _exit, not exit: exit runs the process's static destructors while Android's own threads (the view renderer,
    // "hwuiTask") still use them, which aborted every game on close ("pthread_mutex_lock called on a destroyed mutex")
    // and reported a crash. Everything the player keeps is written and flushed before this point.
    let code = finish(super::run(args));
    unsafe { _exit(code) }
}
