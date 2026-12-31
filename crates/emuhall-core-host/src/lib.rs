#[cfg(target_os = "android")]
mod android;
mod content_identity;
mod disc;
#[cfg(not(windows))]
mod http;
mod netplay;
mod runtime;
mod writer;
use std::ffi::{c_char, c_int, CString};
extern "C" {
    fn eh_citra_content(
        core: *const c_char,
        user: *const c_char,
        input: *const c_char,
        mode: c_int,
        id: *mut u64,
        title: *mut c_char,
        title_cap: usize,
        launch: *mut c_char,
        launch_cap: usize,
        folder: *mut c_char,
        folder_cap: usize,
    ) -> c_int;
    fn eh_pad_read(pad: *mut emuhall_player_runtime::input::Pad);
    fn eh_pad_read_port(port: u32, pad: *mut emuhall_player_runtime::input::Pad);
    fn eh_pad_list();
    fn eh_pad_gestures() -> u32;
    fn eh_desktop_smoke() -> c_int;
    fn eh_shader_smoke() -> c_int;
    fn eh_vk_count_devices() -> c_int;
    fn eh_pad_init() -> c_int;
    fn eh_pad_probe();
    fn eh_pad_shutdown();
    fn eh_ra_hash(system: *const c_char, path: *const c_char, out: *mut c_char) -> c_int;
    fn eh_run(
        core: *const c_char,
        content: *const c_char,
        save: *const c_char,
        frames: u32,
        mode: c_int,
        parent: usize,
    ) -> c_int;
}

