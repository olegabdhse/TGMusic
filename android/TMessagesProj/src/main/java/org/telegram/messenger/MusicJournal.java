package org.telegram.messenger;

import java.io.File;
import java.io.FileOutputStream;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * TG Check: a journal of the music on the disk (files/music_journal.txt): songs that start, the waiting for their data,
 * the download queues of the data center at that time, the loads that stop and fail. Telegram's own logs are off in a
 * release build and the system log keeps a few minutes; this one tells afterwards why a song hung. Up to 2 MB, then the
 * older half goes.
 */
public class MusicJournal {

    private static final long LIMIT = 2 * 1024 * 1024;
    private static final SimpleDateFormat TIME = new SimpleDateFormat("dd.MM HH:mm:ss.SSS", Locale.US);
    private static final DispatchQueue queue = new DispatchQueue("musicJournal");

    public static void add(String line) {
        final String text = TIME.format(new Date()) + "  " + line + "\n";
        queue.postRunnable(() -> {
            try {
                final File dir = ApplicationLoader.applicationContext.getExternalFilesDir(null);
                if (dir == null) return;
                final File file = new File(dir, "music_journal.txt");
                if (file.length() > LIMIT) {
                    final File old = new File(dir, "music_journal.old.txt");
                    old.delete();
                    file.renameTo(old);
                }
                try (FileOutputStream out = new FileOutputStream(file, true)) {
                    out.write(text.getBytes("UTF-8"));
                }
            } catch (Throwable ignore) {
            }
        });
    }
}
