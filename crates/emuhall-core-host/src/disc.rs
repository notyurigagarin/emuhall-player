//! Files as RetroAchievements hashes them. rcheevos fingerprints a GameCube disc from its header, apploader and
//! main executable, reading the file directly; a compressed disc (Dolphin's RVZ and WIA, or CISO) would not be
//! recognized. These callbacks give rcheevos the uncompressed disc instead, read on demand (a hash touches a few MB
//! of a 1.4 GB disc). Every other file is read as it is. The RVZ/WIA layout follows Dolphin's reader
//! (Source/Core/DiscIO/WIABlob.cpp, WIACompression.cpp, LaggedFibonacciGenerator.cpp; docs/WiaAndRvz.md).
use std::{
    ffi::{c_char, c_int, c_void, CStr},
    fs::File,
    io::{self, Read, Seek, SeekFrom},
    path::Path,
};

const DISC_HEADER: u64 = 0x80;
/// Wii disc sector; WIA raw data is stored in whole sectors.
const SECTOR: u64 = 0x8000;
const MAX_CHUNK: u64 = 32 * 1024 * 1024;
const MAX_TABLE: usize = 64 * 1024 * 1024;

pub enum Disc {
    Plain(File),
    Wia(Box<Wia>),
    Ciso(Ciso),
}

impl Disc {
    pub fn open(path: &Path) -> io::Result<Self> {
        let mut file = File::open(path)?;
        let mut magic = [0u8; 4];
        let read = file.read(&mut magic)?;
        file.rewind()?;
        Ok(match &magic[..read] {
            b"RVZ\x01" => Disc::Wia(Box::new(Wia::open(file, true)?)),
            b"WIA\x01" => Disc::Wia(Box::new(Wia::open(file, false)?)),
            b"CISO" => Disc::Ciso(Ciso::open(file)?),
            _ => Disc::Plain(file),
        })
    }
    pub fn size(&mut self) -> io::Result<u64> {
        match self {
            Disc::Plain(file) => Ok(file.metadata()?.len()),
            Disc::Wia(wia) => Ok(wia.iso_size),
            Disc::Ciso(ciso) => Ok(ciso.size),
        }
    }
    /// Reads up to `out.len()` bytes at `offset` of the uncompressed disc; 0 at the end.
    pub fn read_at(&mut self, offset: u64, out: &mut [u8]) -> io::Result<usize> {
        let size = self.size()?;
        if offset >= size || out.is_empty() {
            return Ok(0);
        }
        let n = out.len().min((size - offset) as usize);
        let out = &mut out[..n];
        match self {
            Disc::Plain(file) => {
                file.seek(SeekFrom::Start(offset))?;
                let mut done = 0;
                while done < n {
                    let read = file.read(&mut out[done..])?;
                    if read == 0 {
                        break;
                    }
                    done += read;
                }
                Ok(done)
            }
            Disc::Wia(wia) => wia.read(offset, out).map(|_| n),
            Disc::Ciso(ciso) => ciso.read(offset, out).map(|_| n),
        }
    }
}

fn bad(what: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, what.to_string())
}
fn be32(bytes: &[u8], at: usize) -> u32 {
    u32::from_be_bytes(bytes[at..at + 4].try_into().unwrap())
}
fn be64(bytes: &[u8], at: usize) -> u64 {
    u64::from_be_bytes(bytes[at..at + 8].try_into().unwrap())
}
fn read_exact_at(file: &mut File, offset: u64, len: usize) -> io::Result<Vec<u8>> {
    let mut bytes = vec![0; len];
    file.seek(SeekFrom::Start(offset))?;
    file.read_exact(&mut bytes)?;
    Ok(bytes)
}

#[derive(Clone, Copy, PartialEq)]
enum Compression {
    None,
    Lzma,
    Lzma2,
    Zstd,
}

struct Raw {
    /// Disc offset of the first group (the entry's offset rounded down to a sector) and end of the entry.
    start: u64,
    end: u64,
    first_group: u32,
    groups: u32,
}
struct Group {
    file_offset: u64,
    size: u32,
    compressed: bool,
    packed: u32,
}

