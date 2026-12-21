//! The player executable (desktop). The player itself is in lib.rs, shared with the Android player library.
fn main() {
    std::process::exit(emuhall_core_host::run(std::env::args().collect()));
}
