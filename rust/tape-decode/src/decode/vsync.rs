//! LOCAL: vertical sync tracking (not in upstream), for tapes whose vertical
//! intervals are damaged field after field (mistracking).
//!
//! The pulse classification in [`super::sync`] needs nearly every pulse of a
//! vertical interval. Without them a field is placed by an estimate off the
//! previous one, and the few pulses that do classify move it by a line or
//! flip its order. This module looks at the interval as a whole instead: how
//! well the signal matches the pattern of broad and equalizing pulses at
//! every half line of a field. The broad pulses start every 262.5 (312.5)
//! lines, so the matches of successive fields add up at the same place, also
//! when each of them alone is too weak to tell. The field order follows from
//! the half line the broad pulses start on, against the hsyncs.
//!
//! With `rf_first_line_vsync`, a field whose vertical interval is not
//! recognizable is placed by its picture instead: where steady blanking ends
//! and the picture starts. That is as steady as the sync, but where it is
//! after the sync depends on the source, by a line or so; it is learned from
//! the fields that have both.

use super::sync::upper_median;
use super::*;

/// What a field's matches weigh when the next one's are added.
const MEMORY: f32 = 0.93;
/// A match this good is a vertical interval by itself: a clean one is about
/// 1, two lines beside it 0, noise and picture around 0.
const CLEAR_MATCH: f32 = 0.75;
/// How much better than the tracked place another one has to be.
const CLEAR_LEAD: f32 = 0.3;
/// A vertical interval the pulse classification found is taken when it matches
/// this well, and is that close to the best match (its place is an average
/// over the field's hsyncs).
const CLASSIFIED_MATCH: f32 = 0.6;
const CLASSIFIED_REACH_LINES: f64 = 0.75;
/// It decides the field order when it has the other one in this many fields in
/// a row.
const OTHERS: u32 = 3;
/// Line lengths off the nominal one by more are the tape's speed.
const SPEED_CHANGE: f64 = 0.002;
/// The sum of matches from which a place is believed.
const LOCK_SUM: f32 = 1.2;
/// A place stands out when its matches add up to this much more than those of
/// any other place: the first such place is taken at once, and another than
/// the tracked one when it does so in the last few fields.
const FIRST_LEAD: f32 = 0.14;
const RECENT_LEAD: f32 = 0.25;
const RECENT_MEMORY: f32 = 0.6;
/// Half lines beside a place that match in part because it does.
const BESIDE: usize = 6;
/// The lead another place needs in the sums, as a part of its own sum.
const SUM_LEAD: f32 = 0.08;
/// A field matching less than this at its place is coasting.
const SEEN_MATCH: f32 = 0.3;
/// The variance at which a stretch is only noise.
const NOISE_VARIANCE: f64 = 0.4;
/// The parts of the broad and the equalizing pulses in a match; the blanking
/// between them has the other half.
const BROAD_WEIGHT: f64 = 0.45;
const EQ_WEIGHT: f64 = 0.05;
/// The edges of a pulse left out, as a part of an equalizing pulse.
const EDGE: f64 = 0.25;
/// How far a pulse may be off its place, in lines.
const REACH_LINES: f64 = 0.06;
/// The same away from the tracked place, where a head switch between the
/// hsyncs the grid is from and the pulses can have moved them.
const FAR_REACH_LINES: f64 = 0.24;
/// The lines after the vertical interval whose hsyncs give the line grid.
const GRID_LINES: (f64, f64) = (7.0, 60.0);
/// The start of the broad pulses at least this many lines into the input:
/// line 0 is up to 4 lines before.
const MIN_START_LINES: f64 = 4.5;

/// Off blanking by this part of the sync pulse's depth is picture.
const PICTURE_LEVEL: f32 = 0.2;
/// Half lines of blanking before the first picture line, and of picture from
/// it on, that are looked at.
const BLANK_HALF_LINES: usize = 10;
const PICTURE_HALF_LINES: usize = 8;

