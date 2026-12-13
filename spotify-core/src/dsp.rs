//! playback dsp: a parametric equalizer, and tempo and pitch that can be moved
//! independently of one another.

use std::{
    f32::consts::TAU,
    sync::{
        Arc, Mutex,
        atomic::{AtomicU64, Ordering},
    },
};

use librespot::playback::{NUM_CHANNELS, SAMPLE_RATE};

const CHANNELS: usize = NUM_CHANNELS as usize;

pub(crate) const EQ_BAND_COUNT: usize = 6;
/// the same centres spotify's own equalizer uses, so a curve copied from there
/// means the same thing here.
pub(crate) const EQ_FREQUENCIES: [f32; EQ_BAND_COUNT] =
    [60.0, 150.0, 400.0, 1_000.0, 2_400.0, 15_000.0];
/// wide enough that five bands cover the spectrum without gaps between them.
const EQ_Q: f32 = 0.9;
pub(crate) const MAX_GAIN_DB: f32 = 12.0;

#[derive(Clone, Copy, PartialEq, Debug)]
pub(crate) struct DspSettings {
    pub gains_db: [f32; EQ_BAND_COUNT],
    /// duration factor: 0.5 plays the track in twice the time.
    pub tempo: f32,
    pub pitch_semitones: f32,
    /// whether tempo leaves pitch alone. off is the slowed-and-reverb or
    /// nightcore effect: the whole recording is simply played at another rate.
    pub preserves_pitch: bool,
}

impl Default for DspSettings {
    fn default() -> Self {
        Self {
            gains_db: [0.0; EQ_BAND_COUNT],
            tempo: 1.0,
            pitch_semitones: 0.0,
            preserves_pitch: true,
        }
    }
}

impl DspSettings {
    pub(crate) fn sanitized(mut self) -> Self {
        for gain in &mut self.gains_db {
            *gain = gain.clamp(-MAX_GAIN_DB, MAX_GAIN_DB);
            if !gain.is_finite() {
                *gain = 0.0;
            }
        }
        self.tempo = if self.tempo.is_finite() {
            self.tempo.clamp(0.5, 2.0)
        } else {
            1.0
        };
        self.pitch_semitones = if self.pitch_semitones.is_finite() {
            self.pitch_semitones.clamp(-12.0, 12.0)
        } else {
            0.0
        };
        self
    }

    fn equalizes(&self) -> bool {
        self.gains_db.iter().any(|gain| gain.abs() > 0.01)
    }

    /// how much faster the input is read by the resampler: tempo and key
    /// together, when the key follows the tempo. multiplies pitch, divides
    /// duration.
    fn resample_ratio(&self) -> f32 {
        if self.preserves_pitch {
            1.0
        } else {
            2f32.powf(self.pitch_semitones / 12.0) * self.tempo
        }
    }

    /// the stretch's tempo and key, each without the other, when the key is
    /// kept apart from the tempo: a duration divisor and a frequency factor
    fn stretch_tempo(&self) -> f32 {
        if self.preserves_pitch { self.tempo } else { 1.0 }
    }

    fn transpose(&self) -> f32 {
        if self.preserves_pitch {
            2f32.powf(self.pitch_semitones / 12.0)
        } else {
            1.0
        }
    }
}

/// the settings, as the ui sets them and the audio thread reads them.
#[derive(Clone)]
pub(crate) struct SharedDsp {
    settings: Arc<Mutex<DspSettings>>,
    generation: Arc<AtomicU64>,
}

impl SharedDsp {
    pub(crate) fn new() -> Self {
        Self {
            settings: Arc::new(Mutex::new(DspSettings::default())),
            generation: Arc::new(AtomicU64::new(0)),
        }
    }

    pub(crate) fn set(&self, settings: DspSettings) {
        if let Ok(mut current) = self.settings.lock() {
            let sanitized = settings.sanitized();
            if *current == sanitized {
                return;
            }
            *current = sanitized;
            self.generation.fetch_add(1, Ordering::Release);
        }
    }

    pub(crate) fn get(&self) -> DspSettings {
        self.settings
            .lock()
            .map(|settings| *settings)
            .unwrap_or_default()
    }

    fn generation(&self) -> u64 {
        self.generation.load(Ordering::Acquire)
    }
}

/// one chain, owned by whichever thread is feeding the output.
pub(crate) struct DspProcessor {
    shared: SharedDsp,
    settings: DspSettings,
    generation: u64,
    equalizers: [ChannelEqualizer; CHANNELS],
    resampler: Resampler,
    stretch: TimeStretch,
    limiter: Limiter,
    /// the level the equalizer's input is turned down to, so a curve that
    /// lifts the bass does not lift a loud master past full scale; eased
    /// towards `preamp_target` so moving a slider never clicks
    preamp: f32,
    preamp_target: f32,
    /// a stage, once used, stays in the chain until the next track, even at a
    /// factor of one where it changes nothing: taking it out would drop what
    /// it holds and click, and dragging the pitch through zero would stutter.
    resampling: bool,
    stretching: bool,
    /// frames the track should have come to so far at the tempos it was
    /// played at, and frames handed out, so finish() knows how much of what
    /// the stages still hold is the track and how much the silence after it.
    expected: f64,
    emitted: u64,
    /// the last of what was handed out, interleaved: a stage switched on
    /// mid-song starts from the music before it rather than from nothing,
    /// which left a gap at the moment the key was first moved.
    recent: Vec<f32>,
}

