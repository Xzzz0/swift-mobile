//! the audio device, opened directly. rodio's sink and mixer handed it one
//! sample at a time, each through a stack of wrappers (a queue, a converter
//! with nothing to convert, pausing, stopping, skipping), and kept it running
//! on silence while nothing played: that walk cost as much as the whole
//! interface thread while music played, and a little for ever after the
//! first offline track, whose stream was never closed. here the device is
//! filled a block at a time and stopped while nothing plays.

use std::{
    collections::VecDeque,
    sync::{
        Arc, Mutex, MutexGuard, PoisonError,
        atomic::{AtomicBool, AtomicU32, Ordering},
        mpsc,
    },
    thread,
};

use crate::dsp::Resampler;
use rodio::{
    Source,
    cpal::{
        self,
        traits::{DeviceTrait, HostTrait, StreamTrait},
    },
};

/// the device went away under a stream. android closes a stream for good
/// whenever the sound moves (headphones pulled or plugged, bluetooth), and the
/// stream's own error is the only word of it
static LOST: AtomicBool = AtomicBool::new(false);

fn lost() {
    // elsewhere an error may be a passing one, and the stream plays on
    if cfg!(target_os = "android") {
        LOST.store(true, Ordering::Release);
    }
}

pub(crate) fn was_lost() -> bool {
    LOST.load(Ordering::Acquire)
}

/// the streams are about to be opened afresh
pub(crate) fn clear_lost() {
    LOST.store(false, Ordering::Release);
}

/// the tv stream mode: while it is on, what the device would play is kept
/// for a television to fetch (swift_cast_read) and the phone plays silence.
/// the device's own clock still paces it, so the music runs as fast as ever
static CAST_ON: AtomicBool = AtomicBool::new(false);
static CAST_RATE: AtomicU32 = AtomicU32::new(0);
static CAST_BUFFER: Mutex<VecDeque<f32>> = Mutex::new(VecDeque::new());
/// what is kept at most, unread: two seconds of stereo at 48 khz. no reader,
/// and the oldest goes
const CAST_KEEP: usize = 2 * 2 * 48_000;

/// the tv stream mode on or off; off, anything kept is let go of
pub(crate) fn set_cast(on: bool) {
    CAST_ON.store(on, Ordering::Release);
    if !on {
        CAST_BUFFER.lock().unwrap_or_else(PoisonError::into_inner).clear();
    }
}

/// the device's rate, of what swift_cast_read hands out
pub(crate) fn cast_rate() -> u32 {
    CAST_RATE.load(Ordering::Acquire)
}

/// interleaved stereo kept for the television, oldest first: as much as fits
/// in `out`. returns how many floats were written
pub(crate) fn read_cast(out: &mut [f32]) -> usize {
    let mut buffer = CAST_BUFFER.lock().unwrap_or_else(PoisonError::into_inner);
    // whole frames only, so left and right never swap
    let count = buffer.len().min(out.len()) & !1;
    for (slot, sample) in out.iter_mut().zip(buffer.drain(..count)) {
        *slot = sample;
    }
    count
}

/// on the device's thread, after the block is filled
fn cast_block(data: &mut [f32]) {
    if !CAST_ON.load(Ordering::Acquire) {
        return;
    }
    {
        let mut buffer = CAST_BUFFER.lock().unwrap_or_else(PoisonError::into_inner);
        buffer.extend(data.iter().copied());
        let over = buffer.len().saturating_sub(CAST_KEEP) & !1;
        buffer.drain(..over);
    }
    data.fill(0.0);
}

