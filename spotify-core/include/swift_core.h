/*
 * the c interface to spotify-core, built with `--features capi`. it mirrors
 * the swift-bridge interface the apple apps use (src/swift_ffi.rs).
 *
 * strings are nul-terminated utf-8. a string returned from here is owned by the
 * caller and released with swift_string_free. functions returning an error
 * string return null on success.
 *
 * async calls return immediately. their result is queued as a completion and
 * the descriptor from swift_core_completion_fd becomes readable: drain it,
 * then call swift_core_take_completion until it returns false.
 */
#ifndef SWIFT_CORE_H
#define SWIFT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SwiftCore SwiftCore;

SwiftCore *swift_core_new(void);
void swift_core_free(SwiftCore *core);
void swift_string_free(char *value);

int swift_core_completion_fd(const SwiftCore *core);
#ifdef __ANDROID__
/* the process's JavaVM and a global reference to the application's context,
 * kept for good. once, before swift_core_new. */
void swift_core_init_android(void *vm, void *context);
#endif
/* where there is no descriptor (windows: it is -1), callback(context) is
 * called from the finishing thread instead each time a completion is queued;
 * null takes it back. context lives until then. */
void swift_core_set_completion_callback(const SwiftCore *core, void (*callback)(void *),
                                           void *context);
bool swift_core_take_completion(const SwiftCore *core, uint64_t *request_id, bool *ok,
                                   char **payload);

/* async: each completes with `request_id`. lyrics and playlists complete
 * with json, as do both connects (the login to reconnect with), the rest
 * with an empty payload on success.
 *
 * a play call made while an earlier one is still running replaces it, as do
 * an output restart and a new connection: the earlier one then fails with
 * SWIFT_CORE_SUPERSEDED, having started no sound. */
#define SWIFT_CORE_SUPERSEDED "the request was replaced by a newer one"

/* a completion with this request id is no call's result but something a phone
 * did to the connect device, as json, with "kind": "track" (uri, name, artists
 * [{name, uri}], album, albumUri, cover, durationMs, explicit), "playing"
 * (playing), "volume" (volume, 0 to 1, already applied), or "ended" when the
 * phone has taken playback elsewhere. */
#define SWIFT_CORE_REMOTE_EVENT UINT64_MAX

void swift_core_connect(const SwiftCore *core, uint64_t request_id, const char *access_token,
                           const char *client_id);
/* a login swift_core_connect (or this) completed with: librespot's reusable
 * credentials, which spend no oauth refresh token */
void swift_core_connect_stored(const SwiftCore *core, uint64_t request_id, const char *login,
                                  const char *client_id);
void swift_core_play_track(const SwiftCore *core, uint64_t request_id,
                              const char *spotify_uri);
/* prepares the next Spotify track on the standby player without starting it. */
char *swift_core_preload_track(const SwiftCore *core, const char *spotify_uri,
                                  int preload_standby);
/* starts the preloaded track and overlaps it with the current one for duration_ms. */
void swift_core_crossfade_track(const SwiftCore *core, uint64_t request_id,
                                   const char *spotify_uri, uint32_t duration_ms);
void swift_core_restart_audio_output(const SwiftCore *core, uint64_t request_id);
void swift_core_lyrics_json(const SwiftCore *core, uint64_t request_id,
                               const char *spotify_uri);
/* songs by their uris (comma separated), as json: {"tracks": [...]} */
void swift_core_tracks_json(const SwiftCore *core, uint64_t request_id, const char *uris);
/* a request to spotify's jam service (social-connect/...) or connect state:
 * "METHOD path\n body". completes with "status\n answer". */
void swift_core_social_connect_json(const SwiftCore *core, uint64_t request_id,
                                       const char *endpoint);
/* a playlist's songs read through the session, which still has them for a
 * playlist someone else made. completes with json shaped like the web api's
 * /v1/playlists/{id}/items page. */
void swift_core_playlist_json(const SwiftCore *core, uint64_t request_id,
                                 const char *playlist_uri);
/* an artist's top songs, read through the session, since the web api no
 * longer has them. completes with json shaped like the web api's
 * /v1/artists/{id}/top-tracks response. */
void swift_core_artist_top_tracks_json(const SwiftCore *core, uint64_t request_id,
                                          const char *artist_uri);
/* plays a music file of the person's own from anywhere on disk: mp3, flac,
 * ogg vorbis, wav, aiff, or aac or apple lossless in an m4a. */
void swift_core_play_file(const SwiftCore *core, uint64_t request_id, const char *path);

