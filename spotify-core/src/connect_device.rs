//! swift as a spotify connect device: listed under devices in spotify on a
//! phone, which can then start, skip and pause songs here.
//!
//! the device has a session and a player of its own, beside the ones swift
//! plays its own queue with, so a device that cannot sign in or falls over
//! leaves ordinary playback alone. it plays through the same equalizer and
//! visualizers. while the phone is in charge, play, pause, seek and skip go to
//! the device, and the end of a song is left to spotify's queue. a song picked
//! in swift meanwhile plays through the device too, so the phone shows it;
//! only a music file of the person's own, which spotify cannot play, ends the
//! device's turn.

use std::{
    future::Future,
    hash::{DefaultHasher, Hash, Hasher},
    pin::Pin,
    sync::{
        Arc, MutexGuard, Weak,
        atomic::Ordering,
    },
    time::{Duration, Instant},
};

use librespot::{
    connect::{
        ConnectConfig, LoadContextOptions, LoadRequest, LoadRequestOptions, Options, PlayingTrack,
        Spirc,
    },
    core::{
        Error,
        authentication::Credentials,
        config::{DeviceType, SessionConfig},
        session::Session,
    },
    metadata::{
        Metadata, Track,
        audio::{AudioItem, UniqueFields},
    },
    playback::{
        config::{PlayerConfig, VolumeCtrl},
        mixer::{self, Mixer, MixerConfig},
        player::{PlayerEvent, PlayerEventChannel},
    },
    protocol::authentication::AuthenticationType,
};
use serde_json::json;
use tokio::time::{self, sleep, timeout};

use crate::{PlayerSlot, SpotifyCore, SpotifyState, silence_cached_local_sink};

/// the phone is a device of its own: with the desktop's name and id the two
/// would take each other's place in spotify's list
const MOBILE: bool = cfg!(target_os = "android");
const DEVICE_NAME: &str = if MOBILE { "Swift Mobile" } else { "Swift" };
const RETRY_MIN: Duration = Duration::from_secs(5);
const RETRY_MAX: Duration = Duration::from_secs(120);
/// a device that lasted this long was working, so the next retry starts over
const RETRY_RESET_AFTER: Duration = Duration::from_secs(60);
/// spirc stops the player on its way between some songs; only a stop that
/// nothing follows means the phone is done here
const STOP_MEANS_GONE_AFTER: Duration = Duration::from_millis(1500);
/// spotify echoes each volume it is given; one arriving this soon after the
/// app's slider moved is that echo, and would drag the slider back
const VOLUME_ECHO: Duration = Duration::from_millis(800);
/// the album link is not worth holding the song's name back for any longer
const ALBUM_LOOKUP_LIMIT: Duration = Duration::from_secs(3);

pub(crate) type RemoteListener = Box<dyn Fn(String) + Send + Sync>;

pub(crate) struct ConnectDevice {
    spirc: Spirc,
    session: Session,
    slot: PlayerSlot,
    mixer: Arc<dyn Mixer>,
}

impl Drop for ConnectDevice {
    fn drop(&mut self) {
        let _ = self.spirc.shutdown();
        self.slot.player.stop();
    }
}

/// the same device id each run, so the phone does not collect a new
/// "Swift" every time the app starts
fn device_id(username: &str) -> String {
    let part = |salt: &str| {
        let mut hasher = DefaultHasher::new();
        salt.hash(&mut hasher);
        if MOBILE {
            "mobile".hash(&mut hasher);
        }
        username.hash(&mut hasher);
        hasher.finish()
    };
    format!(
        "{:016x}{:016x}{:08x}",
        part("swift-connect-a"),
        part("swift-connect-b"),
        part("swift-connect-c") as u32
    )
}

fn mixer_volume(volume: f32) -> u16 {
    (volume * VolumeCtrl::MAX_VOLUME as f32).round() as u16
}

