//! Multithreaded decoding as a pipeline whose output is the serial decode's.
//!
//! Locating fields is serial: where a field starts follows from the one
//! before it. Everything around that runs in parallel. Threads demodulate
//! the input blocks ahead of the decoder and gather the fields it is
//! predicted to read ([`DemodBlocks`]); one thread locates the fields
//! ([`Decoder::locate`]); a pool measures each field's bursts
//! ([`LocatedField::measure`]); one thread locks the bursts and orders and
//! numbers the fields ([`FieldOrder::order`]); the pool renders each field's
//! picture ([`FieldRender::render`]); and the calling thread delivers them in
//! order. Under a chroma carrier whose phase continues from field to field
//! (ME-SECAM, see [`DecoderSpec::chroma_phase_continuous`]) the pool renders
//! all but the chroma upconversion, the fields' carrier steps are chained in
//! order under the pool's lock ([`ConversionLoState::advance`]), and the
//! pool then finishes each field's chroma with its carrier. The input is
//! read once, forward, through the shared [`Tape`], from which the blocks are
//! taken without a copy where they lie within one chunk of it.

use std::any::Any;
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{channel, sync_channel, Receiver, Sender, SyncSender};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;

use anyhow::{anyhow, Result};
use tape_decode::{
    expected_track_phase, BlockInput, CarrierStep, ChromaCarrier, ConversionLoState, Decoder,
    DecoderSpec, DemodBlocks, FieldJob, FieldOrder, FieldRender,
    FieldSequencer, LocatedField, MeasuredField, PendingChroma, RawBlock, UnwrittenField,
    WriteableField,
};

use crate::lock;
use crate::reader::DecodeReader;
use crate::tape::Tape;

/// Fields demodulated ahead of the decoder.
const DEMOD_AHEAD_FIELDS: usize = 5;
/// Located fields queued to measure: measuring goes first, so a few keep the
/// pool from waiting on the locating thread.
const MEASURE_QUEUE: usize = 4;

/// What the ordering thread hands the delivery, in output order.
enum Sequenced {
    /// The rendered field with this index comes next.
    Render(usize),
    Duplicate { first_field: bool, seq_no: usize },
    /// The output of this many located fields has been handed over.
    Resolved(usize),
    /// The decode ended, or the error that ended it.
    Done(Result<()>),
}

/// What reaches the ordering thread: the measured fields by their index in
/// input order, out of order, and the end of the located fields.
enum Measured {
    Field(usize, Box<MeasuredField>),
    /// The locating thread ended after this many fields, or with an error.
    End(Result<usize>),
}

enum Job {
    Measure(usize, Box<LocatedField>),
    Render(usize, Box<FieldRender>),
    /// Under a phase-continuous chroma carrier: render the field with this
    /// render index but for its chroma upconversion, as the carrier step
    /// with this chain index.
    RenderPicture { chain: usize, render: usize, field: Box<FieldRender> },
    /// Under a phase-continuous chroma carrier: the carrier step with this
    /// chain index of a field not written.
    StepUnwritten { chain: usize, field: Box<UnwrittenField> },
    /// Finish the chroma of the field with this render index, with its
    /// carrier if it has one.
    FinishChroma(usize, Box<PendingChroma>, Option<ChromaCarrier>),
}

/// The phase-continuous chroma carrier, advanced by the fields' steps in
/// their order as the pool takes them.
struct CarrierChain {
    lo: ConversionLoState,
    /// The chain index of the next step.
    next: usize,
    /// Steps taken ahead of `next`, with the field to finish, if written.
    waiting: BTreeMap<usize, (CarrierStep, Option<(usize, Box<PendingChroma>)>)>,
}

/// Where the ordering thread is: the index of the next field it orders and
/// the chroma track phase that field starts from, for the pool to measure
/// each field's bursts from the phase it is expected to start from.
struct OrderPosition(AtomicU64);

impl OrderPosition {
    fn set(&self, next: usize, track_phase: i64) {
        self.0.store(((next as u64) << 1) | track_phase as u64, Ordering::Relaxed);
    }

    /// The chroma track phase field `index` is expected to start from.
    fn expected_track_phase(&self, index: usize) -> i64 {
        let position = self.0.load(Ordering::Relaxed);
        let next = (position >> 1) as usize;
        expected_track_phase((position & 1) as i64, index.saturating_sub(next))
    }
}