/// What a first picture line counts against a vertical interval: one field's
/// alone does not move the picture.
const PICTURE_WEIGHT: f32 = 0.6;
/// A first picture line this clear is used.
const PICTURE_MATCH: f32 = 0.35;
/// Half lines from the broad pulses to the first picture line: nominal, and
/// how far a source's may be from that.
const PICTURE_LINE_525: usize = 34;
const PICTURE_LINE_625: usize = 45;
const PICTURE_LINE_RANGE: usize = 8;

/// The state carried from field to field.
#[derive(Clone)]
pub(super) struct VsyncTracker {
    /// The absolute sample the last field's broad pulses start at.
    start: f64,
    first_field: bool,
    /// A vertical interval was recognized since the start.
    locked: bool,
    /// The sums of matches at each half line of a field, counted from the
    /// tracked place.
    sums: Vec<f32>,
    /// The same over the last few fields.
    recent: Vec<f32>,
    /// By field order (second, first): the first picture lines seen with a
    /// vertical interval, from [`PICTURE_LINE_RANGE`] before the nominal one.
    picture_lines: [[f32; 2 * PICTURE_LINE_RANGE + 1]; 2],
    /// The pulse classification has the fields in the other order, with the
    /// broad pulses starting this many lines after the place tracked.
    other_order: Option<f64>,
    /// The fields in a row it had so.
    others: u32,
}

pub(super) struct TrackedField {
    /// Line 0 and the field order, once a vertical interval was recognized.
    pub(super) placed: Option<(f64, bool)>,
    /// The field's own vertical interval is not recognizable there.
    pub(super) coasting: bool,
    pub(super) tracker: VsyncTracker,
}

/// The signal between sync tip (-1) and blanking (+1), as running sums of
/// it and its square.
struct Slices {
    sums: Vec<[f64; 2]>,
}

impl Slices {
    fn new(demod_05: &[f32], sync_level: f32, blank_level: f32) -> Self {
        let mid = (sync_level + blank_level) / 2.0;
        let scale = 2.0 / (blank_level - sync_level);
        let mut sum = [0.0; 2];
        let mut sums = Vec::with_capacity(demod_05.len() + 1);
        sums.push(sum);
        sums.extend(demod_05.iter().map(|&v| {
            let v = ((v - mid) * scale).clamp(-1.0, 1.0);
            let v = f64::from(if v.is_nan() { 0.0 } else { v });
            sum = [sum[0] + v, sum[1] + v * v];
            sum
        }));
        Self { sums }
    }

    /// The mean level of a stretch, less the more it varies: noise counts
    /// neither for nor against a pulse.
    fn level(&self, start: f64, end: f64) -> f64 {
        let last = self.sums.len() - 1;
        let at = |x: f64| (x.round().max(0.0) as usize).min(last);
        let (a, b) = (at(start), at(end));
        if b <= a {
            return 0.0;
        }
        let [mean, square] = [0, 1].map(|i| (self.sums[b][i] - self.sums[a][i]) / (b - a) as f64);
        mean * (1.0 - (square - mean * mean) / NOISE_VARIANCE).max(0.0)
    }
}

/// The pulses of a vertical interval: sections of `pulses` half lines.
struct Pattern {
    pulses: usize,
    half_line: f64,
    eq_len: f64,
    broad_len: f64,
}