/// a stream on the default device, stopped until it is played, that plays the
/// interleaved stereo `fill` writes. a device not of two channels or not of
/// floats gets the same stereo, mixed down or padded, in its own format.
pub(crate) fn open_stereo_stream<F>(fill: F) -> Option<(cpal::Stream, u32)>
where
    F: FnMut(&mut [f32]) + Clone + Send + 'static,
{
    let device = cpal::default_host().default_output_device()?;
    let supported = device.default_output_config().ok()?;
    let config: cpal::StreamConfig = supported.config();
    let rate = config.sample_rate.0;
    CAST_RATE.store(rate, Ordering::Release);
    let mut fill = fill;
    let fill = move |data: &mut [f32]| {
        fill(data);
        cast_block(data);
    };
    // a thousand frames a callback rather than the device's usual 512: the
    // system's work for each callback is most of what the stream costs, and
    // at about 21 ms it is still no longer than an analysis hop, so the
    // visualizers are fed as evenly as before. a device that will not take
    // that is opened as it comes
    let larger = match *supported.buffer_size() {
        // what android reports as its smallest is in bytes, for another api,
        // and as a buffer would hold a third of a second
        _ if cfg!(target_os = "android") => Some(cpal::StreamConfig {
            buffer_size: cpal::BufferSize::Fixed(4_096),
            ..config.clone()
        }),
        cpal::SupportedBufferSize::Range { min, max } => Some(cpal::StreamConfig {
            buffer_size: cpal::BufferSize::Fixed(1_024_u32.clamp(min, max)),
            ..config.clone()
        }),
        cpal::SupportedBufferSize::Unknown => None,
    };
    let stream = larger
        .and_then(|larger| {
            build_stereo_stream(&device, supported.sample_format(), &larger, fill.clone())
        })
        .or_else(|| build_stereo_stream(&device, supported.sample_format(), &config, fill))?;
    stream.pause().ok()?;
    Some((stream, rate))
}

fn build_stereo_stream<F>(
    device: &cpal::Device,
    format: cpal::SampleFormat,
    config: &cpal::StreamConfig,
    fill: F,
) -> Option<cpal::Stream>
where
    F: FnMut(&mut [f32]) + Send + 'static,
{
    match (format, config.channels) {
        (cpal::SampleFormat::F32, 2) => {
            let mut fill = fill;
            device
                .build_output_stream::<f32, _, _>(config, move |data, _| fill(data), |_| lost(), None)
                .ok()
        }
        (cpal::SampleFormat::F32, _) => mapped_stream::<f32, F>(device, config, fill),
        (cpal::SampleFormat::I16, _) => mapped_stream::<i16, F>(device, config, fill),
        (cpal::SampleFormat::I32, _) => mapped_stream::<i32, F>(device, config, fill),
        (cpal::SampleFormat::U16, _) => mapped_stream::<u16, F>(device, config, fill),
        (cpal::SampleFormat::F64, _) => mapped_stream::<f64, F>(device, config, fill),
        _ => None,
    }
}

fn mapped_stream<T, F>(
    device: &cpal::Device,
    config: &cpal::StreamConfig,
    mut fill: F,
) -> Option<cpal::Stream>
where
    T: cpal::SizedSample + cpal::FromSample<f32>,
    F: FnMut(&mut [f32]) + Send + 'static,
{
    let channels = usize::from(config.channels);
    let mut stereo = Vec::new();
    device
        .build_output_stream::<T, _, _>(
            config,
            move |data: &mut [T], _| {
                let frames = data.len() / channels;
                // grows only when the device asks for more at once than before
                stereo.resize(frames * 2, 0.0);
                fill(&mut stereo);
                for (frame, out) in data.chunks_exact_mut(channels).enumerate() {
                    let left = stereo[frame * 2];
                    let right = stereo[frame * 2 + 1];
                    if channels == 1 {
                        out[0] = T::from_sample((left + right) * 0.5);
                    } else {
                        out[0] = T::from_sample(left);
                        out[1] = T::from_sample(right);
                        for rest in &mut out[2..] {
                            *rest = T::from_sample(0.0);
                        }
                    }
                }
            },
            |_| lost(),
            None,
        )
        .ok()
}

/// a source the device reads a block at a time
pub(crate) trait BlockSource: Iterator<Item = f32> + Send {
    /// interleaved samples, as many as fit; fewer only at its end
    fn read(&mut self, out: &mut [f32]) -> usize {
        let mut count = 0;
        while count < out.len() {
            let Some(sample) = self.next() else {
                break;
            };
            out[count] = sample;
            count += 1;
        }
        count
    }
}

impl BlockSource for std::vec::IntoIter<f32> {}

/// where offline tracks play: one source at a time, read straight into the
/// device's buffer, with the device stopped while it is paused or has run out.
///
/// a stream is not always free to move between threads, so it lives on a
/// thread of its own, told to play or pause; it closes when this is dropped.
pub(crate) struct LocalOutput {
    shared: Arc<LocalShared>,
    commands: Mutex<mpsc::Sender<bool>>,
    rate: u32,
}