/// The pool's jobs: finishing chroma, which frees a field, then measuring,
/// which the ordering thread waits on, before rendering. Each holds a
/// field's channels, so few are queued.
struct Jobs {
    queues: Mutex<Queues>,
    changed: Condvar,
    /// Renders queued before adding more waits.
    render_capacity: usize,
    /// Under a phase-continuous chroma carrier, fields queued to render or
    /// rendering until their chroma is finished, before adding more waits.
    /// Every field queued renders before the fields after it, so the carrier
    /// chain always has its next step queued or in work.
    carrier_capacity: usize,
    /// Located fields not yet ordered before locating more waits: measuring
    /// goes first, so without a bound a pool slower to render than to
    /// measure piles up measured fields in front of the ordering thread.
    unordered_capacity: usize,
}

struct Queues {
    measure: VecDeque<(usize, Box<LocatedField>)>,
    /// `Job::Render`, `Job::RenderPicture` and `Job::StepUnwritten`.
    render: VecDeque<Job>,
    /// `Job::FinishChroma`.
    finish: VecDeque<Job>,
    /// Under a phase-continuous chroma carrier, its chain.
    carrier: Option<CarrierChain>,
    /// Fields of the chain not yet finished.
    carrier_fields: usize,
    /// Fields queued to measure, measuring or measured, not yet ordered.
    unordered: usize,
    /// No more jobs come; the pool ends once the queues are empty.
    finished: bool,
    /// The decode stopped; the pool ends now.
    stopped: bool,
}

impl Jobs {
    fn new(spec: &DecoderSpec, threads: usize) -> Self {
        let carrier = spec.chroma_phase_continuous().then(|| CarrierChain {
            lo: ConversionLoState::new(spec),
            next: 0,
            waiting: BTreeMap::new(),
        });
        Self {
            queues: Mutex::new(Queues {
                measure: VecDeque::new(),
                render: VecDeque::new(),
                finish: VecDeque::new(),
                carrier,
                carrier_fields: 0,
                unordered: 0,
                finished: false,
                stopped: false,
            }),
            changed: Condvar::new(),
            render_capacity: threads,
            carrier_capacity: 2 * threads,
            unordered_capacity: MEASURE_QUEUE + threads,
        }
    }

    /// Queue a job, waiting while its kind's queue is full; `false` once the
    /// decode stopped.
    fn push(&self, job: Job) -> bool {
        let mut queues = lock(&self.queues);
        loop {
            if queues.stopped {
                return false;
            }
            let room = match job {
                Job::Measure(..) => {
                    queues.measure.len() < MEASURE_QUEUE
                        && queues.unordered < self.unordered_capacity
                }
                Job::Render(..) => queues.render.len() < self.render_capacity,
                Job::RenderPicture { .. } | Job::StepUnwritten { .. } => {
                    queues.carrier_fields < self.carrier_capacity
                }
                Job::FinishChroma(..) => unreachable!("finishing is queued by the carrier chain"),
            };
            if room {
                break;
            }
            queues = self.changed.wait(queues).unwrap();
        }
        match job {
            Job::Measure(index, field) => {
                queues.measure.push_back((index, field));
                queues.unordered += 1;
            }
            Job::RenderPicture { .. } | Job::StepUnwritten { .. } => {
                queues.carrier_fields += 1;
                queues.render.push_back(job);
            }
            job => queues.render.push_back(job),
        }
        self.changed.notify_all();
        true
    }

    /// Take the carrier step with chain index `chain`, with the field it
    /// finishes, if written: chain the steps now in order and queue their
    /// fields to finish.
    fn carrier_step(
        &self,
        spec: &DecoderSpec,
        chain: usize,
        step: CarrierStep,
        pending: Option<(usize, Box<PendingChroma>)>,
    ) {
        let mut queues = lock(&self.queues);
        let queues = &mut *queues;
        // Gone once the decode stopped, with this step still in work.
        let Some(carrier) = queues.carrier.as_mut() else {
            return;
        };
        carrier.waiting.insert(chain, (step, pending));
        while let Some((step, pending)) = carrier.waiting.remove(&carrier.next) {
            carrier.next += 1;
            let field_carrier = carrier.lo.advance(spec, step);
            match pending {
                Some((render, pending)) => {
                    queues.finish.push_back(Job::FinishChroma(render, pending, field_carrier));
                }
                None => queues.carrier_fields -= 1,
            }
        }
        self.changed.notify_all();
    }

    /// A field of the carrier chain was finished.
    fn chroma_finished(&self) {
        lock(&self.queues).carrier_fields -= 1;
        self.changed.notify_all();
    }