impl Pattern {
    /// How well the signal matches with the broad pulses starting at `start`:
    /// 1 when every pulse is at the sync tip and all between them at
    /// blanking, 0 on a constant signal.
    fn matches(&self, signal: &Slices, start: f64) -> f32 {
        let pulses = self.pulses as isize;
        let edge = EDGE * self.eq_len;
        let (mut blank, mut broad, mut eq) = (0.0, 0.0, [0.0; 2]);
        for i in -pulses..2 * pulses {
            let pulse = start + i as f64 * self.half_line;
            let is_broad = (0..pulses).contains(&i);
            let len = if is_broad { self.broad_len } else { self.eq_len };
            let low = signal.level(pulse + edge, pulse + len - edge);
            *(if is_broad { &mut broad } else { &mut eq[i.rem_euclid(2) as usize] }) -= low;
            blank += signal.level(pulse + len + edge, pulse + self.half_line - edge);
        }
        // (every other one may be an hsync, anywhere in the field)
        let eq = 2.0 * eq[0].min(eq[1]);
        let n = self.pulses as f64;
        (0.5 * blank / (3.0 * n) + BROAD_WEIGHT * broad / n + EQ_WEIGHT * eq / (2.0 * n)) as f32
    }
}

/// Each half line's level from `first` on, from blanking (0) in units of
/// [`PICTURE_LEVEL`], and how far the signal strays from it.
fn half_line_levels(
    spec: &DecoderSpec,
    demod_05: &[f32],
    levels: (f32, f32),
    hsyncs: &[f64],
    first: f64,
    half_line: f64,
    count: usize,
) -> Vec<[f32; 2]> {
    let unit = (levels.1 - levels.0) * PICTURE_LEVEL;
    let (porch, end) = (usectoinpx(spec, spec.sys_active_video_us[0] + 1.0), usectoinpx(spec, 2.5));
    // The grid's place for a half line may be off by a part of one, and the
    // hsyncs move against it at a head switch: a half line starts a whole
    // number of them from the nearest hsync.
    let near = |at: f64| {
        let after = hsyncs.partition_point(|&hsync| hsync < at);
        [after.checked_sub(1), Some(after)]
            .into_iter()
            .flatten()
            .filter_map(|i| hsyncs.get(i).copied())
            .min_by(|a, b| (a - at).abs().total_cmp(&(b - at).abs()))
    };
    (0..count)
        .map(|i| {
            let at = first + i as f64 * half_line;
            let Some(hsync) = near(at) else {
                return [f32::MAX; 2];
            };
            let half_lines = ((at - hsync) / half_line).round();
            let start = hsync + half_lines * half_line;
            let from = start + if half_lines % 2.0 == 0.0 { porch } else { end };
            let to = start + half_line - end;
            // (a stretch that is not in the input is no blanking)
            let Some((a, b)) = demod_slice_bounds(demod_05.len(), from as i64, to as i64) else {
                return [f32::MAX; 2];
            };
            let samples = || demod_05[a..b].iter().step_by(4).map(|&v| ((v - levels.1) / unit).clamp(-9.0, 9.0));
            let n = samples().count() as f32;
            let mean = samples().sum::<f32>() / n;
            [mean, samples().map(|v| (v - mean).abs()).sum::<f32>() / n]
        })
        .collect()
}

/// The level and the straying of the blanking right before half line `at` of
/// [`half_line_levels`], when it is blanking.
fn blanking_before(levels: &[[f32; 2]], at: usize) -> Option<[f32; 2]> {
    let before = levels.get(at.checked_sub(BLANK_HALF_LINES)?..at)?;
    let median = |i: usize| upper_median(before.iter().map(|level| level[i])).unwrap_or(f32::MAX);
    let (level, strays) = (median(0), median(1));
    (level.abs() <= 1.0 && strays <= 0.5).then_some([level, strays])
}

/// How well the first picture line fits at half line `at` of
/// [`half_line_levels`]: picture from there on, steady blanking before.
fn picture_starts(levels: &[[f32; 2]], at: usize) -> f32 {
    let (Some([blank, strays]), Some(after)) =
        (blanking_before(levels, at), levels.get(at..at + PICTURE_HALF_LINES))
    else {
        return 0.0;
    };
    let before = &levels[at - BLANK_HALF_LINES..at];
    // (a line of noise more or less in the blanking does not matter, but it
    // ends right before the picture)
    let differs = |level: &[f32; 2]| ((level[0] - blank).abs() + (level[1] - strays).max(0.0)).min(1.0);
    let mean = |part: &[[f32; 2]]| part.iter().map(differs).sum::<f32>() / part.len() as f32;
    (mean(after) - 0.5 * mean(before) - 0.5 * mean(&before[BLANK_HALF_LINES - 2..])).max(0.0)
}

