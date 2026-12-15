//! A decode of an RF range, field by field: what the preview and the export
//! both read from.
//!
//! The decode runs in threads of its own ([`crate::pipeline`]) from the moment
//! the stream is opened, a few fields ahead of the reader. Opening and closing
//! a stream never wait for the disk or the decoder: a closed (or cancelled)
//! stream's threads wind down by themselves.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, Weak};
use std::thread;
use std::time::Duration;

use anyhow::{anyhow, bail, Result};
use tape_decode::WriteableField;

use crate::field::Field;
use crate::lock;
use crate::pipeline::{self, panic_message, Control};
use crate::source::SourceDesc;
use crate::spec::Spec;

/// Fields decoded ahead of the reader (besides those in the pipeline).
const QUEUE_FIELDS: usize = 8;
/// How often a reader waiting for a field looks at the decoder's position.
const POSITION_POLL: Duration = Duration::from_millis(20);

/// A cancellation flag. Raising it stops the streams opened with it, for good,
/// and returns the calls waiting on them.
#[derive(Default)]
pub struct Cancel {
    raised: AtomicBool,
    streams: Mutex<Vec<Weak<Shared>>>,
}

impl Cancel {
    pub fn raise(&self) {
        self.raised.store(true, Ordering::SeqCst);
        let streams = std::mem::take(&mut *lock(&self.streams));
        for stream in streams.iter().filter_map(Weak::upgrade) {
            stream.stop();
        }
    }

    pub fn is_raised(&self) -> bool {
        self.raised.load(Ordering::SeqCst)
    }

    fn register(&self, stream: &Arc<Shared>) {
        let mut streams = lock(&self.streams);
        streams.retain(|s| s.strong_count() > 0);
        streams.push(Arc::downgrade(stream));
        drop(streams);
        if self.is_raised() {
            stream.stop();
        }
    }
}

#[derive(Default)]
struct Queue {
    fields: VecDeque<WriteableField>,
    /// The decode ended: at the end of the range, or with an error.
    done: Option<Result<()>>,
    /// The reader is gone or cancelled.
    stopped: bool,
}

struct Shared {
    queue: Mutex<Queue>,
    /// A field was queued or taken, or the stream ended or stopped.
    changed: Condvar,
    control: Control,
    /// `file_loc` of the last field queued.
    last_field: AtomicU64,
    /// The highest position reported.
    position: AtomicU64,
}

impl Shared {
    fn stop(&self) {
        {
            let mut queue = lock(&self.queue);
            queue.stopped = true;
            queue.fields.clear();
        }
        self.changed.notify_all();
        self.control.stop();
    }

    /// Queue a field, waiting for room; false once the stream stopped.
    fn push(&self, field: WriteableField) -> bool {
        let mut queue = lock(&self.queue);
        while !queue.stopped && queue.fields.len() >= QUEUE_FIELDS {
            queue = self.changed.wait(queue).unwrap();
        }
        if queue.stopped {
            return false;
        }
        self.last_field.store(field.info.file_loc, Ordering::Relaxed);
        queue.fields.push_back(field);
        drop(queue);
        self.changed.notify_all();
        true
    }

    /// The sample decoded up to: where the decoder looks for the next field
    /// while there is none on its way, else the last field's start.
    fn position(&self) -> u64 {
        let now = match self.control.searching_at() {
            Some(sample) => sample,
            None => self.last_field.load(Ordering::Relaxed),
        };
        self.position.fetch_max(now, Ordering::Relaxed).max(now)
    }
}

pub struct StreamParams {
    pub start: u64,
    /// Fields starting here or later are not delivered; `None`: to the end.
    pub end: Option<u64>,
    /// Threads for demodulating, and as many for rendering fields.
    pub threads: usize,
}

pub struct Stream {
    shared: Arc<Shared>,
    eof: bool,
}

impl Stream {
    /// Start decoding. Errors with the input come out of [`Stream::next`].
    /// Raising `cancel` stops the stream.
    pub fn open(source: &SourceDesc, spec: &Arc<Spec>, params: StreamParams, cancel: Option<&Cancel>) -> Result<Self> {
        if params.threads == 0 {
            bail!("a decode needs at least one thread");
        }
        if params.end.is_some_and(|end| end <= params.start) {
            bail!("the range to decode is empty");
        }
        let shared = Arc::new(Shared {
            queue: Mutex::default(),
            changed: Condvar::new(),
            control: Control::default(),
            last_field: AtomicU64::new(params.start),
            position: AtomicU64::new(params.start),
        });
        if let Some(cancel) = cancel {
            cancel.register(&shared);
        }
        let (source, spec, decode) = (source.clone(), Arc::clone(spec), Arc::clone(&shared));
        thread::Builder::new().name("td-stream".into()).spawn(move || {
            let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| run(&source, &spec, &params, &decode)))
                .unwrap_or_else(|payload| Err(anyhow!("the decoder failed: {}", panic_message(&*payload))));
            lock(&decode.queue).done = Some(outcome);
            decode.changed.notify_all();
        })?;
        Ok(Self { shared, eof: false })
    }

    /// Up to `max_fields` fields: waits until there is at least one, the
    /// decoder has gone `max_samples` on without one (0: no limit), the stream
    /// ends ([`Stream::eof`]), or it is cancelled.
    pub fn next(&mut self, max_fields: usize, max_samples: u64) -> Result<Vec<Field>> {
        let shared = &*self.shared;
        let from = shared.position();
        let mut queue = lock(&shared.queue);
        loop {
            if !queue.fields.is_empty() {
                let count = queue.fields.len().min(max_fields);
                let fields: Vec<WriteableField> = queue.fields.drain(..count).collect();
                drop(queue);
                shared.changed.notify_all();
                return Ok(fields.into_iter().map(Field::new).collect());
            }
            if queue.stopped {
                return Ok(Vec::new());
            }
            if let Some(outcome) = queue.done.take() {
                self.eof = true;
                outcome?;
            }
            if self.eof || (max_samples != 0 && shared.position().saturating_sub(from) >= max_samples) {
                return Ok(Vec::new());
            }
            queue = shared.changed.wait_timeout(queue, POSITION_POLL).unwrap().0;
        }
    }

    pub fn position(&self) -> u64 {
        self.shared.position()
    }

    /// Every field has been returned, or the decode failed.
    pub fn eof(&self) -> bool {
        self.eof
    }
}

impl Drop for Stream {
    fn drop(&mut self) {
        self.shared.stop();
    }
}

fn run(source: &SourceDesc, spec: &Spec, params: &StreamParams, shared: &Shared) -> Result<()> {
    let stop = shared.control.stop_flag();
    let decoder_spec = spec.calibrated(source, params.start, &stop)?;
    let reader = source.open_reader_cancellable(Some(stop))?;
    pipeline::decode(reader, decoder_spec, params.threads, params.start, params.end, &shared.control, |field| {
        params.end.is_none_or(|end| field.info.file_loc < end) && shared.push(field)
    })
}
