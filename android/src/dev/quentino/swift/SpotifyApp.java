package dev.quentino.swift;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import com.spotify.android.appremote.api.ConnectionParams;
import com.spotify.android.appremote.api.Connector;
import com.spotify.android.appremote.api.SpotifyAppRemote;
import com.spotify.android.appremote.api.error.NotLoggedInException;
import com.spotify.android.appremote.api.error.UserNotAuthorizedException;
import com.spotify.protocol.client.Subscription;
import com.spotify.protocol.types.Artist;
import com.spotify.protocol.types.PlayerState;
import com.spotify.protocol.types.Track;

import java.security.MessageDigest;

/// the official spotify app, steered through spotify's app remote sdk, for
/// accounts spotify gives librespot no keys for (SpotifyAppCore)
final class SpotifyApp {
    private SpotifyApp() {}

    static native void connectionChanged(boolean connected, String problem, boolean refused);
    static native void stateChanged(String uri, String name, String[] artists, String[] artistUris, String album,
                                    String albumUri, String image, long durationMs, long positionMs, boolean paused);

    private static final String TAG = "swift.spotifyapp";
    /// tells the answer of the spotify app's page from other activities' answers
    private static final int PAGE = 1138;

    private static final Handler main = new Handler(Looper.getMainLooper());
    private static SpotifyAppRemote remote;
    private static Subscription<PlayerState> states;
    /// connects again once the page said yes; null while it is not open
    private static Runnable afterYes;

    static boolean installed(Context context) {
        return SpotifyAppRemote.isSpotifyInstalled(context);
    }

    static void connect(Context context, String clientId, String redirectUri) {
        main.post(() -> connect(context, clientId, redirectUri, true));
    }

    private static void connect(Context context, String clientId, String redirectUri, boolean mayAsk) {
        ConnectionParams params = new ConnectionParams.Builder(clientId)
                .setRedirectUri(redirectUri)
                .showAuthView(false) // ask() does it, and learns why not
                .build();
        SpotifyAppRemote.connect(context, params, new Connector.ConnectionListener() {
            @Override
            public void onConnected(SpotifyAppRemote connected) {
                remote = connected;
                // swift's queue decides what follows
                remote.getPlayerApi().setRepeat(0);
                states = remote.getPlayerApi().subscribeToPlayerState();
                states.setEventCallback(SpotifyApp::report);
                states.setErrorCallback(error -> connectionChanged(false, describe(error), false));
                connectionChanged(true, "", false);
            }

            @Override
            public void onFailure(Throwable error) {
                remote = null;
                boolean refused = error instanceof UserNotAuthorizedException || error instanceof NotLoggedInException;
                if (!refused || !mayAsk || !ask(context, clientId, redirectUri)) {
                    connectionChanged(false, describe(error), refused);
                }
            }
        });
    }

    /// opens the spotify app's page that asks the person whether swift may
    /// steer it, the way spotify's auth library does. the sdk can have the app
    /// open one by itself (showAuthView), but that never came up on a phone
    /// with android 16, and all it says then is "not authorized". false where
    /// nobody can be asked
    private static boolean ask(Context context, String clientId, String redirectUri) {
        // behind other apps android opens no page, and never says so
        if (!(context instanceof Activity) || !((Activity) context).hasWindowFocus()) {
            return false;
        }
        Intent page = new Intent("com.spotify.sso.action.START_AUTH_FLOW")
                .setPackage("com.spotify.music")
                .putExtra("VERSION", 1)
                .putExtra("CLIENT_ID", clientId)
                .putExtra("REDIRECT_URI", redirectUri)
                .putExtra("RESPONSE_TYPE", "code")
                .putExtra("SCOPES", new String[] {"app-remote-control"});
        try {
            ((Activity) context).startActivityForResult(page, PAGE);
        } catch (ActivityNotFoundException none) {
            return false;
        }
        Log.i(TAG, "asking on the spotify app's page");
        afterYes = () -> connect(context, clientId, redirectUri, false);
        return true;
    }

    /// what the page came back with, from SwiftActivity
    static void answered(int request, int result, Intent answer) {
        if (request != PAGE || afterYes == null) {
            return;
        }
        Runnable connect = afterYes;
        afterYes = null;
        if (result == Activity.RESULT_OK) {
            // the code that came along is for a server to redeem: the yes is
            // kept by spotify
            Log.i(TAG, "the page said yes");
            connect.run();
            return;
        }
        String reason = answer != null ? answer.getStringExtra("ERROR") : null;
        String detail = answer != null ? answer.getStringExtra("ERROR_DESCRIPTION") : null;
        if (reason != null && detail != null) {
            // what spotify's server said. an address in it can carry a login, so
            // only its host is passed on
            reason += ": " + detail.replaceAll("(\\w+://[^/?#\\s]+)\\S*", "$1");
        }
        connectionChanged(false, reason != null ? reason : "its page was closed without a yes", true);
    }

    static void disconnect() {
        main.post(() -> {
            afterYes = null;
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
                remote.getPlayerApi().play(uri).setErrorCallback(error -> connectionChanged(remote != null && remote.isConnected(), describe(error), false));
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