fn track_event(item: &AudioItem, album_uri: &str) -> String {
    let (artists, album) = match &item.unique_fields {
        UniqueFields::Track { artists, album, .. } => (
            artists
                .0
                .iter()
                .map(|artist| {
                    json!({
                        "name": artist.name,
                        "uri": artist.id.to_uri().unwrap_or_default(),
                    })
                })
                .collect::<Vec<_>>(),
            album.clone(),
        ),
        UniqueFields::Local { artists, album, .. } => (
            artists
                .iter()
                .map(|name| json!({ "name": name, "uri": "" }))
                .collect(),
            album.clone().unwrap_or_default(),
        ),
        UniqueFields::Episode { show_name, .. } => (
            vec![json!({ "name": show_name, "uri": "" })],
            show_name.clone(),
        ),
    };
    let cover = item
        .covers
        .iter()
        .max_by_key(|cover| cover.width)
        .map(|cover| cover.url.clone())
        .unwrap_or_default();
    json!({
        "kind": "track",
        "uri": item.uri,
        "name": item.name,
        "artists": artists,
        "album": album,
        "albumUri": album_uri,
        "cover": cover,
        "durationMs": item.duration_ms,
        "explicit": item.is_explicit,
    })
    .to_string()
}

impl SpotifyCore {
    /// called with what the phone did: a line of json for the front end
    pub fn set_remote_listener(&self, listener: RemoteListener) {
        if let Ok(mut slot) = self.remote_listener.lock() {
            *slot = Some(listener);
        }
    }

    /// whether connecting also brings up the device
    pub fn set_connect_device_enabled(&self, enabled: bool) {
        self.connect_enabled.store(enabled, Ordering::Release);
    }

    /// brings up the device for the session just connected. it carries on
    /// across the main session reconnecting, and retries by itself.
    pub fn start_connect_device(self: &Arc<Self>) {
        if !self.connect_enabled.load(Ordering::Acquire)
            || self.connect_running.swap(true, Ordering::AcqRel)
        {
            return;
        }
        let session = self.lock_state().ok().and_then(|state| state.session.clone());
        let Some(session) = session else {
            self.connect_running.store(false, Ordering::Release);
            return;
        };
        let credentials = Credentials {
            username: Some(session.username()),
            auth_type: AuthenticationType::AUTHENTICATION_STORED_SPOTIFY_CREDENTIALS,
            auth_data: session.auth_data(),
        };
        let epoch = self.connect_epoch.load(Ordering::Acquire);
        tokio::spawn(run_device(Arc::downgrade(self), epoch, credentials));
    }

    /// signs the device out, as logging out does
    pub(crate) fn stop_connect_device(&self) {
        self.connect_epoch.fetch_add(1, Ordering::AcqRel);
        self.connect_running.store(false, Ordering::Release);
        self.connect_in_charge.store(false, Ordering::Release);
        let device = self.lock_state().ok().and_then(|mut state| state.connect.take());
        drop(device);
    }

    fn tell_front_end(&self, event: String) {
        if let Ok(listener) = self.remote_listener.lock()
            && let Some(listener) = listener.as_ref()
        {
            listener(event);
        }
    }

    pub(crate) fn connect_in_charge(&self) -> bool {
        self.connect_in_charge.load(Ordering::Acquire)
    }

    /// runs `command` on the device if the phone is in charge; none if not,
    /// and the call is swift's own
    pub(crate) fn connect_command(
        &self,
        command: impl FnOnce(&Spirc) -> Result<(), Error>,
    ) -> Option<Result<(), String>> {
        if !self.connect_in_charge() {
            return None;
        }
        let state = self.lock_state().ok()?;
        let device = state.connect.as_ref()?;
        Some(command(&device.spirc).map_err(|error| format!("spotify connect: {error}")))
    }

    /// skips within what the phone started; false if it isn't in charge
    pub fn skip_remote(&self, forward: bool) -> bool {
        self.connect_command(|spirc| if forward { spirc.next() } else { spirc.prev() })
            .is_some_and(|result| result.is_ok())
    }

