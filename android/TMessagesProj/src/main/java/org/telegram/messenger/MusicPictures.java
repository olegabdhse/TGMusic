package org.telegram.messenger;

import android.graphics.Bitmap;

import org.telegram.tgnet.TLRPC;

import java.io.File;
import java.io.FileOutputStream;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;

/*
TGMusic: the pictures of the songs that no search knows a cover for, kept on the phone by the name of the song. What the
player shows (the picture another app gives with its song, the one inside a Telegram file) is shown by the lists too, also
after a restart, when only the name of the song is left.
*/
class MusicPictures {

    private static final int SIDE = 320, MAX = 1500;
    private static final HashSet<String> files = new HashSet<>();
    private static final HashMap<String, Long> asked = new HashMap<>(); // UI thread
    private static boolean read;

    private static File dir() {
        return new File(ApplicationLoader.applicationContext.getFilesDir(), "tgcheck_covers");
    }

    private static String nameOf(String key) {
        return Utilities.MD5(key) + ".jpg";
    }

    /** The path of the picture of the song, null when there is none. */
    static String find(String key) {
        if (key == null || key.length() < 2) return null;
        final String name = nameOf(key);
        synchronized (files) {
            if (!read) {
                read = true;
                final String[] list = dir().list();
                if (list != null) for (String file : list) if (file.endsWith(".jpg")) files.add(file);
            }
            return files.contains(name) ? new File(dir(), name).getAbsolutePath() : null;
        }
    }

    /** Keeps the picture; done: on the UI thread, once it can be shown. */
    static void keep(String key, Bitmap bitmap, Runnable done) {
        if (key == null || key.length() < 2 || bitmap == null || bitmap.isRecycled()) return;
        if (find(key) != null) {
            AndroidUtilities.runOnUIThread(done);
            return;
        }
        Utilities.globalQueue.postRunnable(() -> {
            try {
                write(key, bitmap);
                AndroidUtilities.runOnUIThread(done);
            } catch (Throwable e) {
                FileLog.e(e);
            }
        });
    }

    private static void write(String key, Bitmap bitmap) throws Exception {
        final int side = Math.max(bitmap.getWidth(), bitmap.getHeight());
        if (side < 32) return;
        Bitmap small = bitmap;
        if (side > SIDE) {
            small = Bitmap.createScaledBitmap(bitmap, Math.max(1, bitmap.getWidth() * SIDE / side), Math.max(1, bitmap.getHeight() * SIDE / side), true);
        }
        final File dir = dir();
        dir.mkdirs();
        final String name = nameOf(key);
        final File part = new File(dir, name + ".part"), file = new File(dir, name);
        try (FileOutputStream out = new FileOutputStream(part)) {
            small.compress(Bitmap.CompressFormat.JPEG, 87, out);
        }
        if (!part.renameTo(file)) return;
        synchronized (files) {
            files.add(name);
            if (files.size() <= MAX) return;
        }
        final File[] all = dir.listFiles();
        if (all == null) return;
        Arrays.sort(all, (a, b) -> Long.compare(a.lastModified(), b.lastModified()));
        for (int i = 0; i < all.length - MAX + 100; i++) { // the oldest go
            if (all[i].delete()) synchronized (files) {
                files.remove(all[i].getName());
            }
        }
    }

    /** The picture inside the Telegram file of the song: kept as soon as a list or the player has loaded it. */
    static void keepOf(String key, MessageObject message, Runnable done) {
        final TLRPC.Document document = message != null ? message.getDocument() : null;
        if (document == null || key == null || key.length() < 2) return;
        final TLRPC.PhotoSize thumb = FileLoader.getClosestPhotoSizeWithSize(document.thumbs, SIDE);
        if (!(thumb instanceof TLRPC.TL_photoSize) && !(thumb instanceof TLRPC.TL_photoSizeProgressive)) return;
        final long now = android.os.SystemClock.elapsedRealtime();
        final Long last = asked.get(key);
        if (last != null && now - last < 5000) return;
        asked.put(key, now);
        final int account = message.currentAccount;
        Utilities.globalQueue.postRunnable(() -> {
            try {
                final File file = FileLoader.getInstance(account).getPathToAttach(thumb, true);
                if (file == null || !file.exists()) return; // not loaded yet: asked again when the song is drawn next time
                final Bitmap bitmap = android.graphics.BitmapFactory.decodeFile(file.getAbsolutePath());
                if (bitmap == null) return;
                write(key, bitmap);
                AndroidUtilities.runOnUIThread(done);
            } catch (Throwable e) {
                FileLog.e(e);
            }
        });
    }
}
