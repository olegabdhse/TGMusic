package org.telegram.messenger;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.media.MediaMetadata;
import android.media.session.MediaController;
import android.media.session.MediaSessionManager;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.SystemClock;
import android.provider.Settings;
import android.service.notification.NotificationListenerService;
import android.service.notification.StatusBarNotification;
import android.text.TextUtils;

import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/*
TG Check: the music other apps play on the phone, as in the desktop app (window_system_music.cpp): a song listened to
for half a minute goes to the playlist of its app (Spotify, Yandex Music...) on the music page. Android lets an app see
the players of the others only when the user allows it the access to the notifications; the notifications themselves are
never read. Nothing leaves the phone.
*/
public class TgDeviceMusic extends NotificationListenerService {

    private static final long HEARD_AFTER_MS = 30_000, MIN_SONG_MS = 45_000, MAX_SONG_MS = 15 * 60_000, MAX_BROWSER_SONG_MS = 10 * 60_000;

    private static final Pattern NOISE = Pattern.compile("\\s*[(\\[][^)\\]]*(official|lyric|audio|video|клип|премьера|\\bhd\\b|\\b4k\\b)[^)\\]]*[)\\]]", Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE);
    private static final Pattern CHANNEL = Pattern.compile("(\\s*-\\s*topic|vevo)\\s*$", Pattern.CASE_INSENSITIVE);
    private static final Pattern SPLIT = Pattern.compile("^(.+?)\\s+[-–—]\\s+(.+)$");

    // ===================================================================== The setting

