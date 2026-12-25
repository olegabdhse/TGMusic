package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;

import org.telegram.tgnet.ConnectionsManager;
import org.telegram.tgnet.TLObject;
import org.telegram.tgnet.TLRPC;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.HashMap;
import java.util.Map;

/*
TG Check: the activity map of a contact, as in the desktop app (window_activity.cpp): when they are usually online.
The times the server shows them online are kept on the phone only, 60 days of them; the messages of the chat add to
them, so the map is not empty on the first day and works when the last seen time is hidden.
*/
public class TgActivity {

    private static final int KEEP_DAYS = 60, SHORT_VISIT = 600, MAX_VISIT = 12 * 3600, MESSAGE_MINUTES = 4, PAGES = 8, PAGE_SIZE = 100;

    // when the ones online now came; kept in the settings too: the app may be closed by the system at any moment
    private static final HashMap<Long, Integer> open = new HashMap<>();
    private static boolean restored;

    private static SharedPreferences prefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_activity", Context.MODE_PRIVATE);
    }

    private static File file(long userId) {
        final File folder = new File(ApplicationLoader.getFilesDirFixed(), "tgcheck_activity");
        folder.mkdirs();
        return new File(folder, String.valueOf(userId));
    }

    public static boolean available(TLRPC.User user) {
        return user != null && !user.bot && !UserObject.isDeleted(user) && !UserObject.isService(user.id) && !MessagesController.isSupportUser(user);
    }

    // The visits the app did not see the end of (it was closed): at least a minute each.
    private static void restore() {
        if (restored) return;
        restored = true;
        final SharedPreferences prefs = prefs();
        final Map<String, ?> all = prefs.getAll();
        if (all.isEmpty()) return;
        for (Map.Entry<String, ?> e : all.entrySet()) {
            if (!(e.getValue() instanceof Integer)) continue;
            try {
                final int from = (Integer) e.getValue();
                append(Long.parseLong(e.getKey()), from, from + 60);
            } catch (NumberFormatException ignore) {
            }
        }
        prefs.edit().clear().apply();
    }

    private static void append(long userId, int from, int till) {
        if (till <= from) return;
        final int end = Math.min(till, from + MAX_VISIT);
        Utilities.globalQueue.postRunnable(() -> {
            try (DataOutputStream out = new DataOutputStream(new FileOutputStream(file(userId), true))) {
                out.writeInt(from);
                out.writeInt(end);
            } catch (Exception e) {
                FileLog.e(e);
            }
        });
    }

    /** A status that came from the server; on the UI thread. */
    public static void observe(int account, long userId, TLRPC.UserStatus status) {
        if (status == null || userId == 0 || userId == UserConfig.getInstance(account).getClientUserId()) return;
        final TLRPC.User user = MessagesController.getInstance(account).getUser(userId);
        if (user != null && !available(user)) return;
        restore();
        final int now = ConnectionsManager.getInstance(account).getCurrentTime();
        if (status instanceof TLRPC.TL_userStatusOnline && status.expires > now) {
            if (!open.containsKey(userId)) {
                open.put(userId, now);
                prefs().edit().putInt(String.valueOf(userId), now).apply();
            }
            return;
        }
        final int till = status.expires > 0 ? status.expires : 0;
        final int finish = till > 0 ? Math.min(till, now) : now;
        final Integer from = open.remove(userId);
        if (from != null) {
            prefs().edit().remove(String.valueOf(userId)).apply();
            append(userId, from, Math.max(finish, from + 30));
        } else if (till > 0 && now - till < SHORT_VISIT) {
            append(userId, till - 60, till); // online for a moment between the updates
        }
    }

    // ===================================================================== Your own map

    private static int usedFrom, usedAt;
    private static long usedBy;

    /** The app is on the screen: called on each resume and pause. */
    public static void used(boolean active) {
        final long self = UserConfig.getInstance(UserConfig.selectedAccount).getClientUserId();
        final int now = (int) (System.currentTimeMillis() / 1000);
        if (usedFrom != 0 && (!active || usedBy != self)) {
            append(usedBy, usedFrom, Math.max(now, usedFrom + 30));
            usedFrom = 0;
        }
        if (active && self != 0 && usedFrom == 0) {
            usedFrom = now;
            usedBy = self;
        }
    }

    // ===================================================================== The map

    public static class Stats {
        public final float[][] grid = new float[7][24];
        public boolean loading = true;

        void add(int from, int till) {
            final Calendar calendar = Calendar.getInstance();
            int t = from;
            while (t < till) {
                calendar.setTimeInMillis(t * 1000L);
                final int hourEnd = t + 3600 - calendar.get(Calendar.MINUTE) * 60 - calendar.get(Calendar.SECOND);
                final int next = Math.min(till, hourEnd);
                grid[(calendar.get(Calendar.DAY_OF_WEEK) + 5) % 7][calendar.get(Calendar.HOUR_OF_DAY)] += (next - t) / 60f;
                t = Math.max(next, t + 1);
            }
        }

        public float max() {
            float max = 0;
            for (float[] row : grid) for (float value : row) max = Math.max(max, value);
            return max;
        }

        /** The first of the best three hours in a row, -1 while there is too little to tell. */
        public int bestHour() {
            final float[] byHour = new float[24];
            float total = 0;
            for (float[] row : grid) {
                for (int hour = 0; hour < 24; hour++) {
                    byHour[hour] += row[hour];
                    total += row[hour];
                }
            }
            if (total < 30) return -1;
            int best = 0;
            float bestSum = -1;
            for (int hour = 0; hour < 24; hour++) {
                final float sum = byHour[hour] + byHour[(hour + 1) % 24] + byHour[(hour + 2) % 24];
                if (sum > bestSum) {
                    bestSum = sum;
                    best = hour;
                }
            }
            return best;
        }
    }

    public interface Loaded {
        void run(Stats stats);
    }

    /** Gathers the map; the answer comes on the UI thread. */
    public static void load(int account, long userId, Loaded done) {
        restore();
        final int now = ConnectionsManager.getInstance(account).getCurrentTime();
        final boolean self = userId == UserConfig.getInstance(account).getClientUserId();
        final Integer from = self ? (usedFrom != 0 && usedBy == userId ? (Integer) usedFrom : null) : open.get(userId);
        Utilities.globalQueue.postRunnable(() -> {
            final Stats stats = new Stats();
            readInto(stats, userId, now);
            if (from != null) stats.add(from, Math.max(now, from + 30));
            if (self) {
                finish(stats, done);
            } else {
                loadPage(account, userId, 0, 0, stats, done);
            }
        });
    }

    private static void finish(Stats stats, Loaded done) {
        AndroidUtilities.runOnUIThread(() -> {
            stats.loading = false;
            done.run(stats);
        });
    }

    private static void readInto(Stats stats, long userId, int now) {
        final File file = file(userId);
        if (!file.exists()) return;
        final int oldest = now - KEEP_DAYS * 86400;
        final ArrayList<int[]> kept = new ArrayList<>();
        int dropped = 0;
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(file)))) {
            for (long left = file.length() / 8; left > 0; left--) {
                final int from = in.readInt(), till = in.readInt();
                if (till < oldest) {
                    dropped++;
                    continue;
                }
                kept.add(new int[] { from, till });
                stats.add(from, till);
            }
        } catch (Exception e) {
            FileLog.e(e);
            return;
        }
        if (dropped <= 200) return;
        // the old ones are written out of the file now and then
        try (DataOutputStream out = new DataOutputStream(new java.io.BufferedOutputStream(new FileOutputStream(file)))) {
            for (int[] interval : kept) {
                out.writeInt(interval[0]);
                out.writeInt(interval[1]);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    // The messages of the contact: a few minutes online each.
    private static void loadPage(int account, long userId, int offset, int page, Stats stats, Loaded done) {
        final TLRPC.TL_messages_getHistory req = new TLRPC.TL_messages_getHistory();
        req.peer = MessagesController.getInstance(account).getInputPeer(userId);
        req.offset_id = offset;
        req.limit = PAGE_SIZE;
        ConnectionsManager.getInstance(account).sendRequest(req, (TLObject response, TLRPC.TL_error error) -> {
            int last = 0, count = 0;
            if (response instanceof TLRPC.messages_Messages) {
                for (TLRPC.Message message : ((TLRPC.messages_Messages) response).messages) {
                    last = message.id;
                    count++;
                    if (message.out || message instanceof TLRPC.TL_messageService || message instanceof TLRPC.TL_messageEmpty) continue;
                    stats.add(message.date - MESSAGE_MINUTES * 30, message.date + MESSAGE_MINUTES * 30);
                }
            }
            if (count >= PAGE_SIZE && page + 1 < PAGES && last > 0) {
                loadPage(account, userId, last, page + 1, stats, done);
            } else {
                finish(stats, done);
            }
        });
    }
}
