package dev.quentino.swift;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.drawable.Icon;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;
import android.view.KeyEvent;
import android.view.WindowInsetsController;

/**
 * What android wants of a music player around the sound itself: the media
 * session (lock screen, headphone buttons, the notification), audio focus, and
 * a foreground service, so the process is neither frozen nor killed while it
 * plays in the background. The player lives in C++ (AndroidMedia), which calls
 * the static methods from its thread; everything here runs on the main one.
 */
public class PlaybackService extends Service {
    private static final String TAG = "swift-media";
    private static final String CHANNEL = "playback";
    private static final int NOTIFICATION = 1;
    /** paused this long, the app no longer asks to be kept running */
    private static final long PAUSED_KEEP_MS = 10 * 60 * 1000;

    // as AndroidMedia::Command
    private static final int PLAY = 0, PAUSE = 1, TOGGLE = 2, NEXT = 3, PREVIOUS = 4, SEEK = 5,
            NOISY = 6, OUTPUT_ADDED = 7;

    static native void command(int what, long value);

    private static final Handler main = new Handler(Looper.getMainLooper());
    private static Context app;
    private static PlaybackService service;
    private static MediaSession session;
    private static AudioManager audio;
    private static AudioFocusRequest focus;
    private static PowerManager.WakeLock wake;

    private static String title = "", artist = "", album = "";
    private static long duration;
    private static Bitmap cover;
    private static boolean hasSong, active, loading, login;
    /** the song plays in the spotify app, and the sound is that app's */
    private static boolean inSpotifyApp;
    private static boolean focused, resumeOnGain;

    static boolean mediaKey(KeyEvent event) {
        final int key = event.getKeyCode();
        final boolean media = key == KeyEvent.KEYCODE_HEADSETHOOK
                || (key >= KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE && key <= KeyEvent.KEYCODE_MEDIA_FAST_FORWARD)
                || key == KeyEvent.KEYCODE_MEDIA_PLAY || key == KeyEvent.KEYCODE_MEDIA_PAUSE;
        return media && session != null && session.getController().dispatchMediaButtonEvent(event);
    }

    // --- called from C++ ---------------------------------------------------