pub struct Wia {
    file: File,
    compression: Compression,
    compressor_data: Vec<u8>,
    chunk: u64,
    iso_size: u64,
    header: [u8; DISC_HEADER as usize],
    raws: Vec<Raw>,
    groups: Vec<Group>,
    /// The last group read: hashing reads one group many times in small pieces.
    cache: Option<(usize, Vec<u8>)>,
}

impl Wia {
    fn open(mut file: File, rvz: bool) -> io::Result<Self> {
        let head1 = read_exact_at(&mut file, 0, 0x48)?;
        let head2_size = be32(&head1, 0x0C) as usize;
        if !(0xDC - 7..=4096).contains(&head2_size) {
            return Err(bad("Unsupported disc image header"));
        }
        let iso_size = be64(&head1, 0x24);
        let mut head2 = read_exact_at(&mut file, 0x48, head2_size)?;
        head2.resize(head2_size.max(0xDC), 0);
        let compression = match (be32(&head2, 0x04), rvz) {
            (0, _) => Compression::None,
            (3, _) => Compression::Lzma,
            (4, _) => Compression::Lzma2,
            (5, true) => Compression::Zstd,
            // Purge and bzip2 (WIA only) are not read here.
            _ => return Err(bad("Unsupported disc image compression")),
        };
        let chunk = be32(&head2, 0x0C) as u64;
        if !(SECTOR..=MAX_CHUNK).contains(&chunk) || !chunk.is_multiple_of(SECTOR) {
            return Err(bad("Unsupported disc image chunk size"));
        }
        let mut header = [0u8; DISC_HEADER as usize];
        header.copy_from_slice(&head2[0x10..0x90]);
        // Wii partitions are stored decrypted and would need re-encrypting; GameCube discs have none.
        if be32(&head2, 0x90) != 0 {
            return Err(bad("Wii disc images are not read here"));
        }
        let compressor_data = head2[0xD5..0xD5 + (head2[0xD4] as usize).min(7)].to_vec();
        let mut wia = Wia {
            file,
            compression,
            compressor_data,
            chunk,
            iso_size,
            header,
            raws: Vec::new(),
            groups: Vec::new(),
            cache: None,
        };
        let raw_count = be32(&head2, 0xB4) as usize;
        let raw_table = wia.table(be64(&head2, 0xB8), be32(&head2, 0xC0), raw_count, 24)?;
        let group_count = be32(&head2, 0xC4) as usize;
        let entry = if rvz { 12 } else { 8 };
        let group_table = wia.table(be64(&head2, 0xC8), be32(&head2, 0xD0), group_count, entry)?;
        for i in 0..raw_count {
            let at = i * 24;
            let (offset, size) = (be64(&raw_table, at), be64(&raw_table, at + 8));
            if size == 0 {
                continue;
            }
            wia.raws.push(Raw {
                start: offset - offset % SECTOR,
                end: offset
                    .checked_add(size)
                    .ok_or_else(|| bad("Damaged disc image"))?,
                first_group: be32(&raw_table, at + 16),
                groups: be32(&raw_table, at + 20),
            });
        }
        for i in 0..group_count {
            let at = i * entry;
            let size = be32(&group_table, at + 4);
            wia.groups.push(Group {
                file_offset: (be32(&group_table, at) as u64) << 2,
                size: if rvz { size & 0x7FFF_FFFF } else { size },
                compressed: !rvz || size & 0x8000_0000 != 0,
                packed: if rvz { be32(&group_table, at + 8) } else { 0 },
            });
        }
        Ok(wia)
    }
    /// A table stored compressed with the image's own method.
    fn table(
        &mut self,
        offset: u64,
        stored: u32,
        count: usize,
        entry: usize,
    ) -> io::Result<Vec<u8>> {
        let size = count
            .checked_mul(entry)
            .filter(|size| *size <= MAX_TABLE)
            .ok_or_else(|| bad("Damaged disc image"))?;
        let data = read_exact_at(&mut self.file, offset, stored as usize)?;
        let mut table = self.decompress(data, self.compression, size)?;
        if table.len() < size {
            return Err(bad("Damaged disc image"));
        }
        table.truncate(size);
        Ok(table)
    }
    fn decompress(
        &self,
        data: Vec<u8>,
        compression: Compression,
        size: usize,
    ) -> io::Result<Vec<u8>> {
        let mut out = Vec::with_capacity(size);
        match compression {
            Compression::None => return Ok(data),
            Compression::Zstd => {
                ruzstd::decoding::StreamingDecoder::new(&data[..])
                    .map_err(|_| bad("Damaged disc image"))?
                    .take(MAX_CHUNK * 2)
                    .read_to_end(&mut out)?;
            }
            Compression::Lzma => {
                let props = self
                    .compressor_data
                    .first()
                    .copied()
                    .ok_or_else(|| bad("Damaged disc image"))?;
                let dict = self
                    .compressor_data
                    .get(1..5)
                    .map_or(1 << 24, |d| u32::from_le_bytes(d.try_into().unwrap()));
                // WIA's LZMA streams have no end marker: they end at the size the group decompresses to.
                lzma_rust2::LzmaReader::new_with_props(&data[..], size as u64, props, dict, None)?
                    .take(MAX_CHUNK * 2)
                    .read_to_end(&mut out)?;
            }
            Compression::Lzma2 => {
                let b = self.compressor_data.first().copied().unwrap_or(40) as u32;
                let dict = if b >= 40 {
                    u32::MAX
                } else {
                    (2 | (b & 1)) << (b / 2 + 11)
                };
                lzma_rust2::Lzma2Reader::new(&data[..], dict, None)
                    .take(MAX_CHUNK * 2)
                    .read_to_end(&mut out)?;
            }
        }
        Ok(out)
    }
    /// One group of a raw data entry, uncompressed and unpacked: `len` bytes starting `offset_in_data` into the entry.
    fn group(&mut self, index: usize, offset_in_data: u64, len: usize) -> io::Result<Vec<u8>> {
        if let Some((cached, bytes)) = &self.cache {
            if *cached == index {
                return Ok(bytes.clone());
            }
        }
        let group = self
            .groups
            .get(index)
            .ok_or_else(|| bad("Damaged disc image"))?;
        let (file_offset, size, compressed, packed) = (
            group.file_offset,
            group.size,
            group.compressed,
            group.packed,
        );
        let mut bytes = if size == 0 {
            vec![0; len]
        } else {
            let stored = read_exact_at(&mut self.file, file_offset, size as usize)?;
            let method = if compressed {
                self.compression
            } else {
                Compression::None
            };
            let data = self.decompress(
                stored,
                method,
                if packed != 0 { packed as usize } else { len },
            )?;
            if packed != 0 {
                unpack(&data, offset_in_data, len)?
            } else {
                data
            }
        };
        if bytes.len() < len {
            return Err(bad("Damaged disc image"));
        }
        bytes.truncate(len);
        self.cache = Some((index, bytes.clone()));
        Ok(bytes)
    }
    fn read(&mut self, mut offset: u64, mut out: &mut [u8]) -> io::Result<()> {
        if offset < DISC_HEADER {
            let n = out.len().min((DISC_HEADER - offset) as usize);
            out[..n].copy_from_slice(&self.header[offset as usize..offset as usize + n]);
            offset += n as u64;
            out = &mut out[n..];
        }
        while !out.is_empty() {
            let raw = self
                .raws
                .iter()
                .find(|raw| offset < raw.end && offset >= raw.start)
                .map(|raw| (raw.start, raw.end, raw.first_group, raw.groups));
            let Some((start, end, first_group, groups)) = raw else {
                // Outside every stored region: nothing was there.
                let next = self
                    .raws
                    .iter()
                    .map(|raw| raw.start)
                    .filter(|start| *start > offset)
                    .min()
                    .unwrap_or(u64::MAX);
                let n = out
                    .len()
                    .min(next.saturating_sub(offset).min(usize::MAX as u64) as usize);
                out[..n].fill(0);
                offset += n as u64;
                out = &mut out[n..];
                continue;
            };
            let i = (offset - start) / self.chunk;
            if i >= groups as u64 {
                return Err(bad("Damaged disc image"));
            }
            let offset_in_data = i * self.chunk;
            let len = self.chunk.min(end - start - offset_in_data) as usize;
            let group = self.group(first_group as usize + i as usize, offset_in_data, len)?;
            let within = (offset - start - offset_in_data) as usize;
            let n = out.len().min(len - within);
            out[..n].copy_from_slice(&group[within..within + n]);
            offset += n as u64;
            out = &mut out[n..];
        }
        Ok(())
    }
}