    /// plays `uris` (comma separated) from `index` through the device, so the
    /// phone shows it and can go on from it; false if no phone is in charge
    pub fn play_on_remote(
        &self,
        uris: &str,
        index: u32,
        shuffle: bool,
        repeat: bool,
        repeat_track: bool,
    ) -> bool {
        let request = LoadRequest::from_tracks(
            uris.split(',').map(str::to_owned).collect(),
            LoadRequestOptions {
                start_playing: true,
                seek_to: 0,
                context_options: Some(LoadContextOptions::Options(Options {
                    shuffle,
                    repeat,
                    repeat_track,
                })),
                playing_track: Some(PlayingTrack::Index(index)),
            },
        );
        self.connect_command(|spirc| spirc.load(request))
            .is_some_and(|result| result.is_ok())
    }

    /// plays `uri` from `position_ms` on swift's own connect device, which
    /// becomes the account's active one even with no phone in charge: so a
    /// spotify jam can play on it. false without a device
    pub fn play_on_own_device(&self, uri: &str, position_ms: u32, playing: bool) -> bool {
        let Ok(state) = self.lock_state() else {
            return false;
        };
        let Some(device) = state.connect.as_ref() else {
            return false;
        };
        let request = LoadRequest::from_tracks(
            vec![uri.to_owned()],
            LoadRequestOptions {
                start_playing: playing,
                seek_to: position_ms,
                context_options: None,
                playing_track: Some(PlayingTrack::Index(0)),
            },
        );
        // ignored when it is active already; load is ignored when it is not
        let _ = device.spirc.activate();
        device.spirc.load(request).is_ok()
    }

    /// the app's volume, kept with the device so a phone starts where it is
    pub(crate) fn apply_connect_volume(&self, state: &MutexGuard<'_, SpotifyState>, volume: f32) {
        if self.connect_in_charge()
            && let Ok(mut moved_at) = self.app_volume_moved_at.lock()
        {
            *moved_at = Some(Instant::now());
        }
        let Some(device) = &state.connect else {
            return;
        };
        let volume = mixer_volume(volume);
        if self.connect_in_charge() {
            let _ = device.spirc.set_volume(volume);
        } else {
            device.mixer.set_volume(volume);
        }
    }

    /// the phone's volume slider moved: the app's follows, and so does what
    /// swift plays after the phone is done
    fn follow_phone_volume(&self, raw: u16) {
        if self
            .app_volume_moved_at
            .lock()
            .is_ok_and(|moved_at| moved_at.is_some_and(|at| at.elapsed() < VOLUME_ECHO))
        {
            return;
        }
        let volume = f32::from(raw) / VolumeCtrl::MAX_VOLUME as f32;
        {
            let Ok(mut state) = self.lock_state() else {
                return;
            };
            if (state.volume - volume).abs() < 0.002 {
                return;
            }
            state.volume = volume;
            if let Some(mixer) = &state.mixer {
                mixer.set_volume(raw);
            }
            if let Some(sink) = &state.local_sink {
                sink.set_volume(volume);
            }
        }
        self.tell_front_end(json!({ "kind": "volume", "volume": volume }).to_string());
    }

    /// which album a song the phone started is on, for the link to it; empty
    /// for what has no album or if spotify is slow to say
    async fn album_uri(&self, item: &AudioItem) -> String {
        if !matches!(item.unique_fields, UniqueFields::Track { .. }) {
            return String::new();
        }
        let session = self
            .lock_state()
            .ok()
            .and_then(|state| state.connect.as_ref().map(|device| device.session.clone()));
        let Some(session) = session else {
            return String::new();
        };
        match timeout(ALBUM_LOOKUP_LIMIT, Track::get(&session, &item.track_id)).await {
            Ok(Ok(track)) => track.album.id.to_uri().unwrap_or_default(),
            _ => String::new(),
        }
    }

    /// the phone started something here: everything of swift's own stops
    fn take_charge(&self, epoch: u64) {
        let _switching = self.lock_switching();
        if self.connect_epoch.load(Ordering::Acquire) != epoch
            || self.connect_in_charge.swap(true, Ordering::AcqRel)
        {
            return;
        }
        // a song of ours still loading would start over this one
        self.begin_playback_request();
        self.clear_local_playback();
        silence_cached_local_sink();
        self.spectrum.clear();
        if let Ok(state) = self.lock_state() {
            for slot in [&state.player, &state.standby_player].into_iter().flatten() {
                slot.active.store(false, Ordering::Release);
                slot.player.stop();
            }
            if let Some(device) = &state.connect {
                device.slot.active.store(true, Ordering::Release);
            }
        }
        self.reset_timeline();
    }