    static void init(Context context) {
        main.post(() -> {
            app = context.getApplicationContext();
            audio = app.getSystemService(AudioManager.class);
            wake = app.getSystemService(PowerManager.class)
                    .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "swift:playback");
            wake.setReferenceCounted(false);
            app.getSystemService(NotificationManager.class).createNotificationChannel(
                    new NotificationChannel(CHANNEL, "Playback", NotificationManager.IMPORTANCE_LOW));
            final AudioAttributes attributes = new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build();
            focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(attributes)
                    .setOnAudioFocusChangeListener(PlaybackService::focusChanged, main).build();
            session = new MediaSession(app, "Swift");
            session.setSessionActivity(openApp());
            session.setCallback(new MediaSession.Callback() {
                @Override public void onPlay() { command(PLAY, 0); }
                @Override public void onPause() { command(PAUSE, 0); }
                @Override public void onStop() { command(PAUSE, 0); }
                @Override public void onSkipToNext() { command(NEXT, 0); }
                @Override public void onSkipToPrevious() { command(PREVIOUS, 0); }
                @Override public void onSeekTo(long position) { command(SEEK, position); }
            }, main);
            app.registerReceiver(new BroadcastReceiver() {
                @Override public void onReceive(Context c, Intent intent) { command(NOISY, 0); }
            }, new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY));
            audio.registerAudioDeviceCallback(new AudioDeviceCallback() {
                private boolean first = true; // what is there already is reported once
                @Override public void onAudioDevicesAdded(AudioDeviceInfo[] added) {
                    if (first) {
                        first = false;
                        return;
                    }
                    for (AudioDeviceInfo device : added) {
                        if (device.isSink()) {
                            command(OUTPUT_ADDED, 0);
                            return;
                        }
                    }
                }
            }, main);
        });
    }

    static void update(String newTitle, String newArtist, String newAlbum, long newDuration, long position,
                       boolean playing, boolean nowLoading, boolean canNext, boolean nowInSpotifyApp) {
        main.post(() -> {
            title = newTitle;
            artist = newArtist;
            album = newAlbum;
            duration = newDuration;
            hasSong = true;
            active = playing || nowLoading;
            loading = nowLoading && !playing;
            inSpotifyApp = nowInSpotifyApp;
            long actions = PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_PLAY_PAUSE
                    | PlaybackState.ACTION_STOP | PlaybackState.ACTION_SEEK_TO | PlaybackState.ACTION_SKIP_TO_PREVIOUS;
            if (canNext) {
                actions |= PlaybackState.ACTION_SKIP_TO_NEXT;
            }
            final int state = playing ? PlaybackState.STATE_PLAYING
                    : loading ? PlaybackState.STATE_BUFFERING : PlaybackState.STATE_PAUSED;
            session.setPlaybackState(new PlaybackState.Builder().setActions(actions)
                    .setState(state, position, playing ? 1f : 0f).build());
            publishMetadata();
            session.setActive(true);
            holdFocus();
            holdProcess();
        });
    }

    /** an encoded image, or null for none */
    static void setCover(byte[] encoded) {
        final Bitmap image = encoded == null ? null : BitmapFactory.decodeByteArray(encoded, 0, encoded.length);
        main.post(() -> {
            cover = image;
            if (hasSong) {
                publishMetadata();
                holdProcess();
            }
        });
    }

    static void clear() {
        main.post(() -> {
            hasSong = false;
            active = false;
            cover = null;
            session.setActive(false);
            holdFocus();
            holdProcess();
        });
    }

    /** the browser is in front, and the app has to be there to hear back from it */
    static void setLoginUnderway(boolean underway) {
        main.post(() -> {
            login = underway;
            holdProcess();
        });
    }

    /** as the home button does, so the music plays on */
    /** android's share sheet, for a link to send by messenger or mail */
    static void shareText(Activity activity, String text) {
        main.post(() -> {
            final Intent send = new Intent(Intent.ACTION_SEND);
            send.setType("text/plain");
            send.putExtra(Intent.EXTRA_TEXT, text);
            activity.startActivity(Intent.createChooser(send, null));
        });
    }

    /** a file to the share sheet, as an attachment */
    static void shareFile(Activity activity, String path) {
        main.post(() -> {
            try {
                final android.net.Uri uri = androidx.core.content.FileProvider.getUriForFile(
                        activity, "dev.quentino.swift.logs", new java.io.File(path));
                final Intent send = new Intent(Intent.ACTION_SEND);
                send.setType("text/plain");
                send.putExtra(Intent.EXTRA_STREAM, uri);
                send.putExtra(Intent.EXTRA_SUBJECT, "Swift log");
                send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                activity.startActivity(Intent.createChooser(send, null));
            } catch (RuntimeException failed) {
                Log.w(TAG, "could not share " + path + ": " + failed);
            }
        });
    }

    static void moveToBack(Activity activity) {
        main.post(() -> activity.moveTaskToBack(true));
    }

    static void setDarkSystemBars(Activity activity, boolean dark) {
        main.post(() -> {
            if (Build.VERSION.SDK_INT >= 30) {
                final int both = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                        | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
                activity.getWindow().getDecorView().getWindowInsetsController()
                        .setSystemBarsAppearance(dark ? 0 : both, both);
            }
        });
    }

    // --- audio focus -------------------------------------------------------

    private static void holdFocus() {
        // only one app has the sound. swift taking it would pause the spotify
        // app, and losing it to the spotify app would have swift pause the song
        if (active && !inSpotifyApp && !focused) {
            resumeOnGain = false;
            focused = audio.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
            if (!focused) {
                command(PAUSE, 0); // a call is going on
            }
        } else if (focused && (inSpotifyApp || (!active && !resumeOnGain))) {
            focused = false;
            audio.abandonAudioFocusRequest(focus);
        }
    }

    private static void focusChanged(int change) {
        switch (change) {
            case AudioManager.AUDIOFOCUS_GAIN:
                focused = true;
                if (resumeOnGain) {
                    resumeOnGain = false;
                    command(PLAY, 0);
                }
                break;
            case AudioManager.AUDIOFOCUS_LOSS:
                focused = false;
                resumeOnGain = false;
                command(PAUSE, 0);
                break;
            case AudioManager.AUDIOFOCUS_LOSS_TRANSIENT:
                // the request stands, and the focus comes back by itself
                resumeOnGain = active;
                command(PAUSE, 0);
                break;
            default: // ducking is the system's
                break;
        }
    }

    // --- the notification and the service ----------------------------------

    private static final Runnable letGo = () -> {
        if (service != null && !active && !login) {
            service.stopForeground(STOP_FOREGROUND_DETACH);
            service.stopSelf();
        }
    };

    private static void holdProcess() {
        main.removeCallbacks(letGo);
        if (active) {
            wake.acquire(PAUSED_KEEP_MS + duration);
        } else if (wake.isHeld()) {
            wake.release();
        }
        if (active || login) {
            if (service != null) {
                service.showForeground();
                return;
            }
            try {
                app.startForegroundService(new Intent(app, PlaybackService.class));
            } catch (RuntimeException refused) {
                // from the background android may refuse; the music still plays
                Log.w(TAG, "no foreground service: " + refused);
            }
            return;
        }
        if (service == null) {
            return;
        }
        if (!hasSong) {
            service.stopForeground(STOP_FOREGROUND_REMOVE);
            service.stopSelf();
            return;
        }
        service.showForeground();
        main.postDelayed(letGo, PAUSED_KEEP_MS);
    }

    private static void publishMetadata() {
        final MediaMetadata.Builder data = new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE, title)
                .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
                .putString(MediaMetadata.METADATA_KEY_ALBUM, album)
                .putLong(MediaMetadata.METADATA_KEY_DURATION, duration);
        if (cover != null) {
            data.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, cover);
        }
        session.setMetadata(data.build());
    }

    private static PendingIntent openApp() {
        return PendingIntent.getActivity(app, 0, app.getPackageManager().getLaunchIntentForPackage(app.getPackageName()),
                PendingIntent.FLAG_IMMUTABLE);
    }

    private static Notification.Action action(int icon, String label, int what) {
        final Intent intent = new Intent(app, PlaybackService.class).putExtra("command", what);
        return new Notification.Action.Builder(Icon.createWithResource(app, icon), label,
                PendingIntent.getService(app, what, intent, PendingIntent.FLAG_IMMUTABLE)).build();
    }

    private Notification notification() {
        final Notification.Builder builder = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_notification)
                .setContentIntent(openApp())
                .setOnlyAlertOnce(true)
                .setVisibility(Notification.VISIBILITY_PUBLIC);
        if (!hasSong) {
            return builder.setContentTitle("Waiting for the Spotify login").build();
        }
        return builder.setContentTitle(title).setContentText(artist).setLargeIcon(cover)
                .setCategory(Notification.CATEGORY_TRANSPORT)
                .addAction(action(android.R.drawable.ic_media_previous, "Previous", PREVIOUS))
                .addAction(active ? action(android.R.drawable.ic_media_pause, "Pause", TOGGLE)
                                  : action(android.R.drawable.ic_media_play, "Play", TOGGLE))
                .addAction(action(android.R.drawable.ic_media_next, "Next", NEXT))
                .setStyle(new Notification.MediaStyle().setMediaSession(session.getSessionToken())
                        .setShowActionsInCompactView(0, 1, 2))
                .build();
    }

    private void showForeground() {
        try {
            startForeground(NOTIFICATION, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        } catch (RuntimeException refused) {
            Log.w(TAG, "not in the foreground: " + refused);
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (session == null) { // the process was started for this alone: there is no player
            stopSelf();
            return START_NOT_STICKY;
        }
        service = this;
        // always, and first: started as a foreground service, it has seconds to become one
        showForeground();
        final int what = intent == null ? -1 : intent.getIntExtra("command", -1);
        if (what >= 0) {
            command(what, 0);
        }
        return START_NOT_STICKY;
    }

    /** swiped away from the recent apps: qt ends with its activity */
    @Override public void onTaskRemoved(Intent root) {
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override public void onDestroy() {
        service = null;
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) {
        return null;
    }
}