/// RVZ packing: runs of real data, and runs of the pseudo-random padding discs are mastered with, stored as their seed.
fn unpack(data: &[u8], mut offset: u64, len: usize) -> io::Result<Vec<u8>> {
    let mut out = Vec::with_capacity(len);
    let mut at = 0;
    while out.len() < len {
        let size = data
            .get(at..at + 4)
            .map(|b| be32(b, 0))
            .ok_or_else(|| bad("Damaged disc image"))?;
        at += 4;
        let n = (size & 0x7FFF_FFFF) as usize;
        if n > len - out.len() + (SECTOR as usize) {
            return Err(bad("Damaged disc image"));
        }
        if size & 0x8000_0000 != 0 {
            let seed = data
                .get(at..at + Lfg::SEED_BYTES)
                .ok_or_else(|| bad("Damaged disc image"))?;
            at += Lfg::SEED_BYTES;
            let mut lfg = Lfg::new(seed);
            lfg.forward((offset % SECTOR) as usize);
            let from = out.len();
            out.resize(from + n, 0);
            lfg.bytes(&mut out[from..]);
        } else {
            out.extend_from_slice(
                data.get(at..at + n)
                    .ok_or_else(|| bad("Damaged disc image"))?,
            );
            at += n;
        }
        offset += n as u64;
    }
    out.truncate(len);
    Ok(out)
}

