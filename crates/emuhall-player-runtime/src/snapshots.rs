use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use ring::digest::{Context as Hash, SHA256};
use std::{
    fs,
    io::{Read, Seek, SeekFrom, Write},
    path::Path,
};

/// Verified state, payload stored as is (states written before compression).
const MAGIC: &[u8; 8] = b"EHSAVE01";
/// Verified state, payload deflate-compressed. Emulator states are mostly empty or repeated memory: a 96 MB PS2
/// state is a few MB. The header still describes the uncompressed payload (size and digest).
const MAGIC_PACKED: &[u8; 8] = b"EHSAVE02";
pub const MAX_STATE: usize = 256 * 1024 * 1024;
const MAX_HEADER: usize = 4096;

// Reviewed Windows Mupen build transition: only GLSM texture-deletion bookkeeping
// changed. The CPU/RAM serializer is unchanged; an old saved scene was restored,
// paused/unpaused, and re-saved with the fixed build. No version-wide bypass.
const MUPEN_BEFORE_TEXTURE_FIX: &str =
    "11f7116285e60c961650f855ad108634cf7cd3445b83372d65f1dd29e85563c2";
const MUPEN_AFTER_TEXTURE_FIX: &str =
    "21f97e4e7e123e1c698c1e3322153ccd009933b9badd0ccb107d5a26f79b8c90";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Identity {
    pub game: String,
    pub core: String,
    pub options: String,
    pub target: String,
}
impl Identity {
    /// Whether a state saved under `self` may be restored by `running`: same game bytes, exact engine build
    /// (or the one reviewed graphics-only transition below) and platform. Engine options are not part of a state's format; the payload
    /// checksum still applies and the engine itself rejects a state it cannot restore.
    pub fn restores(&self, running: &Identity) -> bool {
        self.game == running.game
            && self.target == running.target
            && (self.core == running.core
                || (self.target == "x86_64-windows"
                    && self.core == MUPEN_BEFORE_TEXTURE_FIX
                    && running.core == MUPEN_AFTER_TEXTURE_FIX))
    }
    /// `restores`, also accepting a state saved by another build of the same engine made from the same upstream
    /// source. `same_source` lists those builds' file hashes (the player works them out from the engines' build
    /// records). Rebuilding an engine with another compiler or build script changes its file, not the format of its
    /// states; the game and platform must still match, the payload checksum still applies, and the engine itself
    /// still rejects a state it cannot restore.
    pub fn restores_with(&self, running: &Identity, same_source: &[String]) -> bool {
        self.restores(running)
            || (self.game == running.game
                && self.target == running.target
                && same_source.contains(&self.core))
    }
    /// The first identity part that differs, for an actionable message.
    pub fn mismatch(&self, running: &Identity) -> &'static str {
        if self.game != running.game {
            "This state belongs to a different version of the game"
        } else if self.core != running.core {
            "This state was saved with a different emulator version. Choose that version in Settings › Consoles to load it"
        } else {
            "This state was saved on a different kind of computer"
        }
    }
    pub fn validate(&self) -> Result<()> {
        for hash in [&self.game, &self.core, &self.options] {
            if hash.len() != 64 || !hash.bytes().all(|b| b.is_ascii_hexdigit()) {
                bail!("Invalid snapshot identity");
            }
        }
        if self.target.is_empty()
            || self.target.len() > 64
            || !self
                .target
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
        {
            bail!("Invalid snapshot target");
        }
        Ok(())
    }
    pub fn local(game: String, core: String, options: String) -> Self {
        Self {
            game,
            core,
            options,
            target: format!("{}-{}", std::env::consts::ARCH, std::env::consts::OS),
        }
    }
}