/// The player's one-line questions about a game file: "--ra-hash <system> <file>" (the RetroAchievements fingerprint,
/// which PlayerHall identifies games by) and "--identify-n64 <file> <mupen64plus.ini>". Returns the exit code and the
/// answer (or the error) when `args` is one of them. On a computer the launcher runs the player to ask; on Android,
/// where the player is a library of the app, the launcher calls it through `emuhall_host_query` (android.rs).
pub fn query(args: &[String]) -> Option<(i32, String)> {
    let fingerprint = |system: &str, file: &str| -> anyhow::Result<String> {
        let (system, path) = (CString::new(system)?, CString::new(file)?);
        let mut out = [0 as c_char; 33];
        anyhow::ensure!(
            unsafe { eh_ra_hash(system.as_ptr(), path.as_ptr(), out.as_mut_ptr()) } != 0,
            "Cannot fingerprint this file"
        );
        Ok(unsafe { std::ffi::CStr::from_ptr(out.as_ptr()) }
            .to_string_lossy()
            .to_string())
    };
    if args.len() == 4 && args[1] == "--ra-hash" {
        return Some(match fingerprint(&args[2], &args[3]) {
            Ok(hash) => (0, hash),
            Err(_) => (1, String::new()),
        });
    }
    if args.len() == 4 && args[1] == "--identify-n64" {
        let result = fingerprint("n64", &args[2]).and_then(|hash| {
            let title = content_identity::n64_title(std::path::Path::new(&args[3]), &hash)?;
            Ok(serde_json::json!({"title":title,"source":"mupen64plus-rom-catalog"}).to_string())
        });
        return Some(match result {
            Ok(value) => (0, value),
            Err(error) => (1, error.to_string()),
        });
    }
    None
}
/// The player: rgs as on the command line (args[0] is the program). Returns the process exit code. The PC executable
/// (main.rs) calls it with its own arguments; on Android, SDL's activity calls it through SDL_main (android.rs).
pub fn run(args: Vec<String>) -> i32 {
    // One public, read-only request and one badge download through the same code games use (support diagnostic).
    #[cfg(not(windows))]
    if args.len() == 2 && args[1] == "--check-retroachievements" {
        let report = http::self_check();
        println!("{report}");
        return if report["ok"] == true { 0 } else { 1 };
    }
    // Graphics cards with Vulkan 1.1 (the launcher's Automatic renderer choice; CPU drivers are listed on stderr but
    // not counted).
    if args.len() == 2 && args[1] == "--check-vulkan" {
        let devices = unsafe { eh_vk_count_devices() };
        println!(
            "{}",
            serde_json::json!({"devices": devices.max(0), "loader": devices >= 0})
        );
        return 0;
    }
    if let Some((code, text)) = query(&args) {
        if code == 0 {
            println!("{text}");
        } else if !text.is_empty() {
            eprintln!("{text}");
        }
        return code;
    }
    if args.len() == 6 && args[1] == "--3ds-content" {
        let result = (|| -> anyhow::Result<serde_json::Value> {
            let core = CString::new(args[2].as_str())?;
            let user = CString::new(args[3].as_str())?;
            let input = CString::new(args[4].as_str())?;
            let mode: i32 = args[5].parse()?;
            let (mut id, mut title, mut launch, mut folder) =
                (0u64, [0; 1024], [0; 32768], [0; 32768]);
            let status = unsafe {
                eh_citra_content(
                    core.as_ptr(),
                    user.as_ptr(),
                    input.as_ptr(),
                    mode,
                    &mut id,
                    title.as_mut_ptr(),
                    title.len(),
                    launch.as_mut_ptr(),
                    launch.len(),
                    folder.as_mut_ptr(),
                    folder.len(),
                )
            };
            let text = |bytes: &[c_char]| {
                unsafe { std::ffi::CStr::from_ptr(bytes.as_ptr()) }
                    .to_string_lossy()
                    .to_string()
            };
            Ok(
                serde_json::json!({"status":status,"titleId":format!("{id:016x}"),"title":text(&title),"launch":text(&launch),"folder":text(&folder)}),
            )
        })();
        match result {
            Ok(value) => println!("{value}"),
            Err(error) => {
                eprintln!("{error}");
                return 2;
            }
        }
        return 0;
    }
    if args.len() == 2 && args[1] == "--input-test" {
        use std::{
            io::Read,
            sync::{
                atomic::{AtomicBool, Ordering},
                Arc,
            },
            time::{Duration, Instant},
        };
        if let Err(error) = runtime::initialize_profiles() {
            eprintln!("{error}");
            return 2;
        }
        let alive = Arc::new(AtomicBool::new(true));
        let reader = alive.clone();
        std::thread::spawn(move || {
            let _ = std::io::stdin().read(&mut [0]);
            reader.store(false, Ordering::SeqCst);
        });
        unsafe {
            eh_pad_init();
            eh_pad_probe();
        }
        let start = Instant::now();
        let mut tick = 0;
        while alive.load(Ordering::SeqCst) && start.elapsed() < Duration::from_secs(120) {
            let mut first = emuhall_player_runtime::input::Pad::default();
            unsafe {
                eh_pad_read(&mut first);
            }
            if tick % 30 == 0 {
                unsafe {
                    eh_pad_list();
                }
            }
            let ports: Vec<_> = (0..4)
                .map(|port| {
                    let mut pad = emuhall_player_runtime::input::Pad::default();
                    unsafe {
                        eh_pad_read_port(port, &mut pad);
                    }
                    serde_json::json!({"buttons":pad.buttons,"axes":[pad.lx,pad.ly,pad.rx,pad.ry]})
                })
                .collect();
            println!(
                "{}",
                serde_json::json!({"event":"controller-input","ports":ports,"gestures":unsafe {eh_pad_gestures()}})
            );
            tick += 1;
            std::thread::sleep(Duration::from_millis(16));
        }
        unsafe {
            eh_pad_shutdown();
        }
        return 0;
    }
    if args.len() == 3 && args[1] == "--relay-listen" {
        let result = args[2]
            .parse()
            .map_err(anyhow::Error::from)
            .and_then(|address| {
                emuhall_player_runtime::relay::serve(
                    address,
                    std::env::var("EMUHALL_RELAY_SIGNING_KEY")?,
                )
                .map_err(anyhow::Error::from)
            });
        if let Err(error) = result {
            eprintln!("Relay: {error}");
            return 2;
        }
        return 0;
    }
    if args.len() == 2 && args[1] == "--shader-smoke" {
        return if unsafe { eh_shader_smoke() } != 0 {
            0
        } else {
            1
        };
    }
    if args.len() == 2 && args[1] == "--sdl-smoke" {
        return if unsafe { eh_desktop_smoke() } != 0 {
            0
        } else {
            1
        };
    }
    if args.len() == 2 && args[1] == "--controllers" {
        if let Err(error) = runtime::initialize_profiles() {
            eprintln!("Controller profiles: {error}");
            return 2;
        }
        unsafe {
            eh_pad_init();
            eh_pad_probe();
            eh_pad_shutdown();
        }
        return 0;
    }
    if args.len() == 3 && args[1] == "--export-test-core" {
        std::fs::copy(env!("EH_CORE_VALID"), &args[2]).expect("copy test engine");
        return 0;
    }
    if args.len() != 6 {
        eprintln!(
            "Usage: emuhall-core-host CORE CONTENT SAVE FRAMES headless|window|control|embed:HWND"
        );
        return 2;
    }
    let frames = match args[4].parse::<u32>() {
        Ok(n) if n <= 10_000_000 => n,
        _ => {
            eprintln!("Invalid frame limit");
            return 2;
        }
    };
    // `control` and `embed:` read launcher commands from stdin and report events on stdout.
    let (mode, parent) = match args[5].as_str() {
        "headless" => (0, 0),
        "window" => (1, 0),
        "control" => (3, 0),
        "inspect" => (4, 0),
        other => match other
            .strip_prefix("embed:")
            .and_then(|h| h.parse::<usize>().ok())
        {
            Some(parent) if parent != 0 => (2, parent),
            _ => return 2,
        },
    };
    if mode != 4 {
        if let Err(error) = runtime::initialize(
            std::path::Path::new(&args[1]),
            std::path::Path::new(&args[2]),
            std::path::Path::new(&args[3]),
        ) {
            eprintln!("Cannot prepare runtime: {error}");
            return 2;
        }
    }
    let core = CString::new(args[1].as_str()).unwrap();
    let content = CString::new(args[2].as_str()).unwrap();
    let save = CString::new(args[3].as_str()).unwrap();
    // Only our narrow bridge crosses Rust FFI. All Libretro types come from the pinned upstream header.
    unsafe {
        eh_run(
            core.as_ptr(),
            content.as_ptr(),
            save.as_ptr(),
            frames,
            mode,
            parent,
        )
    }
}

