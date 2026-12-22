package dev.quentino.swift;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;

import com.spotify.android.appremote.api.ConnectionParams;
import com.spotify.android.appremote.api.Connector;
import com.spotify.android.appremote.api.SpotifyAppRemote;
import com.spotify.protocol.client.Subscription;
import com.spotify.protocol.types.Artist;
import com.spotify.protocol.types.PlayerState;
import com.spotify.protocol.types.Track;

import java.security.MessageDigest;

/// the official spotify app, steered through spotify's app remote sdk, for
/// accounts spotify gives librespot no keys for (SpotifyAppCore)
final class SpotifyApp {
    private SpotifyApp() {}

    static native void connectionChanged(boolean connected, String problem);
    static native void stateChanged(String uri, String name, String[] artists, String[] artistUris, String album,
                                    String albumUri, String image, long durationMs, long positionMs, boolean paused);

    private static final Handler main = new Handler(Looper.getMainLooper());
    private static SpotifyAppRemote remote;
    private static Subscription<PlayerState> states;

    static boolean installed(Context context) {
        return SpotifyAppRemote.isSpotifyInstalled(context);
    }

    static void connect(Context context, String clientId, String redirectUri) {
        main.post(() -> {
            ConnectionParams params = new ConnectionParams.Builder(clientId)
                    .setRedirectUri(redirectUri)
                    .showAuthView(true)
                    .build();
            SpotifyAppRemote.connect(lettingItAsk(context), params, new Connector.ConnectionListener() {
                @Override
                public void onConnected(SpotifyAppRemote connected) {
                    remote = connected;
                    // swift's queue decides what follows
                    remote.getPlayerApi().setRepeat(0);
                    states = remote.getPlayerApi().subscribeToPlayerState();
                    states.setEventCallback(SpotifyApp::report);
                    states.setErrorCallback(error -> connectionChanged(false, describe(error)));
                    connectionChanged(true, "");
                }

                @Override
                public void onFailure(Throwable error) {
                    remote = null;
                    connectionChanged(false, describe(error));
                }
            });
        });
    }

    /// the spotify app asks for the person's yes in a window of its own. since
    /// android 14 it gets to open one from the background only if the app that
    /// binds it says so, which the sdk (0.8.0, from 2023) does not: android
    /// blocked the window, and all that came back was UserNotAuthorizedException
    private static Context lettingItAsk(Context context) {
        return new ContextWrapper(context.getApplicationContext()) {
            @Override
            public Context getApplicationContext() {
                return this; // the one the sdk binds with
            }

            @Override
            public boolean bindService(Intent service, ServiceConnection connection, int flags) {
                return super.bindService(service, connection,
                        Build.VERSION.SDK_INT >= 34 ? flags | Context.BIND_ALLOW_ACTIVITY_STARTS : flags);
            }
        };
    }

    static void disconnect() {
        main.post(() -> {
            if (states != null) {
                states.cancel();
                states = null;
            }
            if (remote != null) {
                SpotifyAppRemote.disconnect(remote);
                remote = null;
            }
        });
    }

    static void play(String uri) {
        main.post(() -> {
            if (remote != null) {
                remote.getPlayerApi().play(uri).setErrorCallback(error -> connectionChanged(remote != null && remote.isConnected(), describe(error)));
            }
        });
    }

    static void pause() {
        main.post(() -> { if (remote != null) remote.getPlayerApi().pause(); });
    }

    static void resume() {
        main.post(() -> { if (remote != null) remote.getPlayerApi().resume(); });
    }

    static void seek(long positionMs) {
        main.post(() -> { if (remote != null) remote.getPlayerApi().seekTo(positionMs); });
    }

    static void skip(boolean forward) {
        main.post(() -> {
            if (remote != null) {
                if (forward) remote.getPlayerApi().skipNext();
                else remote.getPlayerApi().skipPrevious();
            }
        });
    }

    /// the sha-1 of the certificate this app is signed with, as spotify's
    /// developer dashboard asks for it: AB:CD:...
    @SuppressWarnings("deprecation")
    static String fingerprint(Context context) {
        try {
            PackageManager packages = context.getPackageManager();
            Signature[] signatures;
            if (android.os.Build.VERSION.SDK_INT >= 28) {
                PackageInfo info = packages.getPackageInfo(context.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
                signatures = info.signingInfo.getApkContentsSigners();
            } else {
                signatures = packages.getPackageInfo(context.getPackageName(), PackageManager.GET_SIGNATURES).signatures;
            }
            byte[] digest = MessageDigest.getInstance("SHA-1").digest(signatures[0].toByteArray());
            StringBuilder text = new StringBuilder();
            for (byte b : digest) {
                if (text.length() > 0) text.append(':');
                text.append(String.format("%02X", b));
            }
            return text.toString();
        } catch (Exception error) {
            return "";
        }
    }

    private static void report(PlayerState state) {
        Track track = state.track;
        if (track == null) {
            stateChanged("", "", new String[0], new String[0], "", "", "", 0, state.playbackPosition, state.isPaused);
            return;
        }
        int count = track.artists != null ? track.artists.size() : 0;
        String[] names = new String[count];
        String[] uris = new String[count];
        for (int i = 0; i < count; ++i) {
            Artist artist = track.artists.get(i);
            names[i] = artist.name != null ? artist.name : "";
            uris[i] = artist.uri != null ? artist.uri : "";
        }
        stateChanged(text(track.uri), text(track.name), names, uris, track.album != null ? text(track.album.name) : "",
                     track.album != null ? text(track.album.uri) : "", track.imageUri != null ? text(track.imageUri.raw) : "",
                     track.duration, state.playbackPosition, state.isPaused);
    }

    private static String text(String value) {
        return value != null ? value : "";
    }

    private static String describe(Throwable error) {
        String message = error.getMessage();
        return error.getClass().getSimpleName() + (message != null && !message.isEmpty() ? ": " + message : "");
    }
}