#[derive(Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Header {
    pub identity: Identity,
    pub size: usize,
    pub digest: String,
    /// Stored (compressed) payload length; only in EHSAVE02 states.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub packed: Option<usize>,
}
/// SHA-256 with the processor's own instructions where it has them (`ring`; the `sha2` crate runs plain code on ARM):
/// a PS2 or 3DS state is 40 to 130 MB, and loading one waits for this. Same digests as before.
pub fn digest(bytes: &[u8]) -> String {
    let mut sha = Hash::new(&SHA256);
    sha.update(bytes);
    hex(sha)
}
fn hex(sha: Hash) -> String {
    sha.finish()
        .as_ref()
        .iter()
        .flat_map(|byte| [byte >> 4, byte & 15])
        .map(|digit| char::from_digit(digit.into(), 16).unwrap_or('0'))
        .collect()
}
pub fn file_digest(path: &Path) -> Result<String> {
    let mut file = fs::File::open(path)?;
    let mut sha = Hash::new(&SHA256);
    let mut chunk = vec![0; 256 * 1024];
    loop {
        let n = file.read(&mut chunk)?;
        if n == 0 {
            break;
        }
        sha.update(&chunk[..n]);
    }
    Ok(hex(sha))
}
fn read_header(file: &mut fs::File) -> Result<Header> {
    let mut prefix = [0u8; 12];
    file.read_exact(&mut prefix)
        .context("This is an older or incomplete save state")?;
    let packed = &prefix[..8] == MAGIC_PACKED;
    if !packed && &prefix[..8] != MAGIC {
        bail!("This older state has no compatibility information");
    }
    let n = u32::from_le_bytes(prefix[8..12].try_into()?) as usize;
    if !(1..=MAX_HEADER).contains(&n) {
        bail!("Invalid save-state header");
    }
    let mut bytes = vec![0; n];
    file.read_exact(&mut bytes)?;
    let header: Header = serde_json::from_slice(&bytes)?;
    header.identity.validate()?;
    let stored = match (packed, header.packed) {
        (false, None) => header.size,
        (true, Some(stored)) if stored > 0 && stored < header.size => stored,
        _ => bail!("Invalid save-state header"),
    };
    if header.size == 0
        || header.size > MAX_STATE
        || file.metadata()?.len() != (12 + n + stored) as u64
    {
        bail!("Incomplete or oversized save state");
    }
    if header.digest.len() != 64 || !header.digest.bytes().all(|b| b.is_ascii_hexdigit()) {
        bail!("Invalid save-state checksum");
    }
    Ok(header)
}
pub fn inspect(path: &Path) -> Result<Header> {
    read_header(&mut fs::File::open(path)?)
}
/// Older raw states require an explicit user-selected restore; never use this as
/// an automatic fallback for a damaged or mismatched verified state.
pub fn legacy_size(path: &Path) -> Result<usize> {
    legacy_file_size(&mut fs::File::open(path)?)
}
fn legacy_file_size(file: &mut fs::File) -> Result<usize> {
    let size = file.metadata()?.len();
    if size == 0 || size > MAX_STATE as u64 {
        bail!("Invalid older save-state size");
    }
    let mut prefix = [0; 8];
    let n = file.read(&mut prefix)?;
    if prefix[..n] == MAGIC[..n] || prefix[..n] == MAGIC_PACKED[..n] {
        bail!("Verified-format states cannot bypass compatibility checks");
    }
    Ok(size as usize)
}
pub fn load_legacy_into(path: &Path, target: &mut [u8]) -> Result<usize> {
    let mut file = fs::File::open(path)?;
    let size = legacy_file_size(&mut file)?;
    if size > target.len() {
        bail!("Older state does not fit this engine");
    }
    file.rewind()?;
    file.read_exact(&mut target[..size])?;
    Ok(size)
}
pub fn load(path: &Path, expected: &Identity) -> Result<Vec<u8>> {
    load_with(path, expected, &[])
}
/// `load`, accepting states of the same-source engine builds in `same_source` (see `Identity::restores_with`).
pub fn load_with(path: &Path, expected: &Identity, same_source: &[String]) -> Result<Vec<u8>> {
    expected.validate()?;
    let mut file = fs::File::open(path)?;
    let header = read_header(&mut file)?;
    if !header.identity.restores_with(expected, same_source) {
        bail!("{}", header.identity.mismatch(expected));
    }
    let mut bytes = vec![0; header.size];
    read_payload(&mut file, &header, &mut bytes)?;
    if digest(&bytes) != header.digest {
        bail!("The save-state checksum does not match");
    }
    Ok(bytes)
}
/// Reads the payload that follows the header into `target` (exactly `header.size` bytes), inflating a packed one.
fn read_payload(file: &mut fs::File, header: &Header, target: &mut [u8]) -> Result<()> {
    match header.packed {
        None => file.read_exact(target)?,
        Some(stored) => {
            let mut inflate = flate2::read::DeflateDecoder::new(file.take(stored as u64));
            inflate.read_exact(target).context("Damaged save state")?;
            if inflate.read(&mut [0u8; 1])? != 0 {
                bail!("Damaged save state");
            }
        }
    }
    Ok(())
}
pub fn load_into(path: &Path, expected: &Identity, target: &mut [u8]) -> Result<usize> {
    load_into_with(path, expected, &[], target)
}
/// `load_into`, accepting states of the same-source engine builds in `same_source` (see `Identity::restores_with`).
pub fn load_into_with(
    path: &Path,
    expected: &Identity,
    same_source: &[String],
    target: &mut [u8],
) -> Result<usize> {
    expected.validate()?;
    let mut file = fs::File::open(path)?;
    let header = read_header(&mut file)?;
    if !header.identity.restores_with(expected, same_source) || header.size > target.len() {
        bail!("Incompatible save-state buffer");
    }
    read_payload(&mut file, &header, &mut target[..header.size])?;
    if digest(&target[..header.size]) != header.digest {
        bail!("Save-state checksum mismatch");
    }
    Ok(header.size)
}
/// Replace only a fully synced temporary file. Failed replacements retain the original.
/// Backups are staged and synced before replacing the live generation.
pub fn atomic_write(path: &Path, bytes: &[u8], backup: bool) -> Result<()> {
    write_parts(path, &[bytes], backup)
}
fn write_parts(path: &Path, parts: &[&[u8]], backup: bool) -> Result<()> {
    if parts.iter().map(|part| part.len()).sum::<usize>() > MAX_STATE + MAX_HEADER + 12 {
        bail!("Save exceeds the supported size");
    }
    let parent = path.parent().context("Missing save folder")?;
    fs::create_dir_all(parent)?;
    let temp = parent.join(format!(".emuhall-{}.tmp", uuid::Uuid::new_v4()));
    let result = (|| -> Result<()> {
        let mut file = fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&temp)?;
        for part in parts {
            file.write_all(part)?;
        }
        file.sync_all()?;
        drop(file);
        if backup && path.is_file() {
            if fs::metadata(path)?.len() > (MAX_STATE + MAX_HEADER + 12) as u64 {
                bail!("Previous save exceeds the supported size");
            }
            let name = path
                .file_name()
                .context("Missing save filename")?
                .to_string_lossy();
            let backup_temp = parent.join(format!(".emuhall-{}.tmp", uuid::Uuid::new_v4()));
            let copy = (|| -> Result<()> {
                let mut source = fs::File::open(path)?;
                let mut target = fs::OpenOptions::new()
                    .create_new(true)
                    .write(true)
                    .open(&backup_temp)?;
                std::io::copy(&mut source, &mut target)?;
                target.sync_all()?;
                drop(target);
                replace(&backup_temp, &parent.join(format!("{name}.bak")))
            })();
            if copy.is_err() {
                let _ = fs::remove_file(&backup_temp);
            }
            copy?;
        }
        replace(&temp, path)?;
        #[cfg(unix)]
        fs::File::open(parent)?.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(&temp);
    }
    result
}
#[cfg(not(windows))]
fn replace(from: &Path, to: &Path) -> Result<()> {
    fs::rename(from, to)?;
    Ok(())
}
#[cfg(windows)]
fn replace(from: &Path, to: &Path) -> Result<()> {
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn MoveFileExW(from: *const u16, to: *const u16, flags: u32) -> i32;
    }
    let from: Vec<u16> = from.as_os_str().encode_wide().chain(Some(0)).collect();
    let to: Vec<u16> = to.as_os_str().encode_wide().chain(Some(0)).collect();
    if unsafe { MoveFileExW(from.as_ptr(), to.as_ptr(), 1 | 8) } == 0 {
        return Err(std::io::Error::last_os_error().into());
    }
    Ok(())
}
/// Writes a verified, compressed state. A state is a slot the player chose to overwrite, so no backup copy is kept
/// (a full copy per slot doubled the space states take); an older-format `.bak` beside it is removed.
pub fn save(path: &Path, identity: &Identity, state: &[u8]) -> Result<()> {
    identity.validate()?;
    if state.is_empty() || state.len() > MAX_STATE {
        bail!("Unsupported save-state size");
    }
    let mut deflate = flate2::write::DeflateEncoder::new(
        Vec::with_capacity(state.len() / 4),
        flate2::Compression::fast(),
    );
    deflate.write_all(state)?;
    let packed = deflate.finish()?;
    // Data that does not compress is stored as is.
    let (magic, payload, stored) = if packed.len() < state.len() {
        (MAGIC_PACKED, packed.as_slice(), Some(packed.len()))
    } else {
        (MAGIC, state, None)
    };
    let header = serde_json::to_vec(&Header {
        identity: identity.clone(),
        size: state.len(),
        digest: digest(state),
        packed: stored,
    })?;
    if header.len() > MAX_HEADER {
        bail!("Oversized save-state header");
    }
    let mut prefix = [0; 12];
    prefix[..8].copy_from_slice(magic);
    prefix[8..].copy_from_slice(&(header.len() as u32).to_le_bytes());
    write_parts(path, &[&prefix, &header, payload], false)?;
    remove_state_backup(path);
    Ok(())
}
fn remove_state_backup(path: &Path) {
    if let Some(name) = path.file_name() {
        let _ = fs::remove_file(path.with_file_name(format!("{}.bak", name.to_string_lossy())));
    }
}
/// Rewrites an uncompressed verified state (EHSAVE01) in the compressed format and removes its `.bak` copy.
/// Returns the bytes freed. States that do not verify, legacy raw states and packed states are left untouched
/// (apart from a stale `.bak` beside a packed one), and so are states that would not shrink: some engines (3DS) pack
/// their states themselves, and rewriting those at every start wrote them all again for nothing.
pub fn compact(path: &Path) -> Result<u64> {
    let before = fs::metadata(path)?.len()
        + path
            .file_name()
            .and_then(|name| {
                fs::metadata(path.with_file_name(format!("{}.bak", name.to_string_lossy()))).ok()
            })
            .map_or(0, |meta| meta.len());
    let mut file = fs::File::open(path)?;
    let header = read_header(&mut file)?;
    if header.packed.is_none() {
        let backup = path.with_file_name(format!(
            "{}.bak",
            path.file_name().unwrap_or_default().to_string_lossy()
        ));
        if !backup.exists() && !shrinks(&mut file, header.size)? {
            return Ok(0);
        }
        let mut bytes = vec![0; header.size];
        read_payload(&mut file, &header, &mut bytes)?;
        if digest(&bytes) != header.digest {
            bail!("Save-state checksum mismatch");
        }
        drop(file);
        save(path, &header.identity, &bytes)?;
    } else {
        drop(file);
        remove_state_backup(path);
    }
    Ok(before.saturating_sub(fs::metadata(path)?.len()))
}
/// Whether compressing the payload that starts here is worth it, judged by three pieces of it. Leaves the file where
/// it was.
fn shrinks(file: &mut fs::File, size: usize) -> Result<bool> {
    const PIECE: usize = 128 * 1024;
    let start = file.stream_position()?;
    let mut sample = Vec::with_capacity(3 * PIECE);
    if size <= 3 * PIECE {
        file.take(size as u64).read_to_end(&mut sample)?;
    } else {
        for offset in [0, (size - PIECE) / 2, size - PIECE] {
            file.seek(SeekFrom::Start(start + offset as u64))?;
            file.take(PIECE as u64).read_to_end(&mut sample)?;
        }
    }
    file.seek(SeekFrom::Start(start))?;
    let mut deflate = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::fast());
    deflate.write_all(&sample)?;
    Ok(deflate.finish()?.len() < sample.len() / 20 * 19)
}
/// Compacts every `*.state` under `root` (see [`compact`]). Returns the bytes freed.
pub fn compact_all(root: &Path) -> u64 {
    let mut freed = 0;
    let mut pending = vec![root.to_path_buf()];
    while let Some(dir) = pending.pop() {
        let Ok(entries) = fs::read_dir(&dir) else {
            continue;
        };
        for entry in entries.flatten() {
            let path = entry.path();
            match entry.file_type() {
                Ok(kind) if kind.is_dir() => pending.push(path),
                Ok(kind)
                    if kind.is_file() && path.extension().is_some_and(|ext| ext == "state") =>
                {
                    freed += compact(&path).unwrap_or(0);
                }
                _ => {}
            }
        }
    }
    freed
}