/// frames of the music already played a stage is primed with: more than
/// either stage reaches back.
const RECENT_FRAMES: usize = 8_192;

/// the last RECENT_FRAMES frames of `recent`, or fewer at a track's start
fn latest(recent: &[f32]) -> &[f32] {
    &recent[recent.len().saturating_sub(RECENT_FRAMES * CHANNELS)..]
}

impl DspProcessor {
    pub(crate) fn new(shared: SharedDsp) -> Self {
        let settings = shared.get();
        Self {
            generation: shared.generation(),
            equalizers: std::array::from_fn(|_| ChannelEqualizer::new(settings.gains_db)),
            resampler: Resampler::new(),
            stretch: TimeStretch::new(),
            limiter: Limiter::default(),
            preamp: preamp_for(settings.gains_db),
            preamp_target: preamp_for(settings.gains_db),
            resampling: false,
            stretching: false,
            expected: 0.0,
            emitted: 0,
            recent: Vec::with_capacity(RECENT_FRAMES * CHANNELS * 2),
            settings,
            shared,
        }
    }

    /// drops every buffer. called between tracks, so the tail of one cannot
    /// be overlap-added onto the head of the next.
    pub(crate) fn reset(&mut self) {
        self.resampler = Resampler::new();
        self.stretch = TimeStretch::new();
        self.limiter = Limiter::default();
        self.resampling = false;
        self.stretching = false;
        self.expected = 0.0;
        self.emitted = 0;
        self.recent.clear();
    }

    /// what the stages still hold once the track has run out: the stretch
    /// keeps most of a frame back, which was cut off the end.
    pub(crate) fn finish(&mut self) -> Vec<f32> {
        let mut output = Vec::new();
        if !self.stretching && !self.resampling {
            return output;
        }
        let owed = (self.expected.round() as u64).saturating_sub(self.emitted) as usize;
        let silence = vec![0.0; 4_096 * CHANNELS];
        // enough silence to push the last of it through either stage
        for _ in 0..16 {
            if output.len() >= owed * CHANNELS {
                break;
            }
            output.extend(self.shape(silence.clone()));
        }
        output.truncate(owed * CHANNELS);
        self.emitted += (output.len() / CHANNELS) as u64;
        output
    }

    pub(crate) fn process(&mut self, samples: Vec<f32>) -> Vec<f32> {
        self.refresh();

        let mut samples = samples;
        self.equalize_only(&mut samples);

        // with pitch following the tempo it is not stretched but resampled
        // by the tempo; either way a track comes out 1 / tempo as long
        let tempo = if self.settings.preserves_pitch {
            self.settings.tempo
        } else {
            self.settings.resample_ratio()
        };
        self.expected += (samples.len() / CHANNELS) as f64 / tempo as f64;
        let output = self.shape(samples);
        self.emitted += (output.len() / CHANNELS) as u64;
        if !self.stretching || !self.resampling {
            self.remember(&output);
        }
        output
    }

    fn remember(&mut self, output: &[f32]) {
        self.recent.extend_from_slice(output);
        let limit = RECENT_FRAMES * CHANNELS;
        if self.recent.len() > limit * 2 {
            self.recent.drain(..self.recent.len() - limit);
        }
    }



    fn shape(&mut self, samples: Vec<f32>) -> Vec<f32> {
        let mut samples = samples;

        // the key kept apart from the tempo goes through the stretch, which
        // moves both; the key following the tempo is the resampler alone
        let (tempo, transpose) = (self.settings.stretch_tempo(), self.settings.transpose());
        if !self.stretching && ((tempo - 1.0).abs() > 1e-4 || (transpose - 1.0).abs() > 1e-4) {
            self.stretching = true;
            // what was handed out is the stretch's own input only while
            // nothing was resampling it
            if !self.resampling {
                self.stretch.prime(latest(&self.recent));
            }
        }
        if self.stretching {
            samples = self.stretch.process(&samples, tempo, transpose);
        }

        let ratio = self.settings.resample_ratio() as f64;
        if !self.resampling && (ratio - 1.0).abs() > 1e-4 {
            self.resampling = true;
            self.resampler.prime(latest(&self.recent));
        }
        if self.resampling {
            samples = self.resampler.process(&samples, ratio);
        }

        // a loud master can come out of the equalizer or either stage a
        // little over full scale, where the device would clip it, and
        // clipping crackles
        if self.stretching || self.resampling || self.settings.equalizes() {
            self.limiter.process(&mut samples);
        }

        samples
    }

    /// the equalizer alone, in place: for live audio, which can be neither
    /// slowed down nor sped up, so tempo and pitch are left out
    pub(crate) fn equalize(&mut self, samples: &mut [f32]) {
        self.refresh();
        self.equalize_only(samples);
        if self.settings.equalizes() {
            self.limiter.process(samples);
        }
    }

    /// the equalizer, its input turned down first by as much as the curve
    /// lifts anything
    fn equalize_only(&mut self, samples: &mut [f32]) {
        if !self.settings.equalizes() && (self.preamp - 1.0).abs() < 1e-4 {
            self.preamp = 1.0;
            return;
        }
        for frame in samples.chunks_exact_mut(CHANNELS) {
            self.preamp += (self.preamp_target - self.preamp) * PREAMP_EASE;
            for (channel, sample) in frame.iter_mut().enumerate() {
                *sample = self.equalizers[channel].process(*sample * self.preamp);
            }
        }
    }