    /// The next job, `None` once the pool is to end.
    fn pop(&self) -> Option<Job> {
        let mut queues = lock(&self.queues);
        loop {
            if queues.stopped {
                return None;
            }
            let job = queues.finish.pop_front().or_else(|| {
                queues
                    .measure
                    .pop_front()
                    .map(|(index, field)| Job::Measure(index, field))
                    .or_else(|| queues.render.pop_front())
            });
            if let Some(job) = job {
                self.changed.notify_all();
                return Some(job);
            }
            if queues.finished {
                return None;
            }
            queues = self.changed.wait(queues).unwrap();
        }
    }

    /// A measured field was taken to order.
    fn ordered(&self) {
        lock(&self.queues).unordered -= 1;
        self.changed.notify_all();
    }

    fn finish(&self) {
        lock(&self.queues).finished = true;
        self.changed.notify_all();
    }

    fn stop(&self) {
        let mut queues = lock(&self.queues);
        queues.stopped = true;
        queues.measure.clear();
        queues.render.clear();
        queues.finish.clear();
        queues.carrier = None;
        self.changed.notify_all();
    }
}

/// The running decode as seen from outside: stops it, and tells where it is.
#[derive(Default)]
pub struct Control {
    stop: Arc<AtomicBool>,
    parts: Mutex<Option<Parts>>,
    /// What ended the decode early: a thread's panic.
    failure: Mutex<Option<anyhow::Error>>,
    /// Fields located, and of those the ones whose output was delivered.
    located: AtomicUsize,
    resolved: AtomicUsize,
}

#[derive(Clone)]
struct Parts {
    tape: Arc<Tape>,
    blocks: Arc<DemodBlocks>,
    jobs: Arc<Jobs>,
}

impl Control {
    /// Raised by [`Self::stop`].
    pub fn stop_flag(&self) -> Arc<AtomicBool> {
        Arc::clone(&self.stop)
    }

    /// End the decode: every thread waiting on the input, on blocks or on
    /// jobs wakes and winds down.
    pub fn stop(&self) {
        self.stop.store(true, Ordering::SeqCst);
        let parts = lock(&self.parts).clone();
        if let Some(parts) = parts {
            parts.tape.wake_readers();
            parts.blocks.stop();
            parts.jobs.stop();
        }
    }

    /// Where the decoder looks for the next field, while every field located
    /// so far is delivered.
    pub fn searching_at(&self) -> Option<u64> {
        let resolved = self.resolved.load(Ordering::SeqCst);
        if self.located.load(Ordering::SeqCst) != resolved {
            return None;
        }
        lock(&self.parts).as_ref().map(|parts| parts.tape.needed_from())
    }

    /// Run `body` as a thread of the decode; its panic ends the decode.
    fn spawn<'scope>(
        &'scope self,
        scope: &'scope thread::Scope<'scope, '_>,
        name: &str,
        body: impl FnOnce() + Send + 'scope,
    ) -> Result<()> {
        thread::Builder::new().name(name.into()).spawn_scoped(scope, move || {
            if let Err(payload) = catch_unwind(AssertUnwindSafe(body)) {
                let error = anyhow!("a decoder thread failed: {}", panic_message(&*payload));
                lock(&self.failure).get_or_insert(error);
                self.stop();
            }
        })?;
        Ok(())
    }
}

/// Input read past the end of the range, in field reads: what the last field
/// in it and the one after need.
const TAIL_READS: u64 = 4;

