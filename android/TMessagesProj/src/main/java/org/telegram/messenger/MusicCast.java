package org.telegram.messenger;

import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.ComponentName;
import android.content.Context;
import android.content.BroadcastReceiver;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioManager;
import android.content.SharedPreferences;
import android.os.Build;
import android.os.SystemClock;
import android.text.TextUtils;
import android.widget.Toast;

import androidx.core.app.NotificationCompat;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.tgnet.ConnectionsManager;
import org.telegram.tgnet.TLObject;
import org.telegram.tgnet.TLRPC;
import org.telegram.tgnet.tl.TL_update;
import org.telegram.ui.ActionBar.AlertDialog;
import org.telegram.ui.LaunchActivity;

import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashSet;
import java.util.Locale;

/**
 * "Слушать на устройстве": two copies of TGMusic signed in to the same account find each other, one plays and the other is its
 * remote (as Spotify Connect). No server: every command is a hidden scheduled message in Saved Messages (they reach all
 * sessions at once, never notify and never show), the sender deletes it a few seconds later.
 * The protocol is shared with the desktop port: D:\TGCheck\notes\cast-protocol.md. Everything runs on the UI thread.
 */
public class MusicCast implements NotificationCenter.NotificationCenterDelegate {

    public static final String PREFIX = "TGMCAST1 ";
    public static final String ACTION_ACCEPT = "com.tgcheck.android.cast.accept";
    public static final String ACTION_DECLINE = "com.tgcheck.android.cast.decline";
    public static final int IDLE = 0, REMOTE = 1, HOST = 2;

    private static final int MAX_TEXT = 4096, SCHEDULE_SECONDS = 300 * 86400, MAX_SKEW = 60, PER_REQUEST = 100, SEEN_MAX = 500;
    private static final long DELETE_AFTER_MS = 20_000, SEARCH_MS = 2000, NOBODY_MS = 3000, ANSWER_MS = 60_000, PROMPT_MS = 60_000,
            HEARTBEAT_MS = 60_000, HEARTBEAT_PLAYING_MS = 30_000, LOST_MS = 150_000, STATE_DELAY_MS = 700, START_LIMIT_MS = 20_000, OWN_PAUSE_MS = 2500, BUSY_MS = 8000, SILENT_MS = 5000;
    private static final String CHANNEL = "tgcheck_cast";
    private static final int NOTIFICATION_ID = 0x7c457;

    public interface Listener {
        void onCastChanged();
    }

    /** A device that answered "who is open?". */
    public static class Device {
        public String id, name, platform;
        public String nowArtist, nowTitle; // null: nothing plays there
        public boolean playing;
    }

    /** A song of the queue of the host, as the remote sees it. */
    public static class Song {
        public String artist = "", title = "";
        public int duration;
        public String cover; // v2.0: the cover the host shows for it (an address), when it knows one
        private MusicHub.Track track;

        /** The song for the cover search by performer and title (one per song, so it is looked for once). */
        public MusicHub.Track track() {
            if (track == null) {
                track = new MusicHub.Track();
                track.artist = artist;
                track.title = title;
                track.duration = duration;
                if (cover != null) track.coverBig = cover;
            }
            return track;
        }
    }

    private static MusicCast instance;

    public static MusicCast getInstance() {
        if (instance == null) instance = new MusicCast();
        return instance;
    }

    private final SharedPreferences prefs;
    private final String deviceId;
    private int sequence;
    private final LinkedHashSet<String> seen = new LinkedHashSet<>();
    private final ArrayList<Listener> listeners = new ArrayList<>();

    // the link
    private int role = IDLE;
    private int linkAccount;
    private String peerId, peerName;

    // looking for devices
    public final ArrayList<Device> devices = new ArrayList<>();
    private boolean searching;
    private long searchStarted;

    // a cast sent and not answered yet
    private String waitingId, waitingName;
    private int waitingAccount;

    // a cast that came here and waits for the user
    private JSONObject incoming;
    private int incomingAccount;
    private AlertDialog incomingDialog;

    // remote: what the host plays
    public final ArrayList<Song> remoteQueue = new ArrayList<>();

    // v1.4: the controlling device (the remote) owns "Для вас" of the link. It keeps its own and sends it in "cast" and
    // in "fy" when it changes; the host shows that one while linked and keeps it as its own after the link ends.
    private ArrayList<MusicHub.Track> hostForYou; // on the host: the list of the remote (null: none came)
    private String sentForYouKey, castForYouKey;
    private MusicHub forYouHub;
    private String recordedKey; // on the remote: the song of the host last added to our history
    private final MusicHub.Listener forYouWatch = () -> {
        if (role == REMOTE && forYouHub != null && !forYouKey(forYouHub.forYou).equals(sentForYouKey)) {
            // v1.6: only the final list goes, 2 s after its last change (a swap changes it tile by tile)
            AndroidUtilities.cancelRunOnUIThread(this.forYouSoon);
            AndroidUtilities.runOnUIThread(this.forYouSoon, FOR_YOU_DEBOUNCE_MS);
        }
    };
    private final Runnable forYouSoon = () -> {
        if (role == REMOTE && forYouHub != null && !forYouKey(forYouHub.forYou).equals(sentForYouKey)) sendForYou();
    };
    private static final long FOR_YOU_DEBOUNCE_MS = 2000, FOR_YOU_RESEND_MS = 5000;
    private long forYouResentAt;
    private ArrayList<MusicHub.Track> hostForYouTarget; // host: the last list the remote sent (what must be shown)

    /**
     * v1.6 "fyk": a short key of a "For you" list, the same on every app: the first 8 hex digits of MD5 of the UTF-8
     * text of the songs as they go in "fy", one line each, lower(a) + "|" + lower(ti), joined by LF (none at the end).
     */
    static String forYouListKey(ArrayList<MusicHub.Track> list) {
        final JSONArray fy = forYouSongs(list); // the songs as they go in "fy" (or came in it)
        final StringBuilder b = new StringBuilder();
        for (int k = 0; k < fy.length(); k++) {
            if (k > 0) b.append('\n');
            final JSONObject t = fy.optJSONObject(k);
            b.append(t != null ? t.optString("a", "").toLowerCase(Locale.ROOT) : "").append('|')
                    .append(t != null ? t.optString("ti", "").toLowerCase(Locale.ROOT) : "");
        }
        try {
            final byte[] digest = java.security.MessageDigest.getInstance("MD5").digest(b.toString().getBytes("UTF-8"));
            final StringBuilder hex = new StringBuilder();
            for (int k = 0; k < 4; k++) hex.append(String.format(Locale.US, "%02x", digest[k] & 0xff));
            return hex.toString();
        } catch (Exception e) {
            return "";
        }
    }

    /** The "For you" to show: the remote's while this device is its host, else our own. */
    public ArrayList<MusicHub.Track> forYou(MusicHub hub) {
        return role == HOST && hostForYou != null && !hostForYou.isEmpty() ? hostForYou : hub.forYou;
    }

    public boolean isForYouShared() {
        return role == HOST && hostForYou != null && !hostForYou.isEmpty();
    }

    private static JSONArray forYouSongs(ArrayList<MusicHub.Track> list) {
        final JSONArray fy = new JSONArray();
        for (int k = 0; k < Math.min(FOR_YOU_MAX, list.size()); k++) fy.put(songOf(list.get(k)));
        return fy;
    }

    private static ArrayList<MusicHub.Track> forYouFrom(JSONArray fy) {
        final ArrayList<MusicHub.Track> list = new ArrayList<>();
        for (int k = 0; k < fy.length() && list.size() < FOR_YOU_MAX; k++) {
            final JSONObject s = fy.optJSONObject(k);
            if (s == null) continue;
            final MusicHub.Track t = new MusicHub.Track();
            t.artist = s.optString("a", "");
            t.title = s.optString("ti", "");
            t.duration = s.optInt("d");
            if (t.artist.length() + t.title.length() > 0) list.add(t);
        }
        return list;
    }

    /**
     * Host: the "For you" of the remote. The shown list starts as our own and changes to the new one tile by tile, each
     * tile once its cover is loaded (as the hub's own refresh does), so no tile shows up without its picture.
     */
    private void takeForYou(int account, ArrayList<MusicHub.Track> list) {
        hostForYouTarget = list;
        journal("fy got " + list.size() + " key " + forYouListKey(list));
        if (list.isEmpty()) return; // an empty one: our own stays shown
        final MusicHub hub = MusicHub.getInstance(account);
        final boolean first = hostForYou == null;
        if (first) hostForYou = new ArrayList<>(hub.forYou);
        hub.swapShelf(hostForYou, list);
        if (first) changed(); // the shown list is this one now (the same songs until the swap goes on)
    }

    /** v1.5: the queue here is not the host's: it is asked for a full state (not more often than every 3 s). */
    private void askSync() {
        if (role != REMOTE || peerId == null) return;
        final long now = SystemClock.elapsedRealtime();
        if (now - syncAskedAt < SYNC_AGAIN_MS) return;
        syncAskedAt = now;
        final JSONObject o = command(linkAccount, "cmd", peerId);
        try {
            o.put("c", "sync");
        } catch (Exception ignore) {
        }
        sendPending(o);
    }

    /** Remote: our "For you" changed while linked: the host gets it. */
    private void sendForYou() {
        if (role != REMOTE || peerId == null || forYouHub == null) return;
        sentForYouKey = forYouKey(forYouHub.forYou);
        journal("fy send " + Math.min(FOR_YOU_MAX, forYouHub.forYou.size()) + " key " + forYouListKey(forYouHub.forYou));
        final JSONObject o = command(linkAccount, "fy", peerId);
        try {
            o.put("fy", forYouSongs(forYouHub.forYou));
        } catch (Exception ignore) {
        }
        sendPending(o);
    }

    // ===================================================================== v1.7: commands are never lost

    // A "cmd" / "fy" of the remote is sent again (the same "s", a fresh "at") every 4 s until a state of the host acks it,
    // for one minute at most. Only the newest "load" (and the newest "fy") waits.
    private static final long RESEND_MS = 4000, RESEND_FOR_MS = 60_000, STUCK_MS = 15_000, CATCH_UP_AGAIN_MS = 5000;
    private final java.util.LinkedHashMap<Long, JSONObject> pendingCmds = new java.util.LinkedHashMap<>();
    private final HashMap<Long, Long> pendingSince = new HashMap<>();
    private final HashMap<Long, Long> pendingLast = new HashMap<>(); // when it went last, and how many times it went
    private final HashMap<Long, Integer> pendingSends = new HashMap<>();
    private long peerAck; // host: the highest "s" of a cmd / fy / cast of the remote applied here

    private void sendPending(JSONObject o) {
        if (role != REMOTE || peerId == null) return;
        final long s = o.optLong("s");
        final String kind = kindOf(o);
        if (kind != null) {
            final Iterator<java.util.Map.Entry<Long, JSONObject>> it = pendingCmds.entrySet().iterator();
            while (it.hasNext()) {
                final JSONObject old = it.next().getValue();
                if (kind.equals(kindOf(old))) {
                    journal("pending " + seqOf(old) + " replaced by s" + s);
                    it.remove();
                }
            }
        }
        pendingCmds.put(s, o);
        pendingSince.put(s, SystemClock.elapsedRealtime());
        pendingLast.put(s, SystemClock.elapsedRealtime());
        pendingSends.put(s, 1);
        journal("pending " + seqOf(o) + (o.has("c") ? " " + o.optString("c") : ""));
        send(linkAccount, o, error -> {}); // its own resend, not the one-time retry
        AndroidUtilities.cancelRunOnUIThread(resendTick);
        AndroidUtilities.runOnUIThread(resendTick, RESEND_MS);
    }

    /** v2.0: commands of one kind replace each other while waiting: the host never gets an old move after a new one. */
    private static String kindOf(JSONObject o) {
        if ("fy".equals(o.optString("t"))) return "fy";
        switch (o.optString("c")) {
            case "load":
            case "jump":
            case "next":
            case "prev":
                return "move";
            case "seek":
                return "seek";
            case "play":
            case "pause":
                return "play";
        }
        return null;
    }

    private final Runnable resendTick = new Runnable() {
        @Override
        public void run() {
            AndroidUtilities.cancelRunOnUIThread(this);
            if (role != REMOTE || peerId == null) {
                pendingCmds.clear();
                pendingSince.clear(); pendingLast.clear(); pendingSends.clear();
                return;
            }
            final long now = SystemClock.elapsedRealtime();
            if (now < floodUntil) { // Telegram asked to wait: nothing goes until then
                AndroidUtilities.runOnUIThread(this, floodUntil - now);
                return;
            }
            final Iterator<java.util.Map.Entry<Long, JSONObject>> it = pendingCmds.entrySet().iterator();
            while (it.hasNext()) {
                final java.util.Map.Entry<Long, JSONObject> e = it.next();
                final Long since = pendingSince.get(e.getKey());
                if (since == null || now - since > RESEND_FOR_MS) {
                    journal("gave up " + seqOf(e.getValue()) + ": no ack in " + RESEND_FOR_MS / 1000 + "s");
                    it.remove();
                    pendingSince.remove(e.getKey()); pendingLast.remove(e.getKey()); pendingSends.remove(e.getKey());
                    continue;
                }
                // 4, 8, 16, then every 30 s: frequent sends make Telegram slow the account down
                final Integer sends = pendingSends.get(e.getKey());
                final Long last = pendingLast.get(e.getKey());
                final int count = sends == null ? 1 : sends;
                if (last != null && now - last < Math.min(RESEND_MS << (count - 1), 30_000L)) continue;
                pendingLast.put(e.getKey(), now);
                pendingSends.put(e.getKey(), count + 1);
                final JSONObject o = e.getValue();
                try {
                    o.put("at", now(linkAccount)); // the same message, fresh: the receiver drops it only by its "s"
                } catch (Exception ignore) {
                }
                journal("resend " + seqOf(o));
                send(linkAccount, o, error -> {});
            }
            if (!pendingCmds.isEmpty()) AndroidUtilities.runOnUIThread(this, RESEND_MS);
        }
    };

    private void onAck(long ack) {
        if (ack <= 0 || pendingCmds.isEmpty()) return;
        final Iterator<java.util.Map.Entry<Long, JSONObject>> it = pendingCmds.entrySet().iterator();
        while (it.hasNext()) {
            final java.util.Map.Entry<Long, JSONObject> e = it.next();
            if (e.getKey() <= ack) {
                journal("acked " + seqOf(e.getValue()));
                pendingSince.remove(e.getKey()); pendingLast.remove(e.getKey()); pendingSends.remove(e.getKey());
                it.remove();
            }
        }
        if (pendingCmds.isEmpty()) AndroidUtilities.cancelRunOnUIThread(resendTick);
    }

    // After a gap (the connection came back, the app came to the front) the scheduled commands that came meanwhile are
    // read from Saved Messages: updates missed while away are not delivered again, and the sender deletes them after 6 s.
    private long catchUpAt;
    private boolean wasConnected = true;