    fn refresh(&mut self) {
        let generation = self.shared.generation();
        if generation == self.generation {
            return;
        }
        self.generation = generation;
        let settings = self.shared.get();
        if settings.gains_db != self.settings.gains_db {
            for equalizer in &mut self.equalizers {
                equalizer.retune(settings.gains_db);
            }
            self.preamp_target = preamp_for(settings.gains_db);
        }
        self.settings = settings;
    }
}

// mark: - equalizer

/// how much of the curve's lift is let through to the limiter rather than
/// taken off ahead of the equalizer: a little, so a bass boost still sounds
/// like one, but not so much that the limiter is always at work.
const PREAMP_ALLOWANCE_DB: f32 = 1.0;
/// the preamp follows a slider over a few tens of milliseconds.
const PREAMP_EASE: f32 = 0.0015;

/// the most the whole curve lifts any frequency, in decibels. the bands
/// overlap, so two lifted side by side lift the space between them more than
/// either alone: the response is measured, not the sliders read.
fn curve_peak_db(gains_db: [f32; EQ_BAND_COUNT]) -> f32 {
    if gains_db.iter().all(|gain| gain.abs() <= 0.01) {
        return 0.0;
    }
    let bands: Vec<Biquad> = gains_db
        .iter()
        .enumerate()
        .map(|(index, gain)| Biquad::peaking(EQ_FREQUENCIES[index], EQ_Q, *gain))
        .collect();
    let mut peak = 0.0f32;
    const POINTS: usize = 400;
    for point in 0..POINTS {
        // 20 Hz to 20 kHz, evenly in octaves
        let frequency = 20.0 * 1000f32.powf(point as f32 / (POINTS - 1) as f32);
        let omega = TAU * frequency / SAMPLE_RATE as f32;
        let gain: f32 = bands.iter().map(|band| band.magnitude(omega)).product();
        peak = peak.max(20.0 * gain.log10());
    }
    peak
}

/// the linear gain ahead of the equalizer for a curve
fn preamp_for(gains_db: [f32; EQ_BAND_COUNT]) -> f32 {
    let cut_db = (curve_peak_db(gains_db) - PREAMP_ALLOWANCE_DB).max(0.0);
    10f32.powf(-cut_db / 20.0)
}

/// direct form i. peaking filters in series, one per band.
#[derive(Clone, Copy, Default)]
struct Biquad {
    b0: f32,
    b1: f32,
    b2: f32,
    a1: f32,
    a2: f32,
    x1: f32,
    x2: f32,
    y1: f32,
    y2: f32,
}

impl Biquad {
    /// rbj cookbook peaking eq.
    fn peaking(frequency: f32, q: f32, gain_db: f32) -> Self {
        let amplitude = 10f32.powf(gain_db / 40.0);
        let omega = TAU * frequency / SAMPLE_RATE as f32;
        let (sin, cos) = (omega.sin(), omega.cos());
        let alpha = sin / (2.0 * q);

        let a0 = 1.0 + alpha / amplitude;
        Self {
            b0: (1.0 + alpha * amplitude) / a0,
            b1: (-2.0 * cos) / a0,
            b2: (1.0 - alpha * amplitude) / a0,
            a1: (-2.0 * cos) / a0,
            a2: (1.0 - alpha / amplitude) / a0,
            ..Default::default()
        }
    }

    /// how much the filter scales a tone at `omega` radians a sample
    fn magnitude(&self, omega: f32) -> f32 {
        let (c1, s1) = (omega.cos(), omega.sin());
        let (c2, s2) = ((2.0 * omega).cos(), (2.0 * omega).sin());
        let (num_re, num_im) = (self.b0 + self.b1 * c1 + self.b2 * c2, -(self.b1 * s1 + self.b2 * s2));
        let (den_re, den_im) = (1.0 + self.a1 * c1 + self.a2 * c2, -(self.a1 * s1 + self.a2 * s2));
        ((num_re * num_re + num_im * num_im) / (den_re * den_re + den_im * den_im)).sqrt()
    }

    fn process(&mut self, x: f32) -> f32 {
        let y = self.b0 * x + self.b1 * self.x1 + self.b2 * self.x2
            - self.a1 * self.y1
            - self.a2 * self.y2;
        self.x2 = self.x1;
        self.x1 = x;
        self.y2 = self.y1;
        self.y1 = y;
        y
    }
}

struct ChannelEqualizer {
    bands: [Biquad; EQ_BAND_COUNT],
    active: bool,
}

impl ChannelEqualizer {
    fn new(gains_db: [f32; EQ_BAND_COUNT]) -> Self {
        let mut equalizer = Self {
            bands: [Biquad::default(); EQ_BAND_COUNT],
            active: false,
        };
        equalizer.retune(gains_db);
        equalizer
    }