/// Decode `reader` from absolute sample `start` with `threads` threads each
/// for demodulation and for measuring and rendering, handing the fields to
/// `sink` in output order until it returns false; the fields are those of the
/// serial decode ([`crate::serial`]). Only the input up to `end` and a little
/// past it is read.
pub fn decode(
    reader: DecodeReader,
    spec: Arc<DecoderSpec>,
    threads: usize,
    start: u64,
    end: Option<u64>,
    control: &Control,
    sink: impl FnMut(WriteableField) -> bool,
) -> Result<()> {
    let limit = end.map(|end| end + TAIL_READS * spec.readlen() as u64);
    let tape = Tape::new(reader, first_needed_offset(&spec, start), limit);
    let input = Arc::new(TapeInput {
        tape: Arc::clone(&tape),
        stop: control.stop_flag(),
    });
    let blocks = DemodBlocks::shared(Arc::clone(&spec), DEMOD_AHEAD_FIELDS, input);
    let jobs = Arc::new(Jobs::new(&spec, threads));
    *lock(&control.parts) = Some(Parts {
        tape: Arc::clone(&tape),
        blocks: Arc::clone(&blocks),
        jobs: Arc::clone(&jobs),
    });
    if control.stop.load(Ordering::SeqCst) {
        control.stop(); // raised before the parts were there to wake
    }
    let position = OrderPosition(AtomicU64::new(0));

    let outcome = thread::scope(|scope| {
        let (spec, tape, blocks, jobs, position) = (&spec, &tape, &blocks, &jobs, &position);
        let outcome = (|| {
            for _ in 0..threads {
                control.spawn(scope, "td-demod", || blocks.demodulate_ahead())?;
            }
            let (measured_tx, measured_rx) = channel::<Measured>();
            let (rendered_tx, rendered_rx) = sync_channel::<(usize, WriteableField)>(4 * threads);
            for _ in 0..threads {
                let (measured, rendered) = (measured_tx.clone(), rendered_tx.clone());
                control.spawn(scope, "td-render", move || work(spec, jobs, position, &measured, &rendered))?;
            }
            drop(rendered_tx);
            control.spawn(scope, "td-locate", move || {
                let outcome = locate_fields(spec, tape, Arc::clone(blocks), start, jobs, &control.located);
                let _ = measured_tx.send(Measured::End(outcome));
            })?;
            let (sequence_tx, sequence_rx) = sync_channel::<Sequenced>(4 * threads);
            control.spawn(scope, "td-order", move || {
                let outcome = order_fields(Arc::clone(spec), &measured_rx, jobs, position, &sequence_tx);
                jobs.finish();
                let _ = sequence_tx.send(Sequenced::Done(outcome));
            })?;
            deliver_in_order(sink, &sequence_rx, &rendered_rx, &control.resolved)
        })();
        // Wakes whatever still runs; the scope joins it.
        control.stop();
        tape.stop_forerunner();
        outcome
    });
    tape.join_forerunner();
    *lock(&control.parts) = None;
    match lock(&control.failure).take() {
        Some(failure) => Err(failure),
        None => outcome,
    }
}

/// The tape as the blocks' input: the decoder's progress keeps the input
/// it still needs, and the threads working ahead of it take what is left.
struct TapeInput {
    tape: Arc<Tape>,
    stop: Arc<AtomicBool>,
}

impl BlockInput for TapeInput {
    fn block(&self, start: u64) -> Option<RawBlock> {
        self.tape.block(start, &self.stop)
    }

    fn release(&self, start: u64) {
        self.tape.release(start);
    }
}

/// The first absolute sample a decoder started at `start_offset` will read:
/// a decode call with an empty window does no work, but reports exactly the
/// offset a serial decode would skip its input to.
fn first_needed_offset(spec: &Arc<DecoderSpec>, start_offset: u64) -> u64 {
    let mut probe = Decoder::new(Arc::clone(spec), start_offset);
    probe.decode(&[], 0, false).0
}

/// The message of a panic.
pub fn panic_message(payload: &(dyn Any + Send)) -> &str {
    payload
        .downcast_ref::<&str>()
        .copied()
        .or_else(|| payload.downcast_ref::<String>().map(String::as_str))
        .unwrap_or("no message")
}

/// A pool thread: measure and render fields until the decode is done.
fn work(
    spec: &DecoderSpec,
    jobs: &Jobs,
    position: &OrderPosition,
    measured: &Sender<Measured>,
    rendered: &SyncSender<(usize, WriteableField)>,
) {
    while let Some(job) = jobs.pop() {
        let sent = match job {
            Job::Measure(index, field) => {
                let track_phase = position.expected_track_phase(index);
                let field = field.measure(spec, track_phase);
                measured.send(Measured::Field(index, Box::new(field))).is_ok()
            }
            Job::Render(index, render) => rendered.send((index, render.render(spec))).is_ok(),
            Job::RenderPicture {
                chain,
                render,
                field,
            } => {
                let pending = field.render_picture(spec);
                let step = pending.carrier_step();
                jobs.carrier_step(spec, chain, step, Some((render, Box::new(pending))));
                true
            }
            Job::StepUnwritten { chain, field } => {
                jobs.carrier_step(spec, chain, field.carrier_step(spec), None);
                true
            }
            Job::FinishChroma(index, pending, carrier) => {
                let field = pending.finish(spec, carrier);
                jobs.chroma_finished();
                rendered.send((index, field)).is_ok()
            }
        };
        if !sent {
            return;
        }
    }
}