    public void catchUp(String why) {
        if (role == IDLE) return;
        final long now = SystemClock.elapsedRealtime();
        if (now - catchUpAt < CATCH_UP_AGAIN_MS) return;
        catchUpAt = now;
        final int account = linkAccount;
        final TLRPC.TL_messages_getScheduledHistory req = new TLRPC.TL_messages_getScheduledHistory();
        req.peer = new TLRPC.TL_inputPeerSelf();
        req.hash = 0;
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.messages_Messages)) {
                journal("catch-up (" + why + ") failed" + (error != null ? " " + error.code + " " + error.text : ""));
                return;
            }
            final long self = UserConfig.getInstance(account).getClientUserId();
            final ArrayList<TLRPC.Message> messages = new ArrayList<>(((TLRPC.messages_Messages) response).messages);
            java.util.Collections.sort(messages, (a, b) -> Integer.compare(a.id, b.id));
            int fresh = 0;
            for (TLRPC.Message m : messages) {
                if (!isCommand(m, self)) continue;
                final String json = m.message.substring(PREFIX.length());
                try {
                    final JSONObject o = new JSONObject(json);
                    if (seen.contains(o.optString("from") + ":" + o.optLong("s"))) continue;
                } catch (Exception e) {
                    continue;
                }
                fresh++;
                receive(account, json);
            }
            journal("catch-up (" + why + "): " + fresh);
            if (role == HOST) scheduleState(); // a fresh state at once: the remote may have missed ours too
        }));
    }


    private static String forYouKey(ArrayList<MusicHub.Track> list) {
        final StringBuilder b = new StringBuilder();
        for (int k = 0; k < Math.min(FOR_YOU_MAX, list.size()); k++) b.append(list.get(k).key()).append(';');
        return b.toString();
    }

    private static final int FOR_YOU_MAX = 4;
    private int remoteIndex, remoteDuration;
    // v1.5: the song the host says plays ("now"), the key of the queue held here ("qk"), the last state applied
    private Song remoteNow;
    private boolean remoteNowKnown;
    private String remoteQk;
    private long lastStateSeq = -1, syncAskedAt;
    private static final long SYNC_AGAIN_MS = 3000;
    private long remotePosMs;
    private boolean remoteLiked;
    private boolean remotePlaying;
    private long remoteAt; // the "at" of the last state, server seconds
    private long becameRemoteAt;

    // host: what was told to the remote
    private String sentQueueKey;
    private int sentOffset, sentCount;
    private boolean hostStarting;
    private long hostStartedAt;
    private MessageObject pauseWhenStarts;

    private MusicCast() {
        prefs = ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_cast", Context.MODE_PRIVATE);
        String id = prefs.getString("id", null);
        if (id == null || id.length() != 8) {
            id = String.format(Locale.US, "%08x", new SecureRandom().nextInt());
            prefs.edit().putString("id", id).apply();
        }
        deviceId = id;
        sequence = prefs.getInt("seq", 0);
        startRelay();
        // v2.1: the volume keys (or another app) changed the volume: the remote's line follows
        try {
            final BroadcastReceiver volumeReceiver = new BroadcastReceiver() {
                @Override
                public void onReceive(Context context, Intent intent) {
                    if (intent == null || intent.getIntExtra("android.media.EXTRA_VOLUME_STREAM_TYPE", -1) != AudioManager.STREAM_MUSIC) return;
                    AndroidUtilities.runOnUIThread(() -> {
                        if (role == HOST && !applyingVolume) scheduleState();
                    });
                }
            };
            final IntentFilter filter = new IntentFilter("android.media.VOLUME_CHANGED_ACTION");
            if (Build.VERSION.SDK_INT >= 33) {
                ApplicationLoader.applicationContext.registerReceiver(volumeReceiver, filter, Context.RECEIVER_NOT_EXPORTED);
            } else {
                ApplicationLoader.applicationContext.registerReceiver(volumeReceiver, filter);
            }
        } catch (Throwable ignore) {
        }
        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            final NotificationCenter center = NotificationCenter.getInstance(a);
            center.addObserver(this, NotificationCenter.messagePlayingDidStart);
            center.addObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
            center.addObserver(this, NotificationCenter.messagePlayingDidSeek);
            center.addObserver(this, NotificationCenter.musicIdsLoaded); // the heart changed (here or on another device)
            center.addObserver(this, NotificationCenter.didUpdateConnectionState); // v1.7: catch up after a gap
        }
    }

    // ===================================================================== Who am I

    public static String deviceName() {
        String maker = Build.MANUFACTURER != null ? Build.MANUFACTURER.trim() : "";
        if (maker.length() > 0) maker = maker.substring(0, 1).toUpperCase(Locale.ROOT) + maker.substring(1);
        final String model = Build.MODEL != null ? Build.MODEL.trim() : "";
        return (maker + " " + model).trim();
    }

    public int getRole() {
        return role;
    }

    /** The music of another app of this phone (see TgDeviceMusic) shows in our players as the song of a host does. */
    public boolean isDevice() {
        return role == IDLE && TgDeviceMusic.shown();
    }

    /** The players show and control a song that plays elsewhere: on the host of a cast or in another app here. */
    public boolean isElsewhere() {
        return role == REMOTE || isDevice();
    }

    public String getDeviceSource() {
        return TgDeviceMusic.shownSource();
    }

    static void deviceChanged() {
        final MusicCast cast = getInstance();
        for (Listener l : new ArrayList<>(cast.listeners)) l.onCastChanged();
    }

    /** "Играет на <device>" or "Играет в <app>". */
    public String getElsewhereText() {
        if (isDevice()) return TgLang.tr("Играет в %1", TgDeviceMusic.shownSource());
        return TgLang.tr(isRemotePending() ? "Включается на %1" : "Играет на %1", peerName);
    }

    public String getPeerName() {
        return peerName;
    }

    public boolean isSearching() {
        return searching;
    }

    /** True when the sheet should say that nobody answered. */
    public boolean isNobody() {
        return devices.isEmpty() && SystemClock.elapsedRealtime() - searchStarted >= NOBODY_MS;
    }

    public String getWaitingName() {
        return waitingId != null ? waitingName : null;
    }

    public int getRemoteIndex() {
        return remoteIndex;
    }

    // v2.0: the cross of a player closes it on both devices of a cast: the song pauses, and the players go away there and
    // here until a song plays again. The remote sends a pause with "x"; the host tells it in its state ("x").
    private boolean hostClosed, remoteClosed;

    /** The cross of the player of this device. */
    public void closePlayer() {
        if (role == REMOTE) {
            remoteClosed = true;
            closeNext = true;
            remoteCommand("pause", 0);
            closeNext = false;
            changed();
        } else if (role == HOST) {
            hostClosed = true;
            scheduleState();
            changed();
        } else {
            TgDeviceMusic.close();
        }
    }

    private boolean closeNext;

    // v2.0: the repeat of the song is one for both devices of a cast (the same in the app of the computer): the button
    // of the remote tells the host ("repeat"), the host tells it in its state ("rp": 1 the song again, 0 off).
    private boolean applyingRepeat;
    private long repeatSentAt;

    public void onRepeatChanged() {
        if (applyingRepeat) return;
        // every player of this app shows the repeat at once (changed in one of them)
        AndroidUtilities.runOnUIThread(() -> {
            for (Listener l : new ArrayList<>(listeners)) l.onCastChanged();
        });
        if (role == HOST) {
            scheduleState();
        } else if (role == REMOTE) {
            final JSONObject o = command(linkAccount, "cmd", peerId);
            try {
                o.put("c", "repeat");
                o.put("val", SharedConfig.repeatMode == 2 ? 1 : 0);
            } catch (Exception ignore) {
            }
            repeatSentAt = SystemClock.elapsedRealtime();
            sendPending(o);
        }
    }

    // v2.1: the volume of the songs is the host's (the same in the app of the computer): the line of the remote tells
    // the host ("vol", 0..1, one in 200 ms while it moves), the host tells it in its state ("vol").
    private double remoteVolume = -1;
    private double volumePending = -1;
    private long volumeSentAt;
    private boolean applyingVolume;
    private final Runnable volumeFlush = new Runnable() {
        @Override
        public void run() {
            if (volumePending < 0) return;
            sendVolume();
            AndroidUtilities.runOnUIThread(this, 200);
        }
    };

    private static AudioManager audio() {
        return (AudioManager) ApplicationLoader.applicationContext.getSystemService(Context.AUDIO_SERVICE);
    }

    /** The volume of this device's music, 0..1. */
    public static double localVolume() {
        try {
            final AudioManager am = audio();
            final int max = am.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
            return max > 0 ? am.getStreamVolume(AudioManager.STREAM_MUSIC) / (double) max : 0;
        } catch (Throwable e) {
            return 0;
        }
    }

    private static void setLocalVolume(double value) {
        try {
            final AudioManager am = audio();
            final int max = am.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
            final int index = (int) Math.round(Math.max(0, Math.min(1, value)) * max);
            if (index != am.getStreamVolume(AudioManager.STREAM_MUSIC)) am.setStreamVolume(AudioManager.STREAM_MUSIC, index, 0);
        } catch (Throwable ignore) {
        }
    }

    /** The volume the players show: the host's while this device is its remote, else this device's. */
    public double getVolume() {
        if (role == REMOTE && remoteVolume >= 0) return remoteVolume;
        return localVolume();
    }

    public void setVolume(double value) {
        value = Math.max(0, Math.min(1, value));
        if (role != REMOTE) {
            setLocalVolume(value);
            return;
        }
        remoteVolume = value;
        volumePending = value;
        volumeSentAt = SystemClock.elapsedRealtime();
        AndroidUtilities.cancelRunOnUIThread(volumeFlush);
        sendVolume();
        AndroidUtilities.runOnUIThread(volumeFlush, 200);
    }

    private void sendVolume() {
        if (role != REMOTE || volumePending < 0) {
            volumePending = -1;
            return;
        }
        final JSONObject o = command(linkAccount, "cmd", peerId);
        try {
            o.put("c", "vol");
            o.put("val", Math.round(volumePending * 100) / 100.0);
        } catch (Exception ignore) {
        }
        volumePending = -1;
        volumeSentAt = SystemClock.elapsedRealtime();
        sendPending(o);
    }

    /** The volume keys: a step of the volume (on the host while this device is its remote). */
    public boolean volumeKey(boolean up) {
        if (role != REMOTE || remoteVolume < 0) return false;
        int max = 15;
        try {
            max = Math.max(1, audio().getStreamMaxVolume(AudioManager.STREAM_MUSIC));
        } catch (Throwable ignore) {
        }
        setVolume(remoteVolume + (up ? 1.0 : -1.0) / max);
        changed();
        return true;
    }

    private void applyRepeat(boolean one) {
        final int mode = one ? 2 : 0;
        if ((SharedConfig.repeatMode == 2) == one) return;
        applyingRepeat = true;
        try {
            SharedConfig.setRepeatMode(mode);
        } finally {
            applyingRepeat = false;
        }
        changed();
        if (org.telegram.ui.Components.AudioPlayerAlert.instance != null) org.telegram.ui.Components.AudioPlayerAlert.instance.updateRepeatButton();
    }

    /** The host: its player was closed by the cross (here or on the remote) and nothing plays since. */
    public boolean isHostClosed() {
        return role == HOST && hostClosed;
    }

    /** The remote: the player of the host was closed by a cross. */
    public boolean isRemoteClosed() {
        return role == REMOTE && remoteClosed && !remotePlaying;
    }

    public boolean isRemotePlaying() {
        if (isDevice()) return TgDeviceMusic.shownPlaying();
        if (pendingSong != null) return pendingWantPlay;
        return remotePlaying;
    }

    /** v2.0: nothing waits any more (the chosen song shows at once, see isRemotePending); kept for old callers. */
    public boolean isRemoteBusy() {
        return false;
    }

    // v2.0: what the user chose on the remote shows at once (the song, a starting mark) until the host plays it. Nothing
    // waits for the host: a new choice replaces the last one, and quick taps reach the host as one command.
    private Song pendingSong;
    private String pendingFromKey; // the song of the host when the choice was made
    private long pendingSeq; // the "s" of the command that carries the newest choice (0: not sent yet)
    private boolean pendingSent; // some command of this choice already went to the host
    private long pendingStarted;
    private boolean pendingLoad, pendingWantPlay = true;
    private JSONArray pendingQueue; // a load: its list
    private int pendingIndex = -1; // the place of the chosen song in pendingQueue (load) or in remoteQueue (jump)
    private JSONObject unsentMove;
    private long moveSentAt;
    private long playSeq, playSeqAt, seekSeq, seekSeqAt, likeSeq, likeSeqAt; // play / pause / seek shown here before the host confirms
    private static final long PENDING_MAX_MS = 30_000, MOVE_GAP_MS = 400, OPTIMISTIC_MS = 6000;

    private final Runnable pendingTimeout = () -> {
        if (pendingSong == null) return;
        journal("chosen " + pendingSong.title + " not confirmed in " + PENDING_MAX_MS / 1000 + "s");
        clearPending();
        changed();
    };
    private final Runnable flushMove = this::sendMoveNow;

    /** True from the moment a song is chosen on the remote until the host really plays it. */
    public boolean isRemotePending() {
        return pendingSong != null;
    }

    /** When the current choice was made (elapsedRealtime), for the animations. */
    public long getPendingStarted() {
        return pendingStarted;
    }

    /** The song the players of the remote show: the chosen one while it starts, else what the host plays. */
    public Song getShownSong() {
        if (isDevice()) return TgDeviceMusic.shownSong();
        return pendingSong != null ? pendingSong : getRemoteSong();
    }

    private void clearPending() {
        pendingSong = null;
        pendingFromKey = null;
        pendingSeq = 0;
        pendingSent = false;
        pendingQueue = null;
        pendingIndex = -1;
        pendingLoad = false;
        pendingWantPlay = true;
        AndroidUtilities.cancelRunOnUIThread(pendingTimeout);
    }

    private void startPending(Song song, boolean load, JSONArray queue, int index) {
        if (pendingSong == null) {
            final Song now = getRemoteSong();
            pendingFromKey = now != null ? now.track().key() : "";
            pendingSent = false;
        }
        pendingSong = song;
        pendingLoad = load;
        pendingQueue = queue;
        pendingIndex = index;
        pendingSeq = 0;
        pendingWantPlay = true;
        pendingStarted = SystemClock.elapsedRealtime();
        AndroidUtilities.cancelRunOnUIThread(pendingTimeout);
        AndroidUtilities.runOnUIThread(pendingTimeout, PENDING_MAX_MS);
    }

    /** The newest move goes now, or once the last one had its moment: quick taps make one command, never a queue. */
    private void queueMove(JSONObject o) {
        unsentMove = o;
        AndroidUtilities.cancelRunOnUIThread(flushMove);
        final long wait = moveSentAt + MOVE_GAP_MS - SystemClock.elapsedRealtime();
        if (wait <= 0) sendMoveNow();
        else AndroidUtilities.runOnUIThread(flushMove, wait);
    }

    private void sendMoveNow() {
        final JSONObject o = unsentMove;
        unsentMove = null;
        if (o == null || role != REMOTE) return;
        try {
            o.put("at", now(linkAccount));
        } catch (Exception ignore) {
        }
        moveSentAt = SystemClock.elapsedRealtime();
        if (pendingSong != null) {
            pendingSeq = o.optLong("s");
            pendingSent = true;
        }
        sendPending(o);
    }

    /** Next / previous: counted from the chosen song, so three quick taps go three songs on, at once. */
    private void moveBy(int delta) {
        if (pendingSong != null && pendingLoad && pendingQueue != null) {
            final int i = Math.max(0, Math.min(pendingQueue.length() - 1, pendingIndex + delta));
            if (i != pendingIndex) sendLoad(pendingQueue, i);
            return;
        }
        final int base = pendingSong != null ? pendingIndex : remoteIndex;
        if (base < 0 || base >= remoteQueue.size()) { // nothing to count from: the host moves by itself
            final JSONObject o = command(linkAccount, "cmd", peerId);
            try {
                o.put("c", delta > 0 ? "next" : "prev");
            } catch (Exception ignore) {
            }
            queueMove(o);
            return;
        }
        if (delta < 0 && pendingSong == null && getRemotePositionMs() > 3000) { // as any player: the start of the song first
            remoteCommand("seek", 0);
            return;
        }
        final int i = Math.max(0, Math.min(remoteQueue.size() - 1, base + delta));
        if (i != base) jumpTo(i);
    }

    private void jumpTo(int index) {
        if (index < 0 || index >= remoteQueue.size()) return;
        if (index == remoteIndex && pendingSong != null && !pendingSent) {
            // back to the song that plays before anything went: nothing to tell the host
            unsentMove = null;
            AndroidUtilities.cancelRunOnUIThread(flushMove);
            clearPending();
            changed();
            return;
        }
        startPending(remoteQueue.get(index), false, null, index);
        final JSONObject o = command(linkAccount, "cmd", peerId);
        try {
            o.put("c", "jump");
            o.put("i", index);
        } catch (Exception ignore) {
        }
        queueMove(o);
        changed();
    }

    private void sendLoad(JSONArray q, int index) {
        startPending(songFrom(q.optJSONObject(index)), true, q, index);
        final JSONObject o = command(linkAccount, "cmd", peerId);
        try {
            o.put("c", "load");
            o.put("q", q);
            o.put("i", index);
            o.put("pos", 0);
        } catch (Exception ignore) {
        }
        fit(o);
        queueMove(o);
        changed();
    }

    /** A state of the host: is the chosen song on? Done once the host plays it (or settled on another one). */
    private void checkPending(long ack) {
        if (pendingSong == null || pendingSeq <= 0 || ack < pendingSeq) return;
        final Song now = getRemoteSong();
        final String key = now != null ? now.track().key() : "";
        final String want = pendingSong.track().key();
        if (key.equals(want)) {
            if (remotePlaying || !pendingWantPlay) {
                journal("chosen " + pendingSong.title + " plays after " + (SystemClock.elapsedRealtime() - pendingStarted) + " ms");
                clearPending();
            }
        } else if (!key.isEmpty() && !key.equals(pendingFromKey) && remotePlaying) {
            journal("chosen " + pendingSong.title + ": the host plays " + (now != null ? now.title : "-") + " instead");
            clearPending();
        }
    }

    private long busySince; // the "at" of the command that waits, server seconds
    private final Runnable unbusy = () -> {
        if (busySince == 0) return;
        busySince = 0;
        changed();
    };

    /** The queue of the host changed here (songs found and appended): the remote gets the new one. */
    public static void queueChanged() {
        if (instance != null && instance.role == HOST) instance.scheduleState();
    }

    /** The length of the song of the host; when the host did not know it, the length its queue gives for the song. */
    public int getRemoteDuration() {
        if (isDevice()) return TgDeviceMusic.shownDuration();
        if (pendingSong != null) return pendingSong.duration;
        if (remoteDuration > 0) return remoteDuration;
        final Song song = getRemoteSong();
        return song != null ? song.duration : 0;
    }

    /** The heart of the song of the host: it is in the account's saved music. */
    public boolean isRemoteLiked() {
        if (pendingSong != null || isDevice()) return false;
        return remoteLiked;
    }

    /** The second the host is at now: the last one it told, and the time gone since then while it plays. */
    /** The same in milliseconds, running on smoothly between the states (for the seek lines). */
    public long getRemotePositionMs() {
        if (isDevice()) return TgDeviceMusic.shownPositionMs();
        if (pendingSong != null) return 0; // the chosen song has not started yet
        long ms = remotePosMs;
        if (remotePlaying) ms += remoteLagMs + Math.max(0, SystemClock.elapsedRealtime() - remoteLocalAt);
        final int duration = getRemoteDuration();
        if (duration > 0) ms = Math.min(ms, duration * 1000L);
        return ms;
    }

    private long remoteLocalAt, remoteLagMs; // when the last state came (local clock), and how old it was then

    /** The song that plays on the host, null when nothing is known. */
    public Song getRemoteSong() {
        if (remoteNowKnown) return remoteNow; // v1.5: the host says what plays; the queue only lists it
        return remoteIndex >= 0 && remoteIndex < remoteQueue.size() ? remoteQueue.get(remoteIndex) : null;
    }

    public int getRemotePosition() {
        return (int) (getRemotePositionMs() / 1000);
    }

    public void addListener(Listener listener) {
        if (!listeners.contains(listener)) listeners.add(listener);
    }

    public void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    private void changed() {
        updateAwake();
        MusicCastService.update();
        for (Listener l : new ArrayList<>(listeners)) l.onCastChanged();
    }

    // Commands come as updates of the connection, and scheduled messages are not pushed: while a link, a question or a
    // search is on, the connection of the account is kept up in the background as for a call (Telegram pauses it otherwise).
    private int awakeAccount = -1;

    private void updateAwake() {
        if (TgVpnAccess.enabled()) return; // v3: through our server only: no connection of an account is kept up
        int need = -1;
        if (role != IDLE) need = linkAccount;
        else if (incoming != null) need = incomingAccount;
        else if (waitingId != null) need = waitingAccount;
        else if (searching) need = UserConfig.selectedAccount;
        if (need == awakeAccount) return;
        if (awakeAccount >= 0) ConnectionsManager.getInstance(awakeAccount).setAppPaused(true, false);
        awakeAccount = need;
        if (need >= 0) ConnectionsManager.getInstance(need).setAppPaused(false, false);
    }

    private static int now(int account) {
        return ConnectionsManager.getInstance(account).getCurrentTime();
    }

    private static String text(String ru, String name) {
        return TgLang.tr(ru, name != null ? name : "");
    }

    private static void toast(String text) {
        Toast.makeText(ApplicationLoader.applicationContext, text, Toast.LENGTH_SHORT).show();
    }

    // ===================================================================== The messages

    /** Called where updateNewScheduledMessage is processed (any thread): a command is handed over and the update dropped. */
    public static boolean interceptScheduled(int account, TLRPC.Message message, long selfId) {
        if (!isCommand(message, selfId)) return false;
        final String json = message.message.substring(PREFIX.length());
        AndroidUtilities.runOnUIThread(() -> getInstance().receive(account, json));
        return true;
    }

    private static boolean isCommand(TLRPC.Message message, long selfId) {
        return message != null && message.message != null && message.message.startsWith(PREFIX) && message.peer_id != null
                && message.peer_id.channel_id == 0 && message.peer_id.chat_id == 0 && message.peer_id.user_id == selfId;
    }

    /**
     * The scheduled messages of Saved Messages, loaded from the server or the disk: commands are taken out; those left over
     * (their sender did not delete them) are deleted when deleteOld.
     */
    public static void dropLeftovers(int account, long dialogId, ArrayList<TLRPC.Message> messages, boolean deleteOld) {
        if (messages == null || messages.isEmpty()) return;
        final long self = UserConfig.getInstance(account).getClientUserId();
        if (dialogId != self) return;
        ArrayList<Integer> old = null;
        final int now = now(account);
        for (int i = messages.size() - 1; i >= 0; i--) {
            final TLRPC.Message message = messages.get(i);
            if (!isCommand(message, self)) continue;
            messages.remove(i);
            if (!deleteOld || message.id <= 0) continue;
            long at = 0;
            try {
                at = new JSONObject(message.message.substring(PREFIX.length())).optLong("at");
            } catch (Exception ignore) {
            }
            if (now - at > MAX_SKEW) {
                if (old == null) old = new ArrayList<>();
                old.add(message.id);
            }
        }
        if (old != null) {
            final TLRPC.TL_messages_deleteScheduledMessages req = new TLRPC.TL_messages_deleteScheduledMessages();
            req.peer = new TLRPC.TL_inputPeerSelf();
            req.id = old;
            ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> {});
        }
    }

    private JSONObject command(int account, String type, String to) {
        final JSONObject o = new JSONObject();
        try {
            o.put("v", 1);
            o.put("t", type);
            o.put("from", deviceId);
            if (to != null) o.put("to", to);
            o.put("at", now(account));
            o.put("s", ++sequence);
        } catch (Exception e) {
            FileLog.e(e);
        }
        prefs.edit().putInt("seq", sequence).apply();
        return o;
    }

    /** Too long a queue loses the songs before the current one, then the last ones; returns how many were dropped at the start. */
    private static int fit(JSONObject o) {
        if ((PREFIX + o.toString()).length() <= MAX_TEXT) return 0;
        final JSONArray q = o.optJSONArray("q");
        if (q == null) return 0;
        final int index = Math.max(0, Math.min(o.optInt("i"), q.length() - 1));
        final JSONArray tail = new JSONArray();
        for (int k = index; k < q.length(); k++) tail.put(q.opt(k));
        try {
            o.put("q", tail);
            o.put("i", 0);
            while (tail.length() > 1 && (PREFIX + o.toString()).length() > MAX_TEXT) {
                tail.remove(tail.length() - 1);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return index;
    }

    /** What became of a sent command (on the UI thread): error null when it was sent. */
    private interface Sent {
        void done(TLRPC.TL_error error);
    }

    private static void journal(String line) {
        MusicJournal.add("cast " + line);
    }

    private static String seqOf(JSONObject o) {
        return o.optString("t") + " s" + o.optLong("s");
    }

    // Our commands that are still scheduled (sent, not yet deleted): they count toward the limit of scheduled messages.
    private final HashMap<Integer, Integer> pendingIds = new HashMap<>(); // message id -> account

    /** Seconds to wait after an error: FLOOD_WAIT_X says it, anything else waits 3 s. */
    private static int waitOf(TLRPC.TL_error error) {
        if (error != null && error.text != null && error.text.startsWith("FLOOD_WAIT_")) {
            try {
                return Math.max(1, Math.min(300, Integer.parseInt(error.text.substring("FLOOD_WAIT_".length()))));
            } catch (Exception ignore) {
            }
        }
        return 3;
    }

    private static boolean tooManyScheduled(TLRPC.TL_error error) {
        return error != null && error.text != null && (error.text.contains("SCHEDULE_TOO_MUCH") || error.text.contains("SCHEDULE_DATE")
                || error.text.contains("SLOWMODE"));
    }

    /** Deletes every cast command still scheduled in Saved Messages: ours that wait for deletion, and leftovers. */
    private void sweepScheduled(int account) {
        final ArrayList<Integer> ids = new ArrayList<>();
        for (HashMap.Entry<Integer, Integer> e : pendingIds.entrySet()) {
            if (e.getValue() == account) ids.add(e.getKey());
        }
        if (!ids.isEmpty()) deleteScheduled(account, ids, "sweep");
        final TLRPC.TL_messages_getScheduledHistory req = new TLRPC.TL_messages_getScheduledHistory();
        req.peer = new TLRPC.TL_inputPeerSelf();
        req.hash = 0;
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.messages_Messages)) {
                if (error != null) journal("sweep failed " + error.code + " " + error.text);
                return;
            }
            final long self = UserConfig.getInstance(account).getClientUserId();
            final ArrayList<Integer> left = new ArrayList<>();
            for (TLRPC.Message m : ((TLRPC.messages_Messages) response).messages) {
                if (isCommand(m, self) && m.id > 0) left.add(m.id);
            }
            journal("sweep: " + left.size() + " scheduled commands");
            if (!left.isEmpty()) deleteScheduled(account, left, "sweep");
        }));
    }

    // v1.8: the sent ones are deleted together, one request in DELETE_AFTER_MS, not one per message
    private final HashMap<Integer, ArrayList<Integer>> toDelete = new HashMap<>();
    private boolean deleteTickSet;
    private final Runnable deleteTick = () -> {
        deleteTickSet = false;
        for (java.util.Map.Entry<Integer, ArrayList<Integer>> e : toDelete.entrySet()) {
            if (!e.getValue().isEmpty()) deleteScheduled(e.getKey(), new ArrayList<>(e.getValue()), "batch");
        }
        toDelete.clear();
    };

    private void deleteLater(int account, int messageId) {
        ArrayList<Integer> list = toDelete.get(account);
        if (list == null) toDelete.put(account, list = new ArrayList<>());
        list.add(messageId);
        if (!deleteTickSet) {
            deleteTickSet = true;
            AndroidUtilities.runOnUIThread(deleteTick, DELETE_AFTER_MS);
        }
    }

    private void deleteScheduled(int account, ArrayList<Integer> ids, String why) {
        final TLRPC.TL_messages_deleteScheduledMessages delete = new TLRPC.TL_messages_deleteScheduledMessages();
        delete.peer = new TLRPC.TL_inputPeerSelf();
        delete.id.addAll(ids);
        ConnectionsManager.getInstance(account).sendRequest(delete, (r, e) -> AndroidUtilities.runOnUIThread(() -> {
            if (e != null) {
                journal("delete failed (" + why + ", " + ids.size() + ") " + e.code + " " + e.text);
                return; // kept: the next sweep tries again
            }
            for (Integer id : ids) pendingIds.remove(id);
        }));
    }

    private void send(int account, JSONObject o) {
        send(account, o, null);
    }

    // The connection to Telegram can hang with no error: nothing goes out and nothing comes in, while the network itself works.
    // Two hung sends in a row (30 s) drop the connections and open them again, at most once a minute.
    private int stuckInRow;
    private long lastReconnect;

    private void onSendStuck() {
        if (++stuckInRow < 2) return;
        final long now = SystemClock.elapsedRealtime();
        if (lastReconnect != 0 && now - lastReconnect < 60_000) return;
        lastReconnect = now;
        stuckInRow = 0;
        journal("reconnect: sends hang");
        BuiltInTunnel.restartIfUsed(ApplicationLoader.applicationContext);
        ConnectionsManager.forceReconnect();
    }

    // ===================================================================== v1.9: the relay of our server
    // The devices of one profile talk through our server (bound to the profile in the bot): no limit of messages of the
    // account, no scheduled messages. Frequent ones (state, cmd, fy) go there when the other device polls it too; the rare
    // ones (who, here, cast, accept, decline, bye) go both ways, so a device that does not poll still gets them; a failed
    // send goes through Telegram. Without the server (no binding, other builds) everything is as before.
    private static final long RELAY_OK_MS = 45_000;
    // v2.0: in the background the relay is still read for a while (a request to connect comes there at once), and again
    // after a push (the server wakes the device by a message of its bot when the request finds it not reading)
    private static final long RELAY_BACKGROUND_MS = 10 * 60_000, RELAY_WAKE_MS = 2 * 60_000;
    private volatile long relayAwakeUntil;
    private boolean relayWasPaused;

    /** v2.0: a push came (the app may have been started by it): the relay is read for a while to take the request. */
    public static void wake() {
        try {
            final MusicCast cast = getInstance();
            cast.relayAwakeUntil = Math.max(cast.relayAwakeUntil, SystemClock.elapsedRealtime() + RELAY_WAKE_MS);
        } catch (Exception e) {
            FileLog.e(e);
        }
    }
    private volatile boolean relayBound = true;
    private volatile long relayOkAt;
    private volatile java.util.Set<String> relayOnline = new java.util.HashSet<>();
    private volatile int relayRole = IDLE;
    private Thread relayThread;
    private final java.util.concurrent.ExecutorService relaySender = java.util.concurrent.Executors.newSingleThreadExecutor();

    private void startRelay() {
        if (relayThread != null || !TgVpnAccess.enabled()) return;
        relayThread = new Thread(this::relayLoop, "MusicCastRelay");
        relayThread.setDaemon(true);
        relayThread.start();
    }

    private boolean relayUsable() {
        return relayBound && relayOkAt != 0 && SystemClock.elapsedRealtime() - relayOkAt < RELAY_OK_MS;
    }

    private void relayLoop() {
        long after = -1, backoff = 2000;
        boolean wasOk = false;
        int lastStatus = -1;
        while (true) {
            try {
                final boolean paused = ApplicationLoader.mainInterfacePaused;
                if (paused && !relayWasPaused) {
                    relayAwakeUntil = Math.max(relayAwakeUntil, SystemClock.elapsedRealtime() + RELAY_BACKGROUND_MS);
                }
                relayWasPaused = paused;
                if (relayRole == IDLE && paused && SystemClock.elapsedRealtime() > relayAwakeUntil) { // nobody needs it now
                    Thread.sleep(2000);
                    continue;
                }
                // v3.1: one connection both ways (a WebSocket): the messages come the moment they are sent; the poll
                // below only while it cannot be opened
                if (SystemClock.elapsedRealtime() >= socketRetryAt) {
                    final long[] place = {after};
                    final boolean worked = runSocket(place) && relayBound;
                    after = place[0];
                    if (!worked) {
                        socketRetryAt = SystemClock.elapsedRealtime() + 60_000;
                    } else {
                        backoff = 2000;
                        Thread.sleep(1000); // a dropped one opens again in a second
                        continue;
                    }
                }
                final JSONObject answer = TgVpnAccess.castPost("/v1/cast/poll", new JSONObject().put("after", after).put("id", deviceId), 35_000);
                final int status = answer != null ? answer.optInt("_status") : 0;
                if (status != 200) {
                    relayOkAt = 0;
                    if (status != lastStatus) {
                        final String why = status == 0 ? TgVpnAccess.castError : String.valueOf(status);
                        AndroidUtilities.runOnUIThread(() -> journal("relay fails: " + why));
                    }
                    lastStatus = status;
                    if (wasOk) {
                        wasOk = false;
                        AndroidUtilities.runOnUIThread(() -> journal("relay lost (" + status + ")"));
                    }
                    if (status == 403) {
                        // v2.0: not known to the relay: the device is noted for the cast by the bot (apart from the VPN)
                        relayBound = false; // v3: the server knows the device by its status request (no start of the bot)
                    }
                    Thread.sleep(status == 403 ? 15_000 : backoff);
                    backoff = Math.min(backoff * 2, 60_000);
                    continue;
                }
                lastStatus = status;
                relayBound = true;
                relayOkAt = SystemClock.elapsedRealtime();
                backoff = 2000;
                if (!wasOk) {
                    wasOk = true;
                    AndroidUtilities.runOnUIThread(() -> journal("relay on"));
                }
                after = answer.optLong("seq", after);
                final java.util.HashSet<String> online = new java.util.HashSet<>();
                final JSONArray ids = answer.optJSONArray("online");
                if (ids != null) for (int i = 0; i < ids.length(); i++) online.add(ids.optString(i));
                relayOnline = online;
                final JSONArray messages = answer.optJSONArray("msgs");
                if (messages != null) {
                    for (int i = 0; i < messages.length(); i++) {
                        final String json = messages.optString(i);
                        AndroidUtilities.runOnUIThread(() -> receive(role != IDLE ? linkAccount : UserConfig.selectedAccount, json));
                    }
                }
            } catch (InterruptedException e) {
                return;
            } catch (Exception e) {
                try {
                    Thread.sleep(3000);
                } catch (InterruptedException ignore) {
                    return;
                }
            }
        }
    }

    // ===================================================================== v3.1: the WebSocket of the cast

    private volatile long socketRetryAt;
    private volatile java.io.OutputStream socketOut;
    private final Object socketWriteLock = new Object();
    private int socketKey;
    private final HashMap<Integer, Sent> socketAcks = new HashMap<>();

    /** One connection until it drops; false when it could not be opened at all. "place" is the seq read up to. */
    private boolean runSocket(long[] place) {
        final javax.net.ssl.SSLSocket socket = TgVpnAccess.castSocket();
        if (socket == null) return false;
        try {
            final java.io.InputStream in = new java.io.BufferedInputStream(socket.getInputStream());
            final java.io.OutputStream out = socket.getOutputStream();
            final byte[] keyBytes = new byte[16];
            new SecureRandom().nextBytes(keyBytes);
            final String key = android.util.Base64.encodeToString(keyBytes, android.util.Base64.NO_WRAP);
            out.write(("GET /v1/cast/ws HTTP/1.1\r\nHost: " + TgVpnAccess.castHost() + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    + "Sec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n").getBytes("UTF-8"));
            out.flush();
            final StringBuilder head = new StringBuilder();
            while (!head.toString().endsWith("\r\n\r\n")) {
                final int b = in.read();
                if (b < 0 || head.length() > 4096) throw new java.io.IOException("no upgrade");
                head.append((char) b);
            }
            if (!head.toString().startsWith("HTTP/1.1 101")) throw new java.io.IOException("upgrade: " + head.toString().split("\r\n")[0]);
            synchronized (socketWriteLock) {
                writeFrame(out, 1, new JSONObject().put("op", "hello").put("code", TgVpnAccess.deviceCode()).put("id", deviceId).put("accounts", TgVpnAccess.accountIds())
                        .put("after", place[0]).toString().getBytes("UTF-8"));
            }
            socket.setSoTimeout(45_000); // the server says something every 20 s
            boolean first = true;
            while (true) {
                final Object[] frame = readFrame(in);
                final int opcode = (Integer) frame[0];
                final byte[] data = (byte[]) frame[1];
                if (opcode == 8) break;
                if (opcode == 9) {
                    synchronized (socketWriteLock) {
                        writeFrame(out, 10, data);
                    }
                    continue;
                }
                if (opcode != 1) continue;
                final JSONObject o = new JSONObject(new String(data, "UTF-8"));
                final String op = o.optString("op");
                if ("error".equals(op)) {
                    if ("unbound".equals(o.optString("error"))) relayBound = false;
                    break;
                }
                relayBound = true;
                relayOkAt = SystemClock.elapsedRealtime();
                if (first) {
                    first = false;
                    socketOut = out;
                    AndroidUtilities.runOnUIThread(() -> journal("relay socket on"));
                }
                if (o.has("online")) {
                    final java.util.HashSet<String> online = new java.util.HashSet<>();
                    final JSONArray ids = o.optJSONArray("online");
                    if (ids != null) for (int i = 0; i < ids.length(); i++) online.add(ids.optString(i));
                    relayOnline = online;
                }
                if ("msgs".equals(op)) {
                    place[0] = o.optLong("seq", place[0]);
                    final JSONArray messages = o.optJSONArray("msgs");
                    if (messages != null) {
                        for (int i = 0; i < messages.length(); i++) {
                            final String json = messages.optString(i);
                            AndroidUtilities.runOnUIThread(() -> receive(role != IDLE ? linkAccount : UserConfig.selectedAccount, json));
                        }
                    }
                } else if ("hello".equals(op)) {
                    if (place[0] < 0 || place[0] > o.optLong("seq")) place[0] = o.optLong("seq");
                } else if ("sent".equals(op) || "fail".equals(op)) {
                    final boolean ok = "sent".equals(op);
                    final Sent done;
                    synchronized (socketAcks) {
                        done = socketAcks.remove(o.optInt("k"));
                    }
                    if (done != null) {
                        AndroidUtilities.runOnUIThread(() -> {
                            if (ok) {
                                done.done(null);
                            } else {
                                final TLRPC.TL_error failed = new TLRPC.TL_error();
                                failed.code = -1;
                                failed.text = "RELAY";
                                done.done(failed);
                            }
                        });
                    }
                }
                // nobody needs it now: closed, the loop waits
                if (relayRole == IDLE && ApplicationLoader.mainInterfacePaused && SystemClock.elapsedRealtime() > relayAwakeUntil) break;
            }
            return true;
        } catch (Exception e) {
            final String why = e.getClass().getSimpleName() + ": " + e.getMessage();
            final boolean opened = socketOut != null;
            AndroidUtilities.runOnUIThread(() -> journal("relay socket " + (opened ? "lost: " : "failed: ") + why));
            return opened;
        } finally {
            socketOut = null;
            relayOkAt = 0;
            try {
                socket.close();
            } catch (Exception ignore) {
            }
            // what waited for its answer goes the other way
            final ArrayList<Sent> left;
            synchronized (socketAcks) {
                left = new ArrayList<>(socketAcks.values());
                socketAcks.clear();
            }
            for (Sent done : left) {
                AndroidUtilities.runOnUIThread(() -> {
                    final TLRPC.TL_error failed = new TLRPC.TL_error();
                    failed.code = -1;
                    failed.text = "RELAY";
                    done.done(failed);
                });
            }
        }
    }

    /** Over the open socket; false when there is none (the request way takes it). */
    private boolean socketSend(String text, String what, Sent sent) {
        final java.io.OutputStream out = socketOut;
        if (out == null) return false;
        final int key;
        synchronized (socketAcks) {
            key = ++socketKey;
            if (sent != null) socketAcks.put(key, sent);
        }
        relaySender.execute(() -> {
            try {
                final byte[] data = new JSONObject().put("op", "send").put("k", key).put("msg", text).toString().getBytes("UTF-8");
                synchronized (socketWriteLock) {
                    writeFrame(out, 1, data);
                }
                AndroidUtilities.runOnUIThread(() -> journal("relay socket sent " + what));
            } catch (Exception e) {
                final Sent done;
                synchronized (socketAcks) {
                    done = socketAcks.remove(key);
                }
                if (done != null) {
                    AndroidUtilities.runOnUIThread(() -> {
                        final TLRPC.TL_error failed = new TLRPC.TL_error();
                        failed.code = -1;
                        failed.text = "RELAY";
                        done.done(failed);
                    });
                }
            }
        });
        if (sent != null) {
            // no answer in 10 s: failed (the caller sends it again)
            AndroidUtilities.runOnUIThread(() -> {
                final Sent done;
                synchronized (socketAcks) {
                    done = socketAcks.remove(key);
                }
                if (done != null) {
                    final TLRPC.TL_error failed = new TLRPC.TL_error();
                    failed.code = -1;
                    failed.text = "RELAY";
                    done.done(failed);
                }
            }, 10_000);
        }
        return true;
    }

    // a frame of the client: always masked
    private static void writeFrame(java.io.OutputStream out, int opcode, byte[] data) throws java.io.IOException {
        final java.io.ByteArrayOutputStream frame = new java.io.ByteArrayOutputStream(data.length + 14);
        frame.write(0x80 | opcode);
        if (data.length < 126) {
            frame.write(0x80 | data.length);
        } else if (data.length < 65536) {
            frame.write(0x80 | 126);
            frame.write(data.length >> 8);
            frame.write(data.length & 0xFF);
        } else {
            frame.write(0x80 | 127);
            for (int i = 7; i >= 0; i--) frame.write((int) (((long) data.length >> (8 * i)) & 0xFF));
        }
        final byte[] mask = new byte[4];
        new SecureRandom().nextBytes(mask);
        frame.write(mask, 0, 4);
        for (int i = 0; i < data.length; i++) frame.write(data[i] ^ mask[i & 3]);
        out.write(frame.toByteArray());
        out.flush();
    }

    private static Object[] readFrame(java.io.InputStream in) throws java.io.IOException {
        final int b1 = in.read(), b2 = in.read();
        if (b1 < 0 || b2 < 0) throw new java.io.EOFException("closed");
        long n = b2 & 0x7F;
        if (n == 126) {
            n = (readByte(in) << 8) | readByte(in);
        } else if (n == 127) {
            n = 0;
            for (int i = 0; i < 8; i++) n = (n << 8) | readByte(in);
        }
        if (n > 1 << 20) throw new java.io.IOException("too long");
        final byte[] mask = (b2 & 0x80) != 0 ? new byte[]{(byte) readByte(in), (byte) readByte(in), (byte) readByte(in), (byte) readByte(in)} : null;
        final byte[] data = new byte[(int) n];
        int got = 0;
        while (got < n) {
            final int r = in.read(data, got, (int) n - got);
            if (r < 0) throw new java.io.EOFException("closed");
            got += r;
        }
        if (mask != null) for (int i = 0; i < data.length; i++) data[i] ^= mask[i & 3];
        return new Object[]{b1 & 0x0F, data};
    }

    private static int readByte(java.io.InputStream in) throws java.io.IOException {
        final int b = in.read();
        if (b < 0) throw new java.io.EOFException("closed");
        return b;
    }

    private static boolean isRare(String type) {
        return "who".equals(type) || "here".equals(type) || "cast".equals(type) || "accept".equals(type)
            || "decline".equals(type) || "bye".equals(type);
    }

    private void send(int account, JSONObject o, Sent sent) {
        // v3: the cast is of the devices (of one subscription), not of an account: only our server, nothing is sent
        // from the account (a sent message shows the account online in Telegram)
        if (TgVpnAccess.enabled()) {
            relaySend(account, o, sent);
            return;
        }
        final String type = o.optString("t");
        if (relayUsable()) {
            if (isRare(type)) {
                relaySend(account, o, null); // and through Telegram below
            } else {
                final String to = o.has("to") && !o.isNull("to") ? o.optString("to") : null;
                if (to != null && relayOnline.contains(to)) {
                    relaySend(account, o, sent);
                    return;
                }
            }
        }
        sendTelegram(account, o, sent);
    }

    /** sent != null: the only way it goes, Telegram takes it when the server fails. */
    private void relaySend(int account, JSONObject o, Sent sent) {
        final String text = o.toString();
        final String what = seqOf(o);
        if (socketSend(text, what, sent)) return;
        relaySender.execute(() -> {
            JSONObject answer = null;
            try {
                answer = TgVpnAccess.castPost("/v1/cast/send", new JSONObject().put("msg", text), 10_000);
            } catch (Exception ignore) {
            }
            final boolean ok = answer != null && answer.optInt("_status") == 200;
            AndroidUtilities.runOnUIThread(() -> {
                if (ok) {
                    journal("relay sent " + what);
                    if (sent != null) sent.done(null);
                } else {
                    journal("relay failed " + what);
                    relayOkAt = 0;
                    if (sent != null) {
                        final TLRPC.TL_error failed = new TLRPC.TL_error();
                        failed.code = -1;
                        failed.text = "RELAY";
                        sent.done(failed);
                    }
                }
            });
        });
    }

    /** Sends the command as a raw request: its updates are not applied here, only the id is taken to delete it later. */
    private void sendTelegram(int account, JSONObject o, Sent sent) {
        final String text = PREFIX + o.toString();
        final String what = seqOf(o);
        final TLRPC.TL_messages_sendMessage req = new TLRPC.TL_messages_sendMessage();
        req.peer = new TLRPC.TL_inputPeerSelf();
        req.message = text;
        req.random_id = Utilities.random.nextLong();
        req.schedule_date = now(account) + SCHEDULE_SECONDS;
        req.flags |= 1024;
        req.silent = true;
        req.no_webpage = true;
        final long randomId = req.random_id;
        final boolean[] over = {false}; // the result was given (the real one, or "stuck" after 15 s)
        if (sent != null) {
            AndroidUtilities.runOnUIThread(() -> {
                if (over[0]) return;
                over[0] = true;
                journal("stuck send " + what + " (account " + account + ", state " + ConnectionsManager.getInstance(account).getConnectionState() + "): no answer in " + STUCK_MS / 1000 + "s");
                onSendStuck();
                final TLRPC.TL_error stuck = new TLRPC.TL_error();
                stuck.code = -1;
                stuck.text = "STUCK";
                sent.done(stuck);
            }, STUCK_MS);
        }
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> {
            int id = 0;
            if (response instanceof TLRPC.Updates) {
                for (TLRPC.Update update : ((TLRPC.Updates) response).updates) {
                    if (update instanceof TL_update.TL_updateNewScheduledMessage && ((TL_update.TL_updateNewScheduledMessage) update).message != null) {
                        id = ((TL_update.TL_updateNewScheduledMessage) update).message.id;
                    }
                }
                if (id == 0) { // only the id of the sent message came: it is the scheduled one
                    for (TLRPC.Update update : ((TLRPC.Updates) response).updates) {
                        if (update instanceof TL_update.TL_updateMessageID && ((TL_update.TL_updateMessageID) update).random_id == randomId) {
                            id = ((TL_update.TL_updateMessageID) update).id;
                        }
                    }
                }
            }
            final int messageId = id;
            AndroidUtilities.runOnUIThread(() -> {
                if (error != null) {
                    journal("send failed " + what + " " + error.code + " " + error.text);
                    if (error.text != null && error.text.startsWith("FLOOD_WAIT_")) {
                        floodUntil = Math.max(floodUntil, SystemClock.elapsedRealtime() + waitOf(error) * 1000L);
                    }
                    if (tooManyScheduled(error)) sweepScheduled(account);
                } else {
                    journal("sent " + what + (messageId == 0 ? " (no id: not deleted)" : ""));
                    stuckInRow = 0;
                }
                if (messageId != 0) {
                    pendingIds.put(messageId, account);
                    deleteLater(account, messageId);
                }
                if (sent != null) {
                    if (!over[0]) {
                        over[0] = true;
                        sent.done(error);
                    }
                } else if (error != null && !o.optBoolean("retried") && waitOf(error) <= 20) {
                    // a command (not a state, that one is made anew) is tried once more after the wait
                    try {
                        o.put("retried", true);
                    } catch (Exception ignore) {
                    }
                    AndroidUtilities.runOnUIThread(() -> send(account, o, null), waitOf(error) * 1000L);
                }
            });
        }, ConnectionsManager.RequestFlagFailOnServerErrors); // a FLOOD_WAIT comes back here instead of a silent wait inside tgnet
    }

    private void receive(int account, String json) {
        final JSONObject o;
        try {
            o = new JSONObject(json);
        } catch (Exception e) {
            return;
        }
        final String from = o.optString("from", "");
        if (from.isEmpty() || from.equals(deviceId)) return;
        final String to = o.has("to") && !o.isNull("to") ? o.optString("to") : null;
        if (to != null && !to.equals(deviceId)) return;
        if (Math.abs(now(account) - o.optLong("at")) > MAX_SKEW) {
            journal("drop " + seqOf(o) + ": at is " + (now(account) - o.optLong("at")) + " s off");
            return;
        }
        if (!seen.add(from + ":" + o.optLong("s"))) {
            // a resent cmd / fy that was applied already: our ack did not reach the remote, the next state carries it
            final String t = o.optString("t");
            if (role == HOST && from.equals(peerId) && ("cmd".equals(t) || "fy".equals(t))) scheduleState();
            return;
        }
        while (seen.size() > SEEN_MAX) {
            final Iterator<String> first = seen.iterator();
            first.next();
            first.remove();
        }
        final String type = o.optString("t");
        final boolean fromPeer = role != IDLE && from.equals(peerId);
        journal("got " + seqOf(o) + (fromPeer ? " from peer" : ""));
        if (fromPeer && role == HOST && ("cmd".equals(type) || "fy".equals(type))) {
            peerAck = Math.max(peerAck, o.optLong("s"));
            if ("fy".equals(type)) scheduleState(); // the ack goes soon (a cmd schedules its state anyway)
        }
        if (fromPeer && role == REMOTE) heardHost(); // any message of the host counts, not only a state
        if (fromPeer && role == HOST) {
            remoteHeardAt = SystemClock.elapsedRealtime();
            remoteAskedAt = 0;
        }
        switch (type) {
            case "who":
                answerWho(account, from);
                break;
            case "here":
                onHere(from, o);
                break;
            case "cast":
                onCast(account, from, o);
                break;
            case "accept":
                onAccept(account, from, o);
                break;
            case "decline":
                if (from.equals(waitingId)) {
                    final String name = waitingName;
                    stopWaiting();
                    toast(text("%1 отказался", name));
                    changed();
                }
                break;
            case "state":
                if (fromPeer && role == REMOTE) onState(o);
                break;
            case "cmd":
                if (fromPeer && role == HOST) onCmd(o);
                break;
            case "fy":
                if (fromPeer && role == HOST) {
                    final JSONArray fy = o.optJSONArray("fy");
                    if (fy != null) takeForYou(account, forYouFrom(fy));
                }
                break;
            case "bye":
                if (fromPeer) onBye(o);
                break;
        }
    }

    // ===================================================================== Songs

    /** v2.0: the cover shown here goes with the song that plays: the remote shows the same picture, not its own search. */
    private static JSONObject withCover(JSONObject o, MessageObject message) {
        try {
            final String cover = MusicHub.getInstance(message.currentAccount).coverOf(message);
            if (cover != null && cover.startsWith("https://") && cover.length() < 400) o.put("cv", cover);
        } catch (Exception ignore) {
        }
        return o;
    }

    private static JSONObject songOf(MessageObject message) {
        final JSONObject o = new JSONObject();
        try {
            final MusicHub.Track t = MusicHub.getInstance(message.currentAccount).fromMessage(message);
            final TLRPC.Peer peer = message.messageOwner != null ? message.messageOwner.peer_id : null;
            if (message.getId() > 0 && peer != null && !message.scheduled) {
                final MessagesController controller = MessagesController.getInstance(message.currentAccount);
                long c = 0;
                String h = "0";
                if (peer.channel_id != 0) {
                    c = -(1000000000000L + peer.channel_id);
                    final TLRPC.Chat chat = controller.getChat(peer.channel_id);
                    if (chat != null) h = String.valueOf(chat.access_hash);
                } else if (peer.chat_id != 0) {
                    c = -peer.chat_id;
                } else if (peer.user_id != 0) {
                    c = peer.user_id;
                    final TLRPC.User user = controller.getUser(peer.user_id);
                    if (user != null) h = String.valueOf(user.access_hash);
                }
                if (c != 0) {
                    o.put("c", c);
                    o.put("m", message.getId());
                    o.put("h", h);
                }
            }
            o.put("a", t.artist != null ? t.artist : "");
            o.put("ti", t.title != null ? t.title : "");
            o.put("d", (int) message.getDuration());
        } catch (Exception e) {
            FileLog.e(e);
        }
        return o;
    }

    private static Song songFrom(JSONObject o) {
        final Song s = new Song();
        if (o != null) {
            s.artist = o.optString("a", "");
            s.title = o.optString("ti", "");
            s.duration = o.optInt("d");
            final String cv = o.optString("cv", "");
            if (cv.startsWith("https://")) s.cover = cv;
        }
        return s;
    }

    public static String songText(String artist, String title) {
        if (TextUtils.isEmpty(artist)) return title != null ? title : "";
        if (TextUtils.isEmpty(title)) return artist;
        return artist + " — " + title;
    }

    private static String keyOf(MessageObject m) {
        final TLRPC.Document document = m.getDocument();
        return m.getDialogId() + ":" + m.getId() + ":" + (document != null ? document.id : 0);
    }

    private static boolean isMusicPlaying() {
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        return playing != null && playing.isMusic() && !controller.isMessagePaused();
    }

    private static int playingSecond() {
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        if (playing == null) return 0;
        final long ms = controller.getProgressMs(playing);
        return ms >= 0 ? (int) (ms / 1000) : playing.audioProgressSec;
    }

    /** The messages of the queue are fetched here (by id, or by name when the song has none) and play as our own queue. */
    private void playQueue(int account, JSONArray q, int index, int seconds, boolean play) {
        playQueue(account, q, index, seconds, play, false);
    }

    // beforeIsHistory: q is the play order of the other device (the start of a cast, "Забрать сюда"): what stands before
    // the song played before it there and goes "back" here; in a list chosen on the remote it is the part above the song
    private void playQueue(int account, JSONArray q, int index, int seconds, boolean play, boolean beforeIsHistory) {
        if (q == null || q.length() == 0) return;
        final ArrayList<MusicHub.Track> tracks = new ArrayList<>();
        final HashMap<Long, ArrayList<Integer>> byChannel = new HashMap<>(); // channel id -> places in the queue
        final HashMap<Long, Long> hashes = new HashMap<>();
        final ArrayList<Integer> common = new ArrayList<>(); // users and basic groups: ids are of the account
        for (int k = 0; k < q.length(); k++) {
            final JSONObject s = q.optJSONObject(k);
            final MusicHub.Track t = new MusicHub.Track();
            if (s != null) {
                t.artist = s.optString("a", "");
                t.title = s.optString("ti", "");
                t.duration = s.optInt("d");
                final long c = s.optLong("c");
                final int m = s.optInt("m");
                if (c != 0 && m > 0) {
                    if (c < -1000000000000L) {
                        final long channel = -c - 1000000000000L;
                        ArrayList<Integer> places = byChannel.get(channel);
                        if (places == null) byChannel.put(channel, places = new ArrayList<>());
                        places.add(k);
                        long hash = 0;
                        try {
                            hash = Long.parseLong(s.optString("h", "0"));
                        } catch (Exception ignore) {
                        }
                        if (hash != 0 || !hashes.containsKey(channel)) hashes.put(channel, hash);
                    } else {
                        common.add(k);
                    }
                }
            }
            tracks.add(t);
        }
        final int start = Math.max(0, Math.min(index, tracks.size() - 1));
        final ArrayList<TLObject> requests = new ArrayList<>();
        final ArrayList<ArrayList<Integer>> places = new ArrayList<>();
        for (int from = 0; from < common.size(); from += PER_REQUEST) {
            final TLRPC.TL_messages_getMessages req = new TLRPC.TL_messages_getMessages();
            final ArrayList<Integer> part = new ArrayList<>(common.subList(from, Math.min(common.size(), from + PER_REQUEST)));
            for (int k : part) req.id.add(q.optJSONObject(k).optInt("m"));
            requests.add(req);
            places.add(part);
        }
        for (HashMap.Entry<Long, ArrayList<Integer>> entry : byChannel.entrySet()) {
            final ArrayList<Integer> all = entry.getValue();
            for (int from = 0; from < all.size(); from += PER_REQUEST) {
                final TLRPC.TL_channels_getMessages req = new TLRPC.TL_channels_getMessages();
                final TLRPC.TL_inputChannel channel = new TLRPC.TL_inputChannel();
                channel.channel_id = entry.getKey();
                final Long hash = hashes.get(entry.getKey());
                channel.access_hash = hash != null && hash != 0 ? hash : accessHashOf(account, entry.getKey());
                req.channel = channel;
                final ArrayList<Integer> part = new ArrayList<>(all.subList(from, Math.min(all.size(), from + PER_REQUEST)));
                for (int k : part) req.id.add(q.optJSONObject(k).optInt("m"));
                requests.add(req);
                places.add(part);
            }
        }
        final Runnable begin = () -> MusicHub.getInstance(account).playCast(tracks, tracks.get(start), seconds, play, beforeIsHistory);
        if (requests.isEmpty()) {
            begin.run();
            return;
        }
        final int[] left = {requests.size()};
        for (int r = 0; r < requests.size(); r++) {
            final ArrayList<Integer> part = places.get(r);
            ConnectionsManager.getInstance(account).sendRequest(requests.get(r), (response, error) -> AndroidUtilities.runOnUIThread(() -> {
                if (response instanceof TLRPC.messages_Messages) {
                    final TLRPC.messages_Messages res = (TLRPC.messages_Messages) response;
                    final MessagesController controller = MessagesController.getInstance(account);
                    controller.putUsers(res.users, false);
                    controller.putChats(res.chats, false);
                    for (TLRPC.Message message : res.messages) {
                        if (message == null || message instanceof TLRPC.TL_messageEmpty) continue;
                        for (int k : part) {
                            if (q.optJSONObject(k).optInt("m") != message.id || tracks.get(k).message != null) continue;
                            final MessageObject object = new MessageObject(account, message, false, true);
                            if (object.isMusic()) tracks.get(k).message = object;
                        }
                    }
                } else if (error != null) {
                    FileLog.e("cast: messages of the queue " + error.code + " " + error.text);
                }
                if (--left[0] == 0) begin.run();
            }));
        }
    }

    private static long accessHashOf(int account, long channelId) {
        final TLRPC.Chat chat = MessagesController.getInstance(account).getChat(channelId);
        return chat != null ? chat.access_hash : 0;
    }

    // ===================================================================== Looking for devices

    /** "Who is open?": the devices that answer come into `devices`. */
    public void startSearch() {
        final int account = UserConfig.selectedAccount;
        devices.clear();
        searching = true;
        searchStarted = SystemClock.elapsedRealtime();
        final JSONObject o = command(account, "who", null);
        try {
            o.put("n", deviceName());
            o.put("p", "android");
        } catch (Exception ignore) {
        }
        send(account, o);
        AndroidUtilities.cancelRunOnUIThread(searchDone);
        AndroidUtilities.runOnUIThread(searchDone, SEARCH_MS);
        AndroidUtilities.cancelRunOnUIThread(nobodyCheck);
        AndroidUtilities.runOnUIThread(nobodyCheck, NOBODY_MS);
        changed();
    }

    private final Runnable searchDone = () -> {
        searching = false;
        changed();
    };

    private final Runnable nobodyCheck = this::changed;

    private void answerWho(int account, String from) {
        final JSONObject o = command(account, "here", from);
        try {
            o.put("n", deviceName());
            o.put("p", "android");
            final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
            o.put("now", playing != null && playing.isMusic() ? songOf(playing) : JSONObject.NULL);
            o.put("play", isMusicPlaying());
        } catch (Exception ignore) {
        }
        send(account, o);
    }

    private void onHere(String from, JSONObject o) {
        Device device = null;
        for (Device d : devices) {
            if (d.id.equals(from)) device = d;
        }
        if (device == null) {
            device = new Device();
            device.id = from;
            devices.add(device);
        }
        device.name = o.optString("n", from);
        device.platform = o.optString("p", "");
        final JSONObject now = o.optJSONObject("now");
        device.nowArtist = now != null ? now.optString("a", "") : null;
        device.nowTitle = now != null ? now.optString("ti", "") : null;
        device.playing = o.optBoolean("play");
        changed();
    }

    // ===================================================================== Casting from here

    /** "Play this there": the queue that plays here goes to the device, which asks its user. */
    public void castTo(Device device) {
        final int account = UserConfig.selectedAccount;
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        final JSONObject o = command(account, "cast", device.id);
        try {
            o.put("n", deviceName());
            final JSONArray q = new JSONArray();
            int index = 0;
            if (playing == null) {
                // stopped: the last queue that is still here goes, paused at its start
                for (MessageObject m : controller.getPlayOrder()) q.put(songOf(m));
            } else {
                final ArrayList<MessageObject> order = controller.getPlayOrder();
                index = indexOf(order, playing);
                if (index < 0) {
                    q.put(songOf(playing));
                    index = 0;
                } else {
                    for (MessageObject m : order) q.put(songOf(m));
                }
            }
            o.put("q", q);
            if (q.length() > 0) { // an empty queue: "make me your remote", nothing changes there
                o.put("i", index);
                o.put("pos", playing != null ? playingSecond() : 0);
                o.put("play", isMusicPlaying()); // false: the host loads it paused
            }
            final ArrayList<MusicHub.Track> forYou = MusicHub.getInstance(account).forYou;
            o.put("fy", forYouSongs(forYou));
            castForYouKey = forYouKey(forYou);
        } catch (Exception e) {
            FileLog.e(e);
        }
        fit(o);
        stopWaiting();
        waitingId = device.id;
        waitingName = device.name;
        waitingAccount = account;
        AndroidUtilities.runOnUIThread(noAnswer, ANSWER_MS);
        send(account, o);
        changed();
    }

    private static int indexOf(ArrayList<MessageObject> order, MessageObject playing) {
        int index = order.indexOf(playing);
        if (index < 0) {
            final String key = keyOf(playing);
            for (int k = 0; k < order.size() && index < 0; k++) {
                if (keyOf(order.get(k)).equals(key)) index = k;
            }
        }
        return index;
    }

    private final Runnable noAnswer = () -> {
        if (waitingId == null) return;
        final String name = waitingName;
        waitingId = null;
        toast(text("Нет ответа от %1", name));
        changed();
    };

    public void cancelWaiting() {
        stopWaiting();
        changed();
    }

    private void stopWaiting() {
        waitingId = null;
        AndroidUtilities.cancelRunOnUIThread(noAnswer);
    }

    private void onAccept(int account, String from, JSONObject o) {
        if (!from.equals(waitingId)) return;
        final String name = !TextUtils.isEmpty(o.optString("n")) ? o.optString("n") : waitingName;
        stopWaiting();
        if (role != IDLE && !from.equals(peerId)) sayBye(false);
        role = REMOTE;
        relayRole = role;
        linkAccount = account;
        peerId = from;
        peerName = name;
        remoteQueue.clear();
        remoteIndex = 0;
        remoteNow = null;
        remoteNowKnown = false;
        remoteQk = null;
        lastStateSeq = -1;
        syncAskedAt = 0;
        remotePosMs = 0;
        remoteLiked = false;
        remoteDuration = 0;
        remotePlaying = false;
        remoteAt = now(account);
        remoteLocalAt = SystemClock.elapsedRealtime();
        remoteLagMs = 0;
        recordedKey = null;
        sentForYouKey = castForYouKey; // the cast carried it
        if (forYouHub != null) forYouHub.removeListener(forYouWatch);
        forYouHub = MusicHub.getInstance(account);
        forYouHub.addListener(forYouWatch);
        becameRemoteAt = SystemClock.elapsedRealtime();
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        if (playing != null && !controller.isMessagePaused()) controller.pauseMessage(playing);
        // Telegram's notification of the paused song here goes away: the remote one shows the song of the host
        AndroidUtilities.runOnUIThread(() -> {
            if (role == REMOTE) {
                try {
                    ApplicationLoader.applicationContext.stopService(new Intent(ApplicationLoader.applicationContext, MusicPlayerService.class));
                } catch (Exception e) {
                    FileLog.e(e);
                }
            }
        }, 800);
        journal("link start with " + name + " as remote");
        heardHost();
        changed();
        showConnected(name);
    }

    /** v1.3: on the device that asked, the sheet closes and a message says it is connected. */
    private static void showConnected(String name) {
        org.telegram.ui.MusicCastSheet.closeCurrent();
        final String text = TgLang.tr("Подключено к %1", name);
        final LaunchActivity activity = LaunchActivity.instance;
        if (!ApplicationLoader.mainInterfacePaused && activity != null && !activity.isFinishing()) {
            try {
                new AlertDialog.Builder(activity)
                        .setMessage(text)
                        .setPositiveButton(TgLang.tr("ОК"), null)
                        .show();
                return;
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
        toast(text);
    }

    // ===================================================================== Remote: what the user plays goes to the host

    /**
     * MusicHub.play on a remote: the list does not play here, the host gets it ("load"). The song that already plays
     * there is paused or resumed instead. False when this device is not a remote.
     */
    public static boolean playOnHost(ArrayList<MusicHub.Track> list, MusicHub.Track track) {
        if (instance == null || instance.role != REMOTE || track == null) return false;
        final Song now = instance.getShownSong();
        if (now != null && now.track().key().equals(track.key())) {
            if (instance.pendingSong != null) return true; // it is starting already
            instance.remoteCommand(instance.remotePlaying ? "pause" : "play", 0);
            return true;
        }
        final JSONArray q = new JSONArray();
        int index = list != null ? list.indexOf(track) : -1;
        if (index < 0) {
            q.put(songOf(track));
            index = 0;
        } else {
            for (MusicHub.Track t : list) q.put(songOf(t));
        }
        instance.loadOnHost(q, index);
        return true;
    }

    /**
     * MediaController.playMessage on a remote (a song of a chat, the profile music, a system button): it does not play
     * here; the queue it came with goes to the host, and the paused song of this device resumes the host instead.
     */
    public static boolean playOnHost(MessageObject message) {
        if (instance == null || instance.role != REMOTE || message == null || !message.isMusic()) return false;
        final MediaController controller = MediaController.getInstance();
        final MessageObject current = controller.getPlayingMessageObject();
        if (current != null && current.getId() == message.getId() && current.getDialogId() == message.getDialogId()) {
            instance.remoteCommand("play", 0);
            return true;
        }
        final ArrayList<MessageObject> order = controller.getPlayOrder();
        int index = indexOf(order, message);
        final JSONArray q = new JSONArray();
        if (index < 0) {
            q.put(songOf(message));
            index = 0;
        } else {
            for (MessageObject m : order) q.put(songOf(m));
        }
        instance.loadOnHost(q, index);
        return true;
    }

    private static JSONObject songOf(MusicHub.Track t) {
        if (t.message != null) return songOf(t.message);
        final JSONObject o = new JSONObject();
        try {
            o.put("a", t.artist != null ? t.artist : "");
            o.put("ti", t.title != null ? t.title : "");
            o.put("d", t.duration);
        } catch (Exception ignore) {
        }
        return o;
    }

    private void loadOnHost(JSONArray q, int index) {
        if (q == null || index < 0 || index >= q.length()) return;
        sendLoad(q, index);
    }

    // ===================================================================== Remote

    private boolean lostAsked;
    private static final long LOST_ASK_MS = 20_000;

    private final Runnable lost = () -> {
        if (role != REMOTE) return;
        if (!lostAsked) {
            // nothing from the host for a while: it is asked once ("who" is answered by "here"), then 20 s more
            lostAsked = true;
            journal("host silent " + LOST_MS / 1000 + "s: asking");
            final JSONObject o = command(linkAccount, "who", null);
            try {
                o.put("n", deviceName());
                o.put("p", "android");
            } catch (Exception ignore) {
            }
            send(linkAccount, o);
            AndroidUtilities.runOnUIThread(this.lost, LOST_ASK_MS);
            return;
        }
        final String name = peerName;
        endLink("lost");
        toast(text("Связь с %1 потеряна", name));
    };

    private void heardHost() {
        lostAsked = false;
        AndroidUtilities.cancelRunOnUIThread(lost);
        AndroidUtilities.runOnUIThread(lost, LOST_MS);
    }

    private void onState(JSONObject o) {
        // v1.5: scheduled messages come in no fixed order: an older state is dropped, never applied over a newer one
        final long seq = o.optLong("s");
        if (seq <= lastStateSeq) {
            journal("state s" + seq + " dropped (last s" + lastStateSeq + ")");
            return;
        }
        lastStateSeq = seq;
        onAck(o.optLong("ack"));
        final JSONArray q = o.optJSONArray("q");
        if (q != null) {
            remoteQueue.clear();
            for (int k = 0; k < q.length(); k++) remoteQueue.add(songFrom(q.optJSONObject(k)));
            remoteQk = o.optString("qk", null);
            final MusicHub hub = MusicHub.getInstance(linkAccount);
            final int from = Math.max(0, o.optInt("i"));
            for (int k = from; k < remoteQueue.size() && k < from + 15; k++) hub.coverFor(remoteQueue.get(k).track());
        }
        remoteIndex = o.optInt("i");
        String match = "old host";
        if (o.has("now")) {
            final JSONObject now = o.optJSONObject("now");
            remoteNow = now != null ? songFrom(now) : null;
            remoteNowKnown = true;
            final String qk = o.optString("qk", null);
            final Song listed = remoteIndex >= 0 && remoteIndex < remoteQueue.size() ? remoteQueue.get(remoteIndex) : null;
            final boolean sameQueue = q != null || qk == null || qk.equals(remoteQk);
            final boolean sameSong = remoteNow == null ? listed == null
                    : listed != null && listed.track().key().equals(remoteNow.track().key());
            match = sameSong ? "match" : "mismatch";
            if (!sameQueue || !sameSong) {
                match += sameQueue ? "" : " qk";
                remoteIndex = -1; // "now" is shown, nothing in the list is marked until the full state comes
                askSync();
            }
        }
        final String fyk = o.optString("fyk", null);
        if (fyk != null && forYouHub != null) {
            final String mine = forYouListKey(forYouHub.forYou);
            if (!fyk.equals(mine) && SystemClock.elapsedRealtime() - forYouResentAt >= FOR_YOU_RESEND_MS) {
                forYouResentAt = SystemClock.elapsedRealtime();
                journal("fyk " + fyk + " is not ours " + mine + ": fy again");
                sendForYou();
            }
        }
        journal("state s" + seq + " applied i" + o.optInt("i") + " qk " + o.optString("qk", "-") + (q != null ? " q" + q.length() : "") + " now " + match);
        // v2.0: a play / pause / seek of this device stays shown until the host says it applied it (ack): an older state
        // made before it must not jump the button or the line back
        final long ack = o.optLong("ack");
        final long nowLocal = SystemClock.elapsedRealtime();
        final boolean keepPlay = playSeq > 0 && ack < playSeq && nowLocal - playSeqAt < OPTIMISTIC_MS;
        final boolean keepPos = keepPlay || seekSeq > 0 && ack < seekSeq && nowLocal - seekSeqAt < OPTIMISTIC_MS;
        remoteDuration = o.optInt("dur");
        if (!keepPlay) remotePlaying = o.optBoolean("play");
        remoteClosed = o.optBoolean("x") && !remotePlaying;
        if (o.has("rp") && SystemClock.elapsedRealtime() - repeatSentAt > 4000) applyRepeat(o.optInt("rp") != 0);
        if (o.has("vol") && volumePending < 0 && SystemClock.elapsedRealtime() - volumeSentAt > 1500) {
            remoteVolume = Math.max(0, Math.min(1, o.optDouble("vol", remoteVolume)));
        }
        // the heart of this device stays until the host applied it: an older state must not flip it back
        if (!(likeSeq > 0 && ack < likeSeq && nowLocal - likeSeqAt < OPTIMISTIC_MS)) remoteLiked = o.optBoolean("lk");
        remoteAt = o.optLong("at");
        if (!keepPos) {
            remotePosMs = Math.round(o.optDouble("pos", 0) * 1000); // fractional seconds since v1.2
            // the position runs on from the moment the host made the state: its milliseconds when it sent them
            final long madeMs = o.has("atms") ? o.optLong("atms") : remoteAt * 1000L;
            remoteLocalAt = nowLocal;
            remoteLagMs = Math.max(0, Math.min(MAX_SKEW * 1000L, ConnectionsManager.getInstance(linkAccount).getCurrentTimeMillis() - madeMs));
        }
        rememberQueue(o);
        // v1.4: a song the host started counts in our history, as if it played here ("fy" in a state is ignored)
        final Song current = getRemoteSong();
        if (current != null) {
            final String key = current.track().key();
            if (!key.equals(recordedKey)) {
                recordedKey = key;
                MusicHub.getInstance(linkAccount).recordPlayedElsewhere(current.track());
            }
        }
        final boolean wasPending = pendingSong != null, wantedPlay = pendingWantPlay;
        checkPending(ack);
        if (wasPending && pendingSong == null && !wantedPlay && remotePlaying) {
            // paused while it was starting: the host pauses it now that it plays
            remoteCommand("pause", 0);
        }
        changed();
    }

    /** A button of the remote sheet: play, pause, next, prev, seek (value: seconds) or jump (value: place in the queue). */
    public void remoteCommand(String what, int value) {
        if (isDevice()) {
            TgDeviceMusic.command(what, value);
            return;
        }
        if (role != REMOTE) return;
        switch (what) {
            case "next":
                moveBy(1);
                return;
            case "prev":
                moveBy(-1);
                return;
            case "jump":
                jumpTo(value);
                return;
        }
        if (pendingSong != null) {
            // the chosen song is still starting: play / pause is remembered for it, a seek or a heart waits for it
            if ("play".equals(what) || "pause".equals(what)) {
                pendingWantPlay = "play".equals(what);
                changed();
            }
            return;
        }
        final boolean moves = "seek".equals(what);
        final JSONObject o = command(linkAccount, "cmd", peerId);
        try {
            o.put("c", what);
            // v2.0: the value goes in "val"; "v" is the version of the protocol (a heart off or a seek at 0 put there made
            // the other side drop the command as one of an old version)
            if ("seek".equals(what) || "like".equals(what)) o.put("val", value);
            if ("jump".equals(what)) o.put("i", value);
            if (closeNext && "pause".equals(what)) o.put("x", 1);
        } catch (Exception ignore) {
        }
        if ("like".equals(what)) { // the heart answers at once, the state confirms it
            remoteLiked = value != 0;
            likeSeq = o.optLong("s");
            likeSeqAt = SystemClock.elapsedRealtime();
        }
        // the sheet shows it at once, the state of the host comes a moment later
        if ("play".equals(what) || "pause".equals(what)) {
            remotePosMs = getRemotePositionMs();
            remoteAt = now(linkAccount);
            remoteLocalAt = SystemClock.elapsedRealtime();
            remoteLagMs = 0;
            remotePlaying = "play".equals(what);
        }
        if ("play".equals(what) || "pause".equals(what)) {
            playSeq = o.optLong("s");
            playSeqAt = SystemClock.elapsedRealtime();
        }
        if (moves) {
            // the line moves here at once; the states made before the host applied it do not move it back
            remotePosMs = Math.max(0, value) * 1000L;
            remoteLocalAt = SystemClock.elapsedRealtime();
            remoteLagMs = 0;
            seekSeq = o.optLong("s");
            seekSeqAt = remoteLocalAt;
        }
        sendPending(o);
        changed();
    }

    /** "Забрать сюда": the host stops, the song goes on here from the same place. */
    public void takeHere() {
        if (role != REMOTE) return;
        final int account = linkAccount;
        final ArrayList<Song> queue = new ArrayList<>(remoteQueue);
        final int index = remoteIndex, position = getRemotePosition();
        final JSONArray ids = lastQueue;
        sayBye(true);
        endLink("take here");
        if (queue.isEmpty()) return;
        // the messages of the host are fetched by their ids; a song without one is found by name
        final JSONArray q = new JSONArray();
        for (Song s : queue) {
            final JSONObject o = new JSONObject();
            try {
                o.put("a", s.artist);
                o.put("ti", s.title);
                o.put("d", s.duration);
            } catch (Exception ignore) {
            }
            q.put(o);
        }
        playQueue(account, ids != null && ids.length() == q.length() ? ids : q, index, position, true, true);
    }

    private JSONArray lastQueue; // the queue of the last state as it came, with the ids of the messages

    /** "Отключиться" / "Отключить": the link ends, the host keeps playing. */
    public void disconnect() {
        if (role == IDLE) {
            TgDeviceMusic.close();
            return;
        }
        sayBye(false);
        endLink("disconnect");
    }

    private void sayBye(boolean take) {
        if (role == IDLE || peerId == null) return;
        final JSONObject o = command(linkAccount, "bye", peerId);
        try {
            o.put("take", take);
        } catch (Exception ignore) {
        }
        send(linkAccount, o);
    }

    private void endLink(String reason) {
        if (role != IDLE) journal("link end (" + reason + ") with " + peerName + " as " + (role == HOST ? "host" : "remote"));
        role = IDLE;
        relayRole = role;
        hostClosed = remoteClosed = false;
        pendingCmds.clear();
        pendingSince.clear(); pendingLast.clear(); pendingSends.clear();
        AndroidUtilities.cancelRunOnUIThread(resendTick);
        peerAck = 0;
        stateInFlight = false;
        statePending = false;
        lostAsked = false;
        busySince = 0;
        AndroidUtilities.cancelRunOnUIThread(unbusy);
        clearPending();
        unsentMove = null;
        AndroidUtilities.cancelRunOnUIThread(flushMove);
        playSeq = seekSeq = likeSeq = 0;
        remoteVolume = -1;
        volumePending = -1;
        AndroidUtilities.cancelRunOnUIThread(volumeFlush);
        AndroidUtilities.cancelRunOnUIThread(bufferWatch);
        peerId = null;
        peerName = null;
        remoteQueue.clear();
        lastQueue = null;
        sentQueueKey = null;
        if (hostForYou != null && !hostForYou.isEmpty()) {
            // the "For you" of the device that controlled this one stays, saved as our own
            MusicHub.getInstance(linkAccountOr()).adoptForYou(hostForYou);
        }
        hostForYou = null;
        hostForYouTarget = null;
        MusicHub.getInstance(linkAccountOr()).forYouHeld = false;
        MusicHub.releaseForYouAll();
        AndroidUtilities.cancelRunOnUIThread(forYouSoon);
        sentForYouKey = null;
        recordedKey = null;
        if (forYouHub != null) {
            forYouHub.removeListener(forYouWatch);
            forYouHub = null;
        }
        hostStarting = false;
        AndroidUtilities.cancelRunOnUIThread(lost);
        AndroidUtilities.cancelRunOnUIThread(heartbeat);
        AndroidUtilities.cancelRunOnUIThread(stateSoon);
        changed();
    }

    private void onBye(JSONObject o) {
        final boolean stop = role == HOST && o.optBoolean("take");
        endLink(stop ? "bye take" : "bye");
        if (stop) stopHere();
    }

    // The music went to the other device ("Забрать сюда", or the user played something there): it stops here. A song that
    // is still loading, a queue that is still being found, or a song that comes next a moment later must not start either.
    private long silentUntil;
    private MessageObject silenced; // the song that was stopped: the user may start it again here, it is not paused twice

    private void stopHere() {
        MusicHub.getInstance(linkAccountOr()).cancelStart();
        silentUntil = SystemClock.elapsedRealtime() + SILENT_MS;
        pausedStart = false;
        hostStarting = false;
        final MediaController controller = MediaController.getInstance();
        silenced = controller.getPlayingMessageObject();
        if (silenced != null) controller.pauseMessage(silenced, false);
        keepSilent.run();
    }

    private int linkAccountOr() {
        return linkAccount >= 0 ? linkAccount : UserConfig.selectedAccount;
    }

    private final Runnable keepSilent = new Runnable() {
        @Override
        public void run() {
            AndroidUtilities.cancelRunOnUIThread(this);
            if (role != IDLE || SystemClock.elapsedRealtime() > silentUntil) return; // a new link, or the time is over
            final MediaController controller = MediaController.getInstance();
            final MessageObject playing = controller.getPlayingMessageObject();
            // a song that came after the stopped one (the next of the queue, one that was loading) is paused at once
            if (playing != null && playing.isMusic() && playing != silenced
                    && (!controller.isMessagePaused() || controller.isDownloadingCurrentMessage())) {
                controller.pauseMessage(playing, false);
                silenced = playing;
            } else if (playing != null && playing == silenced && controller.isDownloadingCurrentMessage()) {
                controller.pauseMessage(playing, false); // it would start as soon as its file is there
            }
            AndroidUtilities.runOnUIThread(this, 150);
        }
    };

    // ===================================================================== A cast that came here

    private void onCast(int account, String from, JSONObject o) {
        if (incoming != null) {
            sendDecline(incomingAccount, incoming.optString("from")); // one question at a time: the newer one asks
        }
        closePrompt();
        incoming = o;
        incomingAccount = account;
        updateAwake();
        final String name = o.optString("n", from);
        final JSONArray q = o.optJSONArray("q");
        // v1.3: only a remote is asked for (no music there): it asks too, in its own words
        final boolean onlyRemote = q == null || q.length() == 0;
        final JSONObject song = !onlyRemote ? q.optJSONObject(Math.max(0, Math.min(o.optInt("i"), q.length() - 1))) : null;
        final String title = onlyRemote ? TgLang.tr("%1 хочет подключиться", name) : TgLang.tr("Включить здесь?");
        final String what = onlyRemote ? TgLang.tr("Управлять музыкой этого устройства с %1?", name)
                : name + ": " + songText(song != null ? song.optString("a") : "", song != null ? song.optString("ti") : "");
        final String yes = onlyRemote ? TgLang.tr("Разрешить") : TgLang.tr("Слушать");
        AndroidUtilities.runOnUIThread(promptTimeout, PROMPT_MS);
        final LaunchActivity activity = LaunchActivity.instance;
        if (!ApplicationLoader.mainInterfacePaused && activity != null && !activity.isFinishing()) {
            try {
                incomingDialog = new AlertDialog.Builder(activity)
                        .setTitle(title)
                        .setMessage(what)
                        .setPositiveButton(yes, (d, w) -> acceptIncoming())
                        .setNegativeButton(TgLang.tr("Нет"), (d, w) -> declineIncoming())
                        .create();
                incomingDialog.setOnCancelListener(d -> declineIncoming());
                incomingDialog.show();
                return;
            } catch (Exception e) {
                FileLog.e(e);
                incomingDialog = null;
            }
        }
        showNotification(title, what, yes);
    }

    private final Runnable promptTimeout = () -> {
        if (incoming != null) declineIncoming();
    };

    private void showNotification(String title, String what, String yes) {
        final Context context = ApplicationLoader.applicationContext;
        try {
            final NotificationManager manager = (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
            if (Build.VERSION.SDK_INT >= 26) {
                final NotificationChannel channel = new NotificationChannel(CHANNEL, TgLang.tr("Слушать на устройстве"), NotificationManager.IMPORTANCE_HIGH);
                manager.createNotificationChannel(channel);
            }
            final Intent open = new Intent(context, LaunchActivity.class).setAction(ACTION_ACCEPT).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            final PendingIntent accept = PendingIntent.getActivity(context, 1, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
            final Intent no = new Intent(ACTION_DECLINE).setComponent(new ComponentName(context, MusicPlayerReceiver.class));
            final PendingIntent decline = PendingIntent.getBroadcast(context, 2, no, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
            final NotificationCompat.Builder builder = new NotificationCompat.Builder(context, CHANNEL)
                    .setSmallIcon(R.drawable.tgmusic_notification)
                    .setContentTitle(title)
                    .setContentText(what)
                    .setPriority(NotificationCompat.PRIORITY_HIGH)
                    .setCategory(NotificationCompat.CATEGORY_CALL)
                    .setAutoCancel(true)
                    .setTimeoutAfter(PROMPT_MS)
                    .setContentIntent(accept)
                    .setDeleteIntent(decline)
                    .addAction(0, yes, accept)
                    .addAction(0, TgLang.tr("Нет"), decline);
            manager.notify(NOTIFICATION_ID, builder.build());
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private void closePrompt() {
        AndroidUtilities.cancelRunOnUIThread(promptTimeout);
        if (incomingDialog != null) {
            final AlertDialog dialog = incomingDialog;
            incomingDialog = null;
            dialog.setOnCancelListener(null);
            try {
                dialog.dismiss();
            } catch (Exception ignore) {
            }
        }
        try {
            final NotificationManager manager = (NotificationManager) ApplicationLoader.applicationContext.getSystemService(Context.NOTIFICATION_SERVICE);
            manager.cancel(NOTIFICATION_ID);
        } catch (Exception ignore) {
        }
    }

    private void sendDecline(int account, String to) {
        if (TextUtils.isEmpty(to)) return;
        send(account, command(account, "decline", to));
    }

    /** "Слушать" (the dialog, or a tap on the notification): the queue plays here and this device is the host. */
    public void acceptIncoming() {
        final JSONObject o = incoming;
        final int account = incomingAccount;
        incoming = null;
        closePrompt();
        if (o == null) return;
        final String from = o.optString("from");
        if (role != IDLE && !from.equals(peerId)) sayBye(false);
        stopWaiting();
        peerAck = o.optLong("s"); // v1.7: the cast is acked by the first state
        final JSONObject answer = command(account, "accept", from);
        try {
            answer.put("n", deviceName());
        } catch (Exception ignore) {
        }
        send(account, answer);
        journal("link start with " + o.optString("n", from) + " as host");
        sweepScheduled(account); // leftovers of earlier links do not count toward the limit
        role = HOST;
        relayRole = role;
        linkAccount = account;
        peerId = from;
        peerName = o.optString("n", from);
        sentQueueKey = null;
        final JSONArray fy = o.optJSONArray("fy");
        hostForYou = null;
        hostForYouTarget = null;
        MusicHub.getInstance(account).forYouHeld = true; // our own "For you" is not gathered while the remote's is shown
        if (fy != null) takeForYou(account, forYouFrom(fy)); // the "For you" of the device that controls this one
        hostStarting = true;
        hostStartedAt = SystemClock.elapsedRealtime();
        remoteHeardAt = hostStartedAt;
        remoteSeenOnlineAt = 0;
        remoteAskedAt = 0;
        AndroidUtilities.cancelRunOnUIThread(lost);
        AndroidUtilities.cancelRunOnUIThread(heartbeat);
        AndroidUtilities.runOnUIThread(heartbeat, HEARTBEAT_MS);
        // the position the sender had when it asked, and the time it took to answer
        final boolean play = o.optBoolean("play", true);
        int pos = o.optInt("pos");
        if (play) pos += Math.max(0, now(account) - o.optLong("at"));
        final JSONArray q = o.optJSONArray("q");
        final MessageObject before = MediaController.getInstance().getPlayingMessageObject();
        pauseWhenStarts = null;
        if (q != null && q.length() > 0) {
            playQueue(account, q, o.optInt("i"), pos, play, true);
        } else {
            hostStarting = false;
            scheduleState();
        }
        if (!play && q != null && q.length() > 0) pausedStart = true;
        changed();
    }

    private boolean pausedStart;

    /** A song chosen on this device: the paused start a cast asked for (its song was there already, so it never
     * started and the mark stayed) is not of this one; it paused the next song the user chose here. */
    public void choseHere() {
        if (pausedStart) journal("paused start dropped: a song chosen here");
        pausedStart = false;
    }

    /** "Нет", the notification swiped away, or no answer for a minute. */
    public void declineIncoming() {
        final JSONObject o = incoming;
        incoming = null;
        closePrompt();
        if (o != null) sendDecline(incomingAccount, o.optString("from"));
        updateAwake();
    }

    // ===================================================================== Host

    private final Runnable heartbeat = () -> {
        if (role != HOST) return;
        if (remoteGone()) return;
        AndroidUtilities.runOnUIThread(this.heartbeat, HEARTBEAT_MS); // a sent state sets the next one by itself
        sendState();
    };

    // v2.0: the remote that went away (its app closed, the computer asleep, the line cut) does not leave this device in
    // the cast for hours: while our server works, a remote that has not asked it for messages for 3 minutes and has sent
    // nothing is asked once ("who", answered by "here"); with no answer in 40 s the cast ends here.
    private static final long REMOTE_QUIET_MS = 180_000, REMOTE_ASK_MS = 40_000;
    private long remoteHeardAt, remoteAskedAt, remoteSeenOnlineAt;

    private boolean remoteGone() {
        final long now = SystemClock.elapsedRealtime();
        if (remoteHeardAt == 0) remoteHeardAt = now;
        final boolean relayWorks = relayUsable() && now - relayOkAt < 60_000;
        if (!relayWorks) return false; // nothing to judge by: the link stays
        if (peerId != null && relayOnline.contains(peerId)) remoteSeenOnlineAt = now;
        if (remoteSeenOnlineAt == 0) remoteSeenOnlineAt = now;
        final long quiet = now - Math.max(remoteHeardAt, remoteSeenOnlineAt);
        if (quiet < REMOTE_QUIET_MS) return false;
        if (remoteAskedAt == 0) {
            remoteAskedAt = now;
            journal("remote silent " + quiet / 1000 + "s and not on the relay: asking");
            final JSONObject o = command(linkAccount, "who", null);
            try {
                o.put("n", deviceName());
                o.put("p", "android");
            } catch (Exception ignore) {
            }
            send(linkAccount, o);
            AndroidUtilities.cancelRunOnUIThread(this.heartbeat);
            AndroidUtilities.runOnUIThread(this.heartbeat, REMOTE_ASK_MS);
            return true;
        }
        if (now - remoteAskedAt < REMOTE_ASK_MS) return false;
        final String name = peerName;
        endLink("remote lost");
        toast(text("Связь с %1 потеряна", name));
        changed();
        return true;
    }

    private final Runnable stateSoon = this::sendState;

    private void scheduleState() {
        if (role != HOST) return;
        AndroidUtilities.cancelRunOnUIThread(stateSoon);
        // through our server a state costs nothing: it goes almost at once (the events of one change still make one)
        final boolean viaRelay = relayUsable() && peerId != null && relayOnline.contains(peerId);
        AndroidUtilities.runOnUIThread(stateSoon, viaRelay ? STATE_DELAY_RELAY_MS : STATE_DELAY_MS);
    }

    private static final long STATE_DELAY_RELAY_MS = 150;

    // v2.0: a state went while the song was still loading: the moment the sound starts, the remote is told
    private final Runnable bufferWatch = new Runnable() {
        @Override
        public void run() {
            AndroidUtilities.cancelRunOnUIThread(this);
            if (role != HOST) return;
            if (soundStarting(MediaController.getInstance().getPlayingMessageObject())) {
                AndroidUtilities.runOnUIThread(this, 250);
            } else {
                scheduleState();
            }
        }
    };

    // One state in flight at a time; what changes meanwhile goes in the next one, made when the last is done. A failed one
    // (FLOOD_WAIT_X, too many scheduled, anything) is made anew after X s (or 3 s): the newest state is never dropped.
    private boolean stateInFlight, statePending;
    private long orderWaitSince;
    private static final long ORDER_WAIT_MS = 2000;
    private long emptySince;
    private static final long EMPTY_HOLD_MS = 5000;

    // v1.8: Telegram limits the messages of one account (both devices share it): FLOOD_WAIT_X stops every send for X s,
    // and a state goes at most once in STATE_GAP_MS; what changes meanwhile goes in the next one.
    private long floodUntil, lastStateAt;
    private static final long STATE_GAP_MS = 5000;

    private void sendState() {
        if (role != HOST) return;
        if (stateInFlight) {
            statePending = true;
            return;
        }
        final long nowMs = SystemClock.elapsedRealtime();
        // through our server there is no limit of messages: no gap (v1.9)
        final boolean viaRelay = relayUsable() && peerId != null && relayOnline.contains(peerId);
        final long allowedAt = Math.max(floodUntil, lastStateAt + (viaRelay ? 0 : STATE_GAP_MS));
        if (nowMs < allowedAt) {
            AndroidUtilities.cancelRunOnUIThread(stateSoon);
            AndroidUtilities.runOnUIThread(stateSoon, allowedAt - nowMs);
            return;
        }
        if (hostStarting && SystemClock.elapsedRealtime() - hostStartedAt < START_LIMIT_MS) return; // the new queue is not on yet
        hostStarting = false;
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        // between two songs nothing plays for a moment: "nothing" is sent only when it lasts
        if (playing == null && sentCount > 0) {
            final long now = SystemClock.elapsedRealtime();
            if (emptySince == 0) emptySince = now;
            if (now - emptySince < EMPTY_HOLD_MS) {
                AndroidUtilities.cancelRunOnUIThread(stateSoon);
                AndroidUtilities.runOnUIThread(stateSoon, 1000);
                return;
            }
        } else {
            emptySince = 0;
        }
        final JSONObject o = command(linkAccount, "state", peerId);
        try {
            final ArrayList<MessageObject> order = playing != null ? controller.getPlayOrder() : new ArrayList<>();
            int index = playing != null ? indexOf(order, playing) : -1;
            if (playing != null && index < 0) {
                order.clear();
                order.add(playing);
                index = 0;
            }
            if (playing != null && indexOf(controller.getPlayOrder(), playing) < 0 && !controller.getPlayOrder().isEmpty()) {
                // the song is on but the queue is not set yet (a tap in a chat, the hub still placing it): a moment later
                final long now = SystemClock.elapsedRealtime();
                if (orderWaitSince == 0) orderWaitSince = now;
                if (now - orderWaitSince < ORDER_WAIT_MS) {
                    AndroidUtilities.cancelRunOnUIThread(stateSoon);
                    AndroidUtilities.runOnUIThread(stateSoon, 400);
                    return;
                }
            }
            orderWaitSince = 0;
            final StringBuilder key = new StringBuilder();
            for (MessageObject m : order) key.append(keyOf(m)).append(',');
            final String queueKey = key.toString();
            o.put("now", playing != null ? withCover(songOf(playing), playing) : JSONObject.NULL); // v1.5: always what plays
            // v1.6: the key of the "For you" shown here (the remote's once it came, else our own)
            o.put("ack", peerAck); // v1.7: the newest cmd / fy / cast of the remote applied here
            o.put("fyk", forYouListKey(hostForYouTarget != null ? hostForYouTarget : MusicHub.getInstance(linkAccount).forYou));
            o.put("qk", Integer.toHexString(queueKey.hashCode()));
            final int shown = index - sentOffset;
            if (!queueKey.equals(sentQueueKey) || shown < 0 || shown >= sentCount) {
                final JSONArray q = new JSONArray();
                for (MessageObject m : order) q.put(songOf(m));
                o.put("q", q);
                o.put("i", Math.max(0, index));
                sentOffset = 0;
                putPlayback(o, playing);
                sentOffset = fit(o);
                sentCount = o.optJSONArray("q").length();
                sentQueueKey = queueKey;
            } else {
                o.put("i", shown);
                putPlayback(o, playing);
            }
        } catch (Exception e) {
            FileLog.e(e);
            return;
        }
        stateInFlight = true;
        lastStateAt = SystemClock.elapsedRealtime();
        final int account = linkAccount;
        send(account, o, error -> {
            stateInFlight = false;
            if (role != HOST || account != linkAccount) return;
            if (error != null) {
                sentQueueKey = null; // the remote did not get the queue: the next state carries it again
                statePending = false;
                AndroidUtilities.cancelRunOnUIThread(stateSoon);
                AndroidUtilities.runOnUIThread(stateSoon, waitOf(error) * 1000L);
                return;
            }
            if (statePending) {
                statePending = false;
                scheduleState();
            }
        });
        // the next heartbeat: every 15 s while playing (the remote's seconds stay in step), every minute while paused
        AndroidUtilities.cancelRunOnUIThread(heartbeat);
        AndroidUtilities.runOnUIThread(heartbeat, isMusicPlaying() ? HEARTBEAT_PLAYING_MS : HEARTBEAT_MS);
    }

    // v2.0: the song is heard only once its position moves: the player is "playing" (and not buffering) a moment
    // before the sound comes (the file opens, the decoder starts); the remote shows it playing only from then.
    private MessageObject soundSong;
    private long soundFirstMs = -1, soundSince;
    private boolean soundOn;
    private static final long SOUND_WAIT_MAX_MS = 8000;

    /** v2.0: the song of this device starts and is not heard yet (the file loads, the player buffers): since when, else 0. */
    public static long localStartingSince() {
        final MusicCast cast = getInstance();
        return cast.soundStarting(MediaController.getInstance().getPlayingMessageObject()) ? cast.soundSince : 0;
    }

    private boolean soundStarting(MessageObject playing) {
        if (!isMusicPlaying() || playing == null) return false;
        final MediaController controller = MediaController.getInstance();
        if (controller.isBuffering()) return true;
        final long ms = controller.getProgressMs(playing);
        if (playing != soundSong) {
            soundSong = playing;
            soundFirstMs = ms;
            soundSince = SystemClock.elapsedRealtime();
            soundOn = false;
        }
        if (!soundOn) {
            if (soundFirstMs < 0) soundFirstMs = ms;
            if ((ms >= 0 && soundFirstMs >= 0 && ms > soundFirstMs + 150)
                    || SystemClock.elapsedRealtime() - soundSince > SOUND_WAIT_MAX_MS) {
                soundOn = true;
            }
        }
        return !soundOn;
    }

    /** pos (fractional seconds), atms, dur (never 0 when the song knows its length), play, lk. */
    private void putPlayback(JSONObject o, MessageObject playing) throws org.json.JSONException {
        final MediaController controller = MediaController.getInstance();
        double pos = 0;
        int duration = 0;
        boolean liked = false;
        if (playing != null) {
            final long ms = controller.getProgressMs(playing);
            pos = ms >= 0 ? ms / 1000.0 : playing.audioProgressSec;
            duration = (int) Math.round(playing.getDuration());
            if (duration <= 0) {
                final long playerMs = controller.getDuration();
                if (playerMs > 0) duration = (int) Math.round(playerMs / 1000.0);
            }
            final MusicHub hub = MusicHub.getInstance(playing.currentAccount);
            if (duration <= 0) duration = hub.fromMessage(playing).duration;
            liked = hub.isFavorite(playing);
        }
        o.put("pos", Math.round(pos * 10) / 10.0);
        o.put("atms", ConnectionsManager.getInstance(linkAccount).getCurrentTimeMillis());
        o.put("dur", Math.max(0, duration));
        final boolean starting = soundStarting(playing);
        o.put("play", isMusicPlaying() && !starting); // v2.0: the remote's seconds run only when the sound does
        if (starting) {
            o.put("buf", true);
            AndroidUtilities.cancelRunOnUIThread(bufferWatch);
            AndroidUtilities.runOnUIThread(bufferWatch, 250);
        }
        o.put("lk", liked);
        if (isMusicPlaying()) hostClosed = false;
        if (hostClosed) o.put("x", true);
        o.put("rp", SharedConfig.repeatMode == 2 ? 1 : 0);
        o.put("vol", Math.round(localVolume() * 100) / 100.0);
    }

    /** The value of a seek / like: "val" since v2.0 ("v" is the version of the protocol, old senders overwrote it). */
    private static int valueOf(JSONObject o) {
        return o.has("val") ? o.optInt("val") : o.optInt("v");
    }

    private void onCmd(JSONObject o) {
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        switch (o.optString("c")) {
            case "play":
                if (playing != null && controller.isMessagePaused()) controller.playMessage(playing);
                break;
            case "pause":
                if (playing != null && !controller.isMessagePaused()) controller.pauseMessage(playing);
                if (o.optInt("x") != 0) {
                    hostClosed = true; // the cross of the remote: the player goes away here too
                    changed();
                }
                break;
            case "next":
                controller.playNextMessage();
                break;
            case "prev":
                controller.playPreviousMessage();
                break;
            case "seek":
                if (playing != null && playing.getDuration() > 0) {
                    controller.seekToProgress(playing, (float) Math.max(0, Math.min(1, valueOf(o) / playing.getDuration())));
                }
                break;
            case "jump":
                controller.playFromPlayOrder(o.optInt("i") + sentOffset);
                break;
            case "repeat":
                applyRepeat(valueOf(o) != 0);
                scheduleState();
                break;
            case "vol":
                applyingVolume = true;
                setLocalVolume(o.optDouble("val", localVolume()));
                applyingVolume = false;
                break;
            case "like":
                // the same as the heart here: the song goes to the saved music or out of it; the state tells the new heart
                if (playing != null && MusicHub.isSongMessage(playing)) {
                    final MusicHub hub = MusicHub.getInstance(playing.currentAccount);
                    final boolean want = valueOf(o) != 0;
                    if (hub.isFavorite(playing) != want) hub.setFavorite(playing, want);
                }
                break;
            case "sync":
                sentQueueKey = null; // the next state (debounced as any) carries the whole queue
                journal("sync asked: full state");
                break;
            case "load": {
                // the remote chose new music: it plays here as our own queue, without a question
                final JSONArray q = o.optJSONArray("q");
                if (q != null && q.length() > 0) {
                    silentUntil = 0;
                    pausedStart = false;
                    hostStarting = true;
                    hostStartedAt = SystemClock.elapsedRealtime();
                    playQueue(linkAccount, q, o.optInt("i"), o.optInt("pos"), true);
                }
                break;
            }
        }
        scheduleState();
    }

    @Override
    public void didReceivedNotification(int id, int account, Object... args) {
        if (id == NotificationCenter.didUpdateConnectionState) {
            if (role == IDLE || account != linkAccount) return;
            final int state = ConnectionsManager.getInstance(account).getConnectionState();
            final boolean connected = state == ConnectionsManager.ConnectionStateConnected;
            if (connected && !wasConnected) {
                journal("connection back");
                catchUpAt = 0;
                catchUp("connected");
            } else if (!connected && wasConnected) {
                journal("connection lost (state " + state + ")");
            }
            wasConnected = connected;
            return;
        }
        final MediaController controller = MediaController.getInstance();
        if (id == NotificationCenter.messagePlayingDidStart && pausedStart && role == HOST) {
            pausedStart = false;
            final MessageObject playing = controller.getPlayingMessageObject();
            if (playing != null && !controller.isMessagePaused()) controller.pauseMessage(playing, false);
        }
        if (role == HOST) {
            if (id == NotificationCenter.messagePlayingDidStart) hostStarting = false;
            scheduleState();
        } else if (role == REMOTE && id != NotificationCenter.messagePlayingDidSeek) {
            // a remote never plays here: what starts by a way that was not caught (a button of the system) is paused
            if (isMusicPlaying()) {
                final MessageObject playing = controller.getPlayingMessageObject();
                if (playing != null) controller.pauseMessage(playing, false);
            }
        }
    }

    /** Keeps the queue of the last state with the ids of its messages, for "Забрать сюда". */
    private void rememberQueue(JSONObject o) {
        final JSONArray q = o.optJSONArray("q");
        if (q != null) lastQueue = q;
    }
}
