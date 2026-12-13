package dev.quentino.swift;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Hands a downloaded apk to android, which asks the person and checks that it
 * is signed as the installed app is. Once it is in, android ends the app; only
 * an install that did not happen is reported back (Updater).
 */
public class UpdateInstaller extends BroadcastReceiver {
    private static final String TAG = "swift-update";
    private static boolean asked;

    static native void ended(boolean declined);

    static void install(Context context, String path) {
        asked = true;
        final Context app = context.getApplicationContext();
        new Thread(() -> {
            final PackageInstaller installer = app.getPackageManager().getPackageInstaller();
            int id = -1;
            try {
                // one the person walked away from would hold on to its copy
                for (PackageInstaller.SessionInfo old : installer.getMySessions()) {
                    installer.abandonSession(old.getSessionId());
                }
                final File apk = new File(path);
                final PackageInstaller.SessionParams params =
                        new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
                params.setAppPackageName(app.getPackageName());
                params.setSize(apk.length());
                id = installer.createSession(params);
                try (PackageInstaller.Session session = installer.openSession(id)) {
                    try (InputStream in = new FileInputStream(apk);
                         OutputStream out = session.openWrite("swift.apk", 0, apk.length())) {
                        final byte[] buffer = new byte[1 << 16];
                        for (int read; (read = in.read(buffer)) > 0; ) {
                            out.write(buffer, 0, read);
                        }
                        session.fsync(out);
                    }
                    // android adds its answer to the intent, so it has to be mutable
                    final int flags = PendingIntent.FLAG_UPDATE_CURRENT
                            | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
                    session.commit(PendingIntent.getBroadcast(app, id, new Intent(app, UpdateInstaller.class), flags)
                            .getIntentSender());
                }
            } catch (Exception failed) {
                Log.w(TAG, "not installed: " + failed);
                if (id >= 0) {
                    try {
                        installer.abandonSession(id);
                    } catch (RuntimeException gone) {
                        // it ended by itself
                    }
                }
                ended(false);
            }
        }, "swift-update").start();
    }

    @Override public void onReceive(Context context, Intent intent) {
        final int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_SUCCESS || !asked) {
            return; // not asked: a process started for this alone has no player
        }
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            final Intent question = intent.getParcelableExtra(Intent.EXTRA_INTENT);
            try {
                context.startActivity(question.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            } catch (RuntimeException refused) {
                Log.w(TAG, "could not ask: " + refused);
                ended(false);
            }
            return;
        }
        Log.w(TAG, "not installed: " + status + " " + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
        ended(status == PackageInstaller.STATUS_FAILURE_ABORTED);
    }
}
