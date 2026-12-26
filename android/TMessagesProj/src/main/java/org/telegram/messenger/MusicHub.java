package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.SystemClock;
import android.text.TextUtils;
import android.util.Base64;
import android.util.SparseArray;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.tgnet.ConnectionsManager;
import org.telegram.tgnet.SerializedData;
import org.telegram.tgnet.TLRPC;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.Iterator;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Data behind the Music tab, a port of the desktop TG Check music section: songs from all chats, inline music bots
 * (nothing is sent and no chat with a bot appears), listening history, picks based on it and own mixes.
 * Everything except network work runs on the UI thread.
 */
public class MusicHub implements NotificationCenter.NotificationCenterDelegate {

    public static class Track {
        /** Its last search had no answer at all (no connection): this is not "not found". */
        public transient boolean unanswered;
        public String title = "";
        public String artist = "";
        public int duration;
        public MessageObject message;
        public String streamUrl; // a bot gave a link to a file instead of a Telegram file
        public String coverBig;
        public int plays;
        public long lastPlayed;

        public String key() {
            return normalize(artist) + "|" + normalize(title);
        }
    }

    public static final String KIND_IMPORTED = "imported";

    public static class Playlist {
        public String title;
        public String caption;
        public String kind;
        public String cover;
        public String link;
        public long dialogId; // the chat of a "listening in chats" tile
        public ArrayList<Track> tracks = new ArrayList<>();
    }

    public static final String KIND_CHAT = "chat";

    public interface Listener {
        void onMusicChanged();
    }

    public interface SearchListener {
        void onResults(ArrayList<Track> history, ArrayList<Track> bots, ArrayList<Track> telegram, boolean loading);
    }

    private static final String[] KNOWN_BOTS = {"lybot", "KDMusic_Bot", "fmusbot", "vkm_bot", "Buddy_music_bot", "vkmusic_bot", "melobot", "MusicsHuntersbot"};
    private static final int MIX_SIZE = 30, MIX_MIN = 10, HISTORY_MAX = 200, FOR_YOU_SIZE = 4, FOR_YOU_TRIES = 14, CHAT_MIXES = 12, FIND_FIRST = 8, FIND_PER_SONG = 3, QUEUE_MORE = 12;
    private static final long BACKGROUND_GAP_MS = 1000, QUIET_AFTER_SEARCH_MS = 10_000, SEARCH_DELAY_MS = 900, BOT_GAP_MS = 350,
            REQUEST_LIMIT_MS = 15_000, BACKGROUND_LIMIT_MS = 60_000, BOT_REST_MS = 10 * 60_000, RECOVER_AGAIN_MS = 60_000;
    private static final String DEEZER = "https://api.deezer.com";
    // Memory of what was already found: a song's file is good for a while (Telegram's links live a few hours), a Deezer radio for
    // a few minutes, the picks are not gathered again on every start. Covers by "artist|title" are kept on disk.
    private static final long RESOLVED_TTL_MS = 60 * 60_000L, RADIO_TTL_MS = 10 * 60_000L, FOR_YOU_FRESH_MS = 30 * 60_000L, COVERS_SAVE_DELAY_MS = 3000;
    private static final int COVER_KEYS_MAX = 1000, RESOLVED_MAX = 300, DEEZER_ARTISTS_MAX = 500, CHAT_PARALLEL = 2, PRELOAD_NEXT = 2, FAVORITES_CACHED = 30;

    private static final SparseArray<MusicHub> instances = new SparseArray<>();
    private static final ExecutorService network = Executors.newFixedThreadPool(3);
    // Deezer requests of one build go side by side, not one after another; a separate pool: the callers wait for them on `network`.
    private static final ExecutorService deezerPool = Executors.newFixedThreadPool(4);

    public static MusicHub getInstance(int account) {
        MusicHub hub = instances.get(account);
        if (hub == null) {
            instances.put(account, hub = new MusicHub(account));
        }
        return hub;
    }

    private final int account;
    private final SharedPreferences prefs;
    private final ArrayList<Listener> listeners = new ArrayList<>();
    public final ArrayList<Track> history = new ArrayList<>();
    // The "you listened" shelf: the song that plays goes first; while the shelf itself plays, its songs stay where they are.
    public final ArrayList<Track> heard = new ArrayList<>();

    public final ArrayList<Track> forYou = new ArrayList<>();
    public final ArrayList<Track> favorites = new ArrayList<>();
    public final ArrayList<Playlist> playlists = new ArrayList<>();
    public final ArrayList<Playlist> chatMixes = new ArrayList<>();
    public boolean forYouLoading, chatsLoading;

    private MessagesController.SavedMusicList savedMusic;
    // Big covers found by name: the song keeps its sharp picture in the player and in the history.
    private final HashMap<Long, String> covers = new HashMap<>();

    /** The big cover of a song: the one found for its file, or the one known for the same artist and title (any screen, any source). */
    public String coverOf(MessageObject message) {
        final TLRPC.Document document = message != null ? message.getDocument() : null;
        if (document == null) return null;
        final String known = covers.get(document.id);
        if (known != null) return known;
        if (!isSongMessage(message)) return null;
        if (coverOfFile != document.id) {
            coverOfFile = document.id;
            final Track parsed = fromMessage(message);
            coverOfKey = parsed.key(); // the tags are parsed once per file, not on every redraw
            final String byName = knownCover(coverOfKey);
            if (byName == null) askCover(parsed); // the player shows a song without a cover: looked for too
        }
        return knownCover(coverOfKey);
    }

    private long coverOfFile;
    private String coverOfKey;

    /** The cover a tile or a row shows for the song: its own big one, or the one already known for the same song. */
    public String coverFor(Track track) {
        if (track == null) return null;
        if (lasting(track.coverBig)) return track.coverBig;
        final String known = knownCover(track.key());
        if (known != null) return known;
        askCover(track); // shown without a cover: it is looked for on Deezer once
        final String picture = MusicPictures.find(track.key());
        if (picture != null) return picture; // what the player showed for it
        if (track.message != null) MusicPictures.keepOf(track.key(), track.message, this::pictureKept);
        return track.coverBig;
    }

    /** The picture inside the file that plays: kept for the lists, which know the song by its name only. */
    void keepPicture(MessageObject message, android.graphics.Bitmap bitmap) {
        if (bitmap == null || !isSongMessage(message)) return;
        final String key = fromMessage(message).key();
        if (MusicPictures.find(key) != null) return; // telling about it again would draw everything in a circle
        MusicPictures.keep(key, bitmap, this::pictureKept);
    }

    private boolean pictureTold;

    /** A picture of a song was kept: the lists are drawn with it, once for several of them. */
    void pictureKept() {
        if (pictureTold) return;
        pictureTold = true;
        AndroidUtilities.runOnUIThread(() -> {
            pictureTold = false;
            changed();
        }, 300);
    }

    // A cover that stays: Deezer's and iTunes' pictures. A music bot's thumbnail is a temporary link and Telegram's
    // "athumb" is a lookup that finds nothing for a song iTunes does not have: neither is kept or trusted as the cover.
    static boolean lasting(String url) {
        return url != null && (url.contains("dzcdn.net") || url.contains("deezer.com") || url.contains("mzstatic.com"));
    }

    // ===================================================================== Covers by "artist|title"

    // As desktop's shared cover cache: one song shows one picture everywhere (tab, profile, full player, notification),
    // and a song from a chat takes the cover Deezer gave for it instead of looking for its own once more.
    private final LinkedHashMap<String, String> coverByKey = new LinkedHashMap<String, String>(64, 0.75f, true) {
        @Override
        protected boolean removeEldestEntry(Map.Entry<String, String> eldest) {
            return size() > COVER_KEYS_MAX;
        }
    };
    private boolean coversSaveQueued;

    private String knownCover(String key) {
        if (key == null || key.length() < 2) return null; // "|": no name at all
        synchronized (coverByKey) {
            return coverByKey.get(key);
        }
    }

    private void rememberCover(Track track) {
        if (track == null || !lasting(track.coverBig)) return;
        final String key = track.key();
        if (key.length() < 2) return;
        synchronized (coverByKey) {
            if (track.coverBig.equals(coverByKey.get(key))) return;
            coverByKey.put(key, track.coverBig);
        }
        AndroidUtilities.runOnUIThread(() -> {
            if (coversSaveQueued) return;
            coversSaveQueued = true;
            AndroidUtilities.runOnUIThread(this::saveCovers, COVERS_SAVE_DELAY_MS);
        });
    }

    private void rememberCovers(List<Track> tracks) {
        for (int i = 0; i < tracks.size(); i++) {
            rememberCover(tracks.get(i));
        }
    }