/// The locating thread: locate the fields from the blocks and hand them to
/// the pool to measure, returning how many there were.
fn locate_fields(
    spec: &Arc<DecoderSpec>,
    tape: &Tape,
    blocks: Arc<DemodBlocks>,
    start_offset: u64,
    jobs: &Jobs,
    count: &AtomicUsize,
) -> Result<usize> {
    let mut decoder = Decoder::with_demod_blocks(Arc::clone(spec), start_offset, blocks);
    let mut located = 0usize;
    while let Some(field) = decoder.locate_next() {
        count.store(located + 1, Ordering::SeqCst);
        if !jobs.push(Job::Measure(located, Box::new(field))) {
            return Err(anyhow!("the decode stopped"));
        }
        located += 1;
    }
    // The blocks end where the input does, or where reading it failed.
    match tape.failure() {
        Some(error) => Err(error),
        None => Ok(located),
    }
}

/// The ordering thread: order the measured fields as they were located,
/// and hand their rendering to the pool and their order to the delivery.
fn order_fields(
    spec: Arc<DecoderSpec>,
    measured: &Receiver<Measured>,
    jobs: &Jobs,
    position: &OrderPosition,
    sequence: &SyncSender<Sequenced>,
) -> Result<()> {
    let phase_continuous = spec.chroma_phase_continuous();
    let mut order = FieldOrder::new(spec);
    position.set(0, order.track_phase());
    let mut waiting: BTreeMap<usize, Box<MeasuredField>> = BTreeMap::new();
    let mut next = 0usize;
    let mut end: Option<usize> = None;
    let mut renders = 0usize;
    let mut carrier_steps = 0usize;
    let gone = || anyhow!("the delivery stopped");

    while end != Some(next) {
        let Some(field) = waiting.remove(&next) else {
            match measured
                .recv()
                .map_err(|_| anyhow!("the locating thread ended without its outcome"))?
            {
                Measured::Field(index, field) => {
                    waiting.insert(index, field);
                }
                Measured::End(outcome) => end = Some(outcome?),
            }
            continue;
        };
        next += 1;
        jobs.ordered();
        let field_jobs = order.order(*field);
        position.set(next, order.track_phase());
        for job in field_jobs {
            let entry = match job {
                FieldJob::Render(field) => {
                    let job = if phase_continuous {
                        carrier_steps += 1;
                        Job::RenderPicture {
                            chain: carrier_steps - 1,
                            render: renders,
                            field,
                        }
                    } else {
                        Job::Render(renders, field)
                    };
                    if !jobs.push(job) {
                        return Err(gone());
                    }
                    renders += 1;
                    Sequenced::Render(renders - 1)
                }
                FieldJob::Duplicate { first_field, seq_no } => {
                    Sequenced::Duplicate { first_field, seq_no }
                }
                FieldJob::Unwritten(field) => {
                    carrier_steps += 1;
                    let job = Job::StepUnwritten {
                        chain: carrier_steps - 1,
                        field,
                    };
                    if !jobs.push(job) {
                        return Err(gone());
                    }
                    continue;
                }
            };
            sequence.send(entry).map_err(|_| gone())?;
        }
        sequence.send(Sequenced::Resolved(next)).map_err(|_| gone())?;
    }
    Ok(())
}

/// Hand the fields to `sink` in the ordering thread's order as they are
/// rendered, until the last or until `sink` returns false.
fn deliver_in_order(
    mut sink: impl FnMut(WriteableField) -> bool,
    sequence: &Receiver<Sequenced>,
    rendered: &Receiver<(usize, WriteableField)>,
    resolved: &AtomicUsize,
) -> Result<()> {
    let mut sequencer = FieldSequencer::default();
    let mut waiting: HashMap<usize, WriteableField> = HashMap::new();
    loop {
        let entry = sequence
            .recv()
            .map_err(|_| anyhow!("the ordering thread ended without its outcome"))?;
        let field = match entry {
            Sequenced::Render(index) => {
                let field = loop {
                    if let Some(field) = waiting.remove(&index) {
                        break field;
                    }
                    let (done, field) = rendered
                        .recv()
                        .map_err(|_| anyhow!("the render threads ended early"))?;
                    waiting.insert(done, field);
                };
                sequencer.place(field)
            }
            Sequenced::Duplicate { first_field, seq_no } => {
                sequencer.duplicate(first_field, seq_no)
            }
            Sequenced::Resolved(fields) => {
                resolved.store(fields, Ordering::SeqCst);
                continue;
            }
            Sequenced::Done(outcome) => return outcome,
        };
        if !sink(field) {
            return Ok(());
        }
    }
}