    /// coefficients change, filter state does not: recreating the whole filter
    /// on a slider drag would zero its history and click.
    fn retune(&mut self, gains_db: [f32; EQ_BAND_COUNT]) {
        self.active = gains_db.iter().any(|gain| gain.abs() > 0.01);
        for (index, gain) in gains_db.iter().enumerate() {
            let tuned = Biquad::peaking(EQ_FREQUENCIES[index], EQ_Q, *gain);
            let band = &mut self.bands[index];
            band.b0 = tuned.b0;
            band.b1 = tuned.b1;
            band.b2 = tuned.b2;
            band.a1 = tuned.a1;
            band.a2 = tuned.a2;
        }
    }

    fn process(&mut self, sample: f32) -> f32 {
        if !self.active {
            return sample;
        }
        let mut value = sample;
        for band in &mut self.bands {
            value = band.process(value);
        }
        value
    }
}

// mark: - limiting

/// where the limiter holds the level, and where the soft clip after it
/// starts to bend what still gets past.
const LIMIT_CEILING: f32 = 0.95;
const LIMIT_KNEE: f32 = 0.9;
/// about half a millisecond down, and a tenth of a second back up.
const LIMIT_ATTACK: f32 = 0.045;
const LIMIT_RELEASE: f32 = 0.000_227;

/// turns the whole of a loud passage down a little, rather than flattening
/// its peaks, and rounds off the little that is left over the top.
struct Limiter {
    gain: f32,
}

impl Default for Limiter {
    fn default() -> Self {
        Self { gain: 1.0 }
    }
}

impl Limiter {
    fn process(&mut self, samples: &mut [f32]) {
        for frame in samples.chunks_exact_mut(CHANNELS) {
            let peak = frame.iter().fold(0.0f32, |peak, sample| peak.max(sample.abs()));
            let target = if peak > LIMIT_CEILING { LIMIT_CEILING / peak } else { 1.0 };
            let rate = if target < self.gain { LIMIT_ATTACK } else { LIMIT_RELEASE };
            self.gain += (target - self.gain) * rate;
            for sample in frame {
                *sample = soft_clip(*sample * self.gain);
            }
        }
    }
}

/// untouched up to the knee, then bent smoothly towards full scale and
/// never past it
fn soft_clip(sample: f32) -> f32 {
    let level = sample.abs();
    if level <= LIMIT_KNEE {
        return sample;
    }
    let room = 1.0 - LIMIT_KNEE;
    (LIMIT_KNEE + room * ((level - LIMIT_KNEE) / room).tanh()).copysign(sample)
}

// mark: - resampling

/// zero crossings of the sinc either side of a sample, at full bandwidth. a
/// lower cutoff widens the kernel by as much, so the filter keeps its shape.
const SINC_ZEROS: usize = 16;
/// table entries per zero crossing; the kernel is read between them linearly.
const SINC_RESOLUTION: usize = 512;
/// the furthest the resampler is ever asked to read ahead: a file at 384 khz
/// on a device at 44.1.
const MAX_RATIO: f64 = 9.0;
/// frames of history and lookahead the widest kernel needs.
const SINC_REACH: usize = (SINC_ZEROS as f64 * MAX_RATIO) as usize + 2;

/// a kaiser-windowed sinc, one side of it, from 0 to SINC_ZEROS crossings.
fn sinc_table() -> Vec<f32> {
    const BETA: f64 = 8.6;
    // zeroth-order modified bessel function, by its series
    let bessel = |x: f64| {
        let (mut sum, mut term, mut k) = (1.0, 1.0, 1.0);
        while term > sum * 1e-12 {
            term *= (x / (2.0 * k)).powi(2);
            sum += term;
            k += 1.0;
        }
        sum
    };
    let length = SINC_ZEROS * SINC_RESOLUTION;
    (0..=length + 1)
        .map(|index| {
            let x = index as f64 / SINC_RESOLUTION as f64;
            if x >= SINC_ZEROS as f64 {
                return 0.0;
            }
            let sinc = if index == 0 {
                1.0
            } else {
                (std::f64::consts::PI * x).sin() / (std::f64::consts::PI * x)
            };
            let edge = x / SINC_ZEROS as f64;
            let window = bessel(BETA * (1.0 - edge * edge).sqrt()) / bessel(BETA);
            (sinc * window) as f32
        })
        .collect()
}

/// band-limited resampling with a windowed sinc. changes tempo and pitch
/// together, which is exactly the slowed or sped-up sound when pitch is not
/// being preserved, and is the pitch stage of the chain when it is. reading
/// faster than real time lowers the cutoff with it, so what would fold back
/// past nyquist is filtered out rather than heard as a metallic hiss, and
/// reading slower interpolates without the dull, grainy edges a straight line
/// between samples leaves.
pub(crate) struct Resampler {
    table: Vec<f32>,
    /// interleaved, with SINC_REACH frames of history kept before position.
    input: Vec<f32>,
    /// fractional read position, in frames, into input.
    position: f64,
    primed: bool,
}

impl Resampler {
    /// input frames it waits for past the one it is working on, when it
    /// reads no faster than real time
    pub(crate) const LOOKAHEAD: usize = SINC_ZEROS + 1;

    pub(crate) fn new() -> Self {
        Self {
            table: sinc_table(),
            input: Vec::new(),
            position: SINC_REACH as f64,
            primed: false,
        }
    }