    /// back to swift's own players. `leave` also tells spotify this device
    /// is done, for when swift is the one taking over.
    fn end_charge(&self, leave: bool) -> bool {
        if !self.connect_in_charge.swap(false, Ordering::AcqRel) {
            return false;
        }
        if let Ok(state) = self.lock_state() {
            if let Some(device) = &state.connect {
                device.slot.active.store(false, Ordering::Release);
                device.slot.player.stop();
                if leave {
                    let _ = device.spirc.disconnect(false);
                }
            }
            if let Some(main) = &state.player {
                main.active.store(true, Ordering::Release);
            }
            if let Some(standby) = &state.standby_player {
                standby.active.store(false, Ordering::Release);
            }
        }
        true
    }

    /// swift is about to play something of its own
    pub(crate) fn release_connect(&self) {
        self.end_charge(true);
    }

    fn phone_left(&self) {
        if self.end_charge(false) {
            self.spectrum.clear();
            self.tell_front_end(json!({ "kind": "ended" }).to_string());
        }
    }

    async fn open_device(
        self: &Arc<Self>,
        epoch: u64,
        credentials: Credentials,
    ) -> Result<Pin<Box<dyn Future<Output = ()> + Send>>, String> {
        let username = credentials.username.clone().unwrap_or_default();
        // spotify's own client id, not the one pasted in for the web api: a
        // device has to reach connect-state, which that one need not be let into
        let session = Session::new(
            SessionConfig {
                device_id: device_id(&username),
                ..SessionConfig::default()
            },
            None,
        );
        let builder = mixer::find(None).ok_or_else(|| "no volume mixer".to_owned())?;
        let mixer = builder(MixerConfig::default())
            .map_err(|error| format!("no volume mixer: {error}"))?;
        let (bitrate, volume) = {
            let state = self.lock_state()?;
            (state.stream_bitrate, mixer_volume(state.volume))
        };
        mixer.set_volume(volume);
        let slot = self.make_player_slot(
            &session,
            &mixer,
            PlayerConfig {
                position_update_interval: Some(Duration::from_secs(1)),
                bitrate,
                ..PlayerConfig::default()
            },
            false,
            1.0,
        );
        tokio::spawn(follow_events(
            Arc::downgrade(self),
            epoch,
            slot.player.get_player_event_channel(),
        ));
        let (spirc, task) = Spirc::new(
            ConnectConfig {
                name: DEVICE_NAME.to_owned(),
                device_type: if MOBILE {
                    DeviceType::Smartphone
                } else {
                    DeviceType::Computer
                },
                initial_volume: volume,
                ..ConnectConfig::default()
            },
            session.clone(),
            credentials,
            Arc::clone(&slot.player),
            Arc::clone(&mixer),
        )
        .await
        .map_err(|error| error.to_string())?;

        let device = ConnectDevice { spirc, session, slot, mixer };
        let replaced = {
            let mut state = self.lock_state()?;
            if self.connect_epoch.load(Ordering::Acquire) != epoch {
                drop(state);
                drop(device);
                return Err("signed out while the device came up".to_owned());
            }
            state.connect.replace(device)
        };
        drop(replaced);
        eprintln!("spotify-core: listed as the connect device \"{DEVICE_NAME}\"");
        Ok(Box::pin(task))
    }

    fn close_device(&self, epoch: u64) {
        if self.connect_epoch.load(Ordering::Acquire) != epoch {
            return;
        }
        self.phone_left();
        let device = self.lock_state().ok().and_then(|mut state| state.connect.take());
        drop(device);
    }
}