    private void saveCovers() {
        coversSaveQueued = false;
        final JSONObject out = new JSONObject();
        try {
            synchronized (coverByKey) {
                for (Map.Entry<String, String> e : coverByKey.entrySet()) {
                    out.put(e.getKey(), e.getValue());
                }
            }
            prefs.edit().putString("coverKeys", out.toString()).apply();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private void readCovers() {
        try {
            final JSONObject in = new JSONObject(prefs.getString("coverKeys", "{}"));
            final Iterator<String> keys = in.keys();
            synchronized (coverByKey) {
                while (keys.hasNext()) {
                    final String key = keys.next();
                    final String url = in.optString(key);
                    if (lasting(url)) coverByKey.put(key, url); // the dead links kept by older versions are dropped
                }
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private MusicHub(int account) {
        this.account = account;
        prefs = ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_music_" + account, Context.MODE_PRIVATE);
        readCovers();
        readHistory();
        heard.addAll(history);
        readTracks("forYou", forYou);
        readPlaylists("playlists", playlists);
        joinSharedPlaylists();
        readPlaylists("chatMixes", chatMixes);
        readFavorites();
        healCovers();
        findCovers(favorites);
        findCovers(history);
        // the picks shown from the disk are not gathered again on start while they are fresh and the history is the same
        if (!forYou.isEmpty() && System.currentTimeMillis() - sharedPrefs().getLong("forYouAt", 0) < FOR_YOU_FRESH_MS) {
            forYouSeeds = sharedPrefs().getString("forYouSeeds", null);
        }
        rememberCovers(history); // only what is new for the memory is saved, once, a few seconds later
        rememberCovers(forYou);
        for (Playlist p : playlists) rememberCovers(p.tracks);
        final NotificationCenter center = NotificationCenter.getInstance(account);
        center.addObserver(this, NotificationCenter.messagePlayingDidStart);
        center.addObserver(this, NotificationCenter.musicListLoaded);
        center.addObserver(this, NotificationCenter.fileLoadFailed);
    }

    // ===================================================================== A file link that went stale

    private long recoveringFile, recoveredFile, recoveredAt;

    // Telegram's links to files live for a few hours. A message from a chat gets a new one by itself, but a song from a bot has no
    // message to take it from: the load fails, the player asks again at once, and this loop takes the whole connection, so the next
    // song stays silent too. The same song is looked for again and goes on from the same place; if there is none, the next one starts.
    private void onFileFailed(String name, int reason) {
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        if (reason == 1 || playing == null || !isSongMessage(playing) || playing.getDocument() == null || !TextUtils.equals(name, playing.getFileName())) {
            return;
        }
        final long file = playing.getDocument().id;
        if (recoveringFile == file) return;
        final long now = SystemClock.elapsedRealtime();
        if (recoveredFile == file && now - recoveredAt < RECOVER_AGAIN_MS) {
            skip(playing); // just found and already fails
            return;
        }
        // A song of the profile music kept on the disk has an old file reference: the same file from the fresh profile
        // list plays instead of looking for the song by its name.
        if (savedMusic != null && recoveredFile != file) {
            for (MessageObject fresh : savedMusic.list) {
                final TLRPC.Document document = fresh.getDocument();
                if (fresh != playing && document != null && document.id == file) {
                    recoveredFile = file;
                    recoveredAt = now;
                    controller.replaceMusicPageSong(playing, fresh, playing.audioProgress);
                    return;
                }
            }
        }
        recoveringFile = file;
        final float progress = playing.audioProgress;
        final Track track = fromMessage(playing);
        track.message = null;
        track.coverBig = coverOf(playing);
        FileLog.d("music: the file of the playing song failed, looking for it again");
        MusicJournal.add("the file failed, looking for " + track.artist + " - " + track.title + " again");
        resolvedCache.remove(track.key()); // the remembered file is the one that fails
        resolve(track, true, () -> {
            recoveringFile = 0;
            if (controller.getPlayingMessageObject() != playing) return; // another song is on already
            if (track.message == null) {
                skip(playing);
                return;
            }
            final TLRPC.Document document = track.message.getDocument();
            recoveredFile = document != null ? document.id : 0;
            recoveredAt = SystemClock.elapsedRealtime();
            if (queuedFiles.contains(file)) queuedFiles.add(recoveredFile); // still our queue
            controller.replaceMusicPageSong(playing, track.message, progress);
        });
    }

    private void skip(MessageObject failed) {
        MusicJournal.add("skip " + failed.getFileName() + " (" + failed.getMusicTitle() + "): the file is unavailable");
        final MediaController controller = MediaController.getInstance();
        Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr("Файл песни больше недоступен"), Toast.LENGTH_SHORT).show();
        final ArrayList<MessageObject> queue = controller.getPlaylist();
        if (queue != null && queue.size() > 1 && controller.hasNextMusic()) {
            controller.playNextMessage();
        } else if (controller.getPlayingMessageObject() == failed) {
            controller.cleanupPlayer(true, true);
        }
    }

    public void addListener(Listener listener) {
        if (!listeners.contains(listener)) listeners.add(listener);
    }

    public void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    private void changed() {
        for (int i = 0; i < listeners.size(); i++) {
            listeners.get(i).onMusicChanged();
        }
    }

    @Override
    public void didReceivedNotification(int id, int acc, Object... args) {
        if (id == NotificationCenter.fileLoadFailed) {
            if (args.length > 1) MusicJournal.add("load failed " + args[0] + " reason=" + args[1]);
            if (args.length > 1 && args[0] instanceof String && args[1] instanceof Integer) {
                onFileFailed((String) args[0], (Integer) args[1]);
            }
        } else if (id == NotificationCenter.messagePlayingDidStart) {
            final MessageObject playing = args.length > 0 && args[0] instanceof MessageObject ? (MessageObject) args[0] : null;
            if (playing != null && playing.isMusic() && playing.getDocument() != null) {
                final TLRPC.Document d = playing.getDocument();
                final boolean onDisk = FileLoader.getInstance(account).getPathToMessage(playing.messageOwner).exists();
                MusicJournal.add("start " + playing.getMusicAuthor() + " - " + playing.getMusicTitle() + " | " + playing.getFileName()
                        + " dc" + d.dc_id + " " + d.size / 1024 + "K" + (onDisk ? " on disk" : "") + " ours=" + queuedFiles.contains(d.id)
                        + " net=" + ConnectionsManager.getInstance(account).getConnectionState());
            }
            releaseLoads(playing);
            checkBuffering();
            if (isSongMessage(playing)) {
                if (!restartingLoad) record(fromMessage(playing)); // a restarted load is not a new listen
                changed();
                findMore(FIND_PER_SONG);
                extendQueue(playing);
                songStartedAt = SystemClock.elapsedRealtime();
                AndroidUtilities.cancelRunOnUIThread(preloadLater);
                AndroidUtilities.runOnUIThread(preloadLater, PRELOAD_AFTER_MS);
                refreshSoon();
            }
        } else if (id == NotificationCenter.musicListLoaded) {
            if (args.length > 0 && args[0] == savedMusic) {
                favorites.clear();
                for (MessageObject m : savedMusic.list) {
                    favorites.add(fromMessage(m));
                }
                writeFavorites();
                findCovers(favorites);
                changed();
            }
        }
    }

    // ===================================================================== Favourites on the disk

    // The profile music is asked from the server on every start; until it answers, the shelf shows what it had last time.
    private void readFavorites() {
        try {
            final JSONArray array = new JSONArray(prefs.getString("favoriteDocs", "[]"));
            for (int i = 0; i < array.length(); i++) {
                final SerializedData data = new SerializedData(Base64.decode(array.getString(i), Base64.NO_WRAP));
                final TLRPC.Document document = TLRPC.Document.TLdeserialize(data, data.readInt32(false), false);
                data.cleanup();
                final Track track = document != null ? fromDocument(document, null, null) : null;
                if (track != null) favorites.add(track);
            }
        } catch (Throwable e) {
            FileLog.e(e);
            favorites.clear();
        }
    }

    private void writeFavorites() {
        try {
            final JSONArray array = new JSONArray();
            for (int i = 0; i < favorites.size() && array.length() < FAVORITES_CACHED; i++) {
                final MessageObject message = favorites.get(i).message;
                final TLRPC.Document document = message != null ? message.getDocument() : null;
                if (document == null) continue;
                final SerializedData data = new SerializedData(document.getObjectSize());
                document.serializeToStream(data);
                array.put(Base64.encodeToString(data.toByteArray(), Base64.NO_WRAP));
                data.cleanup();
            }
            prefs.edit().putString("favoriteDocs", array.toString()).apply();
        } catch (Throwable e) {
            FileLog.e(e);
        }
    }

    // ===================================================================== Covers looked for by name

    // A song whose file has no picture (and none known for its name) takes the cover of the same song on Deezer, as the
    // desktop app does: "Favourites" and "You listened" show no Telegram plane where the song has a real cover.
    private final ExecutorService coverSearch = Executors.newSingleThreadExecutor();
    private final HashSet<String> coverAsked = new HashSet<>();
    private final HashMap<String, Long> coverRetry = new HashMap<>(); // no answer came: when to ask again; guarded by coverAsked

    private static boolean hasOwnPicture(TLRPC.Document document) {
        if (document.thumbs == null) return false;
        for (TLRPC.PhotoSize size : document.thumbs) {
            if (size instanceof TLRPC.TL_photoSize || size instanceof TLRPC.TL_photoSizeProgressive) return true;
        }
        return false;
    }

    private void findCovers(List<Track> tracks) {
        for (Track t : new ArrayList<>(tracks)) {
            askCover(t);
        }
    }

    // Songs whose cover is being looked for, and what waits for the answer (a tile that is to appear with its cover).
    private final HashSet<String> coverPending = new HashSet<>(); // guarded by coverAsked
    private final HashMap<String, ArrayList<Runnable>> coverWaiters = new HashMap<>(); // UI thread

    private void coverResolved(String key) {
        synchronized (coverAsked) {
            coverPending.remove(key);
        }
        final ArrayList<Runnable> waiting = coverWaiters.remove(key);
        if (waiting != null) {
            for (Runnable r : waiting) r.run();
        }
    }

    private void askCover(Track t) {
        {
            if (t == null || lasting(t.coverBig)) return;
            final String key = t.key();
            if (key.length() < 2 || knownCover(key) != null) return;
            final TLRPC.Document document = t.message != null ? t.message.getDocument() : null;
            if (document != null && (covers.get(document.id) != null || hasOwnPicture(document))) return; // its own picture is shown
            synchronized (coverAsked) {
                if (!coverAsked.add(key)) {
                    final Long again = coverRetry.get(key);
                    if (again == null || android.os.SystemClock.elapsedRealtime() < again) return;
                    coverRetry.remove(key);
                }
                if (coverMissed(key)) return; // looked for not long ago and nothing matched
                coverPending.add(key);
            }
            coverSearch.execute(() -> { // the search (several requests) never runs on the UI thread
                try {
                    final String cover = lookCover(t);
                    if (TextUtils.isEmpty(cover)) {
                        coverMiss(key); // the song keeps its Telegram picture or none, and is not looked for again soon
                        AndroidUtilities.runOnUIThread(() -> coverResolved(key));
                        return;
                    }
                    AndroidUtilities.runOnUIThread(() -> {
                        t.coverBig = cover;
                        rememberCover(t);
                        if (document != null) covers.put(document.id, cover);
                        coverResolved(key);
                        changed();
                    });
                } catch (Throwable e) { // not answered: it does not mean that nobody knows the song
                    FileLog.e(e);
                    synchronized (coverAsked) {
                        coverRetry.put(key, android.os.SystemClock.elapsedRealtime() + 5 * 60_000);
                    }
                    AndroidUtilities.runOnUIThread(() -> coverResolved(key));
                }
            });
        }
    }

    /** The cover of this very song in the catalogues, null when they do not know it; throws when they did not answer. */
    private String releasedCover(Track t) throws Exception {
        final String artistName = mainArtistOf(t).trim();
        final String query = (artistName + " " + coreTitle(t)).trim();
        final JSONObject found = deezer("/search?limit=5&q=" + URLEncoder.encode(query, "UTF-8"));
        final JSONArray data = found != null ? found.optJSONArray("data") : null;
        for (int i = 0; data != null && i < data.length(); i++) {
            final JSONObject o = data.optJSONObject(i);
            final JSONObject album = o != null ? o.optJSONObject("album") : null;
            final JSONObject artist = o != null ? o.optJSONObject("artist") : null;
            if (album == null || !album.has("cover_big")) continue;
            final Track candidate = new Track();
            candidate.title = o.optString("title");
            candidate.artist = artist != null ? artist.optString("name") : "";
            if (coverMatches(candidate, t)) return album.optString("cover_big");
        }
        final JSONArray songs = itunes(query);
        for (int i = 0; songs != null && i < songs.length(); i++) {
            final JSONObject o = songs.optJSONObject(i);
            if (o == null || !o.has("artworkUrl100")) continue;
            final Track candidate = new Track();
            candidate.title = o.optString("trackName");
            candidate.artist = o.optString("artistName");
            if (coverMatches(candidate, t)) return big(o.optString("artworkUrl100"));
        }
        if (found == null || found.has("error")) throw new java.io.IOException("Deezer does not answer"); // no network, or too many requests
        return null;
    }

    /**
     * Whether it is a real song (a page of a browser names its video like one): TRUE, FALSE, or null when the catalogues
     * did not answer.
     */
    void checkReleased(Track t, Utilities.Callback<Boolean> done) {
        coverSearch.execute(() -> {
            Boolean released = null;
            try {
                released = !TextUtils.isEmpty(releasedCover(t));
            } catch (Throwable e) {
                FileLog.e(e);
            }
            final Boolean result = released;
            AndroidUtilities.runOnUIThread(() -> done.run(result));
        });
    }

    // The cover of the song on Deezer, else on iTunes (it knows more Russian releases), else a picture of its artist:
    // the artist's photo on Deezer or the cover of their other song on iTunes. Only a song nobody knows keeps the plane.
    private String lookCover(Track t) throws Exception {
        final String released = releasedCover(t);
        if (released != null) return released;
        final String artistName = mainArtistOf(t).trim();
        if (artistName.length() < 2) return null;
        final JSONObject artists = deezer("/search/artist?limit=1&q=" + URLEncoder.encode(artistName, "UTF-8"));
        final JSONArray artistData = artists != null ? artists.optJSONArray("data") : null;
        final JSONObject artist = artistData != null ? artistData.optJSONObject(0) : null;
        // the photo of the artist only when it is this very artist (the same name, in any spelling)
        if (artist != null && !compilation(artist.optString("name")) && loose(artist.optString("name")).equals(loose(artistName))
                && artist.has("picture_xl") && !artist.optString("picture_xl").contains("/artist//")) {
            return artist.optString("picture_xl");
        }
        // No cover of another song of "the same artist" any more: a search by a name that is not well known brought the
        // album of a soundtrack ("FOGEL – МАЛЬЧИК" got a Disney cover). Nothing matched: the song keeps its own picture.
        return null;
    }

    // A hit of the cover search is this song only when both its artist and its title are this song's, compared without
    // case, ё, "feat." parts, punctuation, and in Latin letters (so "FOGEL" is "ФОГЕЛЬ", "MALCHIK" is "Мальчик").
    // A soundtrack or a various-artists release is taken only when its artist is this one.
    private static boolean coverMatches(Track found, Track wanted) {
        final String wantedArtist = mainArtistOf(wanted);
        if (loose(wantedArtist).length() < 2 || loose(found.artist).length() < 2) return false;
        boolean artist = false;
        for (String part : ARTISTS.split(found.artist)) {
            if (loose(part).equals(loose(wantedArtist))) artist = true;
        }
        if (!artist && loose(found.artist).equals(loose(wanted.artist))) artist = true;
        if (!artist) return false;
        final String a = loose(coreTitle(found)), b = loose(coreTitle(wanted));
        if (a.length() == 0 || b.length() == 0) return false;
        if (a.equals(b)) return true;
        final HashSet<String> wa = looseWords(coreTitle(found)), wb = looseWords(coreTitle(wanted));
        if (wa.isEmpty() || wb.isEmpty()) return false;
        return (double) common(wa, wb) / Math.max(wa.size(), wb.size()) >= 0.6;
    }

    private static final Pattern ARTISTS = Pattern.compile("\\s*(,|&|;|/|×|\\sx\\s|\\sfeat\\.?\\s|\\sft\\.?\\s|\\sand\\s|\\sи\\s)\\s*", Pattern.CASE_INSENSITIVE);

    static boolean compilation(String artist) {
        final String a = artist == null ? "" : artist.toLowerCase();
        return a.contains("various") || a.contains("soundtrack") || a.contains("cast of") || a.contains("original cast")
                || a.matches(".*\\bost\\b.*") || a.contains("сборник") || a.contains("разные исполнители") || a.contains("саундтрек");
    }

    private static final String[] LATIN = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p", "r",
            "s", "t", "u", "f", "h", "ts", "ch", "sh", "sch", "", "y", "", "e", "yu", "ya"};

    /** A name in Latin letters, with the spellings that differ between transliterations made the same. */
    static String loose(String text) {
        final String n = normalize(FEAT.matcher(text == null ? "" : text).replaceFirst(""));
        final StringBuilder b = new StringBuilder();
        for (int i = 0; i < n.length(); i++) {
            final char c = n.charAt(i);
            if (c >= 'а' && c <= 'я') b.append(LATIN[c - 'а']);
            else if (c == 'і' || c == 'ї') b.append('i');
            else if (c == 'є') b.append("e");
            else b.append(c);
        }
        final String s = b.toString().replace("ck", "k").replace('c', 'k').replace("kh", "h").replace('j', 'y')
                .replace('w', 'v').replace('q', 'k').replace("x", "ks").replace('y', 'i');
        final StringBuilder out = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            if (i == 0 || s.charAt(i) != s.charAt(i - 1)) out.append(s.charAt(i)); // "Fogell" / "Fogel"
        }
        return out.toString();
    }

    private static HashSet<String> looseWords(String text) {
        final HashSet<String> set = new HashSet<>();
        for (String w : words(text)) {
            final String l = loose(w);
            if (l.length() > 0) set.add(l);
        }
        return set;
    }

    // Songs that were looked for and matched nothing: not looked for again for two weeks (kept on the disk).
    private static final long COVER_MISS_MS = 14L * 24 * 60 * 60 * 1000;
    private JSONObject coverMisses;

    private boolean coverMissed(String key) {
        if (coverMisses == null) {
            try {
                coverMisses = new JSONObject(prefs.getString("coverMiss", "{}"));
            } catch (Exception e) {
                coverMisses = new JSONObject();
            }
        }
        return System.currentTimeMillis() - coverMisses.optLong(key) < COVER_MISS_MS;
    }

    private void coverMiss(String key) {
        synchronized (coverAsked) {
            if (coverMisses == null) coverMissed(key);
            try {
                coverMisses.put(key, System.currentTimeMillis());
                while (coverMisses.length() > 1000) coverMisses.remove(coverMisses.keys().next());
            } catch (Exception ignore) {
            }
            prefs.edit().putString("coverMiss", coverMisses.toString()).apply();
        }
    }

    // Once: the covers found by the old search (iTunes pictures could be of another song) are dropped from the memory,
    // the history and "For you"; the shown songs look for them again with the strict match.
    private void healCovers() {
        if (!prefs.getBoolean("coverMissHealed", false)) { // songs written down as unknown while there was no network
            prefs.edit().putBoolean("coverMissHealed", true).remove("coverMiss").apply();
        }
        if (prefs.getInt("coverCheck", 0) >= 2) return;
        synchronized (coverByKey) {
            final Iterator<Map.Entry<String, String>> it = coverByKey.entrySet().iterator();
            while (it.hasNext()) {
                if (it.next().getValue().contains("mzstatic.com")) it.remove();
            }
        }
        boolean history = false, mine = false, liked = false;
        for (Track t : this.history) history |= dropItunesCover(t);
        for (Track t : forYou) mine |= dropItunesCover(t);
        for (Track t : favorites) liked |= dropItunesCover(t);
        try {
            final JSONObject keep = new JSONObject();
            synchronized (coverByKey) {
                for (Map.Entry<String, String> e : coverByKey.entrySet()) keep.put(e.getKey(), e.getValue());
            }
            prefs.edit().putString("coverKeys", keep.toString()).putInt("coverCheck", 2).apply();
        } catch (Exception e) {
            FileLog.e(e);
        }
        if (history) writeHistory();
        if (mine) writeTracks("forYou", forYou);
        if (liked) writeFavorites();
    }

    private static boolean dropItunesCover(Track t) {
        if (t.coverBig == null || !t.coverBig.contains("mzstatic.com")) return false;
        t.coverBig = null;
        return true;
    }

    private static String big(String artwork100) {
        return artwork100.replace("100x100bb", "600x600bb");
    }

    private static JSONArray itunes(String term) {
        HttpURLConnection connection = null;
        try {
            connection = (HttpURLConnection) new URL("https://itunes.apple.com/search?entity=song&limit=5&country=RU&term="
                    + URLEncoder.encode(term, "UTF-8")).openConnection();
            connection.setConnectTimeout(10_000);
            connection.setReadTimeout(15_000);
            try (InputStream in = connection.getInputStream()) {
                final ByteArrayOutputStream out = new ByteArrayOutputStream();
                final byte[] buffer = new byte[8192];
                int read;
                while ((read = in.read(buffer)) > 0) {
                    out.write(buffer, 0, read);
                }
                return new JSONObject(out.toString("UTF-8")).optJSONArray("results");
            }
        } catch (Exception e) {
            FileLog.e(e);
            return null;
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    // ===================================================================== The next songs of the queue

    // As desktop's prefetch: while a song plays, the next two of our queue start loading (when Telegram's own setting lets
    // the next track load), their covers go to the image cache and their words are looked for: the next one starts at once.
    // Only for a song that is listened to: each skipped song would ask for the first parts of the next two, and the
    // parts already asked come from the server even when the load stops, so a few skips in a row took the whole line.
    private static final long PRELOAD_AFTER_MS = 15_000;
    private final Runnable preloadLater = this::preloadNext;
    private long songStartedAt;

    private void preloadNext() {
        if (SystemClock.elapsedRealtime() - songStartedAt < PRELOAD_AFTER_MS - 500) return; // preloadLater comes then
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        final TLRPC.Document current = playing != null ? playing.getDocument() : null;
        if (current == null || !isSongMessage(playing) || !queuedFiles.contains(current.id)) return; // a queue from a chat is Telegram's own
        // The next ones wait until the song that plays is whole on the disk: on a slow line they took its speed while it
        // still waited for its first seconds.
        final boolean currentLocal = !TextUtils.isEmpty(playing.messageOwner.attachPath) && new File(playing.messageOwner.attachPath).exists();
        if (!currentLocal && !FileLoader.getInstance(account).getPathToMessage(playing.messageOwner).exists()) {
            AndroidUtilities.cancelRunOnUIThread(preloadLater);
            AndroidUtilities.runOnUIThread(preloadLater, 3000);
            return;
        }
        final ArrayList<MessageObject> queue = SharedConfig.shuffleMusic ? null : controller.getPlaylist();
        if (queue == null) return;
        final int index = queue.indexOf(playing);
        if (index < 0) return;
        // v2.0: the next song is always loaded ahead, on mobile data too (the auto-download settings of Telegram's chats
        // turned it off there, and every song started from nothing); the ones after it only where Telegram allows it.
        final boolean files = DownloadController.getInstance(account).canDownloadNextTrack();
        for (int step = 1; step <= PRELOAD_NEXT; step++) {
            final int i = index - step; // next goes down the list
            if (i < 0) break;
            final MessageObject next = queue.get(i);
            if (next == null || !isSongMessage(next) || next.getDocument() == null) continue;
            final Track track = fromMessage(next);
            MusicLyrics.get(track.artist, track.title, track.duration * 1000L);
            track.coverBig = coverOf(next);
            preloadCover(track, () -> {});
            if (!files && step > 1) continue;
            final boolean local = !TextUtils.isEmpty(next.messageOwner.attachPath) && new File(next.messageOwner.attachPath).exists();
            if (!local && !FileLoader.getInstance(account).getPathToMessage(next.messageOwner).exists() && !isPreloaded(next)) {
                MusicJournal.add("preload " + next.getFileName() + " (" + next.getMusicTitle() + ")");
                FileLoader.getInstance(account).loadFile(next.getDocument(), next, FileLoader.PRIORITY_LOW, 0);
                preloaded.add(next);
            }
        }
    }

    // Telegram keeps loading a song after it is switched, at the priority of the playing one: a few skipped songs take all
    // the download slots of their data center (five, shared with the photos and videos of the chats), so the new song gets
    // no data (silence while the seconds go) and the chats' media wait. The song that is left and the preloads that are no
    // longer next stop; what they loaded stays on the disk and the load goes on from there when they play.
    private MessageObject loadingSong;
    private final ArrayList<MessageObject> preloaded = new ArrayList<>();

    private boolean isPreloaded(MessageObject message) {
        for (MessageObject m : preloaded) {
            if (m.getDocument() != null && m.getDocument().id == message.getDocument().id) return true;
        }
        return false;
    }

    private void releaseLoads(MessageObject now) {
        final long nowFile = now != null && now.getDocument() != null ? now.getDocument().id : 0;
        if (loadingSong != null && loadingSong.getDocument() != null && loadingSong.getDocument().id != nowFile) {
            stopLoad(loadingSong);
        }
        loadingSong = isSongMessage(now) ? now : null;
        for (MessageObject m : preloaded) {
            if (m.getDocument() != null && m.getDocument().id != nowFile) stopLoad(m);
        }
        preloaded.clear();
    }

    // While the file of the playing song waits for data, the notification stops its seconds (Telegram's player does not
    // tell it): a change of the waiting is told to it as a change of the play state.
    private boolean waitingData;
    private long waitingSince, lastJournal;
    private String waitingFile;
    private final Runnable bufferCheck = this::checkBuffering;

    private void checkBuffering() {
        AndroidUtilities.cancelRunOnUIThread(bufferCheck);
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        if (playing == null || !playing.isMusic()) {
            waitingData = false;
            return;
        }
        AndroidUtilities.runOnUIThread(bufferCheck, 500);
        final boolean waiting = !controller.isMessagePaused() && controller.isBuffering();
        final long now = SystemClock.elapsedRealtime();
        if (waiting && now - lastJournal >= 3000) {
            lastJournal = now;
            final TLRPC.Document d = playing.getDocument();
            final long[] sizes = ImageLoader.getInstance().getFileProgressSizes(playing.getFileName());
            MusicJournal.add("  waiting " + (now - waitingSince) / 1000 + "s at " + playing.audioPositionMs / 1000 + "s, got "
                    + (sizes != null ? sizes[0] / 1024 + "/" + sizes[1] / 1024 + "K" : "?") + " net=" + ConnectionsManager.getInstance(account).getConnectionState()
                    + (d != null ? " | dc" + d.dc_id + " " + FileLoader.getInstance(account).queueSnapshot(d.dc_id) : ""));
        }
        // The wait is counted for each song: a song that comes while the one before waited starts its own count
        // (else a long wait skipped one ready song after another, the whole queue in a second).
        final String file = playing.getFileName();
        if (waiting && waitingData && !TextUtils.equals(file, waitingFile)) waitingSince = now;
        waitingFile = file;
        if (waiting) stopStrayLoads(playing);
        checkStall(controller, playing, waiting, now);
        if (waiting && waitingData && skipSlowStart(controller, playing, now)) return;
        if (waiting == waitingData) return;
        waitingData = waiting;
        if (waiting) {
            waitingSince = now;
            lastJournal = now;
            MusicJournal.add("  waits for data at " + playing.audioPositionMs / 1000 + "s");
        } else {
            MusicJournal.add("  plays again after " + (now - waitingSince) / 1000.0 + "s");
        }
        NotificationCenter.getInstance(playing.currentAccount).postNotificationName(NotificationCenter.messagePlayingPlayStateChanged, playing.getId());
    }

    // A load of the playing song that gets no bytes for 12 s while the connection is up is started again: the load is
    // cancelled and the same song plays again from the same place, which asks for the file anew. The song is never skipped.
    private static final long STALL_MS = 12_000, RESTART_AGAIN_MS = 20_000;
    private String stallFile, restartedFile;
    private long stallBytes, stallSince, restartedAt;
    private boolean restartingLoad;

    private void checkStall(MediaController controller, MessageObject playing, boolean waiting, long now) {
        final String file = playing.getFileName();
        if (!waiting || TextUtils.isEmpty(file)) {
            stallFile = null;
            return;
        }
        final long[] sizes = ImageLoader.getInstance().getFileProgressSizes(file);
        final long got = sizes != null ? sizes[0] : -1;
        if (!file.equals(stallFile) || got != stallBytes) {
            stallFile = file;
            stallBytes = got;
            stallSince = now;
            return;
        }
        if (ConnectionsManager.getInstance(playing.currentAccount).getConnectionState() != ConnectionsManager.ConnectionStateConnected) {
            stallSince = now; // no connection: nothing to blame the load for
            return;
        }
        if (now - stallSince < STALL_MS || file.equals(restartedFile) && now - restartedAt < RESTART_AGAIN_MS) {
            return;
        }
        restartedFile = file;
        restartedAt = now;
        stallSince = now;
        MusicJournal.add("  restart stalled load " + file + " at " + playing.audioPositionMs / 1000 + "s, got "
                + (sizes != null ? sizes[0] / 1024 + "/" + sizes[1] / 1024 + "K" : "?"));
        restartingLoad = true;
        try {
            if (!controller.restartPlayingLoad()) {
                MusicJournal.add("  restart stalled load: no player");
            }
        } finally {
            restartingLoad = false;
        }
    }

    // v2.0: a song that does not start (still at its first second after 20 s of waiting, less than half of it come) gives
    // way to the next one of the queue, when that one is on the disk already: no long silence. Once per song.
    private static final long SKIP_SLOW_MS = 20_000;
    private String skippedSlow;

    private boolean skipSlowStart(MediaController controller, MessageObject playing, long now) {
        final String file = playing.getFileName();
        if (now - waitingSince < SKIP_SLOW_MS || now - songStartedAt < SKIP_SLOW_MS || playing.audioPositionMs > 1500
                || TextUtils.isEmpty(file) || file.equals(skippedSlow)) return false;
        if (!TextUtils.isEmpty(playing.messageOwner.attachPath) && new File(playing.messageOwner.attachPath).exists()
                || FileLoader.getInstance(account).getPathToMessage(playing.messageOwner).exists()) return false; // on the disk: no network to wait for
        final long[] sizes = ImageLoader.getInstance().getFileProgressSizes(file);
        if (sizes != null && sizes[1] > 0 && sizes[0] * 2 >= sizes[1]) return false; // more than half came: it starts soon
        final ArrayList<MessageObject> queue = controller.getPlaylist();
        final int index = queue.indexOf(playing);
        if (index <= 0) return false;
        final MessageObject next = queue.get(index - 1); // next goes down the list
        if (next == null || next.getDocument() == null) return false;
        final boolean ready = !TextUtils.isEmpty(next.messageOwner.attachPath) && new File(next.messageOwner.attachPath).exists()
                || FileLoader.getInstance(account).getPathToMessage(next.messageOwner).exists();
        if (!ready) return false;
        skippedSlow = file;
        MusicJournal.add("  skip slow start " + file + " after " + (now - waitingSince) / 1000 + "s, got "
                + (sizes != null ? sizes[0] / 1024 + "/" + sizes[1] / 1024 + "K" : "?") + ": the next one is ready");
        controller.playNextMessage();
        return true;
    }

    // The old song's player is released a moment after the new one starts, and while it lives its stream asks Telegram for
    // the file again, which loads it anew at the priority of the playing song: the stop is repeated when it is gone.
    // A song that was stopped can be asked for again later by a player that is not released yet: while the playing song
    // waits, such a load is stopped again, so it never shares the connection with it.
    private final ArrayList<MessageObject> stoppedSongs = new ArrayList<>();

    private void stopStrayLoads(MessageObject playing) {
        final long playingFile = playing.getDocument() != null ? playing.getDocument().id : 0;
        for (int i = stoppedSongs.size() - 1; i >= 0; i--) {
            final MessageObject m = stoppedSongs.get(i);
            if (m.getDocument() == null || m.getDocument().id == playingFile) {
                stoppedSongs.remove(i);
                continue;
            }
            if (isPreloaded(m) || !FileLoader.getInstance(account).isLoadingFile(m.getFileName())) continue;
            MusicJournal.add("stop stray load " + m.getFileName() + " (" + m.getMusicTitle() + ")");
            FileLoader.getInstance(account).cancelLoadFile(m.getDocument());
        }
    }

    private void stopLoad(MessageObject message) {
        stoppedSongs.remove(message);
        stoppedSongs.add(message);
        while (stoppedSongs.size() > 8) stoppedSongs.remove(0);
        stopLoadNow(message, true);
        AndroidUtilities.runOnUIThread(() -> stopLoadNow(message, false), 1500);
        AndroidUtilities.runOnUIThread(() -> stopLoadNow(message, false), 4000);
    }

    private void stopLoadNow(MessageObject message, boolean first) {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        final TLRPC.Document document = message.getDocument();
        if (document == null || playing != null && playing.getDocument() != null && playing.getDocument().id == document.id) return;
        final boolean local = !TextUtils.isEmpty(message.messageOwner.attachPath) && new File(message.messageOwner.attachPath).exists();
        if (local || FileLoader.getInstance(account).getPathToMessage(message.messageOwner).exists()) return;
        final boolean loading = FileLoader.getInstance(account).isLoadingFile(message.getFileName());
        if (!first && !loading) return;
        MusicJournal.add((first ? "stop load " : "stop load again ") + message.getFileName() + " (" + message.getMusicTitle() + ")" + (loading ? "" : " not loading"));
        FileLoader.getInstance(account).cancelLoadFile(document);
    }

    // ===================================================================== Text helpers

    private static final Pattern FEAT = Pattern.compile("\\s(feat\\.?|ft\\.?|featuring|при уч\\.?)\\s.*$", Pattern.CASE_INSENSITIVE);
    // Version tails without brackets: "- sped up", "slowed + reverb", "remastered"… are the same song.
    private static final Pattern VERSION = Pattern.compile("\\s+([-–—|/+]\\s*)?\\b(slowed|sped\\s*up|speed\\s*up|reverb|nightcore|bass\\s*boost(ed)?|8d|remaster(ed)?|tik\\s*tok|instrumental|acapella|radio\\s*edit|extended|version|mix)\\b.*$", Pattern.CASE_INSENSITIVE);
    private static final Pattern WORD = Pattern.compile("[\\p{L}\\p{N}]+");
    private static final Pattern AUDIO_EXTENSION = Pattern.compile("\\.(mp3|m4a|ogg|oga|opus|wav|flac|aac|wma)$", Pattern.CASE_INSENSITIVE);

    public static String normalize(String text) {
        if (text == null) return "";
        String lower = text.toLowerCase().replace('ё', 'е');
        // "(feat. …)", "[Official Video]" are not part of the name
        int cut = -1;
        for (int i = 0; i < lower.length() && cut < 0; i++) {
            if (lower.charAt(i) == '(' || lower.charAt(i) == '[') cut = i;
        }
        if (cut > 0) lower = lower.substring(0, cut);
        final StringBuilder out = new StringBuilder();
        for (int i = 0; i < lower.length(); i++) {
            final char c = lower.charAt(i);
            if (Character.isLetterOrDigit(c)) out.append(c);
        }
        return out.toString();
    }

    private static int dash(String text) {
        for (String d : new String[]{" - ", " – ", " — "}) {
            final int i = text.indexOf(d);
            if (i > 0) return i;
        }
        return -1;
    }

    private static String mainArtist(String artist) {
        if (artist == null) return "";
        String name = FEAT.matcher(artist).replaceFirst("");
        for (char c : new char[]{',', '&', ';', '/', '×'}) {
            final int cut = name.indexOf(c);
            if (cut > 0) name = name.substring(0, cut);
        }
        final int x = name.toLowerCase().indexOf(" x ");
        return (x > 0 ? name.substring(0, x) : name).trim();
    }

    private static String mainArtistOf(Track track) {
        if (track.artist.length() > 0) return mainArtist(track.artist);
        final int d = dash(track.title);
        return d > 0 ? mainArtist(track.title.substring(0, d)) : "";
    }

    // The title without "Artist - " in front, without versions and "feat. …".
    private static String coreTitle(Track track) {
        String title = track.title;
        final int d = dash(title);
        if (d > 0 && (track.artist.length() == 0 || normalize(title.substring(0, d)).contains(normalize(mainArtistOf(track))))) {
            title = title.substring(d + 3);
        }
        int cut = -1;
        for (int i = 0; i < title.length() && cut < 0; i++) {
            if (title.charAt(i) == '(' || title.charAt(i) == '[') cut = i;
        }
        if (cut > 0) title = title.substring(0, cut);
        return VERSION.matcher(FEAT.matcher(title).replaceFirst("")).replaceFirst("");
    }

    private static HashSet<String> words(String text) {
        final HashSet<String> set = new HashSet<>();
        final Matcher m = WORD.matcher(text.toLowerCase().replace('ё', 'е'));
        while (m.find()) set.add(m.group());
        return set;
    }

    private static int common(HashSet<String> a, HashSet<String> b) {
        int count = 0;
        for (String w : a) {
            if (b.contains(w)) count++;
        }
        return count;
    }

    /**
     * One and the same song, even when it comes from different channels and its tags are written differently: titles match
     * by 60% of the words, artists by half of the shorter list (or one of them is not given).
     */
    private static boolean sameSong(Track a, Track b) {
        final HashSet<String> ta = words(coreTitle(a)), tb = words(coreTitle(b));
        if (ta.isEmpty() || tb.isEmpty()) return false;
        // the same names in Latin and in Cyrillic letters are the same ("FOGEL" and "ФОГЕЛЬ")
        if ((double) common(ta, tb) / Math.max(ta.size(), tb.size()) < 0.6 && !alike(coreTitle(a), coreTitle(b), true, 0.6)) return false;
        final HashSet<String> aa = words(FEAT.matcher(a.artist.length() > 0 ? a.artist : mainArtistOf(a)).replaceFirst(""));
        final HashSet<String> ab = words(FEAT.matcher(b.artist.length() > 0 ? b.artist : mainArtistOf(b)).replaceFirst(""));
        if (aa.isEmpty() || ab.isEmpty()) return true;
        return (double) common(aa, ab) / Math.min(aa.size(), ab.size()) >= 0.5
            || alike(a.artist.length() > 0 ? a.artist : mainArtistOf(a), b.artist.length() > 0 ? b.artist : mainArtistOf(b), false, 0.5);
    }

    private static boolean alike(String a, String b, boolean ofLonger, double part) {
        final HashSet<String> wa = looseWords(FEAT.matcher(a).replaceFirst("")), wb = looseWords(FEAT.matcher(b).replaceFirst(""));
        if (wa.isEmpty() || wb.isEmpty()) return false;
        return (double) common(wa, wb) / (ofLonger ? Math.max(wa.size(), wb.size()) : Math.min(wa.size(), wb.size())) >= part;
    }

    // The artist is not to be trusted (SoundCloud and the pages give who uploaded it): the whole title and the length say it is the song.
    private static boolean sameRecording(Track wanted, Track found) {
        final String a = loose(coreTitle(wanted)), b = loose(coreTitle(found));
        return a.length() >= 4 && a.equals(b) && wanted.duration > 0 && found.duration > 0 && Math.abs(wanted.duration - found.duration) <= 3;
    }

    // Puts a bot's or a file's tags in order: "Artist – Song" entirely in the title, "Song, Song". {artist, title}, or null if it is unclear what song this is.
    private static String[] tidy(String rawArtist, String rawTitle) {
        String artist = rawArtist == null ? "" : rawArtist.trim();
        String title = rawTitle == null ? "" : rawTitle.trim();
        final int d = dash(title);
        if (d > 0) {
            final String head = normalize(title.substring(0, d));
            if (artist.length() == 0 || head.contains(normalize(artist)) || normalize(artist).contains(head)) {
                if (artist.length() == 0) artist = title.substring(0, d).trim();
                title = title.substring(d + 3).trim();
            }
        }
        title = withoutRepeats(title);
        artist = withoutRepeats(artist);
        if (normalize(title).length() == 0 || normalize(title).equals(normalize(artist))) return null;
        return new String[]{artist, title};
    }

    private static String withoutRepeats(String text) {
        final String[] parts = text.split(", ");
        if (parts.length < 2) return text;
        for (String part : parts) {
            if (!normalize(part).equals(normalize(parts[0]))) return text;
        }
        return parts[0];
    }

    private static boolean matches(Track track, String query) {
        final String text = (track.artist + " " + track.title).toLowerCase().replace('ё', 'е');
        for (String word : query.toLowerCase().replace('ё', 'е').split("[^\\p{L}\\p{N}]+")) {
            if (word.length() > 0 && !text.contains(word)) return false;
        }
        return true;
    }

    // A minute to 15 minutes, when the length is known at all (shorter are sounds and fragments, longer are broadcasts and podcasts);
    // the title is not a file name and is not in the artist's place.
    private static boolean isSong(Track track) {
        if (track == null) return false;
        if (track.duration > 0 && (track.duration < 60 || track.duration > 900)) return false;
        if (track.title.indexOf(' ') < 0 && track.title.length() - track.title.replace("_", "").length() >= 2) return false;
        final String title = normalize(track.title);
        if (title.length() >= 3 && normalize(track.artist).contains(title)) return false;
        if (track.artist.trim().length() > 0 && normalize(track.artist).length() == 0) return false;
        return title.length() > 0;
    }

    // No tags: the file name, "Artist - Song.mp3". "<unknown>" means there is no artist.
    public Track fromMessage(MessageObject message) {
        return fromMessage(message, null, null);
    }

    private Track fromMessage(MessageObject message, String botArtist, String botTitle) {
        final Track track = new Track();
        track.message = message;
        String title = null, performer = null;
        final TLRPC.Document document = message.getDocument();
        if (document != null) {
            for (TLRPC.DocumentAttribute attribute : document.attributes) {
                if (attribute instanceof TLRPC.TL_documentAttributeAudio) {
                    title = attribute.title;
                    performer = attribute.performer;
                }
            }
        }
        if (TextUtils.isEmpty(title)) title = !TextUtils.isEmpty(botTitle) ? botTitle : message.getMusicTitle(false);
        if (title == null) title = "";
        title = AUDIO_EXTENSION.matcher(title).replaceFirst("");
        if (performer != null && performer.toLowerCase().contains("unknown")) performer = null;
        if (TextUtils.isEmpty(performer)) performer = botArtist;
        final String[] named = tidy(performer, title);
        track.artist = named != null ? named[0] : performer != null ? performer : "";
        track.title = named != null ? named[1] : title;
        track.duration = (int) message.getDuration();
        return track;
    }

    private Track fromDocument(TLRPC.Document document, String botArtist, String botTitle) {
        final long self = UserConfig.getInstance(account).getClientUserId();
        final TLRPC.TL_message msg = new TLRPC.TL_message();
        msg.id = SharedConfig.getLastLocalId();
        msg.peer_id = MessagesController.getInstance(account).getPeer(self);
        msg.from_id = MessagesController.getInstance(account).getPeer(self);
        msg.media = new TLRPC.TL_messageMediaDocument();
        msg.media.document = document;
        final MessageObject message = new MessageObject(account, msg, false, false);
        message.checkMediaExistance();
        return message.isMusic() ? fromMessage(message, botArtist, botTitle) : null;
    }

    private static void addDistinct(List<Track> target, List<Track> source, int max) {
        for (Track t : source) {
            if (target.size() >= max) return;
            boolean known = false;
            for (int i = 0; i < target.size() && !known; i++) {
                known = sameSong(target.get(i), t);
            }
            if (!known) target.add(t);
        }
    }

    // ===================================================================== History

    private static Track trackFrom(JSONObject o) {
        final Track t = new Track();
        t.title = o.optString("t");
        t.artist = o.optString("a");
        t.duration = o.optInt("d");
        t.plays = o.optInt("p", 1);
        t.lastPlayed = o.optLong("l");
        t.coverBig = o.has("c") ? o.optString("c") : null;
        return t;
    }

    private static JSONArray tracksToJson(List<Track> tracks) throws org.json.JSONException {
        final JSONArray array = new JSONArray();
        for (Track t : tracks) {
            final JSONObject o = new JSONObject();
            o.put("t", t.title);
            o.put("a", t.artist);
            o.put("d", t.duration);
            o.put("p", t.plays);
            o.put("l", t.lastPlayed);
            if (t.coverBig != null) o.put("c", t.coverBig);
            array.put(o);
        }
        return array;
    }

    // "You listened" and "For you" are of the app, as on the computer: the same on every account, a switch keeps them.
    private SharedPreferences prefsOf(String name) {
        return "history".equals(name) || "forYou".equals(name) ? sharedPrefs() : prefs;
    }

    private void readTracks(String name, ArrayList<Track> out) {
        out.clear();
        try {
            final JSONArray array = new JSONArray(prefsOf(name).getString(name, "[]"));
            for (int i = 0; i < array.length(); i++) {
                out.add(trackFrom(array.getJSONObject(i)));
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private void writeTracks(String name, ArrayList<Track> tracks) {
        try {
            prefsOf(name).edit().putString(name, tracksToJson(tracks).toString()).apply();
            if (tracks == history) shareListened(true);
            else if (tracks == forYou) shareListened(false);
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private void readHistory() {
        joinSharedListened();
        readTracks("history", history);
    }

    private void writeHistory() {
        writeTracks("history", history);
    }

    // Once for each account: what it heard before the lists were shared joins the shared ones (by the time heard),
    // its "For you" is taken when there is none yet.
    private void joinSharedListened() {
        if (prefs.getBoolean("listenedShared", false)) return;
        try {
            final SharedPreferences shared = sharedPrefs();
            final ArrayList<Track> mine = new ArrayList<>(), all = new ArrayList<>();
            final JSONArray own = new JSONArray(prefs.getString("history", "[]"));
            for (int i = 0; i < own.length(); i++) mine.add(trackFrom(own.getJSONObject(i)));
            final JSONArray common = new JSONArray(shared.getString("history", "[]"));
            for (int i = 0; i < common.length(); i++) all.add(trackFrom(common.getJSONObject(i)));
            final HashMap<String, Track> byKey = new HashMap<>();
            for (Track t : all) byKey.put(t.key(), t);
            for (Track t : mine) {
                final Track known = byKey.get(t.key());
                if (known == null) {
                    all.add(t);
                    byKey.put(t.key(), t);
                } else {
                    known.plays = Math.max(known.plays, t.plays);
                    known.lastPlayed = Math.max(known.lastPlayed, t.lastPlayed);
                    if (known.coverBig == null) known.coverBig = t.coverBig;
                }
            }
            java.util.Collections.sort(all, (a, b) -> Long.compare(b.lastPlayed, a.lastPlayed));
            while (all.size() > HISTORY_MAX) all.remove(all.size() - 1);
            final SharedPreferences.Editor editor = shared.edit().putString("history", tracksToJson(all).toString());
            if (!shared.contains("forYou") && prefs.contains("forYou")) {
                editor.putString("forYou", prefs.getString("forYou", "[]"))
                        .putLong("forYouAt", prefs.getLong("forYouAt", 0))
                        .putString("forYouSeeds", prefs.getString("forYouSeeds", null));
            }
            editor.apply();
            prefs.edit().putBoolean("listenedShared", true).apply();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    // Another account heard a song or got a new "For you": the hub of each other account shows the same.
    private void shareListened(boolean history) {
        for (int i = 0; i < instances.size(); i++) {
            final MusicHub other = instances.valueAt(i);
            if (other == this) continue;
            if (history) {
                other.history.clear();
                other.history.addAll(copyTracks(this.history));
                other.heard.clear();
                other.heard.addAll(other.history);
            } else {
                other.replacements.remove(other.forYou);
                other.forYou.clear();
                other.forYou.addAll(copyTracks(this.forYou));
                other.forYouSeeds = this.forYouSeeds;
                other.forYouLoading = false;
            }
            other.changed();
        }
    }

    // The songs without the messages of this account (another account finds its own files by the names).
    private static ArrayList<Track> copyTracks(ArrayList<Track> from) {
        final ArrayList<Track> result = new ArrayList<>(from.size());
        try {
            final JSONArray array = tracksToJson(from);
            for (int i = 0; i < array.length(); i++) result.add(trackFrom(array.getJSONObject(i)));
        } catch (Exception e) {
            FileLog.e(e);
        }
        return result;
    }

    private void readPlaylists(String name, ArrayList<Playlist> out) {
        readPlaylistsFrom(prefs, name, out);
    }

    private static void readPlaylistsFrom(SharedPreferences from, String name, ArrayList<Playlist> out) {
        out.clear();
        try {
            final JSONArray array = new JSONArray(from.getString(name, "[]"));
            for (int i = 0; i < array.length(); i++) {
                final JSONObject o = array.getJSONObject(i);
                final Playlist p = new Playlist();
                p.title = o.optString("title");
                p.caption = o.optString("caption");
                p.kind = o.optString("kind");
                p.cover = o.has("cover") ? o.optString("cover") : null;
                p.link = o.has("link") ? o.optString("link") : null;
                p.dialogId = o.optLong("dialog");
                final JSONArray tracks = o.getJSONArray("tracks");
                for (int j = 0; j < tracks.length(); j++) {
                    p.tracks.add(trackFrom(tracks.getJSONObject(j)));
                }
                out.add(p);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private void writePlaylists() {
        // The user's own playlists are of the app, as on the computer: the same on every account, the switch does
        // not change them. The mixes stay of the account (built from its songs).
        final ArrayList<Playlist> own = new ArrayList<>(), imported = new ArrayList<>();
        for (Playlist p : playlists) (KIND_IMPORTED.equals(p.kind) ? imported : own).add(p);
        writePlaylists("playlists", own);
        writeShared(imported);
        for (int i = 0; i < instances.size(); i++) {
            final MusicHub other = instances.valueAt(i);
            if (other != this) other.takeShared(imported);
        }
    }

    private static SharedPreferences sharedPrefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_music_shared", Context.MODE_PRIVATE);
    }

    private void writeShared(ArrayList<Playlist> imported) {
        final JSONArray array = playlistsJson(imported);
        if (array != null) sharedPrefs().edit().putString("imported", array.toString()).apply();
    }

    // This account's own playlists from before they were shared join the shared ones once; then the shared are shown.
    private void joinSharedPlaylists() {
        final ArrayList<Playlist> shared = new ArrayList<>();
        readPlaylistsFrom(sharedPrefs(), "imported", shared);
        final boolean joined = prefs.getBoolean("importedShared", false);
        if (!joined) {
            for (Playlist p : playlists) {
                if (!KIND_IMPORTED.equals(p.kind)) continue;
                boolean known = false;
                for (Playlist s : shared) {
                    if (samePlaylist(s, p)) { known = true; break; }
                }
                if (!known) shared.add(p);
            }
            final JSONArray array = playlistsJson(shared);
            if (array != null) sharedPrefs().edit().putString("imported", array.toString()).apply();
            prefs.edit().putBoolean("importedShared", true).apply();
        }
        for (int i = playlists.size() - 1; i >= 0; i--) {
            if (KIND_IMPORTED.equals(playlists.get(i).kind)) playlists.remove(i);
        }
        playlists.addAll(shared);
    }

    private static boolean samePlaylist(Playlist a, Playlist b) {
        return a.link != null ? a.link.equals(b.link) && android.text.TextUtils.equals(a.title, b.title)
                : b.link == null && android.text.TextUtils.equals(a.title, b.title);
    }

    // Another account changed the shared playlists: shown here too.
    private void takeShared(ArrayList<Playlist> imported) {
        for (int i = playlists.size() - 1; i >= 0; i--) {
            if (KIND_IMPORTED.equals(playlists.get(i).kind)) playlists.remove(i);
        }
        playlists.addAll(imported);
        changed();
    }

    private void writePlaylists(String name, ArrayList<Playlist> list) {
        final JSONArray array = playlistsJson(list);
        if (array != null) prefs.edit().putString(name, array.toString()).apply();
    }

    private static JSONArray playlistsJson(ArrayList<Playlist> list) {
        try {
            final JSONArray array = new JSONArray();
            for (Playlist p : list) {
                final JSONObject o = new JSONObject();
                o.put("title", p.title);
                o.put("caption", p.caption);
                o.put("kind", p.kind);
                if (p.cover != null) o.put("cover", p.cover);
                if (p.link != null) o.put("link", p.link);
                if (p.dialogId != 0) o.put("dialog", p.dialogId);
                o.put("tracks", tracksToJson(p.tracks));
                array.put(o);
            }
            return array;
        } catch (Exception e) {
            FileLog.e(e);
            return null;
        }
    }

    /** A song for the history and the queue: "music" for Telegram, or any audio file (the files of the music bots and of
     * the playlists are often plain documents), never a voice message, a round video or a video. */
    public static boolean isSongMessage(MessageObject m) {
        if (m == null || m.isVoice() || m.isRoundVideo() || m.isVideo() || m.isGif()) return false;
        if (m.isMusic()) return true;
        final TLRPC.Document document = m.getDocument();
        if (document == null) return false;
        final String mime = document.mime_type != null ? document.mime_type.toLowerCase() : "";
        if (mime.startsWith("audio/") && !mime.contains("ogg")) return true;
        final String name = FileLoader.getDocumentFileName(document);
        return name != null && name.toLowerCase().matches(".*\\.(mp3|m4a|aac|flac|wav|opus|wma|alac|aiff?)$");
    }

    /** Cast v1.4: a song the host started while this device controls it counts here, as if it played here. */
    public void recordPlayedElsewhere(Track track) {
        if (track == null) return;
        record(track);
        changed();
        refreshSoon();
    }

    /** Cast v1.4: the "For you" of the device that controlled this one stays as ours, saved as if made here. */
    public void adoptForYou(ArrayList<Track> list) {
        if (list == null || list.isEmpty()) return;
        replacements.remove(forYou); // a replacement on its way would bring the old list back
        forYou.clear();
        forYou.addAll(list);
        forYouLoading = false;
        writeTracks("forYou", forYou);
        sharedPrefs().edit().putLong("forYouAt", System.currentTimeMillis()).apply();
        changed();
    }

    private static final int HEARD_SHOWN = 30;
    private boolean queueOfHeard; // the queue was started from the shelf "you listened"

    private void record(Track track) {
        if (!isSong(track)) return;
        Track entry = null;
        for (Track t : history) {
            if (t.key().equals(track.key())) {
                entry = t;
                break;
            }
        }
        if (entry == null) {
            entry = new Track();
            entry.title = track.title;
            entry.artist = track.artist;
            entry.duration = track.duration;
        } else {
            history.remove(entry);
        }
        if (track.message != null) entry.message = track.message; // heard in another app: the file known before stays
        else if (lasting(track.coverBig)) entry.coverBig = track.coverBig;
        // the cover has to survive a restart, when the file is known only by its name
        final String known = coverOf(track.message);
        final String artwork = known != null ? known : track.message != null ? track.message.getArtworkUrl(false) : null;
        if (artwork != null) entry.coverBig = artwork;
        if (known != null) rememberCover(entry); // a found big cover, not Telegram's own lookup by name
        entry.plays++;
        entry.lastPlayed = System.currentTimeMillis();
        history.add(0, entry);
        while (history.size() > HISTORY_MAX) history.remove(history.size() - 1);
        // The song that plays now goes first on the shelf, also one heard long ago (it stayed far behind the thirty shown
        // and looked as if it was not kept). Only while the shelf itself plays its songs stay in their places.
        final int place = heard.indexOf(entry);
        if (place < 0 || !queueOfHeard || place >= HEARD_SHOWN) {
            if (place >= 0) heard.remove(place);
            heard.add(0, entry);
        }
        while (heard.size() > HISTORY_MAX) heard.remove(heard.size() - 1);
        writeHistory();
        // as on the computer: new songs heard, "For you" follows them at once (its tiles are replaced quietly)
        AndroidUtilities.runOnUIThread(this::buildForYou);
    }

    private boolean wasPlayed(Track track) {
        final String key = track.key();
        for (Track t : history) {
            if (t.key().equals(key)) return true;
        }
        return false;
    }

    private ArrayList<String> topArtists(int count) {
        final LinkedHashMap<String, Double> weights = new LinkedHashMap<>();
        final LinkedHashMap<String, String> names = new LinkedHashMap<>();
        final long now = System.currentTimeMillis();
        for (Track t : history) {
            final String name = mainArtist(t.artist);
            final String key = normalize(name);
            if (key.length() == 0) continue;
            final double days = Math.max(0, now - t.lastPlayed) / 86_400_000d;
            final double weight = t.plays + 3d / (1d + days);
            final Double old = weights.get(key);
            weights.put(key, (old == null ? 0 : old) + weight);
            if (!names.containsKey(key)) names.put(key, name);
        }
        final ArrayList<Map.Entry<String, Double>> entries = new ArrayList<>(weights.entrySet());
        Collections.sort(entries, (a, b) -> Double.compare(b.getValue(), a.getValue()));
        final ArrayList<String> result = new ArrayList<>();
        for (int i = 0; i < entries.size() && i < count; i++) {
            result.add(names.get(entries.get(i).getKey()));
        }
        return result;
    }

    // ===================================================================== Requests in the background

    // Too many music searches at once make Telegram answer FLOOD_WAIT, and the search the user typed waits behind them:
    // background ones go one by one, once a second, and stay quiet while the user is searching.
    // The songs of the queue that plays go first: picks and chat tiles gathered in the background must not keep the next song waiting.
    private final ArrayDeque<Runnable> backgroundQueue = new ArrayDeque<>();
    private final ArrayDeque<Runnable> urgentQueue = new ArrayDeque<>();
    private boolean backgroundBusy;
    private long quietUntil;

    private void inBackground(Runnable request) {
        backgroundQueue.add(request);
        nextBackground();
    }

    private void inBackgroundFirst(Runnable request) {
        urgentQueue.add(request);
        nextBackground();
    }

    private void nextBackground() {
        if (backgroundBusy || (backgroundQueue.isEmpty() && urgentQueue.isEmpty())) return;
        final long wait = quietUntil - SystemClock.elapsedRealtime();
        if (wait > 0) {
            AndroidUtilities.runOnUIThread(this::nextBackground, wait);
            return;
        }
        backgroundBusy = true;
        final int run = ++backgroundRun;
        // A request that never came back must not stop the picks for good.
        AndroidUtilities.runOnUIThread(() -> {
            if (run == backgroundRun && backgroundBusy) {
                FileLog.d("music: a background request did not finish");
                backgroundBusy = false;
                nextBackground();
            }
        }, BACKGROUND_LIMIT_MS);
        (urgentQueue.isEmpty() ? backgroundQueue : urgentQueue).poll().run();
    }

    private int backgroundRun;

    private void backgroundDone() {
        AndroidUtilities.runOnUIThread(() -> {
            backgroundBusy = false;
            nextBackground();
        }, BACKGROUND_GAP_MS);
    }

    // Exactly one answer, by the deadline at the latest: Telegram may keep a request waiting for a long time.
    private static Tracks once(Tracks done, long limitMs) {
        final boolean[] answered = {false};
        final Tracks guarded = tracks -> {
            if (answered[0]) return;
            answered[0] = true;
            done.run(tracks);
        };
        AndroidUtilities.runOnUIThread(() -> guarded.run(new ArrayList<>()), limitMs);
        return guarded;
    }

    // ===================================================================== Telegram

    private interface Tracks {
        void run(ArrayList<Track> tracks);
    }

    private void searchTelegram(String query, int limit, Tracks answer) {
        final Tracks done = once(answer, REQUEST_LIMIT_MS);
        final TLRPC.TL_messages_searchGlobal req = new TLRPC.TL_messages_searchGlobal();
        req.limit = limit;
        req.q = query;
        req.filter = new TLRPC.TL_inputMessagesFilterMusic();
        req.offset_rate = 0;
        req.offset_id = 0;
        req.offset_peer = new TLRPC.TL_inputPeerEmpty();
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> {
            final ArrayList<MessageObject> messages = new ArrayList<>();
            final TLRPC.messages_Messages res = response instanceof TLRPC.messages_Messages ? (TLRPC.messages_Messages) response : null;
            if (res != null) {
                for (int i = 0; i < res.messages.size(); i++) {
                    final TLRPC.Message message = res.messages.get(i);
                    if (message instanceof TLRPC.TL_message) {
                        messages.add(new MessageObject(account, message, false, false));
                    }
                }
            }
            AndroidUtilities.runOnUIThread(() -> {
                if (res != null) {
                    searchAnswers++;
                    MessagesController.getInstance(account).putUsers(res.users, false);
                    MessagesController.getInstance(account).putChats(res.chats, false);
                }
                final ArrayList<Track> tracks = new ArrayList<>();
                for (MessageObject m : messages) {
                    if (m.isMusic()) {
                        final Track t = fromMessage(m);
                        if (isSong(t)) tracks.add(t);
                    }
                }
                done.run(tracks);
            });
        }, ConnectionsManager.RequestFlagFailOnServerErrors);
    }

    // A bot that answered with songs at least once stays asked. "Found nothing" says nothing about a bot: it is asked next time too.
    // One that gives only other things (gifs, articles) or does not answer rests for a while, not until the app is closed.
    private final HashSet<String> workingBots = new HashSet<>();
    private final HashMap<String, Long> restingBots = new HashMap<>();

    private boolean isResting(String username) {
        final Long until = restingBots.get(username);
        return until != null && SystemClock.elapsedRealtime() < until;
    }

    private void rest(String username) {
        if (!workingBots.contains(username)) restingBots.put(username, SystemClock.elapsedRealtime() + BOT_REST_MS);
    }

    private void searchBot(String username, String query, Tracks answer) {
        if (isResting(username)) {
            answer.run(new ArrayList<>());
            return;
        }
        final Tracks done = once(answer, REQUEST_LIMIT_MS);
        final TLRPC.User known = MessagesController.getInstance(account).getUser(username);
        if (known != null) {
            askBot(known, username, query, done);
            return;
        }
        MessagesController.getInstance(account).getUserNameResolver().resolve(username, peerId -> {
            final TLRPC.User bot = peerId == null || peerId <= 0 ? null : MessagesController.getInstance(account).getUser(peerId);
            if (bot == null) {
                rest(username);
                done.run(new ArrayList<>());
                return;
            }
            askBot(bot, username, query, done);
        });
    }

    private void askBot(TLRPC.User bot, String username, String query, Tracks done) {
        final TLRPC.TL_messages_getInlineBotResults req = new TLRPC.TL_messages_getInlineBotResults();
        req.bot = MessagesController.getInstance(account).getInputUser(bot);
        req.query = query;
        req.offset = "";
        req.peer = new TLRPC.TL_inputPeerSelf(); // as if from Saved Messages: the bot's chat is not created
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            final ArrayList<Track> tracks = new ArrayList<>();
            if (response instanceof TLRPC.messages_BotResults) {
                final TLRPC.messages_BotResults res = (TLRPC.messages_BotResults) response;
                searchAnswers++;
                MessagesController.getInstance(account).putUsers(res.users, false);
                for (TLRPC.BotInlineResult result : res.results) {
                    final Track t = fromBotResult(result);
                    if (isSong(t)) tracks.add(t);
                }
                if (!tracks.isEmpty()) {
                    workingBots.add(username);
                    restingBots.remove(username);
                } else if (!res.results.isEmpty()) {
                    rest(username);
                }
            } else {
                FileLog.d("music bot @" + username + ": " + (error != null ? error.text : "no answer"));
                rest(username);
            }
            final ArrayList<Track> unique = new ArrayList<>();
            addDistinct(unique, tracks, tracks.size()); // one bot often gives the same song as several files
            done.run(unique);
        }), ConnectionsManager.RequestFlagFailOnServerErrors);
    }

    // A file in Telegram, or a link to a file on the bot's server.
    private Track fromBotResult(TLRPC.BotInlineResult result) {
        if (result.document != null) {
            return fromDocument(result.document, result.description, result.title);
        }
        if (result.content == null || result.content.mime_type == null || !result.content.mime_type.startsWith("audio/")) {
            return null;
        }
        String performer = null, title = null;
        int duration = 0;
        for (TLRPC.DocumentAttribute attribute : result.content.attributes) {
            if (attribute instanceof TLRPC.TL_documentAttributeAudio) {
                performer = attribute.performer;
                title = attribute.title;
                duration = (int) attribute.duration;
            }
        }
        final String[] named = tidy(!TextUtils.isEmpty(performer) ? performer : result.description, !TextUtils.isEmpty(title) ? title : result.title);
        if (named == null) return null;
        final Track track = new Track();
        track.artist = named[0];
        track.title = named[1];
        track.duration = duration;
        track.streamUrl = result.content.url;
        if (result.thumb != null) track.coverBig = result.thumb.url;
        return track;
    }

    // The player of Telegram plays Telegram files and local ones: a song by a link is downloaded first and played as a local file.
    private void download(Track track, Runnable done) {
        final String url = track.streamUrl;
        final String artist = track.artist, title = track.title;
        final int duration = track.duration;
        network.execute(() -> {
            File file = new File(FileLoader.getDirectory(FileLoader.MEDIA_DIR_CACHE), "tgcheck_" + Integer.toHexString(url.hashCode()) + ".mp3");
            if (file.length() == 0) {
                final File part = new File(file.getPath() + ".part");
                HttpURLConnection connection = null;
                try {
                    connection = (HttpURLConnection) new URL(url).openConnection();
                    connection.setConnectTimeout(15_000);
                    connection.setReadTimeout(30_000);
                    try (InputStream in = connection.getInputStream(); FileOutputStream out = new FileOutputStream(part)) {
                        final byte[] buffer = new byte[65536];
                        int read;
                        while ((read = in.read(buffer)) > 0) {
                            out.write(buffer, 0, read);
                        }
                    }
                    if (!part.renameTo(file)) file = null;
                } catch (Exception e) {
                    FileLog.e(e);
                    part.delete();
                    file = null;
                } finally {
                    if (connection != null) connection.disconnect();
                }
            }
            final File ready = file;
            AndroidUtilities.runOnUIThread(() -> {
                if (ready != null) {
                    final TLRPC.TL_document document = new TLRPC.TL_document();
                    document.id = Utilities.random.nextLong();
                    document.file_reference = new byte[0];
                    document.mime_type = "audio/mpeg";
                    document.size = ready.length();
                    document.date = (int) (System.currentTimeMillis() / 1000);
                    final TLRPC.TL_documentAttributeAudio audio = new TLRPC.TL_documentAttributeAudio();
                    audio.flags = 3;
                    audio.title = title;
                    audio.performer = artist;
                    audio.duration = duration;
                    document.attributes.add(audio);
                    final long self = UserConfig.getInstance(account).getClientUserId();
                    final TLRPC.TL_message msg = new TLRPC.TL_message();
                    msg.id = SharedConfig.getLastLocalId();
                    msg.peer_id = MessagesController.getInstance(account).getPeer(self);
                    msg.from_id = MessagesController.getInstance(account).getPeer(self);
                    msg.media = new TLRPC.TL_messageMediaDocument();
                    msg.media.document = document;
                    msg.attachPath = ready.getPath();
                    msg.message = "";
                    final MessageObject message = new MessageObject(account, msg, false, false);
                    message.checkMediaExistance();
                    track.message = message;
                    if (track.coverBig != null) covers.put(document.id, track.coverBig);
                }
                done.run();
            });
        });
    }

    // ===================================================================== Search

    private int searchVersion;
    private Runnable pendingSearch;

    public void search(String rawQuery, SearchListener listener) {
        final String query = rawQuery == null ? "" : rawQuery.trim();
        final int version = ++searchVersion;
        if (pendingSearch != null) {
            AndroidUtilities.cancelRunOnUIThread(pendingSearch);
            pendingSearch = null;
        }
        if (query.length() < 2) return;
        // only when typing stopped: every extra request to bots brings FLOOD_WAIT closer
        pendingSearch = () -> {
            pendingSearch = null;
            quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_SEARCH_MS;
            final ArrayList<Track> found = new ArrayList<>();
            for (Track t : history) {
                if (found.size() < 6 && matches(t, query)) found.add(t);
            }
            final HashMap<String, ArrayList<Track>> answers = new HashMap<>();
            final ArrayList<Track> bots = new ArrayList<>();
            final ArrayList<Track> telegram = new ArrayList<>();
            final int[] waiting = {KNOWN_BOTS.length + 1};
            final Runnable finish = () -> {
                if (version == searchVersion) {
                    quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_SEARCH_MS;
                    listener.onResults(found, bots, telegram, --waiting[0] > 0);
                }
            };
            listener.onResults(found, bots, telegram, true);
            searchTelegram(query, 40, tracks -> {
                final HashSet<String> heard = new HashSet<>();
                for (Track t : found) heard.add(t.key());
                for (int i = tracks.size() - 1; i >= 0; i--) {
                    if (heard.contains(tracks.get(i).key())) tracks.remove(i);
                }
                addDistinct(telegram, tracks, 20);
                finish.run();
            });
            for (int i = 0; i < KNOWN_BOTS.length; i++) {
                final String name = KNOWN_BOTS[i];
                AndroidUtilities.runOnUIThread(() -> {
                    if (version != searchVersion) return;
                    searchBot(name, query, tracks -> {
                        answers.put(name, tracks);
                        bots.clear();
                        interleave(answers, 5, 40, bots);
                        finish.run();
                    });
                }, i * BOT_GAP_MS);
            }
        };
        AndroidUtilities.runOnUIThread(pendingSearch, SEARCH_DELAY_MS);
    }

    // One song from each bot in turn, best bots first, up to perBot from each.
    private static void interleave(HashMap<String, ArrayList<Track>> answers, int perBot, int max, ArrayList<Track> out) {
        final HashSet<String> seen = new HashSet<>();
        for (int round = 0; round < perBot; round++) {
            for (String bot : KNOWN_BOTS) {
                final ArrayList<Track> songs = answers.get(bot);
                if (songs == null) continue;
                int taken = 0;
                for (Track t : songs) {
                    if (out.size() >= max) return;
                    if (seen.contains(t.key() + t.duration)) continue;
                    if (taken++ == 0) {
                        seen.add(t.key() + t.duration);
                        out.add(t);
                    }
                }
            }
        }
    }

    // ===================================================================== Home

    /** Picks are rebuilt only when the favourite artists changed; the shelves stay on screen meanwhile. */
    public void loadHome() {
        if (savedMusic == null) {
            savedMusic = new MessagesController.SavedMusicList(account, UserConfig.getInstance(account).getClientUserId());
            savedMusic.load();
            MessagesController.getInstance(account).getSavedMusicIds();
        }
        loadChatMixes();
        buildForYou();
        loadMixes();
        warmUpForYou();
    }

    private boolean warmedUp;

    // The picks shown from the disk are known by name only: their files are looked for in the background once per run,
    // so a tap on a tile starts the song at once instead of searching first.
    private void warmUpForYou() {
        if (warmedUp || forYou.isEmpty()) return;
        warmedUp = true;
        for (Track t : new ArrayList<>(forYou)) {
            if (isFound(t)) continue;
            inBackground(() -> resolve(t, false, () -> {
                backgroundDone();
                // not in Telegram (asked while online, not lost to a bad network): no tile that cannot play
                if (!isFound(t) && org.telegram.tgnet.ConnectionsManager.getInstance(UserConfig.selectedAccount).getConnectionState() == org.telegram.tgnet.ConnectionsManager.ConnectionStateConnected) dropFromForYou(t);
            }));
        }
    }

    // "Listening in chats": the chats and channels where most songs were found, each one a tile with its avatar that opens
    // its songs. Bots are not here: those are service answers, not someone's music. Fewer than ten songs is not a mix.
    private void loadChatMixes() {
        final Calendar now = Calendar.getInstance();
        final String today = now.get(Calendar.YEAR) + "-" + now.get(Calendar.DAY_OF_YEAR);
        if (chatsLoading || (!chatMixes.isEmpty() && today.equals(prefs.getString("chatMixesDay", null)))) return;
        chatsLoading = true;
        changed();
        inBackground(() -> searchTelegram("", 100, recent -> {
            backgroundDone();
            final LinkedHashMap<Long, Integer> counts = new LinkedHashMap<>();
            for (Track t : recent) {
                final long id = t.message.getDialogId();
                final Integer count = counts.get(id);
                counts.put(id, (count == null ? 0 : count) + 1);
            }
            final ArrayList<Map.Entry<Long, Integer>> order = new ArrayList<>(counts.entrySet());
            Collections.sort(order, (a, b) -> b.getValue() - a.getValue());
            final ArrayList<Long> chats = new ArrayList<>();
            for (Map.Entry<Long, Integer> e : order) {
                final long id = e.getKey();
                if (id > 0) {
                    final TLRPC.User user = MessagesController.getInstance(account).getUser(id);
                    if (user == null || user.bot) continue;
                }
                if (chats.size() < CHAT_MIXES * 2) chats.add(id);
            }
            new ChatMixes(chats, today).pump();
        }));
    }

    // The songs of each chat are asked a couple at a time, apart from the queue of music searches: a search inside one chat
    // is not the global one that brings FLOOD_WAIT, and two dozen chats one per second took half a minute. The tiles keep
    // the order of the chats. A shelf that is empty grows tile by tile; one shown from the disk is replaced once, at the end.
    private class ChatMixes {
        final ArrayList<Long> chats;
        final String today;
        final Playlist[] results;
        final boolean[] finished;
        final boolean progressive = chatMixes.isEmpty();
        int started, running, shown;
        boolean over;

        ChatMixes(ArrayList<Long> chats, String today) {
            this.chats = chats;
            this.today = today;
            results = new Playlist[chats.size()];
            finished = new boolean[chats.size()];
        }

        // the mixes of the chats answered so far, in the order of the chats, up to the first one still asked
        ArrayList<Playlist> ready() {
            final ArrayList<Playlist> out = new ArrayList<>();
            for (int i = 0; i < chats.size() && finished[i] && out.size() < CHAT_MIXES; i++) {
                if (results[i] != null) out.add(results[i]);
            }
            return out;
        }

        private int showVersion;

        void pump() {
            if (over) return;
            final ArrayList<Playlist> built = ready();
            while (running < CHAT_PARALLEL && started < chats.size() && built.size() < CHAT_MIXES) {
                ask(started++);
            }
            if (progressive && built.size() > shown) {
                shown = built.size();
                final int version = ++showVersion;
                preloadPlaylists(built, () -> {
                    if (version != showVersion || over) return; // a newer list is on its way
                    chatMixes.clear();
                    chatMixes.addAll(built);
                    changed();
                });
            }
            if (running == 0 && (started >= chats.size() || built.size() >= CHAT_MIXES)) {
                over = true;
                chatsLoading = false;
                if (!built.isEmpty()) {
                    ++showVersion;
                    preloadPlaylists(built, () -> {
                        chatMixes.clear();
                        chatMixes.addAll(built);
                        writePlaylists("chatMixes", chatMixes);
                        prefs.edit().putString("chatMixesDay", today).apply();
                        changed();
                    });
                }
                changed();
            }
        }

        void ask(int index) {
            running++;
            final long dialogId = chats.get(index);
            final boolean[] answered = {false};
            final Runnable done = () -> {
                if (answered[0]) return;
                answered[0] = true;
                running--;
                finished[index] = true;
                pump();
            };
            AndroidUtilities.runOnUIThread(done, REQUEST_LIMIT_MS); // a request that never came back does not stop the shelf
            final TLRPC.TL_messages_search req = new TLRPC.TL_messages_search();
            req.peer = MessagesController.getInstance(account).getInputPeer(dialogId);
            req.q = "";
            req.filter = new TLRPC.TL_inputMessagesFilterMusic();
            req.limit = 100;
            ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> {
                final ArrayList<MessageObject> messages = new ArrayList<>();
                if (response instanceof TLRPC.messages_Messages) {
                    for (TLRPC.Message message : ((TLRPC.messages_Messages) response).messages) {
                        if (message instanceof TLRPC.TL_message) messages.add(new MessageObject(account, message, false, false));
                    }
                }
                AndroidUtilities.runOnUIThread(() -> {
                    if (answered[0]) return;
                    results[index] = mixOf(dialogId, messages);
                    done.run();
                });
            });
        }
    }

    private Playlist mixOf(long dialogId, ArrayList<MessageObject> messages) {
        final ArrayList<Track> songs = new ArrayList<>();
        for (MessageObject m : messages) {
            if (m.isMusic()) {
                final Track t = fromMessage(m);
                if (isSong(t)) songs.add(t);
            }
        }
        final ArrayList<Track> unique = new ArrayList<>();
        Collections.shuffle(songs);
        addDistinct(unique, songs, MIX_SIZE);
        if (unique.size() < MIX_MIN) return null;
        final Playlist mix = new Playlist();
        mix.kind = KIND_CHAT;
        mix.dialogId = dialogId;
        mix.tracks = unique;
        final String kind;
        if (dialogId > 0) {
            final TLRPC.User user = MessagesController.getInstance(account).getUser(dialogId);
            mix.title = user != null ? UserObject.getUserName(user) : TgLang.tr("Переписка");
            kind = TgLang.tr("Переписка");
        } else {
            final TLRPC.Chat chat = MessagesController.getInstance(account).getChat(-dialogId);
            mix.title = chat != null ? chat.title : TgLang.tr("Чат");
            kind = TgLang.tr(ChatObject.isChannelAndNotMegaGroup(chat) ? "Канал" : "Чат");
        }
        mix.caption = kind + " · " + songsText(unique.size());
        return mix;
    }

    public static String songsText(int count) {
        final int tens = count % 100, ones = count % 10;
        return TgLang.plural(count, "%1 песня", "%1 песни", "%1 песен");
    }

    private final Runnable refresh = this::loadHome;

    // A song started: the picks are rebuilt from the very first song. A shelf already on screen waits longer:
    // fast skipping should not change it for each song.
    private void refreshSoon() {
        AndroidUtilities.cancelRunOnUIThread(refresh);
        AndroidUtilities.runOnUIThread(refresh, forYou.isEmpty() ? 2000 : 10_000);
    }

    // ===================================================================== Quiet replacement of a shelf

    private final IdentityHashMap<ArrayList<Track>, Integer> replacements = new IdentityHashMap<>();

    // An empty shelf is filled at once. One already on screen changes tile by tile, as on desktop: a new tile appears
    // when its cover is ready, a quarter of a second after the previous one; the song that is on stays where it is.
    private void replaceQuietly(ArrayList<Track> shelf, ArrayList<Track> target, Runnable done) {
        replaceQuietly(shelf, target, false, done);
    }

    private void replaceQuietly(ArrayList<Track> shelf, ArrayList<Track> target, boolean exact, Runnable done) {
        final Integer old = replacements.get(shelf);
        final int version = (old == null ? 0 : old) + 1;
        replacements.put(shelf, version);
        if (shelf.isEmpty()) {
            // the whole shelf appears at once, with its covers (3 s at most)
            final ArrayList<Track> all = new ArrayList<>(target);
            preloadTracks(all, () -> {
                final Integer now = replacements.get(shelf);
                if (now == null || now != version) return;
                shelf.clear();
                shelf.addAll(all);
                changed();
                done.run();
            });
            return;
        }
        replaceStep(shelf, target, 0, version, exact, done);
    }

    private void replaceStep(ArrayList<Track> shelf, ArrayList<Track> target, int from, int version, boolean exact, Runnable done) {
        final Integer current = replacements.get(shelf);
        if (current == null || current != version) return;
        int i = from;
        while (i < target.size() && i < shelf.size() && (shelf.get(i).key().equals(target.get(i).key()) || !exact && isPlaying(shelf.get(i)))) {
            i++;
        }
        if (i >= target.size()) {
            boolean removed = false;
            for (int k = shelf.size() - 1; k >= target.size(); k--) {
                if (exact || !isPlaying(shelf.get(k))) {
                    shelf.remove(k);
                    removed = true;
                }
            }
            if (removed) changed();
            done.run();
            return;
        }
        final int index = i;
        final Track next = target.get(index);
        preloadCover(next, () -> {
            final Integer now = replacements.get(shelf);
            if (now == null || now != version) return;
            if (index < shelf.size()) shelf.set(index, next);
            else shelf.add(next);
            changed();
            AndroidUtilities.runOnUIThread(() -> replaceStep(shelf, target, index + 1, version, exact, done), 250);
        });
    }

    // Loads the picture into the image cache; the tile then shows it without a flash of its letter. No longer than three seconds.
    // The address is the one the tiles show (coverFor), so the picture that is loaded is the picture that is drawn.
    private void preloadCover(Track track, Runnable done) {
        preloadTrackCover(track, null, done);
    }

    private static final long COVER_WAIT_MS = 3000;

    /**
     * The final cover of the song in the memory cache (its Telegram picture, else the cover the strict search finds; a
     * search on its way is waited for), loaded with the filter it is drawn with. Done when it is there, or after 3 s.
     */
    public void preloadTrackCover(Track track, String filter, Runnable done) {
        if (track == null) {
            done.run();
            return;
        }
        final long started = SystemClock.elapsedRealtime();
        final String known = coverFor(track); // asks the search when nothing is known
        final String key = track.key();
        boolean pending;
        synchronized (coverAsked) {
            pending = coverPending.contains(key);
        }
        if (TextUtils.isEmpty(known) && pending) {
            final boolean[] once = {false};
            final Runnable go = () -> {
                if (once[0]) return;
                once[0] = true;
                final long left = COVER_WAIT_MS - (SystemClock.elapsedRealtime() - started);
                preloadImage(urlOf(track), filter, track, done, Math.max(300, left));
            };
            ArrayList<Runnable> waiting = coverWaiters.get(key);
            if (waiting == null) coverWaiters.put(key, waiting = new ArrayList<>());
            waiting.add(go);
            AndroidUtilities.runOnUIThread(go, COVER_WAIT_MS);
            return;
        }
        preloadImage(urlOf(track), filter, track, done, COVER_WAIT_MS);
    }

    // The address the tiles show (coverFor), so the picture that is loaded is the picture that is drawn.
    private String urlOf(Track track) {
        final String known = coverFor(track);
        return !TextUtils.isEmpty(known) ? known : track.message != null ? track.message.getArtworkUrl(false) : null;
    }

    /** All the pictures at once; done when every one is there (each waits 3 s at most). */
    private void preloadAll(ArrayList<String> urls, Runnable done) {
        final int[] left = {urls.size() + 1};
        final Runnable one = () -> {
            if (--left[0] == 0) done.run();
        };
        for (String url : urls) preloadImage(url, null, null, one, COVER_WAIT_MS);
        one.run();
    }

    private void preloadTracks(ArrayList<Track> tracks, Runnable done) {
        final int[] left = {tracks.size() + 1};
        final Runnable one = () -> {
            if (--left[0] == 0) done.run();
        };
        for (Track t : tracks) preloadTrackCover(t, null, one);
        one.run();
    }

    private void preloadPlaylists(ArrayList<Playlist> lists, Runnable done) {
        final ArrayList<String> urls = new ArrayList<>();
        for (Playlist p : lists) {
            if (!TextUtils.isEmpty(p.cover)) urls.add(p.cover);
        }
        preloadAll(urls, done);
    }

    /** Swaps the shelf to the target one tile at a time, only the tiles that differ, each after its cover is loaded. */
    public void swapShelf(ArrayList<Track> shelf, ArrayList<Track> target) {
        replaceQuietly(shelf, target, true, () -> {}); // ends with exactly the target, also over the song that plays
    }

    /** Cast v1.6: while this device is a host, "For you" is the remote's; ours is not gathered meanwhile. */
    public boolean forYouHeld;
    /** A song chosen whose file is still being found: the player shows it already. */
    public Track tapped;

    /** The link ended: our own "For you" again, on every account (the link may have been held on another one). */
    public static void releaseForYouAll() {
        for (int i = 0; i < instances.size(); i++) {
            final MusicHub hub = instances.valueAt(i);
            if (hub != null && hub.forYouHeld) {
                hub.forYouHeld = false;
                hub.forYouSeeds = null;
                AndroidUtilities.runOnUIThread(hub::buildForYou);
            }
        }
    }

    /** Loads a picture into the memory cache with the filter it is drawn with; done when it is there, or after 3 s. */
    public void preloadImage(String url, String filter, Object parent, Runnable done) {
        preloadImage(url, filter, parent, done, COVER_WAIT_MS);
    }

    private void preloadImage(String url, String filter, Object parent, Runnable done, long timeoutMs) {
        if (TextUtils.isEmpty(url)) {
            done.run();
            return;
        }
        final boolean[] finished = {false};
        final ImageReceiver receiver = new ImageReceiver();
        final Runnable finish = () -> {
            if (finished[0]) return;
            finished[0] = true;
            receiver.setDelegate(null);
            receiver.onDetachedFromWindow();
            done.run();
        };
        receiver.setDelegate((imageReceiver, set, thumb, memCache) -> {
            if (set && !thumb) finish.run();
        });
        receiver.onAttachedToWindow();
        receiver.setImage(ImageLocation.getForPath(url), filter, null, null, parent, 1);
        AndroidUtilities.runOnUIThread(finish, timeoutMs);
    }

    private String forYouSeeds;

    // "For you": four songs that sound like the last seven. Deezer's artist radio suggests them; a tile appears only when
    // its song is found in Telegram and its big cover is loaded: it starts at once and shows no empty picture.
    private void buildForYou() {
        if (forYouHeld) return; // the remote's list is shown; ours is gathered again when the link ends
        if (history.isEmpty()) {
            buildStarter();
            return;
        }
        final ArrayList<String> artists = new ArrayList<>();
        final HashSet<String> recentArtists = new HashSet<>();
        final StringBuilder seeds = new StringBuilder();
        for (int i = 0; i < history.size() && i < 7; i++) {
            final Track t = history.get(i);
            seeds.append(t.key()).append('|');
            final String name = mainArtist(t.artist);
            if (name.length() > 0 && recentArtists.add(normalize(name)) && artists.size() < 3) artists.add(name);
        }
        final String key = seeds.toString();
        if (key.equals(forYouSeeds)) return;
        forYouSeeds = key;
        if (artists.isEmpty()) {
            forYouLoading = false;
            return;
        }
        forYouLoading = forYou.isEmpty();
        changed();
        network.execute(() -> {
            final ArrayList<Track> pool = new ArrayList<>();
            for (ArrayList<Track> radio : deezerRadios(artists, 25)) {
                pool.addAll(radio);
            }
            Collections.shuffle(pool);
            AndroidUtilities.runOnUIThread(() -> {
                if (!key.equals(forYouSeeds)) return;
                final ArrayList<Track> candidates = new ArrayList<>();
                for (Track t : pool) {
                    if (!wasPlayed(t) && !recentArtists.contains(normalize(mainArtist(t.artist)))) candidates.add(t);
                }
                for (Track t : pool) {
                    if (!wasPlayed(t)) candidates.add(t); // few other artists: their own songs too
                }
                final ArrayList<Track> unique = new ArrayList<>();
                addDistinct(unique, candidates, FOR_YOU_TRIES);
                if (unique.isEmpty()) {
                    forYouLoading = false;
                    if (forYou.isEmpty()) forYouSeeds = null; // no answer: next time again
                    changed();
                    return;
                }
                nextForYou(unique, 0, new ArrayList<>(), key, forYou.isEmpty());
            });
        });
    }

    private static final String STARTER = "starter";
    private boolean starterAsked;

    // Nothing listened yet: the songs popular now, so the first entry has what to play. The own picks replace them with the
    // first song listened (another key).
    private void buildStarter() {
        if (starterAsked || STARTER.equals(forYouSeeds) && !forYou.isEmpty()) return;
        starterAsked = true;
        forYouSeeds = STARTER;
        forYouLoading = forYou.isEmpty();
        changed();
        network.execute(() -> {
            final ArrayList<Track> chart = deezerChart(0);
            AndroidUtilities.runOnUIThread(() -> {
                starterAsked = false;
                if (!STARTER.equals(forYouSeeds)) return;
                final ArrayList<Track> unique = new ArrayList<>();
                addDistinct(unique, chart, FOR_YOU_TRIES);
                if (unique.isEmpty()) {
                    forYouLoading = false;
                    forYouSeeds = null; // no answer: next time again
                    changed();
                    return;
                }
                nextForYou(unique, 0, new ArrayList<>(), STARTER, forYou.isEmpty());
            });
        });
    }

    // The songs popular now in a genre of Deezer (0: all of them).
    private ArrayList<Track> deezerChart(int genre) {
        final JSONObject chart = deezer("/chart/" + genre + "/tracks?limit=30");
        final ArrayList<Track> tracks = deezerTracks(chart == null ? null : chart.optJSONArray("data"));
        rememberCovers(tracks);
        return tracks;
    }

    /** No mixes yet, they are being gathered: the page shows their shapes. */
    public boolean mixesLoading() {
        if (!mixesBuilding) return false;
        for (Playlist p : playlists) {
            if (!KIND_IMPORTED.equals(p.kind)) return false;
        }
        return true;
    }

    // Before the first song: mixes of the genres' popular songs instead of an empty shelf.
    private void loadStarterMixes() {
        final Calendar now = Calendar.getInstance();
        final String key = STARTER + (now.get(Calendar.YEAR) * 1000L + now.get(Calendar.DAY_OF_YEAR));
        if (mixesBuilding || key.equals(prefs.getString("mixesKey", null))) return;
        mixesBuilding = true;
        changed();
        final int[] genres = {132, 116, 152, 113, 106};
        final String[] titles = {TgLang.tr("Поп"), TgLang.tr("Хип-хоп"), TgLang.tr("Рок"), TgLang.tr("Танцевальная"), TgLang.tr("Электронная")};
        network.execute(() -> {
            final ArrayList<Playlist> built = new ArrayList<>();
            final HashSet<String> covers = new HashSet<>();
            for (int i = 0; i < genres.length; i++) {
                final ArrayList<Track> tracks = deezerChart(genres[i]);
                if (tracks.size() < MIX_MIN) continue;
                // the charts share songs: each cover is another one
                for (int k = 0; k < tracks.size(); k++) {
                    if (!covers.contains(tracks.get(k).key())) {
                        tracks.add(0, tracks.remove(k));
                        break;
                    }
                }
                covers.add(tracks.get(0).key());
                final Playlist mix = new Playlist();
                mix.title = titles[i];
                mix.kind = "mix";
                mix.tracks.addAll(tracks.subList(0, Math.min(MIX_SIZE, tracks.size())));
                mix.caption = mainArtist(tracks.get(0).artist) + ", " + mainArtist(tracks.get(1).artist);
                built.add(mix);
            }
            AndroidUtilities.runOnUIThread(() -> preloadPlaylists(built, () -> publishMixes(built, key, 0)));
        });
    }

    private void publishMixes(ArrayList<Playlist> built, String key, int heard) {
        mixesBuilding = false;
        if (built.isEmpty()) { // no answer: next time again
            changed();
            return;
        }
        final ArrayList<Playlist> imported = new ArrayList<>();
        for (Playlist p : playlists) {
            if (KIND_IMPORTED.equals(p.kind)) imported.add(p);
        }
        playlists.clear();
        playlists.addAll(built);
        playlists.addAll(imported);
        writePlaylists();
        prefs.edit().putString("mixesKey", key).putInt("mixesHistory", heard).apply();
        changed();
    }

    private void nextForYou(ArrayList<Track> candidates, int index, ArrayList<Track> found, String key, boolean progressive) {
        if (!key.equals(forYouSeeds)) return;
        if (found.size() >= FOR_YOU_SIZE || index >= candidates.size()) {
            forYouLoading = false;
            if (!found.isEmpty()) {
                if (progressive) writeTracks("forYou", forYou);
                else replaceQuietly(forYou, found, () -> writeTracks("forYou", forYou));
                sharedPrefs().edit().putString("forYouSeeds", key).putLong("forYouAt", System.currentTimeMillis()).apply();
                shareListened(false);
            } else if (forYou.isEmpty()) {
                forYouSeeds = null;
            }
            changed();
            return;
        }
        final Track candidate = candidates.get(index);
        inBackground(() -> resolve(candidate, false, () -> {
            backgroundDone();
            if (!key.equals(forYouSeeds)) return;
            if (!isFound(candidate)) {
                nextForYou(candidates, index + 1, found, key, progressive);
                return;
            }
            preloadCover(candidate, () -> {
                if (!key.equals(forYouSeeds)) return;
                found.add(candidate);
                if (progressive) {
                    forYou.add(candidate);
                    forYouLoading = false;
                    changed();
                }
                nextForYou(candidates, index + 1, found, key, progressive);
            });
        }));
    }

    // Own mixes: titles come from Deezer, the files are found in Telegram when a song starts.
    private boolean mixesBuilding;

    // New mixes for each part of the day. Those built from a very short history are rebuilt while it grows.
    private void loadMixes() {
        final ArrayList<String> artists = topArtists(9);
        if (artists.isEmpty()) loadStarterMixes();
        if (mixesBuilding || artists.isEmpty()) return;
        final Calendar now = Calendar.getInstance();
        final int hour = now.get(Calendar.HOUR_OF_DAY);
        final String part = hour >= 5 && hour < 12 ? "Утро" : hour >= 12 && hour < 18 ? "День" : hour >= 18 && hour < 23 ? "Вечер" : "Ночь";
        final long seed = now.get(Calendar.YEAR) * 1000L + now.get(Calendar.DAY_OF_YEAR);
        final String key = seed + part;
        final int heard = history.size();
        final int builtFrom = prefs.getInt("mixesHistory", 0);
        if (key.equals(prefs.getString("mixesKey", null)) && (builtFrom >= 5 || heard <= builtFrom)) return;
        mixesBuilding = true;
        final ArrayList<Track> known = new ArrayList<>(history);
        network.execute(() -> {
            deezerRadios(artists, 25); // all radios at once; the mixes below take them from the memory, each artist asked once
            final ArrayList<Playlist> built = new ArrayList<>();
            final HashSet<String> used = new HashSet<>();
            addMix(built, TgLang.tr("Настроение дня"), "mood", part, artists.subList(0, Math.min(4, artists.size())), known, used, new Random(seed + part.hashCode()));
            for (int i = 0; i * 3 < artists.size() && i < 3; i++) {
                addMix(built, TgLang.tr("Микс %1", built.size()), "mix", null, artists.subList(i * 3, Math.min(i * 3 + 3, artists.size())), known, used, new Random(seed + i));
            }
            AndroidUtilities.runOnUIThread(() -> preloadPlaylists(built, () -> publishMixes(built, key, heard)));
        });
    }

    // ===================================================================== Playlists by a link

    public interface ImportDone {
        void run(Playlist playlist, String error);
    }

    public void importPlaylist(String text, ImportDone done) {
        network.execute(() -> {
            Playlist loaded = null;
            String failure = null;
            try {
                loaded = MusicImport.load(text);
            } catch (MusicImport.ImportException e) {
                failure = e.getMessage();
            } catch (Exception e) {
                FileLog.e(e);
                failure = TgLang.tr("Не удалось добавить плейлист.");
            }
            final Playlist playlist = loaded;
            final String error = failure;
            AndroidUtilities.runOnUIThread(() -> {
                if (playlist != null) {
                    for (int i = playlists.size() - 1; i >= 0; i--) {
                        final Playlist p = playlists.get(i);
                        if (playlist.link != null && playlist.link.equals(p.link)) playlists.remove(i); // already added: the songs are updated
                    }
                    int firstImported = 0;
                    while (firstImported < playlists.size() && !KIND_IMPORTED.equals(playlists.get(firstImported).kind)) firstImported++;
                    playlists.add(firstImported, playlist);
                    writePlaylists();
                    changed();
                }
                done.run(playlist, error);
            });
        });
    }

    public interface AddDone {
        void run(int added, String last, String error);
    }

    // More songs in the user's own playlist: one name (the song as Deezer knows it, else as written), a link to a song,
    // an album or a playlist, or a list "Artist — Title" by line.
    public void addToPlaylist(Playlist target, String input, AddDone done) {
        final String text = input == null ? "" : input.trim();
        network.execute(() -> {
            final ArrayList<Track> songs = new ArrayList<>();
            String failure = null;
            try {
                if (text.length() == 0) {
                    failure = TgLang.tr("Введите название песни или вставьте ссылку.");
                } else if (text.indexOf('\n') < 0 && !text.contains("://") && !MusicImport.isMusicLink(text)) {
                    final JSONObject found = deezer("/search?limit=1&q=" + URLEncoder.encode(text, "UTF-8"));
                    final JSONArray data = found != null ? found.optJSONArray("data") : null;
                    final JSONObject o = data != null && data.length() > 0 ? data.optJSONObject(0) : null;
                    final Track t = new Track();
                    if (o != null && o.optString("title").length() > 0) {
                        t.title = o.optString("title");
                        final JSONObject who = o.optJSONObject("artist");
                        t.artist = who != null ? who.optString("name") : "";
                        t.duration = o.optInt("duration");
                        final JSONObject album = o.optJSONObject("album");
                        t.coverBig = album != null && album.has("cover_big") ? album.optString("cover_big") : null;
                    } else {
                        final String[] parts = text.split("\\s+[-–—]\\s+", 2);
                        t.artist = parts.length == 2 ? parts[0].trim() : "";
                        t.title = parts.length == 2 ? parts[1].trim() : text;
                    }
                    songs.add(t);
                } else {
                    songs.addAll(MusicImport.load(text).tracks);
                }
            } catch (MusicImport.ImportException e) {
                failure = e.getMessage();
            } catch (Exception e) {
                FileLog.e(e);
                failure = TgLang.tr("Не удалось добавить песню.");
            }
            final String error = failure;
            AndroidUtilities.runOnUIThread(() -> {
                if (error != null) {
                    done.run(0, null, error);
                    return;
                }
                final HashSet<String> known = new HashSet<>();
                for (Track t : target.tracks) known.add(t.key());
                int added = 0;
                String last = null;
                for (Track t : songs) {
                    if (!known.add(t.key())) continue;
                    target.tracks.add(t);
                    added++;
                    last = TextUtils.isEmpty(t.artist) ? t.title : t.artist + " — " + t.title;
                }
                if (added > 0) {
                    writePlaylists();
                    changed();
                }
                done.run(added, last, null);
            });
        });
    }

    private static final String DEVICE_LINK = "device:";

    /** The app whose songs the playlist keeps ("Spotify"...), null for the other playlists. */
    public static String deviceSourceOf(Playlist playlist) {
        return playlist != null && playlist.link != null && playlist.link.startsWith(DEVICE_LINK) ? playlist.link.substring(DEVICE_LINK.length()) : null;
    }

    /** The first of its newest songs with a cover: the picture of the playlist of an app. */
    public Track coveredOf(Playlist playlist) {
        for (int i = 0; i < Math.min(6, playlist.tracks.size()); i++) {
            if (!TextUtils.isEmpty(coverFor(playlist.tracks.get(i)))) return playlist.tracks.get(i);
        }
        return playlist.tracks.isEmpty() ? null : playlist.tracks.get(0);
    }
    private static final int DEVICE_MAX = 500;

    /** A song another app played on the phone (TgDeviceMusic): first in the playlist of that app, once. */
    public void addDeviceSong(String source, Track track) {
        if (!isSong(track) || songIsMissed(track.key())) return;
        Playlist playlist = null;
        for (Playlist p : playlists) {
            if ((DEVICE_LINK + source).equals(p.link)) {
                playlist = p;
                break;
            }
        }
        if (playlist == null) {
            playlist = new Playlist();
            playlist.title = source;
            playlist.caption = TgLang.tr("Играло на телефоне");
            playlist.kind = KIND_IMPORTED;
            playlist.link = DEVICE_LINK + source;
            playlists.add(playlist);
        }
        final String key = track.key();
        for (int i = playlist.tracks.size() - 1; i >= 0; i--) {
            final Track known = playlist.tracks.get(i);
            if (!known.key().equals(key)) continue;
            if (track.coverBig == null) track.coverBig = known.coverBig;
            playlist.tracks.remove(i);
        }
        playlist.tracks.add(0, track);
        while (playlist.tracks.size() > DEVICE_MAX) playlist.tracks.remove(playlist.tracks.size() - 1);
        writePlaylists();
        askCover(track);
        recordPlayedElsewhere(track); // "You listened" too, and "For you" follows it
    }

    public void removePlaylist(Playlist playlist) {
        playlists.remove(playlist);
        writePlaylists();
        changed();
    }

    private void addMix(ArrayList<Playlist> out, String title, String kind, String part, List<String> seeds, ArrayList<Track> known, HashSet<String> used, Random random) {
        final ArrayList<Track> fresh = new ArrayList<>();
        for (String seed : seeds) {
            fresh.addAll(deezerRadio(seed, 25));
        }
        Collections.shuffle(fresh, random);
        final ArrayList<Track> old = new ArrayList<>();
        for (Track t : known) {
            for (String seed : seeds) {
                if (normalize(mainArtist(t.artist)).equals(normalize(seed))) {
                    old.add(t);
                    break;
                }
            }
        }
        Collections.shuffle(old, random);
        final Playlist mix = new Playlist();
        mix.title = title;
        mix.kind = kind;
        int f = 0, o = 0;
        // after every two new songs, a familiar one
        while (mix.tracks.size() < MIX_SIZE && (f < fresh.size() || o < old.size())) {
            final Track next = (mix.tracks.size() % 3 == 2 && o < old.size()) || f >= fresh.size() ? old.get(o++) : fresh.get(f++);
            if (used.add(next.key())) mix.tracks.add(next);
        }
        if (mix.tracks.size() < MIX_MIN) return;
        final String who = TextUtils.join(", ", seeds.subList(0, Math.min(2, seeds.size())));
        mix.caption = part != null ? TgLang.tr(part) + " · " + who : who; // the part of the day stays Russian for the key and the seed
        out.add(mix);
    }

    // ===================================================================== Deezer

    private static JSONObject deezer(String path) {
        HttpURLConnection connection = null;
        try {
            connection = (HttpURLConnection) new URL(DEEZER + path).openConnection();
            connection.setConnectTimeout(10_000);
            connection.setReadTimeout(15_000);
            try (InputStream in = connection.getInputStream()) {
                final ByteArrayOutputStream out = new ByteArrayOutputStream();
                final byte[] buffer = new byte[8192];
                int read;
                while ((read = in.read(buffer)) > 0) {
                    out.write(buffer, 0, read);
                }
                return new JSONObject(out.toString("UTF-8"));
            }
        } catch (Exception e) {
            FileLog.e(e);
            return null;
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    // An artist's Deezer id does not change: it is asked once and kept on the disk. An artist Deezer does not know is not asked
    // again in this run. A radio is kept for a few minutes: the mixes and the picks of one build share it.
    private final HashMap<String, Long> deezerArtists = new HashMap<>();
    private final HashSet<String> deezerUnknown = new HashSet<>();
    private boolean deezerArtistsRead;

    private static class Radio {
        final ArrayList<Track> tracks;
        final long at;

        Radio(ArrayList<Track> tracks) {
            this.tracks = tracks;
            at = SystemClock.elapsedRealtime();
        }
    }

    private final HashMap<String, Radio> radios = new HashMap<>();

    private long deezerArtist(String name) {
        final String key = normalize(name);
        synchronized (deezerArtists) {
            if (!deezerArtistsRead) {
                deezerArtistsRead = true;
                try {
                    final JSONObject saved = new JSONObject(prefs.getString("deezerArtists", "{}"));
                    final Iterator<String> names = saved.keys();
                    while (names.hasNext()) {
                        final String n = names.next();
                        deezerArtists.put(n, saved.optLong(n));
                    }
                } catch (Exception e) {
                    FileLog.e(e);
                }
            }
            final Long known = deezerArtists.get(key);
            if (known != null) return known;
            if (deezerUnknown.contains(key)) return 0;
        }
        try {
            final JSONObject found = deezer("/search/artist?limit=1&q=" + URLEncoder.encode(name, "UTF-8"));
            if (found == null) return 0; // no network: asked again next time
            final JSONArray data = found.optJSONArray("data");
            final long id = data != null && data.length() > 0 ? data.getJSONObject(0).optLong("id") : 0;
            synchronized (deezerArtists) {
                if (id == 0) {
                    deezerUnknown.add(key);
                } else {
                    deezerArtists.put(key, id);
                    if (deezerArtists.size() > DEEZER_ARTISTS_MAX) deezerArtists.clear(); // rare: a new memory starts
                    final JSONObject out = new JSONObject();
                    for (Map.Entry<String, Long> e : deezerArtists.entrySet()) {
                        out.put(e.getKey(), e.getValue());
                    }
                    prefs.edit().putString("deezerArtists", out.toString()).apply();
                }
            }
            return id;
        } catch (Exception e) {
            return 0;
        }
    }

    private static Track copyOf(Track source) {
        final Track t = new Track();
        t.title = source.title;
        t.artist = source.artist;
        t.duration = source.duration;
        t.coverBig = source.coverBig;
        return t;
    }

    private static ArrayList<Track> deezerTracks(JSONArray data) {
        final ArrayList<Track> tracks = new ArrayList<>();
        for (int i = 0; data != null && i < data.length(); i++) {
            final JSONObject o = data.optJSONObject(i);
            if (o == null) continue;
            final Track t = new Track();
            t.title = o.optString("title");
            final JSONObject who = o.optJSONObject("artist");
            t.artist = who != null ? who.optString("name") : "";
            t.duration = o.optInt("duration");
            final JSONObject album = o.optJSONObject("album");
            t.coverBig = album != null && album.has("cover_big") ? album.optString("cover_big") : null;
            if (t.title.length() > 0) tracks.add(t);
        }
        return tracks;
    }

    // Each list gets its own copies: a song found for one shelf is not changed under another.
    private ArrayList<Track> deezerRadio(String artist, int limit) {
        final String key = normalize(artist) + "#" + limit;
        synchronized (radios) {
            final Radio known = radios.get(key);
            if (known != null && SystemClock.elapsedRealtime() - known.at < RADIO_TTL_MS) {
                final ArrayList<Track> copy = new ArrayList<>();
                for (Track t : known.tracks) copy.add(copyOf(t));
                return copy;
            }
        }
        final ArrayList<Track> tracks = new ArrayList<>();
        final long id = deezerArtist(artist);
        if (id == 0) return tracks;
        final JSONObject radio = deezer("/artist/" + id + "/radio?limit=" + limit);
        tracks.addAll(deezerTracks(radio == null ? null : radio.optJSONArray("data")));
        if (radio != null) {
            rememberCovers(tracks);
            synchronized (radios) {
                radios.put(key, new Radio(tracks));
            }
            final ArrayList<Track> copy = new ArrayList<>();
            for (Track t : tracks) copy.add(copyOf(t));
            return copy;
        }
        return tracks;
    }

    // The radios of several artists side by side, in the order of the artists. Called on a `network` thread, never on deezerPool.
    private ArrayList<ArrayList<Track>> deezerRadios(List<String> artists, int limit) {
        final ArrayList<Future<ArrayList<Track>>> asked = new ArrayList<>();
        final HashSet<String> distinct = new HashSet<>();
        for (String artist : artists) {
            if (distinct.add(normalize(artist))) {
                final Future<ArrayList<Track>> radio = deezerPool.submit(() -> deezerRadio(artist, limit));
                asked.add(radio);
            } else {
                asked.add(null);
            }
        }
        final ArrayList<ArrayList<Track>> out = new ArrayList<>();
        for (int i = 0; i < asked.size(); i++) {
            ArrayList<Track> radio = null;
            try {
                radio = asked.get(i) != null ? asked.get(i).get(40, TimeUnit.SECONDS) : deezerRadio(artists.get(i), limit); // a repeat comes from the memory
            } catch (Exception e) {
                FileLog.e(e);
            }
            out.add(radio != null ? radio : new ArrayList<>());
        }
        return out;
    }

    // ===================================================================== Playback

    private int playVersion;

    private boolean isFound(Track track) {
        return track.message != null || track.streamUrl != null;
    }

    private boolean take(Track track, ArrayList<Track> tracks) {
        final Track t = closest(track, tracks, track.duration);
        if (t == null) return false;
        apply(track, t);
        return true;
    }

    // Of the files with the name of the song, the one closest to its length: an other version (a video cut, a live,
    // a sped up one) has the same name but a longer or shorter length, and the words of the song do not fit it.
    private Track closest(Track track, ArrayList<Track> tracks, int wanted) {
        for (Track t : tracks) {
            if (track.artist.length() > 0 || dash(track.title) > 0 ? sameSong(t, track) : sameRecording(track, t)) return t;
        }
        return null;
    }

    private void apply(Track track, Track t) {
        track.message = t.message;
        track.streamUrl = t.streamUrl;
        if (t.duration > 0) track.duration = t.duration;
        if (track.coverBig == null) track.coverBig = t.coverBig;
        else if (t.message != null && t.message.getDocument() != null) covers.put(t.message.getDocument().id, track.coverBig);
    }

    // The file of a song known by its name: chats and channels first, then bots. A song the user tapped asks all bots at once
    // and takes the first answer; picks in the background ask two, those that have already given songs first.
    private void resolve(Track track, boolean tapped, Runnable answer) {
        if (track.message != null) {
            answer.run();
            return;
        }
        final Runnable done = () -> {
            if (tapped && track.message == null && track.streamUrl != null) download(track, answer);
            else answer.run();
        };
        if (track.streamUrl != null) {
            done.run();
            return;
        }
        // The same song is not looked for twice: a file found a little earlier is taken at once, and a search that is
        // already on is joined. A tap that joined a background search which found nothing asks all the bots itself.
        final String key = track.key();
        if (key.length() < 2) { // no name to remember it by
            lookUp(track, tapped, done);
            return;
        }
        final Resolved known = resolvedCache.get(key);
        if (known != null && SystemClock.elapsedRealtime() - known.at < RESOLVED_TTL_MS) {
            known.applyTo(track);
            done.run();
            return;
        }
        final ArrayList<Waiter> joined = resolving.get(key);
        if (joined != null) {
            joined.add(new Waiter(track, tapped, answer));
            return;
        }
        final ArrayList<Waiter> waiters = new ArrayList<>();
        resolving.put(key, waiters);
        lookUp(track, tapped, () -> {
            resolving.remove(key);
            if (isFound(track)) resolvedCache.put(key, new Resolved(track));
            done.run();
            for (Waiter w : waiters) {
                if (isFound(track) || (w.tapped && !tapped)) resolve(w.track, w.tapped, w.answer); // from the memory, or asked again with all bots
                else w.answer.run();
            }
        });
    }

    private static class Waiter {
        final Track track;
        final boolean tapped;
        final Runnable answer;

        Waiter(Track track, boolean tapped, Runnable answer) {
            this.track = track;
            this.tapped = tapped;
            this.answer = answer;
        }
    }

    private static class Resolved {
        final MessageObject message;
        final String streamUrl, coverBig;
        final int duration;
        final long at = SystemClock.elapsedRealtime();

        Resolved(Track track) {
            message = track.message;
            streamUrl = track.message == null ? track.streamUrl : null;
            coverBig = track.coverBig;
            duration = track.duration;
        }

        void applyTo(Track track) {
            track.message = message;
            if (message == null) track.streamUrl = streamUrl;
            if (duration > 0) track.duration = duration;
            if (track.coverBig == null) track.coverBig = coverBig;
        }
    }

    private final HashMap<String, ArrayList<Waiter>> resolving = new HashMap<>();
    private final LinkedHashMap<String, Resolved> resolvedCache = new LinkedHashMap<String, Resolved>(64, 0.75f, true) {
        @Override
        protected boolean removeEldestEntry(Map.Entry<String, Resolved> eldest) {
            return size() > RESOLVED_MAX;
        }
    };

    private int searchAnswers; // how many searches really answered: "not found" is not "no network"
    private static final int ANSWERS_ENOUGH = 3;

    /**
     * The song under its name, then under the other ways to read it: "Artist - Song" given whole as the title (SoundCloud
     * puts the uploader as the artist), "Song - Artist", the title alone. The other ways are asked only when nothing was found.
     */
    private void lookUp(Track track, boolean tapped, Runnable done) {
        final ArrayList<Track> readings = new ArrayList<>();
        readings.add(track);
        final int d = dash(track.title);
        if (d > 0) {
            final String head = track.title.substring(0, d).trim(), tail = track.title.substring(d + 3).trim();
            addReading(readings, head, tail, track);
            if (tapped) addReading(readings, tail, head, track);
        }
        if (tapped && track.artist.length() > 0 && track.duration > 0 && d <= 0) addReading(readings, "", track.title, track);
        final int before = searchAnswers;
        lookUpNext(track, readings, 0, tapped, () -> {
            track.unanswered = !isFound(track) && searchAnswers == before;
            if (tapped && !isFound(track)) {
                final int answers = searchAnswers - before;
                MusicJournal.add("nobody has it: " + readings.size() + " readings of the name, " + answers + " answers");
                if (answers >= ANSWERS_ENOUGH) songMissed(track);
            }
            done.run();
        });
    }

    private static void addReading(ArrayList<Track> readings, String artist, String title, Track of) {
        if (normalize(title).isEmpty()) return;
        final Track t = new Track();
        t.artist = artist;
        t.title = title;
        t.duration = of.duration;
        final String query = normalize(mainArtistOf(t) + coreTitle(t));
        for (Track known : readings) {
            if (normalize(mainArtistOf(known) + coreTitle(known)).equals(query)) return; // the same words would be asked again
        }
        readings.add(t);
    }

    private void lookUpNext(Track track, ArrayList<Track> readings, int index, boolean tapped, Runnable done) {
        final int before = searchAnswers;
        lookUpAs(track, readings.get(index), tapped, () -> {
            if (isFound(track) || index + 1 >= readings.size() || searchAnswers == before) done.run(); // no answers: no connection
            else lookUpNext(track, readings, index + 1, tapped, done);
        });
    }

    // Songs that nobody has: not taken into the lists again for two weeks (kept on the disk).
    private static final String SONG_MISSES = "songMiss";

    private static boolean songIsMissed(String key) {
        try {
            return System.currentTimeMillis() - new JSONObject(sharedPrefs().getString(SONG_MISSES, "{}")).optLong(key) < COVER_MISS_MS;
        } catch (Exception e) {
            return false;
        }
    }

    // All the searches answered and nobody has it: a song that can't be played leaves "You listened" and the playlists of
    // the apps of the phone. The playlists the user imported stay as they are.
    private void songMissed(Track track) {
        final String key = track.key();
        if (key.length() < 2) return;
        try {
            final JSONObject misses = new JSONObject(sharedPrefs().getString(SONG_MISSES, "{}"));
            misses.put(key, System.currentTimeMillis());
            while (misses.length() > 500) misses.remove(misses.keys().next());
            sharedPrefs().edit().putString(SONG_MISSES, misses.toString()).apply();
        } catch (Exception e) {
            FileLog.e(e);
        }
        forgetSong(key);
    }

    /** The user takes a song out of "You listened". */
    public void removeHeard(Track track) {
        final String key = track.key();
        for (int i = history.size() - 1; i >= 0; i--) {
            if (history.get(i).key().equals(key)) history.remove(i);
        }
        for (int i = heard.size() - 1; i >= 0; i--) {
            if (heard.get(i).key().equals(key)) heard.remove(i);
        }
        writeHistory();
        changed();
    }

    /** The user takes a song out of a playlist; the playlist of an app goes with its last song. */
    public void removeFromPlaylist(Playlist playlist, Track track) {
        final String key = track.key();
        for (int i = playlist.tracks.size() - 1; i >= 0; i--) {
            if (playlist.tracks.get(i).key().equals(key)) playlist.tracks.remove(i);
        }
        if (playlist.tracks.isEmpty() && deviceSourceOf(playlist) != null) playlists.remove(playlist);
        writePlaylists();
        changed();
    }

    /** Out of "You listened" and of the playlists of the apps of the phone. */
    private void forgetSong(String key) {
        boolean listened = false, played = false;
        for (int i = history.size() - 1; i >= 0; i--) {
            if (history.get(i).key().equals(key)) {
                history.remove(i);
                listened = true;
            }
        }
        for (int i = heard.size() - 1; i >= 0; i--) {
            if (heard.get(i).key().equals(key)) heard.remove(i);
        }
        for (Playlist p : playlists) {
            if (deviceSourceOf(p) == null) continue;
            for (int i = p.tracks.size() - 1; i >= 0; i--) {
                if (p.tracks.get(i).key().equals(key)) {
                    p.tracks.remove(i);
                    played = true;
                }
            }
        }
        if (listened) writeHistory();
        if (played) writePlaylists();
        if (listened || played) {
            MusicJournal.add("a song that can't be played left the lists");
            changed();
        }
    }

    /** The videos of the pages kept as songs before 1.0.8: once, those the catalogues of music do not know leave the lists. */
    void checkKeptFrom(String source) {
        for (Playlist p : playlists) {
            if (!source.equals(deviceSourceOf(p))) continue;
            for (Track t : new ArrayList<>(p.tracks)) {
                checkReleased(t, released -> {
                    if (Boolean.FALSE.equals(released)) forgetSong(t.key());
                });
            }
        }
    }

    /** The file of a song for sending it: found as on a tap, null when nobody has it. */
    public void fileOf(Track track, Utilities.Callback<MessageObject> done) {
        resolve(track, true, () -> done.run(track.message));
    }

    private void lookUpAs(Track track, Track as, boolean tapped, Runnable done) {
        // "chErniova_ Умри,если": the signs are not a part of the words, a search takes them for one long word
        final String query = (mainArtistOf(as) + " " + coreTitle(as)).replaceAll("[^\\p{L}\\p{N}'’]+", " ").trim();
        if (query.isEmpty()) {
            done.run();
            return;
        }
        if (tapped) quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_SEARCH_MS;
        // The length the song should have (from Deezer): a file of another version is taken only when no bot has this one.
        final int wanted = track.duration;
        final Track[] fallback = {null};
        searchTelegram(query, tapped ? 20 : 10, tracks -> {
            final Track inChats = closest(as, tracks, wanted);
            if (inChats != null) {
                apply(track, inChats);
                done.run();
                return;
            }
            fallback[0] = inChats;
            final ArrayList<String> bots = new ArrayList<>();
            for (String bot : KNOWN_BOTS) {
                if (workingBots.contains(bot)) bots.add(bot);
            }
            for (String bot : KNOWN_BOTS) {
                if (!workingBots.contains(bot)) bots.add(bot);
            }
            final int count = tapped ? bots.size() : Math.min(2, bots.size());
            if (count == 0) {
                if (fallback[0] != null) apply(track, fallback[0]);
                done.run();
                return;
            }
            final boolean[] finished = {false};
            final int[] waiting = {count};
            for (int i = 0; i < count; i++) {
                final String bot = bots.get(i);
                AndroidUtilities.runOnUIThread(() -> {
                    if (finished[0]) return;
                    if (tapped) restingBots.remove(bot); // the user waits for this very song: every bot is asked
                    searchBot(bot, query, botTracks -> {
                        if (finished[0]) return;
                        final Track fromBot = closest(as, botTracks, wanted);
                        if (fromBot != null) {
                            finished[0] = true;
                            apply(track, fromBot);
                            done.run();
                            return;
                        }
                        if (fromBot != null && (fallback[0] == null || wanted > 0 && fallback[0].duration > 0 && fromBot.duration > 0
                                && Math.abs(fromBot.duration - wanted) < Math.abs(fallback[0].duration - wanted))) {
                            fallback[0] = fromBot;
                        }
                        if (--waiting[0] == 0) {
                            finished[0] = true;
                            if (fallback[0] != null) apply(track, fallback[0]); // only another version exists: it plays
                            done.run();
                        }
                    });
                }, i * BOT_GAP_MS);
            }
        });
    }

    public boolean isPlaying(Track track) {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        if (playing == null || track == null || !isSongMessage(playing)) return false;
        if (track.message != null && playing.getDocument() != null && track.message.getDocument() != null
                && playing.getDocument().id == track.message.getDocument().id) {
            return true;
        }
        if (playing != playingKeyOf) { // every tile asks on every redraw: the tags of the playing song are parsed once
            playingKeyOf = playing;
            playingKey = fromMessage(playing).key();
        }
        return playingKey.equals(track.key()); // known by its name: from an earlier run, or found again under a new file
    }

    private MessageObject playingKeyOf;
    private String playingKey;

    /** A song found by the search plays alone, then "For you" goes on (as on the desktop), not the other found songs. */
    // A pick whose file was not found in Telegram leaves the picks at once (and on the disk too).
    private void dropFromForYou(Track track) {
        AndroidUtilities.runOnUIThread(() -> {
            boolean removed = false;
            for (int i = forYou.size() - 1; i >= 0; i--) {
                if (forYou.get(i) == track || forYou.get(i).key().equals(track.key())) {
                    forYou.remove(i);
                    removed = true;
                }
            }
            if (removed) {
                writeTracks("forYou", forYou);
                changed();
            }
        });
    }

    public void playAlone(Track track) {
        final ArrayList<Track> list = new ArrayList<>();
        list.add(track);
        for (Track t : forYou) {
            if (!t.key().equals(track.key())) list.add(t);
        }
        play(list, track);
    }

    /** Plays the song, and the list goes on from it. Tapping the song that is already on pauses or resumes it. */
    public void play(ArrayList<Track> list, Track track) {
        if (MusicCast.playOnHost(list, track)) return; // this device is the remote of another one: the music plays there
        final MediaController controller = MediaController.getInstance();
        if (isPlaying(track)) {
            final MessageObject playing = controller.getPlayingMessageObject();
            if (controller.isMessagePaused()) controller.playMessage(playing);
            else controller.pauseMessage(playing);
            return;
        }
        MusicCast.getInstance().choseHere(); // a pause the cast asked for is not of this song
        startQueue(list, track, 0, true, true, false);
    }

    /**
     * Cast: a queue that came from another device plays as our own one (found further, preloaded, extended), from the given
     * second of the song; paused when it was paused there.
     */
    public void playCast(ArrayList<Track> list, Track track, int seconds, boolean playing, boolean beforeIsHistory) {
        startQueue(list, track, seconds, playing, true, beforeIsHistory); // the same queue as here: the cast only moves the sound
    }

    /** Cast: the music went to another device: a queue that is still being found does not start, nothing more is added. */
    public void cancelStart() {
        playVersion++;
        toFind = new ArrayList<>();
    }

    private void startQueue(ArrayList<Track> list, Track track, int seconds, boolean playing, boolean keepHistory, boolean beforeIsHistory) {
        final MediaController controller = MediaController.getInstance();
        final int version = ++playVersion;
        queueOfHeard = list == heard;
        if (queueOfHeard) list = new ArrayList<>(heard); // the shelf changes while the queue is made
        final ArrayList<Track> chosen = list;
        final String shownCover = coverFor(track); // the picture its row showed
        final MessageObject interrupted = controller.getPlayingMessageObject();
        // v2.0: one queue for "back" and "forward" (the same in the app of the computer): what really played before (the
        // last 30 songs of our queue), then the chosen song and the list after it, then the songs of the list above it.
        // "Back" goes to the song heard before, "forward" from there returns to the one left; the same for a cast (it only
        // moves the sound). The playlist of the player is stored reversed: what played before stands after it.
        final ArrayList<MessageObject> history = new ArrayList<>();
        if (keepHistory && !beforeIsHistory && interrupted != null && controller.isMusicPageQueue()) {
            final ArrayList<MessageObject> current = new ArrayList<>(controller.getPlaylist());
            final int at = current.indexOf(interrupted);
            if (at >= 0) {
                for (int i = Math.min(current.size() - 1, at + 29); i >= at; i--) {
                    final MessageObject m = current.get(i);
                    if (m != null && m.isMusic()) history.add(m);
                }
            }
        }
        // the chosen song is in the player at once (its name, its cover, the loading mark) while its file is found
        tapped = track;
        changed();
        final long tappedAt = SystemClock.elapsedRealtime();
        final boolean named = track.message == null;
        final ArrayList<android.media.session.MediaController> stopped = playing ? TgDeviceMusic.pauseOthers() : new ArrayList<>();
        final boolean ownStopped = named && interrupted != null && playing && !controller.isMessagePaused();
        if (ownStopped) controller.pauseMessage(interrupted); // its file is looked for: silence, not the song before
        resolve(track, true, () -> {
            if (named) MusicJournal.add("tapped " + track.artist + " - " + track.title + ": " + (track.message != null ? "found" : "not found")
                + " in " + (SystemClock.elapsedRealtime() - tappedAt) + "ms");
            if (tapped == track) {
                tapped = null;
                if (track.message == null || version != playVersion) changed();
            }
            if (version != playVersion) return;
            keepShownCover(track, shownCover);
            if (track.message == null) {
                Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr(track.unanswered ? "Нет связи с Telegram, попробуйте ещё раз" : "Эта песня не нашлась в Telegram"), Toast.LENGTH_SHORT).show();
                if (!track.unanswered) dropFromForYou(track);
                TgDeviceMusic.resumeOthers(stopped);
                if (ownStopped && controller.getPlayingMessageObject() == interrupted && controller.isMessagePaused()) controller.playMessage(interrupted);
                return;
            }
            final double length = track.message.getDuration();
            if (seconds > 0 && length > 0) track.message.forceSeekTo = (float) Math.min(0.99, seconds / length);
            // The same song never plays twice in a row: one title and one file go into the queue once.
            queuedTitles.clear();
            queuedFiles.clear();
            takeIntoQueue(track);
            final ArrayList<MessageObject> ordered = new ArrayList<>();
            for (MessageObject m : history) {
                if (takeIntoQueue(fromMessage(m))) {
                    // heard before: from its start when "back" comes to it
                    m.audioProgress = 0;
                    m.audioProgressSec = 0;
                    m.forceSeekTo = -1;
                    ordered.add(m);
                }
            }
            // v2.0: the song this choice cut off does not come back after it (it stood further in the chosen list)
            if (interrupted != null && interrupted.getDocument() != null && track.message.getDocument() != null
                    && interrupted.getDocument().id != track.message.getDocument().id) {
                takeIntoQueue(fromMessage(interrupted));
                interrupted.audioProgress = 0;
                interrupted.audioProgressSec = 0;
            }
            final ArrayList<MessageObject> above = new ArrayList<>();
            final ArrayList<Track> missing = new ArrayList<>();
            boolean afterCurrent = false;
            for (Track t : chosen) {
                if (t == track) {
                    afterCurrent = true;
                    ordered.add(t.message);
                } else if (t.message != null) {
                    keepShownCover(t, null);
                    if (takeIntoQueue(t)) {
                        // a song heard before starts from its beginning, not where it was left
                        t.message.audioProgress = 0;
                        t.message.audioProgressSec = 0;
                        t.message.forceSeekTo = -1;
                        if (afterCurrent || !keepHistory || beforeIsHistory) ordered.add(t.message); // (the other device's history: "back")
                        else above.add(t.message); // the list above the chosen song plays after the rest of it
                    }
                } else if (afterCurrent && !queuedTitles.contains(titleKey(t))) {
                    missing.add(t);
                }
            }
            ordered.addAll(above);
            aboveFirst = above.isEmpty() ? null : above.get(0);
            MusicJournal.add("queue: " + ordered.size() + " in it, " + ordered.indexOf(track.message) + " back, "
                + above.size() + " of the list above, " + missing.size() + " still to find" + (beforeIsHistory ? ", cast order" : ""));
            controller.setMusicPagePlaylist(ordered, track.message);
            if (!playing) controller.pauseMessage(track.message, false);
            toFind = missing;
            findMore(FIND_FIRST);
        });
    }

    // v2.0: the player shows the picture the list showed for the song. Its file often has none of its own, and its tags
    // may name it otherwise than the list did, so the cover known by name was not found for it.
    private void keepShownCover(Track t, String shown) {
        final TLRPC.Document document = t.message != null ? t.message.getDocument() : null;
        if (document == null || covers.get(document.id) != null) return;
        final String cover = !TextUtils.isEmpty(shown) ? shown : coverFor(t);
        if (!TextUtils.isEmpty(cover)) covers.put(document.id, cover);
    }

    private boolean extending;

    // The music does not stop at the end of a short shelf: when one or no songs are left, more of the same kind go to the queue.
    private void extendQueue(MessageObject playing) {
        final TLRPC.Document document = playing.getDocument();
        if (extending || !toFind.isEmpty() || document == null || !queuedFiles.contains(document.id)) return; // a queue from a chat stays as it is
        final int left = MediaController.getInstance().getPlaylist().indexOf(playing); // next goes down the list
        if (left < 0 || left > 1) return;
        final String artist = mainArtistOf(fromMessage(playing));
        final ArrayList<String> topArtists = topArtists(3);
        final int version = playVersion;
        extending = true;
        network.execute(() -> {
            final ArrayList<String> asked = new ArrayList<>();
            if (artist.length() > 0) asked.add(artist);
            asked.addAll(topArtists);
            final ArrayList<ArrayList<Track>> answers = deezerRadios(asked, 25); // side by side; the top artists only fill up a short pool
            final ArrayList<Track> pool = new ArrayList<>();
            int next = 0;
            if (artist.length() > 0) pool.addAll(answers.get(next++));
            for (; next < answers.size() && pool.size() < 10; next++) {
                pool.addAll(answers.get(next));
            }
            Collections.shuffle(pool);
            AndroidUtilities.runOnUIThread(() -> {
                extending = false;
                if (version != playVersion) return;
                final ArrayList<Track> fresh = new ArrayList<>();
                for (Track t : pool) {
                    if (!wasPlayed(t) && !queuedTitles.contains(titleKey(t))) fresh.add(t);
                }
                addDistinct(toFind, fresh, QUEUE_MORE);
                FileLog.d("music: queue goes on, " + toFind.size() + " more to look for");
                findMore(FIND_FIRST);
            });
        });
    }

    private ArrayList<Track> toFind = new ArrayList<>();
    // the first song of the list above the chosen one: the songs of the list found later go before it, not after it
    private MessageObject aboveFirst;
    private final HashSet<String> queuedTitles = new HashSet<>();
    private final HashSet<Long> queuedFiles = new HashSet<>();

    // The title without what stands in brackets: "Song (Remastered)" and "Song [Official Audio]" are one song.
    private static String titleKey(Track track) {
        return normalize(coreTitle(track));
    }

    private boolean takeIntoQueue(Track track) {
        final TLRPC.Document document = track.message != null ? track.message.getDocument() : null;
        if (document != null && queuedFiles.contains(document.id)) return false;
        final String title = titleKey(track);
        if (title.length() > 0 && !queuedTitles.add(title)) return false;
        if (document != null) queuedFiles.add(document.id);
        return true;
    }

    // Mix and playlist songs are found a few at a time while the first ones play: a whole big playlist at once would bring FLOOD_WAIT.
    private void findMore(int count) {
        final int version = playVersion;
        for (int i = 0; i < count && !toFind.isEmpty(); i++) {
            final Track t = toFind.remove(0);
            inBackgroundFirst(() -> {
                if (version != playVersion) {
                    backgroundDone();
                    return;
                }
                if (queuedTitles.contains(titleKey(t))) {
                    backgroundDone(); // the same song is already in the queue: no need to look for it
                    return;
                }
                final Runnable add = () -> {
                    if (t.message != null && version == playVersion && takeIntoQueue(t)) {
                        // a song heard before starts from its beginning, not where it was left
                        t.message.audioProgress = 0;
                        t.message.audioProgressSec = 0;
                        t.message.forceSeekTo = -1;
                        MediaController.getInstance().appendToMusicPagePlaylist(t.message, aboveFirst);
                        preloadNext(); // the song that just came may be the next one
                        MusicCast.queueChanged(); // a remote of this device sees the longer queue
                    }
                    backgroundDone();
                };
                resolve(t, false, () -> {
                    if (t.message == null && t.streamUrl != null && version == playVersion) download(t, add);
                    else add.run();
                });
            });
        }
    }

    // ===================================================================== Favourites

    public boolean isFavorite(MessageObject message) {
        final TLRPC.Document document = message != null ? message.getDocument() : null;
        if (document == null) return false;
        if (MessagesController.getInstance(account).getSavedMusicIds().ids.contains(document.id)) return true;
        // v2.0: at once, from our own list of favorites kept on the device: the list of Telegram comes a moment later.
        // The same song by name too (the file found for it may be another one than the saved).
        final Track playing = fromMessage(message);
        final String title = titleKey(playing), artist = normalize(mainArtistOf(playing));
        for (Track t : favorites) {
            final TLRPC.Document other = t.message != null ? t.message.getDocument() : null;
            if (other != null && other.id == document.id) return true;
            if (title.length() > 0 && title.equals(titleKey(t)) && artist.equals(normalize(mainArtistOf(t)))) return true;
        }
        return false;
    }

    /** Adds the song to the music in your profile (on top), or removes it. */
    public void setFavorite(MessageObject message, boolean favorite) {
        final TLRPC.Document document = message != null ? message.getDocument() : null;
        if (document == null) return;
        final TLRPC.TL_account_saveMusic req = new TLRPC.TL_account_saveMusic();
        req.id = new TLRPC.TL_inputDocument();
        req.id.id = document.id;
        req.id.access_hash = document.access_hash;
        req.id.file_reference = document.file_reference != null ? document.file_reference : new byte[0];
        req.unsave = !favorite;
        MessagesController.getInstance(account).getSavedMusicIds().update(document.id, favorite);
        if (favorite) {
            final Track t = fromMessage(message);
            favorites.add(0, t);
        } else {
            final Track removed = fromMessage(message);
            final String title = titleKey(removed), artist = normalize(mainArtistOf(removed));
            for (int i = favorites.size() - 1; i >= 0; i--) {
                final Track t = favorites.get(i);
                final TLRPC.Document other = t.message != null ? t.message.getDocument() : null;
                final boolean sameName = title.length() > 0 && title.equals(titleKey(t)) && artist.equals(normalize(mainArtistOf(t)));
                if (other != null && other.id == document.id || sameName) {
                    if (other != null && other.id != document.id) MessagesController.getInstance(account).getSavedMusicIds().update(other.id, false);
                    favorites.remove(i);
                }
            }
        }
        writeFavorites();
        changed();
        // the heart of the notification and of Telegram's player show the new state too
        NotificationCenter.getInstance(account).postNotificationName(NotificationCenter.musicIdsLoaded);
        ConnectionsManager.getInstance(account).sendRequest(req, (response, error) -> {
            if (error != null) {
                AndroidUtilities.runOnUIThread(() -> {
                    MessagesController.getInstance(account).getSavedMusicIds().update(document.id, !favorite);
                    Toast.makeText(ApplicationLoader.applicationContext, text("Не удалось изменить музыку профиля", "Could not change the music of your profile"), Toast.LENGTH_SHORT).show();
                    changed();
                    NotificationCenter.getInstance(account).postNotificationName(NotificationCenter.musicIdsLoaded);
                });
            }
        });
    }

    /** The heart of the notification and of the full player: the playing song goes to the profile music, or out of it. */
    public static void toggleFavoritePlaying() {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        if (playing == null || !isSongMessage(playing) || playing.getDocument() == null) return;
        final MusicHub hub = getInstance(playing.currentAccount);
        hub.setFavorite(playing, !hub.isFavorite(playing));
    }

    public static boolean isFavoritePlaying() {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        return playing != null && isSongMessage(playing) && getInstance(playing.currentAccount).isFavorite(playing);
    }

    /** The texts of the music pages: Russian for Russian, Ukrainian and Belarusian, English for the rest. */
    public static String text(String ru, String en) {
        return TgLang.trOr(ru, en);
    }
}