    private static SharedPreferences prefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_device_music", Context.MODE_PRIVATE);
    }

    private static ComponentName component() {
        return new ComponentName(ApplicationLoader.applicationContext, TgDeviceMusic.class);
    }

    /** Wanted by the user and allowed by Android. */
    public static boolean enabled() {
        return prefs().getBoolean("enabled", false) && allowed();
    }

    public static boolean allowed() {
        final String list = Settings.Secure.getString(ApplicationLoader.applicationContext.getContentResolver(), "enabled_notification_listeners");
        if (TextUtils.isEmpty(list)) return false;
        for (String name : list.split(":")) {
            if (component().equals(ComponentName.unflattenFromString(name))) return true;
        }
        return false;
    }

    public static void setEnabled(boolean value) {
        prefs().edit().putBoolean("enabled", value).apply();
        ensure();
        if (value && allowed() && Build.VERSION.SDK_INT >= 24) requestRebind(component());
    }

    /** The page of the system where the access is given. */
    public static Intent accessIntent() {
        if (Build.VERSION.SDK_INT >= 30) {
            return new Intent(Settings.ACTION_NOTIFICATION_LISTENER_DETAIL_SETTINGS)
                .putExtra(Settings.EXTRA_NOTIFICATION_LISTENER_COMPONENT_NAME, component().flattenToString());
        }
        return new Intent("android.settings.ACTION_NOTIFICATION_LISTENER_SETTINGS");
    }

    // ===================================================================== The players

    /*
    The players are watched by the app itself, not by this service: Android needs the service only as the sign that the
    access is given. The system (and some phones on their own) disconnects the service at any time, and the songs must
    still be kept while the app lives.
    */
    private static final long PAUSED_SHOWN_MS = 30 * 60_000;

    /** One player of another app. */
    private static class Player extends MediaController.Callback {
        final MediaController controller;
        PlaybackState state;
        Song song;
        String key;
        long since, heardFor; // since: the time up to which heardFor is counted, 0 while it does not play
        long startedAt, pausedAt;
        boolean kept, closed;
        boolean released, asking; // a browser or a video app: the catalogues of music know this song
        int asked;

        Player(MediaController controller) {
            this.controller = controller;
        }

        boolean playing() {
            if (state == null) return false;
            final int now = state.getState();
            // between two songs a player loads the next one: it is not stopped
            return now == PlaybackState.STATE_PLAYING || startedAt > pausedAt && (now == PlaybackState.STATE_BUFFERING
                || now == PlaybackState.STATE_SKIPPING_TO_NEXT || now == PlaybackState.STATE_SKIPPING_TO_PREVIOUS || now == PlaybackState.STATE_SKIPPING_TO_QUEUE_ITEM);
        }

        @Override
        public void onPlaybackStateChanged(PlaybackState value) {
            final boolean was = since != 0;
            takeState(value);
            if (was != (since != 0)) changed(); // some players tell their position every second: the lines read it by themselves
        }

        @Override
        public void onMetadataChanged(MediaMetadata data) {
            takeSong(data);
            changed();
        }

        @Override
        public void onSessionDestroyed() {
            settle(this);
            players.remove(this);
            changed();
        }

        void takeState(PlaybackState value) {
            settle(this);
            final boolean was = state != null && playing();
            state = value;
            final boolean plays = playing();
            final long now = SystemClock.elapsedRealtime();
            if (plays && !was) {
                startedAt = Math.max(now, pausedAt + 1);
                closed = false;
            } else if (!plays && was) {
                pausedAt = now;
            }
            since = plays ? now : 0;
        }

        void takeSong(MediaMetadata data) {
            settle(this); // the song before is counted up to now
            final Song next = data != null ? read(controller.getPackageName(), data) : null;
            final String nextKey = next != null ? next.source + "\n" + next.title.toLowerCase() + "\n" + next.artist.toLowerCase() : null;
            if (next != null) rememberApp(next.source, controller.getPackageName());
            if (TextUtils.equals(nextKey, key)) {
                if (next != null && song != null) { // its length or its cover came later
                    next.shown = song.shown;
                    next.picture = song.picture;
                    if (next.shown != null && next.duration > 0) next.shown.duration = (int) (next.duration / 1000);
                    song = next;
                    if (next.picture == null) keepPicture(this, next, data);
                }
                return;
            }
            key = nextKey;
            song = next;
            heardFor = 0;
            kept = false;
            released = asking = false;
            asked = 0;
            if (next != null) {
                keepPicture(this, next, data);
                // the notification or the picture itself often comes a moment later than the song
                AndroidUtilities.runOnUIThread(() -> lookAgain(this, next), 2500);
                AndroidUtilities.runOnUIThread(() -> lookAgain(this, next), 10_000);
            }
        }
    }

    private static void lookAgain(Player player, Song song) {
        if (song == null || player.song != song || song.cover != null || song.picture != null) return;
        final MediaMetadata data = player.controller.getMetadata();
        if (data == null) return;
        final Song now = read(player.controller.getPackageName(), data);
        if (now != null && now.title.equals(song.title) && now.artist.equals(song.artist)) keepPicture(player, song, data);
    }

    private static final java.util.ArrayList<Player> players = new java.util.ArrayList<>();
    private static MediaSessionManager manager;
    private static final Runnable check = TgDeviceMusic::check;
    private static final MediaSessionManager.OnActiveSessionsChangedListener sessions = TgDeviceMusic::take;

    private static volatile TgDeviceMusic service;

    @Override
    public void onListenerDisconnected() {
        super.onListenerDisconnected();
        service = null;
        MusicJournal.add("device music: notifications off");
    }

    @Override
    public void onListenerConnected() {
        super.onListenerConnected();
        service = this;
        MusicJournal.add("device music: notifications on");
        ApplicationLoader.postInitApplication(); // the system may start the app only for this service
        AndroidUtilities.runOnUIThread(() -> {
            ensure();
            for (Player player : players) lookAgain(player, player.song); // the pictures missed while it was off
        });
    }

    /** Starts to watch when it is wanted and allowed; called at the start of the app and each time it is opened. */
    public static void ensure() {
        if (ApplicationLoader.applicationContext == null) return;
        try {
            if (!enabled()) {
                stop();
                return;
            }
            if (manager == null) {
                final MediaSessionManager m = (MediaSessionManager) ApplicationLoader.applicationContext.getSystemService(Context.MEDIA_SESSION_SERVICE);
                m.addOnActiveSessionsChangedListener(sessions, component(), ApplicationLoader.applicationHandler);
                manager = m;
                AndroidUtilities.runOnUIThread(TgDeviceMusic::checkKeptOnce, 20_000);
                MusicJournal.add("device music: watching");
            }
            take(manager.getActiveSessions(component())); // also what the system did not tell about
            if (service == null) {
                AndroidUtilities.cancelRunOnUIThread(reconnect);
                AndroidUtilities.runOnUIThread(reconnect, 4000); // the system may be connecting it right now
            }
        } catch (Exception e) { // the access was taken back
            FileLog.e(e);
            MusicJournal.add("device music: " + e.getClass().getSimpleName());
            stop();
        }
    }

    private static long reconnectedAt;

    // Some phones (Xiaomi without the autostart) stop the app and then refuse to connect this service again, for good:
    // the songs are still seen, the pictures of the notifications are not. The system connects a service anew when its
    // component is turned off and on; the access given by the user stays.
    private static final Runnable reconnect = () -> {
        final long now = SystemClock.elapsedRealtime();
        if (service != null || !enabled() || reconnectedAt != 0 && now - reconnectedAt < 60_000) return;
        reconnectedAt = now;
        try {
            final android.content.pm.PackageManager packages = ApplicationLoader.applicationContext.getPackageManager();
            packages.setComponentEnabledSetting(component(), android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_DISABLED, android.content.pm.PackageManager.DONT_KILL_APP);
            packages.setComponentEnabledSetting(component(), android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_ENABLED, android.content.pm.PackageManager.DONT_KILL_APP);
            if (Build.VERSION.SDK_INT >= 24) requestRebind(component());
            MusicJournal.add("device music: connecting to the notifications again");
        } catch (Exception e) {
            FileLog.e(e);
        }
    };

    private static void stop() {
        AndroidUtilities.cancelRunOnUIThread(reconnect);
        AndroidUtilities.cancelRunOnUIThread(check);
        if (manager == null) return;
        try {
            manager.removeOnActiveSessionsChangedListener(sessions);
        } catch (Exception e) {
            FileLog.e(e);
        }
        manager = null;
        for (Player player : players) player.controller.unregisterCallback(player);
        players.clear();
        MusicJournal.add("device music: stopped");
        changed();
    }

    // The players there are now; the ones known already keep what was heard in them.
    private static void take(List<MediaController> list) {
        if (manager == null) return;
        final java.util.ArrayList<Player> now = new java.util.ArrayList<>();
        final String own = ApplicationLoader.applicationContext.getPackageName();
        if (list != null) {
            for (MediaController controller : list) {
                if (own.equals(controller.getPackageName())) continue;
                Player known = null;
                for (Player player : players) {
                    if (player.controller.getSessionToken().equals(controller.getSessionToken())) known = player;
                }
                if (known == null) {
                    known = new Player(controller);
                    controller.registerCallback(known, ApplicationLoader.applicationHandler);
                    final PlaybackState state = controller.getPlaybackState();
                    if (state != null && state.getState() == PlaybackState.STATE_PAUSED && state.getPosition() > 0 && state.getLastPositionUpdateTime() > 0) {
                        known.pausedAt = state.getLastPositionUpdateTime(); // paused while the app was not running
                        known.startedAt = known.pausedAt - 1;
                    }
                }
                known.takeState(known.controller.getPlaybackState());
                known.takeSong(known.controller.getMetadata());
                now.add(known);
            }
        }
        for (Player player : players) {
            if (now.contains(player)) continue;
            settle(player);
            // some apps leave the list on a pause: the song stays in our players while its session lives
            final PlaybackState state = player.controller.getPlaybackState();
            if (state != null && player.startedAt != 0 && !player.closed
                && SystemClock.elapsedRealtime() - (player.since != 0 ? SystemClock.elapsedRealtime() : player.pausedAt) < PAUSED_SHOWN_MS) {
                player.takeState(state);
                if (player.since == 0) {
                    now.add(player);
                    continue;
                }
            }
            player.controller.unregisterCallback(player);
        }
        players.clear();
        players.addAll(now);
        changed();
    }

    // Adds the time the song played since the last look; half a minute of it, and the song is kept.
    private static void settle(Player player) {
        if (player.since == 0) return;
        final long now = SystemClock.elapsedRealtime();
        player.heardFor += Math.max(0, now - player.since);
        player.since = now;
        final Song song = player.song;
        if (player.kept || song == null || player.heardFor < HEARD_AFTER_MS || !worth(player)) return;
        player.kept = true;
        final MusicHub.Track track = new MusicHub.Track();
        track.title = song.title;
        track.artist = song.artist;
        track.duration = (int) (song.duration / 1000);
        track.coverBig = song.cover;
        MusicJournal.add("device music: kept, " + song.source + (song.cover != null ? ", cover" : song.picture != null ? ", picture" : ", no picture")
            + (service == null ? ", notifications off" : ""));
        MusicHub.getInstance(UserConfig.selectedAccount).addDeviceSong(song.source, track);
    }

    // The songs that play are looked at again when their half a minute is over, not every few seconds.
    private static void check() {
        AndroidUtilities.cancelRunOnUIThread(check);
        long next = Long.MAX_VALUE;
        final long now = SystemClock.elapsedRealtime();
        for (Player player : new java.util.ArrayList<>(players)) {
            settle(player);
            askReleased(player);
            if (player.since != 0 && !player.kept && player.song != null && worth(player)) {
                next = Math.min(next, HEARD_AFTER_MS - player.heardFor);
            }
            if (player.since == 0 && player.startedAt != 0 && now - player.pausedAt < PAUSED_SHOWN_MS) {
                next = Math.min(next, PAUSED_SHOWN_MS - (now - player.pausedAt)); // a long pause: it goes from our players
            }
        }
        if (next != Long.MAX_VALUE) AndroidUtilities.runOnUIThread(checkAndShow, Math.max(500, next + 50));
    }

    private static final Runnable checkAndShow = TgDeviceMusic::changed;
    private static boolean telling;

    private static void changed() {
        AndroidUtilities.cancelRunOnUIThread(checkAndShow);
        check();
        if (telling) return;
        telling = true; // several changes of one moment: the players draw once
        AndroidUtilities.runOnUIThread(() -> {
            telling = false;
            MusicCast.deviceChanged();
        });
    }

    // ===================================================================== Shown in our players

    private static long ownPlayedAt;

    /** The player of another app our players show now: what plays there, or paused there a short while ago. */
    private static Player shownPlayer() {
        if (players.isEmpty()) return null;
        final org.telegram.messenger.MediaController ours = org.telegram.messenger.MediaController.getInstance();
        final MessageObject own = ours.getPlayingMessageObject();
        if (own != null && !ours.isMessagePaused()) {
            ownPlayedAt = SystemClock.elapsedRealtime();
            return null;
        }
        Player best = null;
        final long now = SystemClock.elapsedRealtime();
        for (int i = 0; i < players.size(); i++) {
            final Player player = players.get(i);
            if (player.closed || player.startedAt == 0 || player.song == null || player.song.artist.isEmpty()) continue;
            if (player.song.browser && !worth(player)) continue; // a video of a page
            final boolean plays = player.since != 0;
            // both paused: the one that played last
            if (!plays && (own != null && ownPlayedAt > player.pausedAt || now - player.pausedAt >= PAUSED_SHOWN_MS)) continue;
            final boolean bestPlays = best != null && best.since != 0;
            if (best == null || plays && !bestPlays || plays == bestPlays && player.startedAt > best.startedAt) best = player;
        }
        if (best != null && MusicHub.getInstance(UserConfig.selectedAccount).tapped != null) return null; // a song just chosen here
        return best;
    }

    // ===================================================================== The icons of the apps

    private static final java.util.HashMap<String, android.graphics.drawable.Drawable> icons = new java.util.HashMap<>();

    private static void rememberApp(String source, String packageName) {
        if (packageName.equals(prefs().getString("app:" + source, null))) return;
        prefs().edit().putString("app:" + source, packageName).apply();
        icons.remove(source);
    }

    /** The icon of the app the songs of this name come from ("Spotify"...), null when it is not known. */
    public static android.graphics.drawable.Drawable icon(String source) {
        if (source == null) return null;
        android.graphics.drawable.Drawable icon = icons.get(source);
        if (icon == null) {
            final String app = prefs().getString("app:" + source, null);
            if (app == null) return null;
            try {
                icon = ApplicationLoader.applicationContext.getPackageManager().getApplicationIcon(app);
            } catch (Exception e) { // removed from the phone
                return null;
            }
            icons.put(source, icon);
        }
        final android.graphics.drawable.Drawable.ConstantState state = icon.getConstantState();
        return state != null ? state.newDrawable().mutate() : icon; // each view sets its own bounds
    }

    static boolean shown() {
        return shownPlayer() != null;
    }

    static MusicCast.Song shownSong() {
        final Player player = shownPlayer();
        if (player == null) return null;
        final Song song = player.song;
        if (song.shown == null) {
            song.shown = new MusicCast.Song();
            song.shown.artist = song.artist;
            song.shown.title = song.title;
            song.shown.duration = (int) (song.duration / 1000);
            song.shown.cover = song.cover != null ? song.cover : song.picture;
        }
        return song.shown;
    }

    static String shownSource() {
        final Player player = shownPlayer();
        return player != null ? player.song.source : "";
    }

    static boolean shownPlaying() {
        final Player player = shownPlayer();
        return player != null && player.since != 0;
    }

    static int shownDuration() {
        final Player player = shownPlayer();
        return player != null ? (int) (player.song.duration / 1000) : 0;
    }

    static long shownPositionMs() {
        final Player player = shownPlayer();
        if (player == null || player.state == null) return 0;
        long ms = player.state.getPosition();
        if (player.state.getState() == PlaybackState.STATE_PLAYING && player.state.getLastPositionUpdateTime() > 0) {
            final float speed = player.state.getPlaybackSpeed();
            ms += (long) ((SystemClock.elapsedRealtime() - player.state.getLastPositionUpdateTime()) * (speed > 0 ? speed : 1f));
        }
        ms = Math.max(0, ms);
        return player.song.duration > 0 ? Math.min(ms, player.song.duration) : ms;
    }

    /** play, pause, next, prev, seek (the second). */
    static void command(String what, int value) {
        final Player player = shownPlayer();
        if (player == null) return;
        try {
            final MediaController.TransportControls controls = player.controller.getTransportControls();
            switch (what) {
                case "play":
                    controls.play();
                    break;
                case "pause":
                    controls.pause();
                    break;
                case "next":
                    controls.skipToNext();
                    break;
                case "prev":
                    controls.skipToPrevious();
                    break;
                case "seek":
                    controls.seekTo(value * 1000L);
                    break;
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    /** The cross: the song pauses there, our players hide it until something plays there again. */
    static void close() {
        final Player player = shownPlayer();
        if (player == null) return;
        command("pause", 0);
        player.closed = true;
        changed();
    }

    // The picture the app gives with its song: shown when no cover is found by the name.
    private static void keepPicture(Player player, Song song, MediaMetadata data) {
        if (song.cover != null) return;
        android.graphics.Bitmap found = data.getBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART);
        if (found == null) found = data.getBitmap(MediaMetadata.METADATA_KEY_ART);
        if (found == null) found = data.getBitmap(MediaMetadata.METADATA_KEY_DISPLAY_ICON);
        if (found == null) found = fromNotification(player.controller.getPackageName(), song);
        if (found != null) keepPicture(player, song, found);
        else loadPicture(player, song, data);
    }

    // Only a link to the picture was given (SoundCloud...): it is loaded once and kept as the others.
    private static void loadPicture(Player player, Song song, MediaMetadata data) {
        if (song.loading) return;
        String link = null;
        for (String name : new String[]{MediaMetadata.METADATA_KEY_ALBUM_ART_URI, MediaMetadata.METADATA_KEY_ART_URI, MediaMetadata.METADATA_KEY_DISPLAY_ICON_URI}) {
            final String value = data.getString(name);
            if (value != null && (value.startsWith("https://") || value.startsWith("content://"))) {
                link = value;
                break;
            }
        }
        if (link == null) return;
        song.loading = true;
        final String from = link;
        pictures.execute(() -> {
            android.graphics.Bitmap loaded = null;
            try {
                loaded = load(from);
            } catch (Throwable e) { // no network, or the other app does not share it
                FileLog.e(e);
            }
            final android.graphics.Bitmap found = loaded;
            AndroidUtilities.runOnUIThread(() -> {
                song.loading = false;
                if (found != null) keepPicture(player, song, found);
            });
        });
    }

    private static final java.util.concurrent.ExecutorService pictures = java.util.concurrent.Executors.newSingleThreadExecutor();
    private static final int PICTURE_BYTES_MAX = 8 * 1024 * 1024;

    private static android.graphics.Bitmap load(String link) throws Exception {
        java.net.HttpURLConnection connection = null;
        try {
            if (link.startsWith("https://")) {
                connection = (java.net.HttpURLConnection) new java.net.URL(link).openConnection();
                connection.setConnectTimeout(10_000);
                connection.setReadTimeout(15_000);
            }
            final java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
            try (java.io.InputStream in = connection != null ? connection.getInputStream()
                : ApplicationLoader.applicationContext.getContentResolver().openInputStream(android.net.Uri.parse(link))) {
                if (in == null) return null;
                final byte[] buffer = new byte[16384];
                int read;
                while ((read = in.read(buffer)) > 0) {
                    out.write(buffer, 0, read);
                    if (out.size() > PICTURE_BYTES_MAX) return null;
                }
            }
            final byte[] bytes = out.toByteArray();
            final android.graphics.BitmapFactory.Options options = new android.graphics.BitmapFactory.Options();
            options.inJustDecodeBounds = true;
            android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
            int sample = 1;
            while (Math.max(options.outWidth, options.outHeight) / (sample * 2) >= 320) sample *= 2;
            options.inJustDecodeBounds = false;
            options.inSampleSize = sample;
            return android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.length, options);
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    private static void keepPicture(Player player, Song song, android.graphics.Bitmap found) {
        final MusicHub.Track named = new MusicHub.Track();
        named.title = song.title;
        named.artist = song.artist;
        final String key = named.key();
        MusicPictures.keep(key, found, () -> {
            MusicHub.getInstance(UserConfig.selectedAccount).pictureKept(); // the lists show it too
            if (player.song != song) return;
            song.picture = MusicPictures.find(key);
            song.shown = null; // made again, with the picture
            changed();
        });
    }

    // Some apps put the picture only into their notification. It is taken when the notification names this very song: it
    // changes a moment later than the song itself.
    private static android.graphics.Bitmap fromNotification(String packageName, Song song) {
        final TgDeviceMusic on = service;
        if (on == null) return null;
        try {
            final StatusBarNotification[] list = on.getActiveNotifications();
            for (int i = 0; list != null && i < list.length; i++) {
                if (!packageName.equals(list[i].getPackageName())) continue;
                final android.graphics.Bitmap found = pictureOf(list[i], song);
                if (found != null) return found;
            }
        } catch (Throwable e) { // the system has just disconnected the service
            FileLog.e(e);
        }
        return null;
    }

    private static android.graphics.Bitmap pictureOf(StatusBarNotification posted, Song song) {
        final android.app.Notification notification = posted.getNotification();
        if (notification == null || notification.extras == null) return null;
        final String names = MusicHub.normalize(notification.extras.getCharSequence(android.app.Notification.EXTRA_TITLE, "") + " "
            + notification.extras.getCharSequence(android.app.Notification.EXTRA_TEXT, ""));
        final String title = MusicHub.normalize(song.title);
        if (title.isEmpty() || !names.contains(title)) return null;
        if (Build.VERSION.SDK_INT < 23) return notification.largeIcon;
        final android.graphics.drawable.Icon icon = notification.getLargeIcon();
        final android.graphics.drawable.Drawable drawable = icon != null ? icon.loadDrawable(ApplicationLoader.applicationContext) : null;
        return drawable instanceof android.graphics.drawable.BitmapDrawable ? ((android.graphics.drawable.BitmapDrawable) drawable).getBitmap() : null;
    }

    @Override
    public void onNotificationPosted(StatusBarNotification posted) {
        if (posted == null) return;
        AndroidUtilities.runOnUIThread(() -> {
            for (Player player : players) {
                final Song song = player.song;
                if (song == null || song.cover != null || song.picture != null || !posted.getPackageName().equals(player.controller.getPackageName())) continue;
                try {
                    final android.graphics.Bitmap found = pictureOf(posted, song);
                    if (found != null) keepPicture(player, song, found);
                } catch (Throwable e) {
                    FileLog.e(e);
                }
            }
        });
    }

    /** A song was chosen in this app: the other apps stop at once, not when its file is found. Returns what stopped. */
    static java.util.ArrayList<MediaController> pauseOthers() {
        final java.util.ArrayList<MediaController> stopped = new java.util.ArrayList<>();
        for (Player player : players) {
            if (player.since == 0 || player.song == null) continue;
            try {
                player.controller.getTransportControls().pause();
                stopped.add(player.controller);
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
        return stopped;
    }

    /** The chosen song was not found: what played before goes on. */
    static void resumeOthers(java.util.ArrayList<MediaController> stopped) {
        for (MediaController controller : stopped) {
            try {
                controller.getTransportControls().play();
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
    }

    private static class Song {
        String source, title, artist, cover, picture;
        MusicCast.Song shown;
        boolean browser, loading;
        long duration;
    }

    private static boolean browser(String app) {
        return app.contains("chrome") || app.contains("firefox") || app.contains("opera") || app.contains("brave") || app.contains("vivaldi")
            || app.contains("emmx") || app.contains("browser") || app.contains("duckduckgo");
    }

    // Before 1.0.8 any video of a page was kept as a song.
    private static void checkKeptOnce() {
        if (prefs().getBoolean("pagesChecked", false)) return;
        prefs().edit().putBoolean("pagesChecked", true).apply();
        for (java.util.Map.Entry<String, ?> entry : prefs().getAll().entrySet()) {
            if (entry.getKey().startsWith("app:") && browser(String.valueOf(entry.getValue()).toLowerCase())) {
                MusicHub.getInstance(UserConfig.selectedAccount).checkKeptFrom(entry.getKey().substring(4));
            }
        }
    }

    private static Song read(String packageName, MediaMetadata data) {
        final Song song = new Song();
        final String app = packageName.toLowerCase();
        song.browser = browser(app);
        final boolean videos = app.equals("com.google.android.youtube") || app.contains("youtube") && !app.contains("music");
        song.source = name(app, packageName);
        song.title = text(data, MediaMetadata.METADATA_KEY_TITLE, MediaMetadata.METADATA_KEY_DISPLAY_TITLE);
        song.artist = text(data, MediaMetadata.METADATA_KEY_ARTIST, MediaMetadata.METADATA_KEY_ALBUM_ARTIST);
        if (song.artist.isEmpty()) song.artist = text(data, MediaMetadata.METADATA_KEY_AUTHOR, MediaMetadata.METADATA_KEY_DISPLAY_SUBTITLE);
        song.title = NOISE.matcher(song.title).replaceAll("").trim();
        song.artist = CHANNEL.matcher(song.artist).replaceAll("").trim();
        if (song.browser || videos) {
            final Matcher split = SPLIT.matcher(song.title);
            if (split.matches()) {
                song.artist = split.group(1).trim();
                song.title = split.group(2).trim();
            } else if (videos) {
                return null; // a video, not a song
            }
        }
        song.browser |= videos;
        song.duration = Math.max(0, data.getLong(MediaMetadata.METADATA_KEY_DURATION));
        String cover = data.getString(MediaMetadata.METADATA_KEY_ALBUM_ART_URI);
        if (cover == null) cover = data.getString(MediaMetadata.METADATA_KEY_ART_URI);
        song.cover = MusicHub.lasting(cover) ? cover : null; // the others are found by the name
        return song.title.isEmpty() ? null : song;
    }

    private static String text(MediaMetadata data, String first, String second) {
        CharSequence value = data.getText(first);
        if (TextUtils.isEmpty(value)) value = data.getText(second);
        return value != null ? value.toString().trim() : "";
    }

    // The pages of a browser and the video apps name any video as "artist and title": only what the catalogues of music
    // know is a song. A video of a site is neither kept nor shown in our players.
    private static boolean worth(Player player) {
        return fits(player.song) && (!player.song.browser || player.released);
    }

    private static void askReleased(Player player) {
        final Song song = player.song;
        if (player.since == 0 || player.released || player.asking || player.asked >= 3 || song == null || !song.browser || !fits(song)) return;
        player.asking = true;
        player.asked++;
        final String key = player.key;
        final MusicHub.Track track = new MusicHub.Track();
        track.title = song.title;
        track.artist = song.artist;
        track.duration = (int) (song.duration / 1000);
        MusicHub.getInstance(UserConfig.selectedAccount).checkReleased(track, released -> {
            if (!TextUtils.equals(key, player.key)) return; // another one plays there already
            if (released == null) { // no network: asked again a little later
                AndroidUtilities.runOnUIThread(() -> {
                    if (!TextUtils.equals(key, player.key)) return;
                    player.asking = false;
                    changed();
                }, 15_000);
                return;
            }
            player.asking = false;
            player.asked = 3;
            player.released = released;
            MusicJournal.add("device music: " + song.source + (released ? ", a song" : ", a video, not kept"));
            if (released) changed();
        });
    }

    private static boolean fits(Song song) {
        if (song.title.isEmpty() || song.artist.isEmpty()) return false;
        if (song.duration == 0) return !song.browser;
        return song.duration >= MIN_SONG_MS && song.duration <= (song.browser ? MAX_BROWSER_SONG_MS : MAX_SONG_MS);
    }

    private static String name(String app, String packageName) {
        if (app.contains("spotify")) return "Spotify";
        if (app.equals("ru.yandex.music")) return TgLang.tr("Яндекс Музыка");
        if (app.contains("youtube.music")) return "YouTube Music";
        if (app.contains("youtube")) return "YouTube";
        if (app.contains("apple.android.music")) return "Apple Music";
        if (app.contains("deezer")) return "Deezer";
        if (app.contains("soundcloud")) return "SoundCloud";
        if (app.contains("shazam")) return "Shazam";
        if (app.contains("uma.musicvk") || app.contains("vkontakte") || app.contains("vk.music")) return TgLang.tr("VK Музыка");
        try { // the name the user sees under its icon
            final android.content.pm.PackageManager manager = ApplicationLoader.applicationContext.getPackageManager();
            return manager.getApplicationLabel(manager.getApplicationInfo(packageName, 0)).toString();
        } catch (Exception ignore) { // hidden from us since Android 11
        }
        final String last = packageName.substring(packageName.lastIndexOf('.') + 1);
        return last.isEmpty() ? packageName : Character.toUpperCase(last.charAt(0)) + last.substring(1);
    }
}