    fn kernel(&self, distance: f64) -> f32 {
        let at = distance.abs() * SINC_RESOLUTION as f64;
        let index = at as usize;
        if index + 1 >= self.table.len() {
            return 0.0;
        }
        let fraction = (at - index as f64) as f32;
        self.table[index] + (self.table[index + 1] - self.table[index]) * fraction
    }

    /// starts from the music before it, rather than from its own first frame
    /// held: `history`, interleaved, the latest last
    fn prime(&mut self, history: &[f32]) {
        let frames = history.len() / CHANNELS;
        if frames == 0 || self.primed {
            return;
        }
        // short of SINC_REACH, the earliest frame there is is held before it
        for _ in frames..SINC_REACH {
            self.input.extend_from_slice(&history[..CHANNELS]);
        }
        let from = frames.saturating_sub(SINC_REACH) * CHANNELS;
        self.input.extend_from_slice(&history[from..frames * CHANNELS]);
        self.primed = true;
    }

    pub(crate) fn process(&mut self, input: &[f32], ratio: f64) -> Vec<f32> {
        if input.len() < CHANNELS {
            return Vec::new();
        }
        if !self.primed {
            // history of the first frame held, rather than silence, so a
            // stage switched on mid-song does not start from a step
            for _ in 0..SINC_REACH {
                self.input.extend_from_slice(&input[..CHANNELS]);
            }
            self.primed = true;
        }
        self.input.extend_from_slice(input);

        let ratio = ratio.clamp(1.0 / MAX_RATIO, MAX_RATIO);
        let cutoff = (1.0 / ratio).min(1.0);
        let reach = (SINC_ZEROS as f64 / cutoff).ceil() as isize;
        let frames = (self.input.len() / CHANNELS) as isize;

        let mut output = Vec::with_capacity((input.len() as f64 / ratio) as usize + 2 * CHANNELS);
        while (self.position.floor() as isize) + reach + 1 < frames {
            let base = self.position.floor() as isize;
            let mut sums = [0.0f32; CHANNELS];
            let mut total = 0.0f32;
            for frame in (base - reach + 1)..=(base + reach) {
                let weight = self.kernel((self.position - frame as f64) * cutoff);
                if weight == 0.0 {
                    continue;
                }
                total += weight;
                let offset = frame as usize * CHANNELS;
                for (channel, sum) in sums.iter_mut().enumerate() {
                    *sum += self.input[offset + channel] * weight;
                }
            }
            // the weights sum to one in theory; dividing by what they came to
            // keeps a steady level from rippling with the fractional position
            let scale = if total.abs() > 1e-6 { 1.0 / total } else { 0.0 };
            output.extend(sums.iter().map(|sum| sum * scale));
            self.position += ratio;
        }

        // keep only what the widest kernel can still reach back to
        let keep_from = (self.position.floor() as isize - SINC_REACH as isize).max(0) as usize;
        if keep_from > 0 {
            self.input.drain(..keep_from * CHANNELS);
            self.position -= keep_from as f64;
        }
        output
    }
}

// mark: - time stretching

/// signalsmith stretch (src/stretch.cpp, vendor/signalsmith-stretch)
#[repr(C)]
struct StretchHandle {
    _private: [u8; 0],
}

unsafe extern "C" {
    fn swift_stretch_create(channels: i32, sample_rate: f32) -> *mut StretchHandle;
    fn swift_stretch_destroy(handle: *mut StretchHandle);
    fn swift_stretch_input_latency(handle: *const StretchHandle) -> usize;
    fn swift_stretch_output_latency(handle: *const StretchHandle) -> usize;
    fn swift_stretch_set_transpose(handle: *mut StretchHandle, factor: f32);
    fn swift_stretch_seek(handle: *mut StretchHandle, input: *mut f32, frames: usize, rate: f64);
    fn swift_stretch_process(
        handle: *mut StretchHandle,
        input: *mut f32,
        input_frames: usize,
        output: *mut f32,
        output_frames: usize,
    );
}

/// tempo and key moved apart, by signalsmith stretch. what was here before,
/// pieces of the recording overlap-added (wsola) and then a phase vocoder of
/// its own, crackled at the joins and sounded washed out; this keeps a mix
/// sounding like itself.
///
/// made when first used, since it takes a few hundred kilobytes, and
/// started either from the music just played or, at a track's start, from
/// silence. what comes out at first lags what goes in by the library's
/// latency, and is thrown away, so the music carries on where it was.
struct TimeStretch {
    handle: Option<std::ptr::NonNull<StretchHandle>>,
    transpose: f32,
    /// input frames not yet turned into whole output frames, as output
    fraction: f64,
    /// output frames still to be thrown away
    discard: usize,
    history: Vec<f32>,
}

// SAFETY: the handle is owned here alone and only ever used through &mut self
unsafe impl Send for TimeStretch {}

impl Drop for TimeStretch {
    fn drop(&mut self) {
        if let Some(handle) = self.handle.take() {
            // SAFETY: made by swift_stretch_create and not used again
            unsafe { swift_stretch_destroy(handle.as_ptr()) }
        }
    }
}

impl TimeStretch {
    fn new() -> Self {
        Self {
            handle: None,
            transpose: 1.0,
            fraction: 0.0,
            discard: 0,
            history: Vec::new(),
        }
    }

    /// the music just played, to start from once the stretch is made
    fn prime(&mut self, history: &[f32]) {
        if self.handle.is_none() {
            self.history = history.to_vec();
        }
    }

