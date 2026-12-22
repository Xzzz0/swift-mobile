package dev.quentino.swift;

import android.content.Intent;
import android.media.AudioManager;
import android.os.Bundle;
import android.view.KeyEvent;

import org.qtproject.qt.android.bindings.QtActivity;

public class SwiftActivity extends QtActivity {
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        // the volume keys turn the music, also while none plays
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
    }

    /** a headset's buttons come here first while the app is in front, and qt keeps them to itself */
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        return PlaybackService.mediaKey(event) || super.dispatchKeyEvent(event);
    }

    @Override protected void onActivityResult(int request, int result, Intent answer) {
        super.onActivityResult(request, result, answer);
        SpotifyApp.answered(request, result, answer);
    }
}