#[cfg(test)]
mod tests {
    use emuhall_player_runtime::input::Pad;
    extern "C" {
        fn eh_pad_rewind(on: std::ffi::c_int);
        fn eh_pad_fast(on: std::ffi::c_int);
        fn eh_pad_combos(key: *const std::ffi::c_char, pad: *mut Pad) -> u32;
    }
    const SELECT: u32 = 1 << 2;
    const L2: u32 = 1 << 12;
    const R2: u32 = 1 << 13;
    const A: u32 = 1 << 8;
    const BACK: u32 = 8;
    const FAST: u32 = 16;
    /// What the game gets of these buttons, and the gesture seen.
    fn press(key: &std::ffi::CStr, buttons: u32) -> (u32, u32) {
        let trigger = |b| if buttons & b != 0 { 30000 } else { 0 };
        let mut pad = Pad { buttons, lx: 0, ly: 0, rx: 0, ry: 0, lt: trigger(L2), rt: trigger(R2), guide: 0 };
        let seen = unsafe { eh_pad_combos(key.as_ptr(), &mut pad) };
        assert_eq!((pad.lt != 0, pad.rt != 0), (pad.buttons & L2 != 0, pad.buttons & R2 != 0));
        (pad.buttons, seen)
    }
    #[test]
    fn select_with_l2_and_with_r2_never_reach_the_game() {
        let (one, two) = (c"one", c"two");
        unsafe {
            eh_pad_rewind(1);
            eh_pad_fast(1);
        }
        assert_eq!(press(one, R2 | A), (R2 | A, 0), "R2 alone is the game's");
        assert_eq!(press(one, 0), (0, 0));
        assert_eq!(press(one, SELECT), (SELECT, 0));
        assert_eq!(press(one, SELECT | R2 | A), (A, FAST));
        assert_eq!(press(two, SELECT), (SELECT, 0), "another controller is not held");
        assert_eq!(press(one, R2), (0, 0), "Select let go first");
        assert_eq!(press(one, SELECT | R2), (0, FAST), "and pressed again");
        // From one to the other without letting Select go, there and back.
        assert_eq!(press(one, SELECT), (0, 0));
        assert_eq!(press(one, SELECT | L2), (0, BACK));
        assert_eq!(press(one, SELECT | L2 | R2), (0, BACK), "all three: rewind");
        assert_eq!(press(one, SELECT | R2), (0, FAST));
        assert_eq!(press(one, SELECT), (0, 0));
        assert_eq!(press(one, 0), (0, 0));
        assert_eq!(press(one, SELECT | L2), (0, BACK));
        assert_eq!(press(one, 0), (0, 0));
        assert_eq!(press(one, SELECT), (SELECT, 0), "all up: the buttons are the game's again");
        // A game that cannot rewind keeps Select + L2; without fast forward (online play) it keeps Select + R2.
        unsafe {
            eh_pad_rewind(2);
            eh_pad_fast(0);
        }
        assert_eq!(press(one, 0), (0, 0));
        assert_eq!(press(one, SELECT | L2), (SELECT | L2, BACK));
        assert_eq!(press(one, SELECT | R2), (SELECT | R2, 0));
    }
}
