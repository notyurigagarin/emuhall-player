//! How often the rewind history keeps a moment, and how far back it reaches. A light game gets a minute of close
//! moments; a heavy one steps down to 30, 15 and then 5 seconds with moments up to a second apart, and back up when it
//! gets lighter. Only a game that would stand still for three quarters of a second at every moment goes without a history.

/// Seconds each level reaches back, lightest first.
pub const REACH_S: [u32; 4] = [60, 30, 15, 5];
/// The frames one moment may hold the picture for at each level but the last, which takes anything.
const HOLD: [f64; 3] = [0.25, 0.5, 1.0];
/// The longest wait between two moments at each level, in seconds.
const MAX_GAP_S: [f64; 4] = [0.25, 0.5, 1.0, 1.0];
/// The same for moments that freeze the picture (FREEZE_MS): rare is better than close.
const FROZEN_GAP_S: f64 = 5.0;
const FREEZE_MS: f64 = 100.0;
/// Once two in a row froze it, after the warm-up.
const OFTEN_FROZEN_GAP_S: f64 = 10.0;
/// Two in a row this long: no spacing makes up for a game that stops like this.
/// (The 3DS takes a quarter of a second on a laptop's mains power, and about twice that on its battery.)
const HOPELESS_MS: f64 = 750.0;
/// Of the game's time, on average, that keeping moments may cost.
const SHARE: f64 = 0.04;
const MIN_GAP: f64 = 2.0;
/// The first moments pay for memory and code used for the first time.
const WARM_UP: u32 = 2;
const HEAVY_IN_A_ROW: u32 = 3;
/// How long a lighter level must fit, with room to spare, before going back to it.
const CALM_S: f64 = 5.0;
const CALM_MAX_S: f64 = 80.0;
const MARGIN: f64 = 1.4;

