//! The rewind history: the newest state whole, and every older one as its difference from the one after it.
//!
//! Two states a fraction of a second apart are nearly the same bytes, so the difference (XOR) is mostly zeros and packs
//! into a fraction of the size: seconds of history fit where a handful of whole states would. States may change size
//! between frames; what one is missing counts as zeros.
use std::collections::VecDeque;

/// One moment of the game. `words` holds the engine's state (`state_len` bytes) and, after it, whatever the player keeps
/// with it (`total_len` bytes in all).
#[derive(Default)]
pub struct Moment {
    pub words: Vec<u64>,
    pub state_len: usize,
    pub total_len: usize,
    pub frame: u64,
}
pub fn words_for(bytes: usize) -> usize {
    bytes.div_ceil(8)
}
struct Older {
    packed: Box<[u64]>,
    state_len: usize,
    total_len: usize,
    frame: u64,
}
pub struct Timeline {
    newest: Option<Moment>,
    older: VecDeque<Older>,
    packed_words: usize,
    budget: usize,
    max_age: u64,
    least: u64,
}
/// `a ^ b` over the longer of the two, as runs: a word with how many zero words come first (high half) and how many
/// words follow as they are (low half), then those words. One zero word alone is cheaper left among the others.
fn pack(a: &[u64], b: &[u64]) -> Vec<u64> {
    let len = a.len().max(b.len());
    let shared = a.len().min(b.len());
    let rest = if a.len() > b.len() { a } else { b };
    let at = |i: usize| {
        if i < shared {
            a[i] ^ b[i]
        } else {
            rest[i]
        }
    };
    let mut out = Vec::new();
    let mut i = 0;
    while i < len {
        let start = i;
        // Whole blocks at a time: almost everything is equal, and this is what the time goes into.
        while i + 8 <= shared && i - start < u32::MAX as usize - 8 && a[i..i + 8] == b[i..i + 8] {
            i += 8;
        }
        while i < len && i - start < u32::MAX as usize && at(i) == 0 {
            i += 1;
        }
        if i == len {
            break;
        }
        let header = out.len();
        let zeros = i - start;
        out.push(0);
        let literal = i;
        while i < len && i - literal < u32::MAX as usize {
            let word = at(i);
            if word == 0 && (i + 1 >= len || at(i + 1) == 0) {
                break;
            }
            out.push(word);
            i += 1;
        }
        out[header] = (zeros as u64) << 32 | (i - literal) as u64;
    }
    out
}
fn apply(packed: &[u64], onto: &mut [u64]) {
    let (mut read, mut write) = (0, 0);
    while read < packed.len() {
        let (zeros, literals) = (
            (packed[read] >> 32) as usize,
            (packed[read] & 0xffff_ffff) as usize,
        );
        read += 1;
        write += zeros;
        for (word, change) in onto[write..write + literals]
            .iter_mut()
            .zip(&packed[read..read + literals])
        {
            *word ^= change;
        }
        read += literals;
        write += literals;
    }
}
impl Timeline {
    /// `budget` bounds every byte kept here, the buffer the next moment is written into included. `max_age` is how many
    /// frames back it reaches.
    pub fn new(budget: usize, max_age: u64) -> Self {
        Self {
            newest: None,
            older: VecDeque::new(),
            packed_words: 0,
            budget,
            max_age,
            least: max_age,
        }
    }
    /// How much it may hold from the next moment on: consoles with big states get more.
    pub fn set_budget(&mut self, budget: usize) {
        self.budget = budget;
    }
    /// How many frames back it reaches from the next moment on. The oldest moment stays past that while the one after
    /// it does not go back `least` frames: moments seconds apart would otherwise leave less than was promised.
    pub fn set_max_age(&mut self, frames: u64, least: u64) {
        self.max_age = frames;
        self.least = least.min(frames);
    }
    /// The oldest moment is older than asked, and the one after it still goes back far enough.
    fn too_long(&self, frame: u64) -> bool {
        let age = |at: usize| self.older.get(at).map_or(0, |o| frame - o.frame);
        age(0) > self.max_age && age(1) >= self.least
    }
    /// What the packed moments take, and the room they have beside the whole ones.
    pub fn room(&self) -> crate::rewind::Room {
        let whole = self.newest.as_ref().map_or(0, |n| n.words.len()) * 16;
        crate::rewind::Room {
            moments: self.older.len(),
            packed: self.packed_words * 8,
            room: self.budget.saturating_sub(whole),
        }
    }
    /// Whether states of this size leave room for a history at all.
    pub fn fits(&self, bytes: usize) -> bool {
        bytes > 0 && bytes.saturating_mul(5) / 2 <= self.budget
    }
    pub fn clear(&mut self) {
        self.newest = None;
        self.older.clear();
        self.packed_words = 0;
    }
    fn used(&self) -> usize {
        // The newest and the buffer beside it, which is about the same size.
        let whole = self.newest.as_ref().map_or(0, |n| n.words.len()) * 2;
        (whole + self.packed_words) * 8 + self.older.len() * std::mem::size_of::<Older>()
    }
    /// Keeps a moment and hands back the buffer it no longer needs, for the next one.
    pub fn push(&mut self, mut moment: Moment) -> Vec<u64> {
        if !self.fits(moment.total_len)
            || moment.state_len == 0
            || moment.state_len > moment.total_len
            || moment.words.len() < words_for(moment.total_len)
        {
            return moment.words;
        }
        moment.words.truncate(words_for(moment.total_len));
        let frame = moment.frame;
        let spare = match self.newest.take() {
            // The game went back without the history being told: what is here is another line of time.
            Some(before) if before.frame >= frame => {
                self.clear();
                before.words
            }
            Some(before) => {
                let packed = pack(&before.words, &moment.words).into_boxed_slice();
                self.packed_words += packed.len();
                self.older.push_back(Older {
                    packed,
                    state_len: before.state_len,
                    total_len: before.total_len,
                    frame: before.frame,
                });
                before.words
            }
            None => Vec::new(),
        };
        self.newest = Some(moment);
        while self.used() > self.budget || self.too_long(frame) {
            let Some(old) = self.older.pop_front() else {
                break;
            };
            self.packed_words -= old.packed.len();
        }
        spare
    }
    pub fn newest(&self) -> Option<&Moment> {
        self.newest.as_ref()
    }
    /// The frame of the moment before the newest.
    pub fn before(&self) -> Option<u64> {
        self.older.back().map(|o| o.frame)
    }
    /// Drops the newest moment for the one before it. False at the beginning of the history, which stays as it is.
    pub fn step_back(&mut self) -> bool {
        let Some(newest) = self.newest.as_mut() else {
            return false;
        };
        let Some(old) = self.older.pop_back() else {
            return false;
        };
        self.packed_words -= old.packed.len();
        let words = words_for(old.total_len);
        if newest.words.len() < words {
            newest.words.resize(words, 0);
        }
        apply(&old.packed, &mut newest.words);
        newest.words.truncate(words);
        newest.state_len = old.state_len;
        newest.total_len = old.total_len;
        newest.frame = old.frame;
        true
    }
    pub fn count(&self) -> usize {
        self.older.len() + self.newest.is_some() as usize
    }
    /// Frames between the oldest moment kept and the newest.
    pub fn span(&self) -> u64 {
        match (self.older.front(), &self.newest) {
            (Some(old), Some(new)) => new.frame - old.frame,
            _ => 0,
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    fn moment(frame: u64, bytes: &[u8]) -> Moment {
        let mut words = vec![0u64; words_for(bytes.len())];
        for (i, b) in bytes.iter().enumerate() {
            words[i / 8] |= (*b as u64) << (i % 8 * 8);
        }
        Moment {
            words,
            state_len: bytes.len(),
            total_len: bytes.len(),
            frame,
        }
    }
    fn bytes(m: &Moment) -> Vec<u8> {
        let mut all: Vec<u8> = m.words.iter().flat_map(|w| w.to_le_bytes()).collect();
        all.truncate(m.total_len);
        all
    }
    fn game(frame: u64, size: usize) -> Vec<u8> {
        (0..size)
            .map(|i| {
                if i % 97 < 3 || i as u64 == frame * 31 % size as u64 {
                    (frame as usize * 7 + i) as u8
                } else {
                    (i / 5) as u8
                }
            })
            .collect()
    }
    #[test]
    fn every_moment_comes_back_exactly_newest_first() {
        let mut t = Timeline::new(1 << 20, 1000);
        for frame in 0..60 {
            t.push(moment(frame, &game(frame, 5003)));
        }
        assert_eq!((t.count(), t.span()), (60, 59));
        for frame in (0..60).rev() {
            let now = t.newest().unwrap();
            assert_eq!(now.frame, frame);
            assert_eq!(bytes(now), game(frame, 5003));
            assert_eq!(t.step_back(), frame > 0);
        }
        // The beginning stays, and playing on from there records again.
        assert_eq!(bytes(t.newest().unwrap()), game(0, 5003));
        t.push(moment(1, &game(9, 5003)));
        assert!(t.step_back());
        assert_eq!(bytes(t.newest().unwrap()), game(0, 5003));
    }
    #[test]
    fn states_that_change_size_come_back_whole() {
        let sizes = [40, 4000, 17, 17, 900, 8, 1, 4096];
        let mut t = Timeline::new(1 << 20, 1000);
        for (i, size) in sizes.iter().enumerate() {
            t.push(moment(i as u64, &game(i as u64, *size)));
        }
        for (i, size) in sizes.iter().enumerate().rev() {
            assert_eq!(bytes(t.newest().unwrap()), game(i as u64, *size));
            t.step_back();
        }
    }
    #[test]
    fn stays_inside_its_memory_and_forgets_the_oldest() {
        let noise = |frame: u64| -> Vec<u8> {
            let mut x = frame * 0x9E37_79B9 + 1;
            (0..1024)
                .map(|_| {
                    x ^= x << 13;
                    x ^= x >> 7;
                    x ^= x << 17;
                    x as u8
                })
                .collect()
        };
        let mut t = Timeline::new(8192, 1000);
        for frame in 0..40 {
            t.push(moment(frame, &noise(frame)));
            assert!(t.used() <= 8192);
        }
        assert!(t.count() >= 4 && t.count() < 8, "{}", t.count());
        let kept = t.count() as u64;
        while t.step_back() {}
        assert_eq!(t.newest().unwrap().frame, 40 - kept);
        assert_eq!(bytes(t.newest().unwrap()), noise(40 - kept));
        assert!(!t.fits(4096));
        assert!(t.push(moment(99, &[1; 4096])).len() == 512);
        assert_eq!(t.newest().unwrap().frame, 40 - kept);
    }
    #[test]
    fn moments_seconds_apart_never_leave_less_than_promised() {
        // As measured on PS2: moments near 220 frames apart, and one 450 frames apart after going back.
        let mut t = Timeline::new(1 << 20, 300);
        let mut frame = 0;
        for (kept, gap) in [450, 222, 213, 229, 221, 450, 221, 229, 213].into_iter().enumerate() {
            t.set_max_age(427, 300);
            t.push(moment(frame, &game(frame, 512)));
            assert!(kept < 2 || t.span() >= 300, "{}", t.span());
            assert!(t.count() <= 4);
            frame += gap;
        }
    }
    #[test]
    fn reaches_back_only_so_far_and_starts_over_after_a_jump() {
        let mut t = Timeline::new(1 << 20, 20);
        for frame in (0..100).step_by(5) {
            t.push(moment(frame, &game(frame, 512)));
        }
        assert_eq!((t.span(), t.count()), (20, 5));
        t.push(moment(50, &game(50, 512)));
        assert_eq!((t.span(), t.count()), (0, 1));
        t.clear();
        assert!(t.newest().is_none() && !t.step_back());
    }
}