    fn handle(&mut self, tempo: f32) -> *mut StretchHandle {
        if let Some(handle) = self.handle {
            return handle.as_ptr();
        }
        // SAFETY: a fresh instance, freed in drop
        let handle = unsafe { swift_stretch_create(CHANNELS as i32, SAMPLE_RATE as f32) };
        let handle = std::ptr::NonNull::new(handle).expect("signalsmith stretch could not be made");
        let (input_latency, output_latency) = unsafe {
            (
                swift_stretch_input_latency(handle.as_ptr()),
                swift_stretch_output_latency(handle.as_ptr()),
            )
        };
        // the music before, as much as it reaches back, silence short of it
        let mut lead = vec![0.0f32; input_latency * 2 * CHANNELS];
        let length = self.history.len().min(lead.len());
        let from = lead.len() - length;
        lead[from..].copy_from_slice(&self.history[self.history.len() - length..]);
        self.history = Vec::new();
        // SAFETY: lead holds input_latency * 2 interleaved frames
        unsafe {
            swift_stretch_seek(handle.as_ptr(), lead.as_mut_ptr(), lead.len() / CHANNELS, f64::from(tempo));
        }
        self.discard = (input_latency as f64 / f64::from(tempo)).round() as usize + output_latency;
        self.handle = Some(handle);
        handle.as_ptr()
    }