/// The lagged Fibonacci generator Nintendo's disc padding comes from (Dolphin's LaggedFibonacciGenerator).
/// Words are kept as the bytes they output, big-endian.
struct Lfg {
    buffer: [u32; Self::K],
    position: usize,
}
impl Lfg {
    const K: usize = 521;
    const J: usize = 32;
    const SEED: usize = 17;
    const SEED_BYTES: usize = Self::SEED * 4;
    fn new(seed: &[u8]) -> Self {
        let mut buffer = [0u32; Self::K];
        for (i, word) in buffer.iter_mut().enumerate().take(Self::SEED) {
            *word = be32(seed, i * 4);
        }
        for i in Self::SEED..Self::K {
            buffer[i] = (buffer[i - 17] << 23) ^ (buffer[i - 16] >> 9) ^ buffer[i - 1];
        }
        for x in buffer.iter_mut() {
            *x = (*x & 0xFF00_FFFF) | ((*x >> 2) & 0x00FF_0000);
        }
        let mut lfg = Lfg {
            buffer,
            position: 0,
        };
        for _ in 0..4 {
            lfg.step();
        }
        lfg
    }
    fn step(&mut self) {
        for i in 0..Self::J {
            self.buffer[i] ^= self.buffer[i + Self::K - Self::J];
        }
        for i in Self::J..Self::K {
            self.buffer[i] ^= self.buffer[i - Self::J];
        }
    }
    fn forward(&mut self, count: usize) {
        self.position += count;
        while self.position >= Self::K * 4 {
            self.step();
            self.position -= Self::K * 4;
        }
    }
    fn bytes(&mut self, out: &mut [u8]) {
        for byte in out {
            *byte = self.buffer[self.position / 4].to_be_bytes()[self.position % 4];
            self.position += 1;
            if self.position == Self::K * 4 {
                self.step();
                self.position = 0;
            }
        }
    }
}