/* what a music file's tags say, as json: title, artist, album, albumArtist,
 * trackNumber, discNumber, date, genre (each null when the file does not
 * say), durationMs and artworkPath (an embedded cover written into
 * artwork_dir under a name taken from its contents, or a cover image kept
 * beside the file, or null). null with *error set if it cannot be read.
 * needs no core and may be called from any thread. */
char *swift_read_local_tags(const char *path, const char *artwork_dir, char **error);
/* writes edits into a music file's tags: json with any of title, artist,
 * album, albumArtist, genre, date, trackNumber, discNumber (each set, or
 * cleared when empty; one left out is kept) and removeArtwork, with
 * `artwork` (artwork_len bytes of a jpeg or png, or null) as the front
 * cover. returns null, or an error to free; the file is left as it was if
 * anything fails. needs no core and may be called from any thread. */
char *swift_write_local_tags(const char *path, const char *edits, const uint8_t *artwork,
                                size_t artwork_len);

void swift_core_disconnect(const SwiftCore *core);

/* whether connecting also lists this core as a spotify connect device, which
 * a phone can play on. off until asked for. */
void swift_core_set_connect_device(const SwiftCore *core, bool enabled);
/* plays uris (comma separated) from index through the connect device, so the
 * phone shows them; false if no phone is in charge. */
bool swift_core_play_on_remote(const SwiftCore *core, const char *uris, uint32_t index,
                                  bool shuffle, bool repeat, bool repeat_track);
/* plays uri from position_ms on swift's own connect device, which becomes the
 * account's active one; false without a device. */
bool swift_core_play_on_own_device(const SwiftCore *core, const char *uri, uint32_t position_ms,
                                   bool playing);
/* while a log is recorded the core says more; android only. */
void swift_core_set_verbose_logs(bool verbose);
/* skips within what a phone started; false if no phone is in charge. */
bool swift_core_skip_remote(const SwiftCore *core, bool forward);

char *swift_core_play(const SwiftCore *core);
char *swift_core_pause(const SwiftCore *core);
char *swift_core_seek(const SwiftCore *core, uint32_t position_ms);
char *swift_core_set_volume(const SwiftCore *core, float volume);
char *swift_core_set_stream_quality(const SwiftCore *core, uint32_t kbps);
/* keeps streamed songs in path (empty: none), up to limit_bytes; applies the
 * next time playback connects */
char *swift_core_set_audio_cache(const SwiftCore *core, const char *path,
                                    uint64_t limit_bytes);
char *swift_core_set_playback_shaping(const SwiftCore *core, float tempo,
                                         float pitch_semitones, bool preserves_pitch);
char *swift_core_set_equalizer(const SwiftCore *core, const float *gains_db, size_t count);

bool swift_core_session_is_valid(const SwiftCore *core);
bool swift_core_audio_output_stalled(const SwiftCore *core);
uint32_t swift_core_playback_position_ms(const SwiftCore *core);
uint32_t swift_core_playback_duration_ms(const SwiftCore *core);
bool swift_core_take_end_of_track(const SwiftCore *core);
float swift_core_volume(const SwiftCore *core);
/* the rate the output for files and live audio runs at (opening it); 0 if none */
uint32_t swift_core_output_rate(const SwiftCore *core);

void swift_core_set_spectrum_enabled(const SwiftCore *core, bool enabled);
/* 48 bands in 0...1. allocates nothing; returns how many were written. */
size_t swift_core_spectrum_levels(const SwiftCore *core, float *out, size_t capacity);

/* the tv stream mode: on, the phone plays silence and keeps what it would play */
void swift_cast_set_enabled(bool enabled);
/* the rate in hz of what swift_cast_read hands out, 0 before any sound */
uint32_t swift_cast_rate(void);
/* interleaved stereo floats kept for the television, oldest first */
size_t swift_cast_read(float *out, size_t capacity);

/* the equalizer's centre frequencies in hz; returns how many were written. */
size_t swift_equalizer_frequencies(float *out, size_t capacity);

/* audio another program plays, handed over as it plays: interleaved f32 at
 * the rate and channels it was made for. it outlives any core it plays
 * through. push may be called from any thread. */
typedef struct SwiftLiveBuffer SwiftLiveBuffer;
SwiftLiveBuffer *swift_live_buffer_new(uint32_t rate, uint32_t channels);
void swift_live_buffer_free(SwiftLiveBuffer *buffer);
void swift_live_buffer_push(const SwiftLiveBuffer *buffer, const float *samples, size_t count);
/* plays the buffer through the equalizer and the spectrum in place of
 * whatever played; one already playing carries on */
char *swift_core_play_live(const SwiftCore *core, const SwiftLiveBuffer *buffer);
void swift_core_stop_live(const SwiftCore *core);

#ifdef __cplusplus
}
#endif

#endif