    /// `tempo` divides the duration, `transpose` multiplies the frequencies
    fn process(&mut self, input: &[f32], tempo: f32, transpose: f32) -> Vec<f32> {
        let handle = self.handle(tempo);
        if transpose != self.transpose {
            self.transpose = transpose;
            // SAFETY: a live handle
            unsafe { swift_stretch_set_transpose(handle, transpose) }
        }
        let input_frames = input.len() / CHANNELS;
        let exact = input_frames as f64 / f64::from(tempo.max(0.01)) + self.fraction;
        let output_frames = exact.floor() as usize;
        self.fraction = exact - output_frames as f64;

        let mut input = input[..input_frames * CHANNELS].to_vec();
        let mut output = vec![0.0f32; output_frames * CHANNELS];
        // SAFETY: both buffers hold the frames given, interleaved
        unsafe {
            swift_stretch_process(
                handle,
                input.as_mut_ptr(),
                input_frames,
                output.as_mut_ptr(),
                output_frames,
            );
        }
        let skipped = self.discard.min(output_frames);
        self.discard -= skipped;
        output.drain(..skipped * CHANNELS);
        output
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tone(frequency: f32, seconds: f32) -> Vec<f32> {
        let frames = (SAMPLE_RATE as f32 * seconds) as usize;
        (0..frames)
            .flat_map(|frame| {
                let value = (TAU * frequency * frame as f32 / SAMPLE_RATE as f32).sin() * 0.5;
                [value, value]
            })
            .collect()
    }

    /// zero crossings per second of the left channel, which is a frequency
    /// measurement that does not need an fft.
    fn crossings_per_second(samples: &[f32]) -> f32 {
        let frames = samples.len() / CHANNELS;
        if frames < 2 {
            return 0.0;
        }
        let crossings = (1..frames)
            .filter(|frame| {
                let previous = samples[(frame - 1) * CHANNELS];
                let current = samples[frame * CHANNELS];
                previous <= 0.0 && current > 0.0
            })
            .count();
        crossings as f32 * SAMPLE_RATE as f32 / frames as f32
    }

    fn settings(tempo: f32, semitones: f32, preserves_pitch: bool) -> DspSettings {
        DspSettings {
            tempo,
            pitch_semitones: semitones,
            preserves_pitch,
            ..DspSettings::default()
        }
    }

    fn full_scale_tone(frequency: f32, seconds: f32) -> Vec<f32> {
        tone(frequency, seconds).into_iter().map(|sample| sample * 2.0).collect()
    }

    #[test]
    fn a_bass_boost_on_a_loud_master_does_not_clip() {
        let shared = SharedDsp::new();
        shared.set(DspSettings {
            gains_db: [7.0, 5.5, 2.5, 0.0, 0.0, 0.0],
            ..DspSettings::default()
        });
        let mut processor = DspProcessor::new(shared);
        let mut output = Vec::new();
        for _ in 0..20 {
            output.extend(processor.process(full_scale_tone(80.0, 0.05)));
        }
        let peak = output.iter().fold(0.0f32, |peak, sample| peak.max(sample.abs()));
        assert!(peak <= 1.0, "the boosted bass went past full scale: {peak}");
        // turned down ahead of the equalizer, so the limiter only rounds it
        // gently: past the first moments nothing comes near full scale
        let near_full = output[output.len() / 2..]
            .iter()
            .filter(|sample| sample.abs() > 0.97)
            .count();
        assert_eq!(near_full, 0, "the settled tone was pushed against full scale");
        // and the bass is still boosted against a flat curve
        let mut flat = DspProcessor::new(SharedDsp::new());
        let flat_peak = flat
            .process(tone(80.0, 0.5))
            .iter()
            .fold(0.0f32, |peak, sample| peak.max(sample.abs()));
        let mut boosted = DspProcessor::new({
            let shared = SharedDsp::new();
            shared.set(DspSettings {
                gains_db: [7.0, 5.5, 2.5, 0.0, 0.0, 0.0],
                ..DspSettings::default()
            });
            shared
        });
        let boosted_output = boosted.process(tone(1_000.0, 0.5));
        let boosted_mid = boosted_output[boosted_output.len() / 2..]
            .iter()
            .fold(0.0f32, |peak, sample| peak.max(sample.abs()));
        assert!(boosted_mid < flat_peak, "the mids should sit lower than the bass now");
    }

    #[test]
    fn a_flat_curve_turns_nothing_down() {
        assert_eq!(preamp_for([0.0; EQ_BAND_COUNT]), 1.0);
        let peak = curve_peak_db([7.0, 5.5, 2.5, 0.0, 0.0, 0.0]);
        assert!(peak >= 7.0 && peak < 12.0, "measured {peak} dB");
        // a cut alone needs no headroom
        assert_eq!(preamp_for([-6.0, 0.0, 0.0, 0.0, 0.0, 0.0]), 1.0);
    }

    #[test]
    fn a_flat_chain_returns_the_audio_untouched() {
        let shared = SharedDsp::new();
        let mut processor = DspProcessor::new(shared);
        let input = tone(440.0, 0.2);
        assert_eq!(processor.process(input.clone()), input);
    }

    #[test]
    fn halving_the_tempo_doubles_the_length_and_keeps_the_pitch() {
        let shared = SharedDsp::new();
        shared.set(settings(0.5, 0.0, true));
        let mut processor = DspProcessor::new(shared);

        let mut output = Vec::new();
        for _ in 0..40 {
            output.extend(processor.process(tone(440.0, 0.05)));
        }
        output.extend(processor.finish());

        let input_frames = 40 * (SAMPLE_RATE as f32 * 0.05) as usize;
        let ratio = (output.len() / CHANNELS) as f32 / input_frames as f32;
        assert!(
            (ratio - 2.0).abs() < 0.01,
            "expected roughly twice the frames, got {ratio}x"
        );

        let frequency = crossings_per_second(&output);
        assert!(
            (frequency - 440.0).abs() < 20.0,
            "pitch should not move when only the tempo does, measured {frequency} Hz"
        );
    }

    #[test]
    fn letting_pitch_follow_the_tempo_lowers_the_tone() {
        let shared = SharedDsp::new();
        shared.set(settings(0.5, 0.0, false));
        let mut processor = DspProcessor::new(shared);

        let mut output = Vec::new();
        for _ in 0..20 {
            output.extend(processor.process(tone(440.0, 0.05)));
        }

        let frequency = crossings_per_second(&output);
        assert!(
            (frequency - 220.0).abs() < 10.0,
            "half speed should halve the frequency, measured {frequency} Hz"
        );
    }

    #[test]
    fn an_octave_of_pitch_doubles_the_frequency_and_keeps_the_length() {
        let shared = SharedDsp::new();
        shared.set(settings(1.0, 12.0, true));
        let mut processor = DspProcessor::new(shared);

        let mut output = Vec::new();
        for _ in 0..40 {
            output.extend(processor.process(tone(440.0, 0.05)));
        }

        let input_frames = 40 * (SAMPLE_RATE as f32 * 0.05) as usize;
        let ratio = (output.len() / CHANNELS) as f32 / input_frames as f32;
        assert!(
            (ratio - 1.0).abs() < 0.08,
            "the track should still take as long, got {ratio}x"
        );

        let frequency = crossings_per_second(&output);
        assert!(
            (frequency - 880.0).abs() < 40.0,
            "an octave up should double the frequency, measured {frequency} Hz"
        );
    }

    #[test]
    fn a_boosted_band_grows_and_leaves_the_others_alone() {
        let shared = SharedDsp::new();
        let mut boosted = DspSettings::default();
        boosted.gains_db[0] = 12.0;
        shared.set(boosted);
        let mut processor = DspProcessor::new(shared);

        let bass = processor.process(tone(EQ_FREQUENCIES[0], 0.5));
        let mut flat = DspProcessor::new(SharedDsp::new());
        let air = processor.process(tone(EQ_FREQUENCIES[5], 0.5));
        let air_reference = flat.process(tone(EQ_FREQUENCIES[5], 0.5));

        // compare the settled half, past the filter's own start-up.
        let energy = |samples: &[f32]| -> f32 {
            let half = samples.len() / 2;
            samples[half..]
                .iter()
                .map(|value| value * value)
                .sum::<f32>()
                / (samples.len() - half) as f32
        };

        assert!(
            energy(&bass) > energy(&air) * 4.0,
            "a 12 dB boost at {} Hz should stand well above an untouched band",
            EQ_FREQUENCIES[0]
        );
        // turned down by the preamp the boost needs, and otherwise alone
        let preamp = preamp_for(boosted.gains_db);
        assert!(preamp < 1.0, "a 12 dB boost needs headroom");
        let expected = energy(&air_reference) * preamp * preamp;
        assert!(
            (energy(&air) - expected).abs() < expected * 0.25,
            "a band nobody touched should come out as it went in, but for the preamp"
        );
    }

    #[test]
    fn settings_are_clamped_to_something_playable() {
        let wild = DspSettings {
            gains_db: [40.0; EQ_BAND_COUNT],
            tempo: 12.0,
            pitch_semitones: f32::NAN,
            preserves_pitch: true,
        }
        .sanitized();

        assert_eq!(wild.gains_db[0], MAX_GAIN_DB);
        assert_eq!(wild.tempo, 2.0);
        assert_eq!(wild.pitch_semitones, 0.0);
    }

    /// what comes out of a shift that is not one of the partials going in,
    /// in db against what is: the splices and the interpolation, heard as
    /// crackle and hiss. the partials are not harmonics of one another, so
    /// the signal never repeats and the stretch cannot hide its joins in a
    /// period, as it could with a plain tone.
    fn shift_noise(semitones: f32) -> f32 {
        use rustfft::{FftPlanner, num_complex::Complex};

        const PARTIALS: [(f32, f32); 5] = [
            (55.0, 0.3),
            (117.3, 0.25),
            (231.7, 0.15),
            (446.1, 0.1),
            (873.9, 0.05),
        ];
        let frames = SAMPLE_RATE as usize * 2;
        let input: Vec<f32> = (0..frames)
            .flat_map(|frame| {
                let time = frame as f32 / SAMPLE_RATE as f32;
                let value: f32 = PARTIALS
                    .iter()
                    .map(|(frequency, amplitude)| (TAU * frequency * time).sin() * amplitude)
                    .sum();
                [value, value]
            })
            .collect();

        let shared = SharedDsp::new();
        shared.set(settings(1.0, semitones, true));
        let mut processor = DspProcessor::new(shared);
        let mut output = Vec::new();
        for block in input.chunks(4_096) {
            output.extend(processor.process(block.to_vec()));
        }

        let size = 32_768;
        let start = output.len() / CHANNELS / 2 - size / 2;
        let mut spectrum: Vec<Complex<f32>> = (0..size)
            .map(|index| {
                let window = 0.5 - 0.5 * (TAU * index as f32 / size as f32).cos();
                Complex::new(output[(start + index) * CHANNELS] * window, 0.0)
            })
            .collect();
        FftPlanner::new()
            .plan_fft_forward(size)
            .process(&mut spectrum);

        let factor = 2f32.powf(semitones / 12.0);
        let bin = SAMPLE_RATE as f32 / size as f32;
        let (mut wanted, mut unwanted) = (0.0f64, 0.0f64);
        for (index, value) in spectrum.iter().enumerate().take(size / 2).skip(1) {
            let frequency = index as f32 * bin;
            let near = PARTIALS
                .iter()
                .any(|(partial, _)| (frequency - partial * factor).abs() < 4.0 * bin);
            if near {
                wanted += value.norm_sqr() as f64;
            } else {
                unwanted += value.norm_sqr() as f64;
            }
        }
        10.0 * (unwanted / wanted).log10() as f32
    }

    #[test]
    fn shifting_the_key_stays_clean_both_ways() {
        // stretching after resampling put the noise at the level of the music
        // itself a fifth down, and above it a tone up
        for semitones in [-12.0, -7.0, -2.0, 2.0, 7.0, 12.0] {
            let noise = shift_noise(semitones);
            assert!(
                noise < -10.0,
                "{semitones} semitones should leave the noise well under the music, got {noise:.1} dB"
            );
        }
    }

    #[test]
    fn moving_the_key_mid_song_leaves_no_gap() {
        // the stages used to start from nothing, and the music dropped out
        // for a moment, a pop, as the key was first moved
        let shared = SharedDsp::new();
        let mut processor = DspProcessor::new(shared.clone());
        let input = tone(220.0, 1.0);
        let mut output = Vec::new();
        for (index, block) in input.chunks(1_024 * CHANNELS).enumerate() {
            if index == 20 {
                shared.set(settings(1.0, -3.0, true));
            }
            output.extend(processor.process(block.to_vec()));
        }
        let window = 220 * CHANNELS;
        let quietest = output[..output.len() - window]
            .chunks(window)
            .map(|chunk| (chunk.iter().map(|value| value * value).sum::<f32>() / chunk.len() as f32).sqrt())
            .fold(f32::MAX, f32::min);
        // a sine of 0.5 is 0.354 rms
        assert!(quietest > 0.3, "the level should hold through the change, fell to {quietest}");
    }

    #[test]
    fn a_stage_left_at_a_factor_of_one_hands_the_audio_back() {
        let shared = SharedDsp::new();
        shared.set(settings(1.0, -5.0, true));
        let mut processor = DspProcessor::new(shared.clone());
        // one unbroken tone: pieces of it started over would each begin
        // with a jump of their own
        let input = tone(330.0, 1.5);
        let (first, second) = input.split_at(input.len() / 3);
        processor.process(first.to_vec());

        // back to the original key: the stages stay, and come out level
        shared.set(settings(1.0, 0.0, true));
        let mut output = Vec::new();
        for block in second.chunks(2_205 * CHANNELS) {
            output.extend(processor.process(block.to_vec()));
        }
        let settled = &output[output.len() / 2..];
        let peak = settled
            .iter()
            .fold(0.0f32, |peak, value| peak.max(value.abs()));
        assert!(
            (peak - 0.5).abs() < 0.02,
            "the level should hold at 0.5, got {peak}"
        );
        let frequency = crossings_per_second(settled);
        assert!(
            (frequency - 330.0).abs() < 10.0,
            "the key should be back, measured {frequency} Hz"
        );
    }
}