/// CISO: a block map, then only the blocks that hold data.
pub struct Ciso {
    file: File,
    block: u64,
    /// Index of each present block among the stored ones.
    stored: Vec<Option<u32>>,
    size: u64,
}
impl Ciso {
    const MAP: usize = 0x8000 - 8;
    fn open(mut file: File) -> io::Result<Self> {
        let head = read_exact_at(&mut file, 0, 0x8000)?;
        let block = u32::from_le_bytes(head[4..8].try_into().unwrap()) as u64;
        if !(0x8000..=MAX_CHUNK).contains(&block) {
            return Err(bad("Unsupported disc image block size"));
        }
        let mut next = 0;
        let stored: Vec<Option<u32>> = head[8..8 + Self::MAP]
            .iter()
            .map(|present| {
                (*present != 0).then(|| {
                    next += 1;
                    next - 1
                })
            })
            .collect();
        let last = stored
            .iter()
            .rposition(Option::is_some)
            .map_or(0, |i| i + 1);
        Ok(Ciso {
            file,
            block,
            stored,
            size: last as u64 * block,
        })
    }
    fn read(&mut self, mut offset: u64, mut out: &mut [u8]) -> io::Result<()> {
        while !out.is_empty() {
            let index = (offset / self.block) as usize;
            let within = offset % self.block;
            let n = out.len().min((self.block - within) as usize);
            match self.stored.get(index).copied().flatten() {
                Some(slot) => {
                    self.file
                        .seek(SeekFrom::Start(0x8000 + slot as u64 * self.block + within))?;
                    self.file.read_exact(&mut out[..n])?;
                }
                None => out[..n].fill(0),
            }
            offset += n as u64;
            out = &mut out[n..];
        }
        Ok(())
    }
}

/// rcheevos' file reader (rc_hash_filereader_t): open, seek, tell, read, close over [`Disc`].
struct Handle {
    disc: Disc,
    position: u64,
}