#[derive(Default)]
struct LocalShared {
    playing: Mutex<Option<LocalStream>>,
    /// an f32's bits
    volume: AtomicU32,
    paused: AtomicBool,
}

impl LocalShared {
    fn playing(&self) -> MutexGuard<'_, Option<LocalStream>> {
        self.playing.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn fill(&self, out: &mut [f32]) {
        let volume = f32::from_bits(self.volume.load(Ordering::Relaxed));
        let written = self
            .playing()
            .as_mut()
            .map_or(0, |stream| stream.fill(out, volume));
        out[written..].fill(0.0);
    }
}

impl LocalOutput {
    pub(crate) fn open() -> Option<Self> {
        let shared = Arc::new(LocalShared {
            volume: AtomicU32::new(1.0_f32.to_bits()),
            paused: AtomicBool::new(true),
            ..LocalShared::default()
        });
        let (commands, received) = mpsc::channel::<bool>();
        let (opened, opening) = mpsc::sync_channel(1);
        let filled = Arc::clone(&shared);
        thread::Builder::new()
            .name("swift-local-output".to_owned())
            .spawn(move || {
                let Some((stream, rate)) = open_stereo_stream(move |out| filled.fill(out)) else {
                    let _ = opened.send(None);
                    return;
                };
                let _ = opened.send(Some(rate));
                // until every handle has gone
                while let Ok(play) = received.recv() {
                    if play {
                        let _ = stream.play();
                    } else {
                        let _ = stream.pause();
                    }
                }
            })
            .ok()?;
        let rate = opening.recv().ok()??;
        Some(Self {
            shared,
            commands: Mutex::new(commands),
            rate,
        })
    }

    fn command(&self, play: bool) {
        self.shared.paused.store(!play, Ordering::Release);
        let _ = self
            .commands
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .send(play);
    }

    /// what plays next, in place of whatever played before
    pub(crate) fn append<S>(&self, source: S)
    where
        S: Source<Item = f32> + BlockSource + 'static,
    {
        let channels = usize::from(source.channels()).max(1);
        let rate = source.sample_rate().max(1);
        let stream = LocalStream::new(Box::new(source), channels, rate, self.rate);
        let previous = self.shared.playing().replace(stream);
        drop(previous);
    }

    pub(crate) fn clear(&self) {
        let previous = self.shared.playing().take();
        drop(previous);
    }

    pub(crate) fn stop(&self) {
        self.clear();
        self.pause();
    }

    pub(crate) fn play(&self) {
        self.command(true);
    }

    pub(crate) fn pause(&self) {
        self.command(false);
    }

    /// the device's rate, which a source at the same rate plays at untouched
    pub(crate) fn rate(&self) -> u32 {
        self.rate
    }

    pub(crate) fn is_paused(&self) -> bool {
        self.shared.paused.load(Ordering::Acquire)
    }

    pub(crate) fn set_volume(&self, volume: f32) {
        self.shared
            .volume
            .store(volume.to_bits(), Ordering::Relaxed);
    }

    /// nothing left to play
    pub(crate) fn empty(&self) -> bool {
        self.shared
            .playing()
            .as_ref()
            .is_none_or(LocalStream::ended)
    }

    /// stops the device if what played has run out, and nothing has taken
    /// its place: a source appended meanwhile, and played, keeps playing
    pub(crate) fn pause_if_ended(&self) {
        let playing = self.shared.playing();
        if playing.as_ref().is_none_or(LocalStream::ended) {
            self.command(false);
        }
        drop(playing);
    }
}

/// a source brought to the device: its channels to two, its rate to the
/// device's
struct LocalStream {
    source: Box<dyn BlockSource>,
    /// what was read from the source and not yet played, `buffered` of it
    /// from `taken`
    buffer: Box<[f32]>,
    taken: usize,
    buffered: usize,
    drained: bool,
    channels: usize,
    /// source frames a device frame steps over
    step: f64,
    resampler: Resampler,
    /// stereo at the device's rate, played up to `at`
    converted: Vec<f32>,
    at: usize,
    /// source frames read, and device frames made of them
    frames_in: u64,
    frames_out: u64,
    /// the source's last frames are in `converted`
    finished: bool,
    ended: bool,
}

