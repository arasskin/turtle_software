package dev.drawdo.filepicker;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicLong;

/** One instance per Activity. Forward onActivityResult and call close in onDestroy. */
public final class FilePicker {
    private final WeakReference<Activity> activity;
    private final int requestCode;
    private final AtomicLong pending = new AtomicLong();
    private volatile boolean closed;
    private native void install();
    private native void uninstall();
    private native boolean complete(long id, int status, byte[] path, byte[] name,
                                    byte[] mime, long size, byte[] error);

    public FilePicker(Activity activity, int requestCode) {
        if (requestCode < 0 || requestCode > 65535)
            throw new IllegalArgumentException("Use a free 16-bit activity request code");
        this.activity = new WeakReference<>(activity);
        this.requestCode = requestCode;
        install();
    }
    private static byte[] utf8(String s) {
        return s == null ? null : s.getBytes(StandardCharsets.UTF_8);
    }
    private void finish(long id, int status, File file, String name, String mime, String error) {
        boolean handedOff = false;
        if (pending.compareAndSet(id, 0))
            handedOff = complete(id, status, utf8(file == null ? null : file.getAbsolutePath()),
                utf8(name), utf8(mime), file == null ? 0 : file.length(), utf8(error));
        if (!handedOff && file != null)
            file.delete();
    }
    /** Called by C; the actual presentation runs on the UI thread. */
    public boolean open(long id, int kind) {
        Activity a = activity.get();
        if (closed || a == null || a.isFinishing() || !pending.compareAndSet(0, id))
            return false;
        a.runOnUiThread(() -> {
            if (closed || a.isFinishing() || a.isDestroyed()) {
                finish(id, 2, null, null, null, null);
                return;
            }
            String type = kind == 1 ? "image/*" : "*/*";
            // Try the platform photo picker, including system backports. No AndroidX required.
            if (kind == 1) {
                try {
                    a.startActivityForResult(new Intent("android.provider.action.PICK_IMAGES")
                        .setType(type), requestCode);
                    return;
                } catch (android.content.ActivityNotFoundException unavailable) {
                    // Older devices use the system file browser, filtered to pictures.
                } catch (RuntimeException error) {
                    finish(id, 3, null, null, null, error.toString());
                    return;
                }
            }
            try {
                a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE).setType(type)
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), requestCode);
            } catch (RuntimeException error) {
                finish(id, 3, null, null, null, error.toString());
            }
        });
        return true;
    }
    public boolean onActivityResult(int code, int result, Intent data) {
        if (code != requestCode)
            return false;
        long id = pending.get();
        if (id == 0)
            return true;
        if (result != Activity.RESULT_OK) {
            finish(id, 2, null, null, null, null);
            return true;
        }
        Activity a = activity.get();
        Uri uri = data == null ? null : data.getData();
        if (a == null || uri == null) {
            finish(id, 3, null, null, null, "Picker returned no file");
            return true;
        }
        android.content.Context context = a.getApplicationContext();
        // Providers (including cloud storage) can block. Never copy on the UI/app thread.
        new Thread(() -> {
            File local = null;
            try {
                String name = "file";
                try (Cursor cursor = context.getContentResolver().query(uri,
                        new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                    if (cursor != null && cursor.moveToFirst() && !cursor.isNull(0))
                        name = cursor.getString(0);
                } catch (RuntimeException missingMetadata) {
                    // A provider can supply readable content without a display name.
                }
                String mime = context.getContentResolver().getType(uri);
                local = File.createTempFile("drawdo-pick-", ".tmp", context.getCacheDir());
                try (InputStream input = context.getContentResolver().openInputStream(uri);
                     FileOutputStream output = new FileOutputStream(local)) {
                    if (input == null)
                        throw new java.io.IOException("Provider returned no stream");
                    byte[] buffer = new byte[64 * 1024];
                    int n;
                    while ((n = input.read(buffer)) != -1) {
                        if (closed || pending.get() != id)
                            throw new java.io.IOException("Selection cancelled");
                        output.write(buffer, 0, n);
                    }
                }
                finish(id, 1, local, name, mime, null);
            } catch (Exception error) {
                if (local != null)
                    local.delete();
                finish(id, 3, null, null, null, error.toString());
            }
        }, "file-picker-copy").start();
        return true;
    }
    public void close() {
        closed = true;
        long id = pending.get();
        if (id != 0)
            finish(id, 2, null, null, null, null);
        uninstall();
        activity.clear();
    }
}