#[no_mangle]
unsafe extern "C" fn eh_disc_open(path: *const c_char) -> *mut c_void {
    if path.is_null() {
        return std::ptr::null_mut();
    }
    let Ok(path) = CStr::from_ptr(path).to_str() else {
        return std::ptr::null_mut();
    };
    match Disc::open(Path::new(path)) {
        Ok(disc) => Box::into_raw(Box::new(Handle { disc, position: 0 })).cast(),
        Err(error) => {
            eprintln!("RetroAchievements: could not read {path}: {error}");
            std::ptr::null_mut()
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_disc_seek(handle: *mut c_void, offset: i64, origin: c_int) {
    let Some(handle) = handle.cast::<Handle>().as_mut() else {
        return;
    };
    let base = match origin {
        1 => handle.position as i64,
        2 => handle.disc.size().unwrap_or(0) as i64,
        _ => 0,
    };
    handle.position = base.saturating_add(offset).max(0) as u64;
}
#[no_mangle]
unsafe extern "C" fn eh_disc_tell(handle: *mut c_void) -> i64 {
    handle
        .cast::<Handle>()
        .as_ref()
        .map_or(0, |handle| handle.position as i64)
}
#[no_mangle]
unsafe extern "C" fn eh_disc_read(
    handle: *mut c_void,
    buffer: *mut c_void,
    requested: usize,
) -> usize {
    let Some(handle) = handle.cast::<Handle>().as_mut() else {
        return 0;
    };
    if buffer.is_null() || requested == 0 {
        return 0;
    }
    let out = std::slice::from_raw_parts_mut(buffer.cast::<u8>(), requested);
    match handle.disc.read_at(handle.position, out) {
        Ok(n) => {
            handle.position += n as u64;
            n
        }
        Err(error) => {
            eprintln!(
                "RetroAchievements: could not read the disc at offset {}: {error}",
                handle.position
            );
            0
        }
    }
}
#[no_mangle]
unsafe extern "C" fn eh_disc_close(handle: *mut c_void) {
    if !handle.is_null() {
        drop(Box::from_raw(handle.cast::<Handle>()));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    /// An original synthetic GameCube-like disc: a header with the GameCube magic and varied, compressible data.
    fn disc(size: usize) -> Vec<u8> {
        let mut bytes: Vec<u8> = (0..size)
            .map(|i| ((i / 7) % 251) as u8 ^ (i % 13) as u8)
            .collect();
        bytes[..6].copy_from_slice(b"GEHE01");
        bytes[0x1C..0x20].copy_from_slice(&[0xC2, 0x33, 0x9F, 0x3D]);
        bytes
    }
    fn put32(out: &mut Vec<u8>, value: u32) {
        out.extend_from_slice(&value.to_be_bytes());
    }
    fn put64(out: &mut Vec<u8>, value: u64) {
        out.extend_from_slice(&value.to_be_bytes());
    }
    /// Builds an RVZ image of `iso` the way Dolphin lays one out: one raw data entry from 0x80, groups of `chunk`
    /// bytes, each zstd-compressed (or stored) and, when `junk_from` is set, with the bytes from there on stored as
    /// an RVZ junk run regenerated from a seed.
    fn rvz(iso: &[u8], chunk: usize, compress: bool, junk: Option<(usize, [u8; 68])>) -> Vec<u8> {
        let mut groups = Vec::new();
        let mut data = Vec::new();
        let body_start = 0x48 + 0xDC;
        for (i, part) in iso.chunks(chunk).enumerate() {
            let group_start = i * chunk;
            let mut payload = Vec::new();
            let mut packed = 0u32;
            if let Some((from, seed)) = junk {
                if group_start + part.len() > from {
                    let real = from.saturating_sub(group_start).min(part.len());
                    put32(&mut payload, real as u32);
                    payload.extend_from_slice(&part[..real]);
                    put32(&mut payload, 0x8000_0000 | (part.len() - real) as u32);
                    payload.extend_from_slice(&seed);
                    packed = payload.len() as u32;
                }
            }
            if packed == 0 {
                payload = part.to_vec();
            }
            let stored = if compress {
                ruzstd::encoding::compress_to_vec(
                    &payload[..],
                    ruzstd::encoding::CompressionLevel::Fastest,
                )
            } else {
                payload
            };
            while (body_start + data.len()) % 4 != 0 {
                data.push(0);
            }
            groups.push((
                (body_start + data.len()) as u32 >> 2,
                stored.len() as u32 | if compress { 0x8000_0000 } else { 0 },
                packed,
            ));
            data.extend_from_slice(&stored);
        }
        let mut raw_table = Vec::new();
        put64(&mut raw_table, 0x80);
        put64(&mut raw_table, iso.len() as u64 - 0x80);
        put32(&mut raw_table, 0);
        put32(&mut raw_table, groups.len() as u32);
        let mut group_table = Vec::new();
        for (offset, size, packed) in &groups {
            put32(&mut group_table, *offset);
            put32(&mut group_table, *size);
            put32(&mut group_table, *packed);
        }
        let pack = |table: Vec<u8>| {
            if compress {
                ruzstd::encoding::compress_to_vec(
                    &table[..],
                    ruzstd::encoding::CompressionLevel::Fastest,
                )
            } else {
                table
            }
        };
        let (raw_table, group_table) = (pack(raw_table), pack(group_table));
        let raw_at = (body_start + data.len()) as u64;
        let group_at = raw_at + raw_table.len() as u64;
        let mut head2 = Vec::new();
        put32(&mut head2, 1); // GameCube
        put32(&mut head2, if compress { 5 } else { 0 });
        put32(&mut head2, 0);
        put32(&mut head2, chunk as u32);
        head2.extend_from_slice(&iso[..0x80]);
        put32(&mut head2, 0);
        put32(&mut head2, 0x30);
        put64(&mut head2, 0);
        head2.extend_from_slice(&[0; 20]);
        put32(&mut head2, 1);
        put64(&mut head2, raw_at);
        put32(&mut head2, raw_table.len() as u32);
        put32(&mut head2, groups.len() as u32);
        put64(&mut head2, group_at);
        put32(&mut head2, group_table.len() as u32);
        head2.extend_from_slice(&[0; 8]);
        let mut file = Vec::new();
        file.extend_from_slice(b"RVZ\x01");
        put32(&mut file, 0x0100_0000);
        put32(&mut file, 0x0003_0000);
        put32(&mut file, head2.len() as u32);
        file.extend_from_slice(&[0; 20]);
        put64(&mut file, iso.len() as u64);
        put64(&mut file, 0);
        file.extend_from_slice(&[0; 20]);
        file.extend_from_slice(&head2);
        file.extend_from_slice(&data);
        file.extend_from_slice(&raw_table);
        file.extend_from_slice(&group_table);
        file
    }
    fn read_all(path: &Path, step: usize) -> Vec<u8> {
        let mut disc = Disc::open(path).unwrap();
        let size = disc.size().unwrap() as usize;
        let mut out = vec![0; size];
        let mut at = 0;
        while at < size {
            let n = disc
                .read_at(at as u64, &mut out[at..(at + step).min(size)])
                .unwrap();
            assert!(n > 0);
            at += n;
        }
        out
    }

    #[test]
    fn rvz_discs_read_back_as_the_original_disc_compressed_or_not() {
        let dir = tempfile::tempdir().unwrap();
        let iso = disc(5 * 0x20000 + 0x1234);
        for compress in [false, true] {
            let path = dir.path().join(format!("disc-{compress}.rvz"));
            File::create(&path)
                .unwrap()
                .write_all(&rvz(&iso, 0x20000, compress, None))
                .unwrap();
            // Odd-sized reads cross groups and the stored disc header.
            assert_eq!(read_all(&path, 0x7777), iso);
            assert_eq!(read_all(&path, 3), iso[..].to_vec());
        }
    }

    #[test]
    fn rvz_padding_is_regenerated_from_its_seed() {
        let seed: [u8; 68] = std::array::from_fn(|i| (i * 37 + 11) as u8);
        // The padding a disc would hold from 0x30000 on, generated the way Dolphin's writer expects to read it.
        let mut iso = disc(4 * 0x20000);
        let from = 0x30000;
        let mut offset = from as u64;
        let mut at = from;
        while at < iso.len() {
            let group_end = ((at / 0x20000) + 1) * 0x20000;
            let mut lfg = Lfg::new(&seed);
            lfg.forward((offset % SECTOR) as usize);
            lfg.bytes(&mut iso[at..group_end]);
            offset += (group_end - at) as u64;
            at = group_end;
        }
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("padded.rvz");
        File::create(&path)
            .unwrap()
            .write_all(&rvz(&iso, 0x20000, true, Some((from, seed))))
            .unwrap();
        assert_eq!(read_all(&path, 0x5000), iso);
    }

    #[test]
    fn lagged_fibonacci_skipping_ahead_matches_reading_through() {
        let mut lfg = Lfg::new(&[0xFF; 68]);
        let mut a = [0u8; 4096];
        lfg.bytes(&mut a);
        // Skipping ahead lands on the same bytes as reading through.
        let mut skipped = Lfg::new(&[0xFF; 68]);
        skipped.forward(3000);
        let mut b = [0u8; 1096];
        skipped.bytes(&mut b);
        assert_eq!(&a[3000..], &b[..]);
        assert_ne!(a[..64], [0u8; 64]);
    }

    #[test]
    fn ciso_and_plain_files_read_through() {
        let dir = tempfile::tempdir().unwrap();
        let iso = disc(3 * 0x8000);
        let mut ciso = b"CISO".to_vec();
        ciso.extend_from_slice(&0x8000u32.to_le_bytes());
        let mut map = vec![0u8; Ciso::MAP];
        map[0] = 1;
        map[2] = 1;
        ciso.extend_from_slice(&map);
        ciso.extend_from_slice(&iso[..0x8000]);
        ciso.extend_from_slice(&iso[0x10000..]);
        let path = dir.path().join("disc.ciso");
        File::create(&path).unwrap().write_all(&ciso).unwrap();
        let mut expected = iso.clone();
        expected[0x8000..0x10000].fill(0);
        assert_eq!(read_all(&path, 0x3000), expected);
        let plain = dir.path().join("disc.iso");
        File::create(&plain).unwrap().write_all(&iso).unwrap();
        assert_eq!(read_all(&plain, 0x3000), iso);
    }

    #[test]
    fn damaged_or_wii_images_are_refused() {
        let dir = tempfile::tempdir().unwrap();
        let iso = disc(0x40000);
        let mut image = rvz(&iso, 0x20000, true, None);
        image[0x48 + 0x93] = 1; // one Wii partition
        let path = dir.path().join("wii.rvz");
        File::create(&path).unwrap().write_all(&image).unwrap();
        assert!(Disc::open(&path).is_err());
        let path = dir.path().join("short.rvz");
        File::create(&path)
            .unwrap()
            .write_all(&rvz(&iso, 0x20000, true, None)[..0x60])
            .unwrap();
        assert!(Disc::open(&path).is_err());
    }
}