impl LocalStream {
    /// read from the source at a time
    const BLOCK: usize = 4_096;

    fn new(source: Box<dyn BlockSource>, channels: usize, from: u32, to: u32) -> Self {
        Self {
            source,
            buffer: vec![0.0; Self::BLOCK].into_boxed_slice(),
            taken: 0,
            buffered: 0,
            drained: false,
            channels,
            step: f64::from(from) / f64::from(to),
            resampler: Resampler::new(),
            converted: Vec::new(),
            at: 0,
            frames_in: 0,
            frames_out: 0,
            finished: false,
            ended: false,
        }
    }

    fn ended(&self) -> bool {
        self.ended
    }

    fn next_sample(&mut self) -> Option<f32> {
        if self.taken == self.buffered {
            if self.drained {
                return None;
            }
            self.buffered = self.source.read(&mut self.buffer);
            self.taken = 0;
            self.drained = self.buffered < self.buffer.len();
            if self.buffered == 0 {
                return None;
            }
        }
        let sample = self.buffer[self.taken];
        self.taken += 1;
        Some(sample)
    }

    /// a frame of the source, as stereo
    fn read(&mut self) -> Option<[f32; 2]> {
        let left = self.next_sample()?;
        if self.channels == 1 {
            return Some([left, left]);
        }
        let right = self.next_sample()?;
        for _ in 2..self.channels {
            self.next_sample();
        }
        Some([left, right])
    }

    fn next_frame(&mut self) -> Option<[f32; 2]> {
        if self.ended {
            return None;
        }
        if self.step == 1.0 {
            let frame = self.read();
            self.ended = frame.is_none();
            return frame;
        }
        while self.at == self.converted.len() {
            if self.finished {
                self.ended = true;
                return None;
            }
            self.convert();
        }
        let frame = [self.converted[self.at], self.converted[self.at + 1]];
        self.at += 2;
        Some(frame)
    }

    /// the next block of the source, at the device's rate
    fn convert(&mut self) {
        let mut block = Vec::with_capacity(Self::BLOCK);
        while block.len() < Self::BLOCK {
            let Some(frame) = self.read() else {
                self.finished = true;
                break;
            };
            block.extend(frame);
        }
        self.frames_in += (block.len() / 2) as u64;
        if self.finished {
            // silence to bring out what the resampler waits with
            let reach = Resampler::LOOKAHEAD as f64 * self.step.max(1.0);
            block.resize(block.len() + (reach.ceil() as usize + 2) * 2, 0.0);
        }
        self.converted = self.resampler.process(&block, self.step);
        self.at = 0;
        if self.finished {
            let all = (self.frames_in as f64 / self.step).ceil() as u64;
            self.converted
                .truncate(all.saturating_sub(self.frames_out) as usize * 2);
        }
        self.frames_out += (self.converted.len() / 2) as u64;
    }

    /// stereo at the device's rate, as it comes: copied a run at a time
    fn copy(&mut self, out: &mut [f32], volume: f32) -> usize {
        let mut written = 0;
        while written < out.len() {
            if self.taken == self.buffered && self.next_sample().map(|_| self.taken -= 1).is_none()
            {
                self.ended = true;
                break;
            }
            let run = (out.len() - written).min(self.buffered - self.taken);
            for (to, from) in out[written..written + run]
                .iter_mut()
                .zip(&self.buffer[self.taken..self.taken + run])
            {
                *to = from * volume;
            }
            self.taken += run;
            written += run;
        }
        written
    }

    /// interleaved stereo, as much as the source has left; how many samples
    fn fill(&mut self, out: &mut [f32], volume: f32) -> usize {
        if self.step == 1.0 && self.channels == 2 && !self.ended {
            return self.copy(out, volume);
        }
        let mut written = 0;
        while written + 2 <= out.len() {
            let Some([left, right]) = self.next_frame() else {
                break;
            };
            out[written] = left * volume;
            out[written + 1] = right * volume;
            written += 2;
        }
        written
    }
}

#[cfg(test)]
mod tests {
    use super::LocalStream;

    fn stream(samples: Vec<f32>, channels: usize, from: u32, to: u32) -> LocalStream {
        LocalStream::new(Box::new(samples.into_iter()), channels, from, to)
    }