#[cfg(test)]
mod tests {
    use super::*;
    fn identity() -> Identity {
        Identity::local("a".repeat(64), "b".repeat(64), "c".repeat(64))
    }
    #[test]
    fn digests_are_the_ones_earlier_builds_recorded() {
        use sha2::Digest;
        for size in [0usize, 1, 55, 56, 64, 65, 300_000] {
            let bytes: Vec<u8> = (0..size).map(|i| (i * 31 + 7) as u8).collect();
            let before = format!("{:x}", sha2::Sha256::digest(&bytes));
            assert_eq!(digest(&bytes), before);
            let file = tempfile::NamedTempFile::new().unwrap();
            fs::write(file.path(), &bytes).unwrap();
            assert_eq!(file_digest(file.path()).unwrap(), before);
        }
    }
    #[test]
    fn states_that_cannot_shrink_are_not_written_again() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("state1.state");
        // Original noise: what an engine that packs its own states hands over.
        let mut seed = 0x2545_f491_4f6c_dd1d_u64;
        let noise: Vec<u8> = (0..900_000)
            .map(|_| {
                seed ^= seed << 13;
                seed ^= seed >> 7;
                seed ^= seed << 17;
                (seed >> 24) as u8
            })
            .collect();
        save(&path, &identity(), &noise).unwrap();
        let old = std::time::UNIX_EPOCH + std::time::Duration::from_secs(1_000_000);
        fs::OpenOptions::new()
            .write(true)
            .open(&path)
            .unwrap()
            .set_modified(old)
            .unwrap();
        assert_eq!(compact(&path).unwrap(), 0);
        assert_eq!(fs::metadata(&path).unwrap().modified().unwrap(), old);
        assert_eq!(load(&path, &identity()).unwrap(), noise);
    }
    #[test]
    fn same_source_engine_builds_restore_each_other_states_for_the_same_game_and_platform() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("state.state");
        let saved = identity();
        save(&path, &saved, b"original synthetic state").unwrap();
        let mut rebuilt = saved.clone();
        rebuilt.core = "d".repeat(64);
        let same_source = vec![saved.core.clone()];
        // Without the list the rebuilt engine refuses; with it, the state loads into either buffer.
        assert!(load(&path, &rebuilt).is_err());
        assert_eq!(
            load_with(&path, &rebuilt, &same_source).unwrap(),
            b"original synthetic state"
        );
        let mut target = vec![0; 64];
        assert_eq!(
            load_into_with(&path, &rebuilt, &same_source, &mut target).unwrap(),
            24
        );
        // Another game, another platform or an unlisted build still refuse.
        for part in [0, 1, 2] {
            let mut other = rebuilt.clone();
            match part {
                0 => other.game = "e".repeat(64),
                1 => other.target = "aarch64-android".into(),
                _ => {}
            }
            let list = if part == 2 {
                vec!["f".repeat(64)]
            } else {
                same_source.clone()
            };
            assert!(load_with(&path, &other, &list).is_err());
            assert!(!saved.restores_with(&other, &list));
        }
    }
    #[test]
    fn graphics_only_mupen_transition_accepts_only_the_reviewed_forward_hash_pair() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("state.state");
        let mut old = identity();
        old.target = "x86_64-windows".into();
        old.core = MUPEN_BEFORE_TEXTURE_FIX.into();
        let mut fixed = old.clone();
        fixed.core = MUPEN_AFTER_TEXTURE_FIX.into();
        save(&path, &old, b"original synthetic state").unwrap();
        assert_eq!(load(&path, &fixed).unwrap(), b"original synthetic state");
        assert!(!fixed.restores(&old));
        for part in [0, 1, 2] {
            let mut other = fixed.clone();
            match part {
                0 => other.game = "d".repeat(64),
                1 => other.core = "d".repeat(64),
                _ => other.target = "aarch64-macos".into(),
            }
            assert!(load(&path, &other).is_err());
        }
        let mut damaged = fs::read(&path).unwrap();
        *damaged.last_mut().unwrap() ^= 1;
        fs::write(path, damaged).unwrap();
        assert!(load(&dir.path().join("state.state"), &fixed).is_err());
    }
    #[test]
    fn snapshots_verify_game_engine_platform_and_checksum_but_not_engine_settings() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path().join("state.state");
        let id = identity();
        save(&p, &id, b"original state").unwrap();
        assert_eq!(load(&p, &id).unwrap(), b"original state");
        for field in 0..3 {
            let mut other = id.clone();
            match field {
                0 => other.game = "d".repeat(64),
                1 => other.core = "d".repeat(64),
                _ => other.target = "different-platform".into(),
            };
            assert!(load(&p, &other).is_err());
        }
        // Changing a renderer or speed setting keeps existing states loadable.
        let mut tuned = id.clone();
        tuned.options = "d".repeat(64);
        assert_eq!(load(&p, &tuned).unwrap(), b"original state");
        let mut damaged = fs::read(&p).unwrap();
        *damaged.last_mut().unwrap() ^= 1;
        fs::write(&p, damaged).unwrap();
        assert!(load(&p, &id).is_err());
    }
    #[test]
    fn interrupted_and_legacy_states_never_reach_the_core() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path().join("state.state");
        let id = identity();
        save(&p, &id, b"first").unwrap();
        save(&p, &id, b"second-variable-length").unwrap();
        assert!(!dir.path().join("state.state.bak").exists());
        assert_eq!(load(&p, &id).unwrap(), b"second-variable-length");
        let bytes = fs::read(&p).unwrap();
        for size in [0, 7, 12, bytes.len() - 1] {
            fs::write(&p, &bytes[..size]).unwrap();
            assert!(load(&p, &id).is_err());
            assert!(legacy_size(&p).is_err());
            assert!(load_legacy_into(&p, &mut [0; 1024]).is_err());
        }
        fs::write(&p, b"legacy-raw-state").unwrap();
        assert!(load(&p, &id).is_err());
        let mut raw = [0; 16];
        assert_eq!(load_legacy_into(&p, &mut raw).unwrap(), 16);
        assert_eq!(&raw, b"legacy-raw-state");
    }
    /// Writes a state the way builds before compression did (EHSAVE01, raw payload, with a .bak copy).
    fn save_uncompressed(path: &Path, id: &Identity, state: &[u8]) {
        let header = serde_json::to_vec(&Header {
            identity: id.clone(),
            size: state.len(),
            digest: digest(state),
            packed: None,
        })
        .unwrap();
        let mut prefix = [0; 12];
        prefix[..8].copy_from_slice(MAGIC);
        prefix[8..].copy_from_slice(&(header.len() as u32).to_le_bytes());
        write_parts(path, &[&prefix, &header, state], true).unwrap();
    }
    #[test]
    fn states_are_compressed_and_older_ones_still_load_and_compact() {
        let dir = tempfile::tempdir().unwrap();
        let id = identity();
        // Emulator memory: long empty runs with some data, like a console's RAM.
        let mut state = vec![0u8; 4 * 1024 * 1024];
        for (i, byte) in state.iter_mut().enumerate().step_by(97) {
            *byte = (i % 251) as u8;
        }
        let packed = dir.path().join("state1.state");
        save(&packed, &id, &state).unwrap();
        assert!(fs::metadata(&packed).unwrap().len() < state.len() as u64 / 4);
        assert_eq!(load(&packed, &id).unwrap(), state);
        assert_eq!(inspect(&packed).unwrap().size, state.len());
        let mut target = vec![0; state.len()];
        assert_eq!(load_into(&packed, &id, &mut target).unwrap(), state.len());
        assert_eq!(target, state);
        assert!(legacy_size(&packed).is_err());
        // A damaged compressed payload is rejected, never handed to the engine.
        let mut damaged = fs::read(&packed).unwrap();
        let middle = damaged.len() - 40;
        damaged[middle] ^= 0x5a;
        fs::write(dir.path().join("damaged.state"), &damaged).unwrap();
        assert!(load(&dir.path().join("damaged.state"), &id).is_err());
        // Uncompressed states from older builds load, and compacting shrinks them and drops their .bak.
        let old = dir.path().join("state2.state");
        save_uncompressed(&old, &id, b"older generation");
        save_uncompressed(&old, &id, &state);
        assert!(dir.path().join("state2.state.bak").exists());
        assert_eq!(load(&old, &id).unwrap(), state);
        let freed = compact_all(dir.path());
        assert!(freed > state.len() as u64 / 2);
        assert!(!dir.path().join("state2.state.bak").exists());
        assert_eq!(load(&old, &id).unwrap(), state);
        assert!(inspect(&old).unwrap().packed.is_some());
        // Data that does not compress is stored as is and still verifies.
        let noise: Vec<u8> = (0..4096u32)
            .map(|i| (i.wrapping_mul(2654435761) >> 13) as u8)
            .collect();
        let raw = dir.path().join("state3.state");
        save(&raw, &id, &noise).unwrap();
        assert_eq!(load(&raw, &id).unwrap(), noise);
    }
}