async fn run_device(core: Weak<SpotifyCore>, epoch: u64, credentials: Credentials) {
    let mut delay = RETRY_MIN;
    loop {
        let opened = {
            let Some(core) = core.upgrade() else {
                return;
            };
            if core.connect_epoch.load(Ordering::Acquire) != epoch {
                return;
            }
            core.open_device(epoch, credentials.clone()).await
        };
        match opened {
            Ok(task) => {
                let started = Instant::now();
                task.await;
                if started.elapsed() >= RETRY_RESET_AFTER {
                    delay = RETRY_MIN;
                }
            }
            Err(error) => eprintln!("spotify-core: no connect device: {error}"),
        }
        {
            let Some(core) = core.upgrade() else {
                return;
            };
            if core.connect_epoch.load(Ordering::Acquire) != epoch {
                return;
            }
            core.close_device(epoch);
        }
        sleep(delay).await;
        delay = (delay * 2).min(RETRY_MAX);
    }
}

async fn follow_events(core: Weak<SpotifyCore>, epoch: u64, mut events: PlayerEventChannel) {
    let mut stopped_at: Option<time::Instant> = None;
    loop {
        let gone_at = stopped_at.unwrap_or_else(time::Instant::now);
        let event = tokio::select! {
            event = events.recv() => event,
            _ = time::sleep_until(gone_at), if stopped_at.is_some() => {
                stopped_at = None;
                let Some(core) = core.upgrade() else {
                    return;
                };
                if core.connect_epoch.load(Ordering::Acquire) == epoch {
                    core.phone_left();
                }
                continue;
            }
        };
        let (Some(event), Some(core)) = (event, core.upgrade()) else {
            return;
        };
        if core.connect_epoch.load(Ordering::Acquire) != epoch {
            return;
        }
        match event {
            // only a new song takes over: the pause that swift's own
            // taking over causes must not take it back
            PlayerEvent::Loading { .. } => {
                stopped_at = None;
                core.take_charge(epoch);
            }
            PlayerEvent::TrackChanged { audio_item } if core.connect_in_charge() => {
                let album_uri = core.album_uri(&audio_item).await;
                core.tell_front_end(track_event(&audio_item, &album_uri));
            }
            PlayerEvent::VolumeChanged { volume } if core.connect_in_charge() => {
                core.follow_phone_volume(volume);
            }
            PlayerEvent::Playing { .. } if core.connect_in_charge() => {
                stopped_at = None;
                core.tell_front_end(json!({ "kind": "playing", "playing": true }).to_string());
            }
            PlayerEvent::Paused { .. } if core.connect_in_charge() => {
                core.tell_front_end(json!({ "kind": "playing", "playing": false }).to_string());
            }
            PlayerEvent::Stopped { .. } if core.connect_in_charge() => {
                stopped_at = Some(time::Instant::now() + STOP_MEANS_GONE_AFTER);
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use std::sync::{
        Arc, Mutex,
        atomic::Ordering,
    };

    use librespot::playback::config::VolumeCtrl;

    use super::device_id;
    use crate::SpotifyCore;

    #[test]
    fn the_phones_volume_reaches_the_app_but_not_its_own_echo() {
        let core = SpotifyCore::new();
        let told = Arc::new(Mutex::new(Vec::new()));
        let sink = Arc::clone(&told);
        core.set_remote_listener(Box::new(move |event| sink.lock().unwrap().push(event)));
        core.connect_in_charge.store(true, Ordering::Release);
        core.set_volume(0.5).unwrap();

        // straight after the slider moved: spotify repeating an older value
        core.follow_phone_volume(VolumeCtrl::MAX_VOLUME / 4);
        assert!(told.lock().unwrap().is_empty());

        *core.app_volume_moved_at.lock().unwrap() = None;
        core.follow_phone_volume(VolumeCtrl::MAX_VOLUME / 4);
        assert_eq!(told.lock().unwrap().len(), 1);
        assert!(told.lock().unwrap()[0].contains("\"kind\":\"volume\""));
        assert!((core.lock_state().unwrap().volume - 0.25).abs() < 0.01);
    }

    #[test]
    fn the_device_keeps_its_id_and_each_account_has_its_own() {
        let id = device_id("someone");
        assert_eq!(id, device_id("someone"));
        assert_ne!(id, device_id("someone else"));
        assert_eq!(id.len(), 40);
    }
}