/// What keeping one moment took.
#[derive(Clone, Copy)]
pub struct Cost {
    /// In all, and the most of it inside one frame.
    pub total_ms: f64,
    pub hold_ms: f64,
    /// The game's own work on that frame, and the time a frame has.
    pub run_ms: f64,
    pub frame_ms: f64,
    /// False while frames run at another speed (fast forward): the level then stays.
    pub timed: bool,
}
/// What the history holds: how many packed moments, their bytes, and the room for them.
#[derive(Clone, Copy, Default)]
pub struct Room {
    pub moments: usize,
    pub packed: usize,
    pub room: usize,
}
pub struct Pace {
    level: usize,
    seen: u32,
    total_ms: f64,
    hold_ms: f64,
    run_ms: f64,
    heavy: u32,
    lightest_heavy: usize,
    calm_s: f64,
    calm_needed_s: f64,
    since_up_s: f64,
    gap: u32,
    last_hold_ms: f64,
    hopeless: bool,
}
impl Default for Pace {
    fn default() -> Self {
        Self {
            level: 0,
            seen: 0,
            total_ms: 0.0,
            hold_ms: 0.0,
            run_ms: 0.0,
            heavy: 0,
            lightest_heavy: 3,
            calm_s: 0.0,
            calm_needed_s: CALM_S,
            since_up_s: f64::MAX,
            gap: MIN_GAP as u32,
            last_hold_ms: 0.0,
            hopeless: false,
        }
    }
}
fn tight(hold_ms: f64, run_ms: f64, frame_ms: f64) -> bool {
    hold_ms > 1.0 && run_ms + hold_ms > 0.95 * frame_ms
}
/// Seconds between moments for this much reach to fit in the room.
fn spacing(room: &Room, reach_s: u32) -> f64 {
    if room.moments < 8 || room.room == 0 {
        return 0.0;
    }
    reach_s as f64 * (room.packed as f64 / room.moments as f64) / room.room as f64
}
fn wanted(hold_ms: f64, run_ms: f64, frame_ms: f64, room: &Room, margin: f64) -> usize {
    let hold = hold_ms * margin;
    let by_time = HOLD.iter().filter(|most| hold > **most * frame_ms).count();
    let by_time = if tight(hold, run_ms, frame_ms) { by_time.max(2) } else { by_time };
    let by_room = (0..3)
        .find(|&l| spacing(room, REACH_S[l]) * margin <= MAX_GAP_S[l])
        .unwrap_or(3);
    by_time.max(by_room)
}
impl Pace {
    /// Takes in what one moment cost. True when the level changed.
    pub fn note(&mut self, cost: Cost, room: Room) -> bool {
        self.seen = self.seen.saturating_add(1);
        let blend = if self.seen <= WARM_UP + 1 { 1.0 } else { 0.1 };
        self.total_ms += (cost.total_ms - self.total_ms) * blend;
        self.hold_ms += (cost.hold_ms - self.hold_ms) * blend;
        self.run_ms += (cost.run_ms - self.run_ms) * blend;
        let passed_s = self.gap as f64 * cost.frame_ms / 1000.0;
        let before = self.level;
        let now = wanted(cost.hold_ms, cost.run_ms, cost.frame_ms, &room, 1.0);
        if cost.timed && self.seen > WARM_UP {
            self.since_up_s += passed_s;
            if now > self.level {
                self.heavy += 1;
                self.lightest_heavy = self.lightest_heavy.min(now);
                self.calm_s = 0.0;
                if self.heavy >= HEAVY_IN_A_ROW {
                    // Going up did not last: the next try waits longer.
                    self.calm_needed_s = if self.since_up_s < 20.0 {
                        (self.calm_needed_s * 2.0).min(CALM_MAX_S)
                    } else {
                        CALM_S
                    };
                    self.level = self.lightest_heavy;
                }
            } else {
                self.heavy = 0;
                self.lightest_heavy = 3;
                let easy = wanted(self.hold_ms, self.run_ms, cost.frame_ms, &room, MARGIN);
                self.calm_s = if easy < self.level { self.calm_s + passed_s } else { 0.0 };
                if self.calm_s >= self.calm_needed_s {
                    self.level -= 1;
                    self.since_up_s = 0.0;
                }
            }
            if self.level != before {
                self.heavy = 0;
                self.lightest_heavy = 3;
                self.calm_s = 0.0;
            }
        }
        // A heavy moment is followed by a longer wait at once, before the level has moved.
        let level = self.level.max(now);
        let fps = 1000.0 / cost.frame_ms;
        let twice = cost.hold_ms.min(self.last_hold_ms);
        self.last_hold_ms = cost.hold_ms;
        self.hopeless = twice >= HOPELESS_MS;
        let most = if twice >= FREEZE_MS && self.seen > WARM_UP {
            OFTEN_FROZEN_GAP_S
        } else if self.hold_ms >= FREEZE_MS {
            FROZEN_GAP_S
        } else {
            MAX_GAP_S[level]
        } * fps;
        let mut gap = (self.total_ms / (SHARE * cost.frame_ms)).max(spacing(&room, REACH_S[level]) * fps);
        if tight(self.hold_ms, self.run_ms, cost.frame_ms) {
            gap = gap.max(fps);
        }
        self.gap = gap.min(most).max(MIN_GAP).ceil() as u32;
        self.level != before
    }
    /// True when keeping moments stops the game for too long to be worth it.
    pub fn hopeless(&self) -> bool {
        self.hopeless
    }
    /// Frames until the next moment.
    pub fn gap(&self) -> u32 {
        self.gap
    }
    pub fn reach_s(&self) -> u32 {
        REACH_S[self.level]
    }
    /// The frames of the level's own reach, which the history covers whatever the gaps between its moments were.
    pub fn least(&self, fps: f64) -> u64 {
        (self.reach_s() as f64 * fps).ceil() as u64
    }
    /// How many frames back the history keeps: never less than two moments apart.
    pub fn reach(&self, fps: f64) -> u64 {
        self.least(fps).max(self.gap as u64 * 2 + 1)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    const FRAME: f64 = 1000.0 / 60.0;
    const EMPTY: Room = Room { moments: 0, packed: 0, room: 64 << 20 };
    fn cost(ms: f64) -> Cost {
        Cost { total_ms: ms, hold_ms: ms, run_ms: 3.0, frame_ms: FRAME, timed: true }
    }
    fn play(pace: &mut Pace, ms: f64, seconds: f64, room: Room) {
        let mut left = seconds * 60.0;
        while left > 0.0 {
            pace.note(cost(ms), room);
            left -= pace.gap() as f64;
        }
    }
    #[test]
    fn each_cost_has_its_level() {
        for (ms, reach, most_gap) in
            [(0.5, 60, 2), (3.0, 60, 6), (7.0, 30, 12), (12.0, 15, 60), (44.0, 5, 60), (120.0, 5, 600), (240.0, 5, 600)]
        {
            let mut pace = Pace::default();
            play(&mut pace, ms, 120.0, EMPTY);
            assert_eq!(pace.reach_s(), reach, "{ms} ms");
            assert!(pace.gap() <= most_gap, "{ms} ms: {}", pace.gap());
            assert!(pace.reach(60.0) >= 2 * pace.gap() as u64);
            assert!(!pace.hopeless(), "{ms} ms");
        }
    }
    #[test]
    fn a_lone_hitch_changes_nothing_and_a_busy_spell_passes() {
        let mut pace = Pace::default();
        play(&mut pace, 2.0, 5.0, EMPTY);
        for _ in 0..4 {
            assert!(!pace.note(cost(150.0), EMPTY));
            play(&mut pace, 2.0, 5.0, EMPTY);
            assert_eq!(pace.reach_s(), 60);
        }
        play(&mut pace, 45.0, 10.0, EMPTY);
        assert_eq!(pace.reach_s(), 5);
        play(&mut pace, 2.0, 60.0, EMPTY);
        assert_eq!(pace.reach_s(), 60);
    }
    #[test]
    fn only_a_game_that_stops_twice_in_a_row_goes_without() {
        let mut pace = Pace::default();
        for ms in [900.0, 3.0, 1200.0, 3.0, 450.0, 450.0] {
            pace.note(cost(ms), EMPTY);
            assert!(!pace.hopeless(), "{ms} ms");
        }
        let mut pace = Pace::default();
        pace.note(cost(1850.0), EMPTY);
        assert!(!pace.hopeless() && pace.gap() <= 300);
        pace.note(cost(1850.0), EMPTY);
        assert!(pace.hopeless());
    }
    #[test]
    fn a_cost_on_the_edge_does_not_swing() {
        let mut pace = Pace::default();
        let mut changes = 0;
        for i in 0..6000 {
            changes += pace.note(cost(if i / 5 % 2 == 0 { 3.9 } else { 4.4 }), EMPTY) as u32;
        }
        assert!(changes <= 3, "{changes}");
    }
    #[test]
    fn little_room_reaches_less_far_and_fast_forward_moves_no_level() {
        let mut pace = Pace::default();
        // 1 MB a moment in 40 MB: a minute would need one every 1.5 s, 15 seconds one every 0.4 s.
        let full = Room { moments: 40, packed: 40 << 20, room: 40 << 20 };
        play(&mut pace, 1.0, 20.0, full);
        assert_eq!(pace.reach_s(), 15);
        assert!((20..=60).contains(&pace.gap()), "{}", pace.gap());
        let mut pace = Pace::default();
        for _ in 0..100 {
            pace.note(Cost { timed: false, ..cost(50.0) }, EMPTY);
        }
        assert_eq!(pace.reach_s(), 60);
    }
    #[test]
    fn a_game_with_no_time_to_spare_gets_one_moment_a_second() {
        let mut pace = Pace::default();
        for _ in 0..50 {
            pace.note(Cost { run_ms: 15.0, ..cost(3.0) }, EMPTY);
        }
        assert_eq!((pace.reach_s(), pace.gap()), (15, 60));
    }
}