fn best(values: &[f32]) -> usize {
    (0..values.len()).max_by(|&a, &b| values[a].total_cmp(&values[b])).unwrap_or(0)
}

/// Whether the matches at `place` are far above those everywhere else.
fn stands_out(sums: &[f32], place: usize, lead: f32) -> bool {
    let elsewhere = (BESIDE + 1..sums.len() - BESIDE)
        .map(|i| sums[(place + i) % sums.len()])
        .fold(0.0, f32::max);
    sums[place] - elsewhere >= lead
}

/// Whether half line `place` is the tracked place or close to it.
fn beside(place: usize, period: usize) -> bool {
    place.min(period - place) <= BESIDE
}

/// Lines from line 0 to the broad pulses.
fn broad_line(is_ntsc: bool, first_field: bool) -> f64 {
    match (is_ntsc, first_field) {
        (true, true) => 4.0,
        (true, false) => 3.5,
        (false, true) => 3.0,
        (false, false) => 3.5,
    }
}

/// Track the vertical interval through the field at `readloc`, with its
/// hsyncs, and line 0 and the order the pulse classification found, if it
/// found a vertical interval. `None` when the tracking is off or the field has no levels.
pub(super) fn track(
    spec: &DecoderSpec,
    demod_05: &[f32],
    levels: (f32, f32),
    hsyncs: &[f64],
    linelen: f64,
    readloc: u64,
    tracker: Option<&VsyncTracker>,
    classified: Option<(f64, bool)>,
) -> Option<TrackedField> {
    if !spec.rf_vsync_tracking && !spec.rf_first_line_vsync {
        return None;
    }
    let is_ntsc = spec.sys_frame_lines == LineSystem::Line525;
    let period = spec.sys_frame_lines.line_count() as usize;
    if !(levels.1 > levels.0) {
        return None;
    }
    let half_line = linelen / 2.0;
    let pattern = Pattern {
        pulses: spec.sys_num_pulses as usize,
        half_line,
        eq_len: usectoinpx(spec, spec.sys_eq_pulse_us),
        broad_len: usectoinpx(spec, spec.sys_vsync_pulse_us),
    };
    let readloc = readloc as f64;
    let min_start = MIN_START_LINES * linelen;
    // (as the field rate has it: tape tension stretches the lines, and the
    // head switches make up for it; another speed changes both)
    let nominal = usectoinpx(spec, spec.sys_line_period);
    let speed_change = (linelen / nominal - 1.0).abs() > SPEED_CHANGE;
    let field_len = period as f64 / 2.0 * if speed_change { linelen } else { nominal };

    // Where the broad pulses are due, and the order of the field there.
    let (mut due, mut first_field) = match tracker {
        Some(tracker) => (tracker.start - readloc + field_len, !tracker.first_field),
        None => (min_start, true),
    };
    // (up to a few lines early is still this field's)
    while due < min_start - linelen {
        due += field_len;
        first_field = !first_field;
    }
    while due >= min_start + field_len {
        due -= field_len;
        first_field = !first_field;
    }
    // On the grid of the hsyncs after the interval, where the broad pulses
    // of the first field start on a line, those of the second between two.
    let grid_offset = |first_field: bool| if first_field { 0.0 } else { half_line };
    let mut offsets: Vec<f64> = hsyncs
        .iter()
        .filter(|&&h| h > due + GRID_LINES.0 * linelen && h < due + GRID_LINES.1 * linelen)
        .map(|&h| {
            let lines = (h - due - grid_offset(first_field)) / linelen;
            lines - lines.round()
        })
        .collect();
    if offsets.len() >= 8 {
        offsets.sort_unstable_by(f64::total_cmp);
        due += offsets[offsets.len() / 2] * linelen;
    }

    let signal = Slices::new(demod_05, levels.0, levels.1);
    // Half line `i` after the due place, or the same place a field earlier
    // when that is in the input.
    let place = |i: usize| {
        let at = due + i as f64 * half_line;
        if at - field_len >= min_start { at - field_len } else { at }
    };
    let mut matches: Vec<f32> = (0..period)
        .map(|i| {
            let (reach, steps) = if beside(i, period) { (REACH_LINES, 2) } else { (FAR_REACH_LINES, 4) };
            (-steps..=steps)
                .map(|step| pattern.matches(&signal, place(i) + f64::from(step) / f64::from(steps) * reach * linelen))
                .fold(f32::MIN, f32::max)
        })
        .collect();
    // (what the picture matches everywhere does not add up)
    let picture = upper_median(matches.iter().copied()).unwrap_or(0.0).max(0.0);
    for value in &mut matches {
        *value -= picture;
    }
    let was_locked = tracker.is_some_and(|tracker| tracker.locked);
    let mut picture_lines = tracker.map_or_else(Default::default, |tracker| tracker.picture_lines);
    if spec.rf_first_line_vsync {
        // The half lines from the first place in the input on, and past the
        // last one to its first picture line.
        let nominal = if is_ntsc { PICTURE_LINE_525 } else { PICTURE_LINE_625 };
        let lead = BLANK_HALF_LINES + (due / half_line) as usize;
        let count = lead + period + nominal + PICTURE_LINE_RANGE + PICTURE_HALF_LINES;
        let first = due - lead as f64 * half_line;
        let picture = half_line_levels(spec, demod_05, levels, hsyncs, first, half_line, count);
        let index = |i: usize| ((place(i) - first) / half_line).round() as usize;
        // The order of the field with its broad pulses at half line `i`.
        let order = |i: usize| usize::from(first_field == ((index(i) + lead) % 2 == 0));
        let seen = best(&matches);
        let least = if spec.rf_vsync_tracking { SEEN_MATCH } else { CLASSIFIED_MATCH };
        if matches[seen] >= least {
            // The vertical interval is good: it only tells where this
            // source's picture starts after it.
            for (i, sum) in picture_lines[order(seen)].iter_mut().enumerate() {
                let at = index(seen) + nominal - PICTURE_LINE_RANGE + i;
                *sum = *sum * MEMORY + picture_starts(&picture, at);
            }
        } else {
            let picture_line = picture_lines.map(|sums| {
                let line = best(&sums);
                nominal - PICTURE_LINE_RANGE + if sums[line] >= LOCK_SUM { line } else { PICTURE_LINE_RANGE }
            });
            let mut starts: Vec<f32> =
                (0..period).map(|i| picture_starts(&picture, index(i) + picture_line[order(i)])).collect();
            // While there is blanking where it is due, a later start is a
            // picture that is dark at the top (unless it is about there).
            if was_locked && blanking_before(&picture, index(0) + picture_line[order(0)]).is_some() {
                starts[3..period - 2 * BLANK_HALF_LINES].fill(0.0);
            }
            if starts[best(&starts)] >= PICTURE_MATCH {
                matches = starts.iter().map(|start| start * PICTURE_WEIGHT).collect();
            } else if !spec.rf_vsync_tracking {
                matches.fill(0.0);
            }
        }
    }
    let add = |sums: Option<&Vec<f32>>, memory: f32| -> Vec<f32> {
        match sums {
            Some(sums) => sums.iter().zip(&matches).map(|(sum, m)| sum * memory + m).collect(),
            None => matches.clone(),
        }
    };
    let mut sums = add(tracker.map(|tracker| &tracker.sums), MEMORY);
    let mut recent = add(tracker.map(|tracker| &tracker.recent), RECENT_MEMORY);

    // A clear interval that the pulse classification found as well is where it
    // is, also when the field before had another length (the start of a
    // recording, a deck's servo settling).
    let clear = best(&matches);
    let order_at = |step: usize| {
        let earlier = step != 0 && place(step) < due - 0.5 * half_line;
        first_field ^ ((step + usize::from(earlier)) % 2 == 1)
    };
    let found = classified;
    let classified = classified.filter(|&(line0, order)| {
        let clear_line0 = place(clear) - broad_line(is_ntsc, order) * linelen;
        // (at a speed that is off, nothing is where it is due)
        speed_change
            || matches[clear] >= CLASSIFIED_MATCH
                && order == order_at(clear)
                && (line0 - clear_line0).abs() < CLASSIFIED_REACH_LINES * linelen
    });
    let summed = best(&sums);
    let step = if let Some((line0, order)) = classified.filter(|_| speed_change) {
        sums = matches.clone();
        let half_lines = (line0 + broad_line(is_ntsc, order) * linelen - due) / half_line;
        (half_lines.round() as i64).rem_euclid(period as i64) as usize
    } else if classified.is_some()
        || matches[clear] >= CLEAR_MATCH && (tracker.is_none() || matches[clear] - matches[0] >= CLEAR_LEAD)
    {
        if clear != 0 {
            sums = matches.clone();
        }
        clear
    } else if stands_out(&recent, best(&recent), RECENT_LEAD) && !beside(best(&recent), period) {
        sums = recent.clone();
        best(&recent)
    } else if !was_locked && stands_out(&sums, summed, FIRST_LEAD) {
        summed
    } else if sums[summed] >= LOCK_SUM && sums[summed] - sums[0] > SUM_LEAD * sums[summed] {
        summed
    } else {
        0
    };
    let locked = was_locked
        || classified.is_some()
        || sums[step] >= LOCK_SUM
        || matches[step] >= CLEAR_MATCH
        || (step == summed && stands_out(&sums, summed, FIRST_LEAD));
    let start = place(step);
    let first_field = classified.map_or(order_at(step), |(_, order)| order);
    sums.rotate_left(step);
    recent.rotate_left(step);
    let mut line0 = classified.map_or(start - broad_line(is_ntsc, first_field) * linelen, |(line0, _)| line0);

    // Some sources' intervals are not to the standard, and the pulse
    // classification reads the other field order from every one of them. Both
    // orders fit then, and the classification's is kept.
    let (mut other_order, mut others) = tracker.map_or((None, 0), |tracker| (tracker.other_order, tracker.others));
    let other = found.filter(|&(found, order)| {
        classified.is_none()
            && step == clear
            && matches[clear] >= if other_order.is_some() { SEEN_MATCH } else { CLASSIFIED_MATCH }
            && order != first_field
            && (found - line0).abs() < 1.25 * linelen
    });
    if classified.is_some() {
        (other_order, others) = (None, 0);
    } else if let Some((found, _)) = other {
        others += 1;
        if others >= OTHERS || !was_locked || other_order.is_some() {
            other_order = Some((found - line0) / linelen + broad_line(is_ntsc, !first_field) - broad_line(is_ntsc, first_field));
        }
    } else {
        others = 0;
    }
    if let Some(lines) = other_order {
        line0 = match other {
            Some((found, _)) => found,
            None => line0 + (lines + broad_line(is_ntsc, first_field) - broad_line(is_ntsc, !first_field)) * linelen,
        };
    }
    let coasting = matches[step] < SEEN_MATCH;
    Some(TrackedField {
        placed: locked.then_some((line0, first_field ^ other_order.is_some())),
        coasting,
        tracker: VsyncTracker {
            start: readloc + start,
            first_field,
            locked,
            sums,
            recent,
            picture_lines,
            other_order,
            others,
        },
    })
}