    fn drain(stream: &mut LocalStream) -> Vec<f32> {
        let mut out = Vec::new();
        let mut block = [0.0_f32; 64];
        loop {
            let written = stream.fill(&mut block, 1.0);
            out.extend_from_slice(&block[..written]);
            if written < block.len() {
                return out;
            }
        }
    }

    /// one test for the tv stream mode, as its buffer is the process's own
    #[test]
    fn the_tv_stream_mode_keeps_the_sound_and_silences_the_phone() {
        use super::{cast_block, read_cast, set_cast, CAST_KEEP};
        let mut block: Vec<f32> = (0..8).map(|index| index as f32 + 1.0).collect();
        cast_block(&mut block);
        assert_eq!(block[0], 1.0, "off, the phone plays as ever");
        let mut out = [0.0_f32; 16];
        assert_eq!(read_cast(&mut out), 0);

        set_cast(true);
        cast_block(&mut block);
        assert!(block.iter().all(|sample| *sample == 0.0), "on, the phone is silent");
        let mut fresh: Vec<f32> = (0..8).map(|index| index as f32 + 1.0).collect();
        cast_block(&mut fresh);
        // whole frames only: three floats asked for, two handed out
        let mut three = [0.0_f32; 3];
        assert_eq!(read_cast(&mut three), 2);
        assert_eq!(&three[..2], &[1.0, 2.0]);
        // the rest of the first block, then the whole second one
        assert_eq!(read_cast(&mut out), 14);
        assert_eq!(&out[..8], &[3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 1.0, 2.0]);

        // left unread, it keeps the newest two seconds
        let mut long = vec![0.5_f32; CAST_KEEP + 1_000];
        cast_block(&mut long);
        let mut all = vec![0.0_f32; CAST_KEEP * 2];
        assert_eq!(read_cast(&mut all), CAST_KEEP);

        set_cast(false);
        let mut again = vec![1.0_f32; 4];
        cast_block(&mut again);
        assert_eq!(read_cast(&mut out), 0);
        assert_eq!(again[0], 1.0);
    }

    #[test]
    fn a_source_at_the_devices_rate_plays_as_it_is() {
        let samples: Vec<f32> = (0..200).map(|index| index as f32).collect();
        let mut played = stream(samples.clone(), 2, 48_000, 48_000);
        assert_eq!(drain(&mut played), samples);
        assert!(played.ended());
    }

    #[test]
    fn mono_plays_on_both_sides() {
        let mut played = stream(vec![0.25, 0.5], 1, 44_100, 44_100);
        assert_eq!(drain(&mut played), vec![0.25, 0.25, 0.5, 0.5]);
    }

    #[test]
    fn a_tone_stays_a_tone_at_another_rate() {
        // at rates a phone meets: every frame lies on the same wave, and
        // there are as many as the ratio says
        for (from, to) in [(44_100_u32, 48_000_u32), (96_000, 48_000), (192_000, 44_100), (22_050, 48_000)] {
            let tone = |rate: u32, frame: usize| {
                (std::f64::consts::TAU * 1_000.0 * frame as f64 / f64::from(rate)).sin() as f32
            };
            let samples: Vec<f32> = (0..from as usize / 2)
                .flat_map(|frame| [tone(from, frame), -tone(from, frame)])
                .collect();
            let played = drain(&mut stream(samples, 2, from, to));
            let count = played.len() / 2;
            assert!((count as i64 - i64::from(to / 2)).abs() <= 1, "{from} to {to}: {count} frames");
            for (index, frame) in played.as_chunks::<2>().0.iter().enumerate().take(count - 200).skip(200) {
                let expected = tone(to, index);
                assert!(
                    (frame[0] - expected).abs() < 2e-3 && (frame[1] + expected).abs() < 2e-3,
                    "{from} to {to}, frame {index}: {} for {expected}",
                    frame[0]
                );
            }
        }
    }

    #[test]
    fn surround_keeps_its_front_pair() {
        let mut played = stream(vec![1.0, 2.0, 3.0, 4.0, 5.0, 6.0], 6, 48_000, 48_000);
        assert_eq!(drain(&mut played), vec![1.0, 2.0]);
    }
}
