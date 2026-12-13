package org.telegram.messenger;

import android.os.SystemClock;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The words of the songs in time (karaoke) for the full player, a port of the desktop window_lyrics.
 * NetEase (open search, the words in time for many songs) and LRCLIB (lrclib.net, lines) are asked at once: NetEase's words win,
 * LRCLIB's lines are shown if NetEase is slow, and its words replace them when they come. Kept on the disk; "none" is
 * remembered for a few days, no network is asked again in a minute. A line without the times of its words is lit by syllables.
 * Everything except network work runs on the UI thread.
 */
public class MusicLyrics {

    public static class Word {
        public long start;
        public int from, till; // the letters of the line: [from, till)
    }

    public static class Line {
        public long start, end;
        public long sung; // when its voice ends (0: not known)
        public String text = "";
        public final ArrayList<Word> words = new ArrayList<>();

        Line copy() {
            final Line line = new Line();
            line.start = start;
            line.end = end;
            line.sung = sung;
            line.text = text;
            for (Word w : words) {
                final Word c = new Word();
                c.start = w.start;
                c.from = w.from;
                c.till = w.till;
                line.words.add(c);
            }
            return line;
        }
    }

    public static class Track {
        public final ArrayList<Line> lines = new ArrayList<>();
        public boolean byWords; // the source gave the times of the words
    }

    public static class At {
        public int line = -1; // -1: before the first line
        public float lit; // the letters of the line lit, with a fraction
    }

    public interface Listener {
        void onLyricsChanged();
    }

    private static final long RETRY_NONE_MS = 3L * 24 * 3600 * 1000, RETRY_OFFLINE_MS = 60_000, LRCLIB_FIRST_MS = 2500, SYLLABLE_MS = 300;

    private static class Race {
        String netease = "";
        boolean neteaseWords;
        int neteaseDone; // 0: asking, 1: answered, 2: no network
        String lrclib = "";
        int lrclibDone;
        boolean shown; // a provisional answer is shown already
    }

    private static final ExecutorService network = Executors.newFixedThreadPool(2);
    private static final HashMap<String, Track> loaded = new HashMap<>();
    private static final HashSet<String> pending = new HashSet<>();
    private static final HashSet<String> none = new HashSet<>();
    private static final HashMap<String, Race> races = new HashMap<>();
    // No network for a song: asked again not before this moment (else every frame of the player would ask again).
    private static final HashMap<String, Long> retryAt = new HashMap<>();
    private static final ArrayList<Listener> listeners = new ArrayList<>();

    public static void addListener(Listener listener) {
        if (!listeners.contains(listener)) listeners.add(listener);
    }

    public static void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    private static void fire() {
        for (Listener listener : new ArrayList<>(listeners)) {
            listener.onLyricsChanged();
        }
    }

    private static File folder() {
        return new File(ApplicationLoader.applicationContext.getFilesDir(), "tgcheck_lyrics");
    }

    // The length is in the key: a remix, a live or a sped up version of the song has the same name but other times,
    // so its words are looked for (and kept) apart.
    private static String keyFor(String performer, String title, long durationMs) {
        final String name = simplified(performer) + " - " + simplified(title);
        return durationMs > 0 ? name + " #" + Math.round(durationMs / 1000.0 / 6) : name;
    }

    private static String simplified(String text) {
        return text == null ? "" : text.trim().toLowerCase(Locale.ROOT).replaceAll("\\s+", " ");
    }

    private static File fileFor(String key, String ext) {
        try {
            final byte[] hash = MessageDigest.getInstance("SHA-1").digest(key.getBytes("UTF-8"));
            final StringBuilder name = new StringBuilder();
            for (byte b : hash) {
                name.append(String.format(Locale.US, "%02x", b & 0xff));
            }
            return new File(folder(), name + ext);
        } catch (Exception e) {
            return new File(folder(), Integer.toHexString(key.hashCode()) + ext);
        }
    }

    // ===================================================================== Parsing

    // "01:23.45": milliseconds, -1 when not a time.
    private static long parseTime(String text) {
        final int colon = text.indexOf(':');
        if (colon <= 0) return -1;
        try {
            final int minutes = Integer.parseInt(text.substring(0, colon).trim());
            final double seconds = Double.parseDouble(text.substring(colon + 1).trim());
            return minutes * 60000L + Math.round(seconds * 1000.0);
        } catch (Exception e) {
            return -1;
        }
    }

    private static final String VOWELS = "aeiouyаеёиоуыэюяіїєáéíóúýàèìòùäëïöüåæø";

    private static int syllables(String word) {
        int count = 0, letters = 0, wide = 0;
        boolean inVowel = false;
        for (int i = 0; i < word.length(); i++) {
            final char ch = word.charAt(i);
            if (!Character.isLetter(ch)) {
                inVowel = false;
                continue;
            }
            letters++;
            if (ch >= 0x2E80) wide++; // a letter of the East: a syllable each
            final boolean vowel = VOWELS.indexOf(Character.toLowerCase(ch)) >= 0;
            if (vowel && !inVowel) count++;
            inVowel = vowel;
        }
        if (wide > 0) return wide + count;
        return count > 0 ? count : (letters > 0 ? Math.max(1, (letters + 2) / 3) : 0);
    }

    private static class Piece {
        int from, till, weight;
    }

    private static ArrayList<Piece> pieces(String text) {
        final ArrayList<Piece> result = new ArrayList<>();
        int i = 0;
        final int size = text.length();
        while (i < size) {
            while (i < size && Character.isWhitespace(text.charAt(i))) i++;
            final int from = i;
            while (i < size && !Character.isWhitespace(text.charAt(i))) i++;
            if (i > from) {
                final int weight = syllables(text.substring(from, i));
                if (weight == 0 && !result.isEmpty()) {
                    result.get(result.size() - 1).till = i; // a dash, a comma: with the word
                } else {
                    final Piece piece = new Piece();
                    piece.from = from;
                    piece.till = i;
                    piece.weight = Math.max(weight, 1);
                    result.add(piece);
                }
            }
        }
        return result;
    }

    private static int weight(ArrayList<Piece> pieces) {
        int result = 0;
        for (Piece piece : pieces) result += piece.weight;
        return result;
    }

    // The words over [from, till) by their syllables.
    private static void spreadWords(Line line, long from, long till) {
        final ArrayList<Piece> pieces = pieces(line.text);
        final int total = weight(pieces);
        line.words.clear();
        if (total == 0 || till <= from) return;
        int before = 0;
        for (Piece piece : pieces) {
            final Word word = new Word();
            word.start = from + (till - from) * before / total;
            word.from = piece.from;
            word.till = piece.till;
            line.words.add(word);
            before += piece.weight;
        }
        line.sung = till;
    }

    // Without the voice: a syllable takes about a third of a second, a pause after the line is not sung.
    private static long guessSung(Line line, long next) {
        final int total = weight(pieces(line.text));
        return Math.min(next, line.start + total * SYLLABLE_MS + 400);
    }

    static Track parse(String lrc) {
        if (lrc == null) return null;
        final Track result = new Track();
        for (String raw : lrc.split("\n")) {
            String rest = raw.trim();
            final ArrayList<Long> times = new ArrayList<>();
            while (rest.startsWith("[")) {
                final int close = rest.indexOf(']');
                if (close < 0) break;
                final long time = parseTime(rest.substring(1, close));
                if (time >= 0) times.add(time);
                rest = rest.substring(close + 1);
            }
            if (times.isEmpty()) continue; // the tags of the file ([ar:], [ti:]) or a plain line
            // The times of the words: "<01:23.45>word <01:24.00>word".
            final Line line = new Line();
            final StringBuilder text = new StringBuilder();
            int i = 0;
            while (i < rest.length()) {
                if (rest.charAt(i) == '<') {
                    final int close = rest.indexOf('>', i);
                    final long time = close > i ? parseTime(rest.substring(i + 1, close)) : -1;
                    if (time >= 0) {
                        if (!line.words.isEmpty()) line.words.get(line.words.size() - 1).till = text.length();
                        final Word word = new Word();
                        word.start = time;
                        word.from = text.length();
                        line.words.add(word);
                        i = close + 1;
                        continue;
                    }
                }
                text.append(rest.charAt(i));
                i++;
            }
            if (!line.words.isEmpty()) line.words.get(line.words.size() - 1).till = text.length();
            // Spaces at the ends are not lit (the words keep their places).
            int length = text.length();
            while (length > 0 && Character.isWhitespace(text.charAt(length - 1))) length--;
            line.text = text.substring(0, length);
            for (Word word : line.words) {
                word.till = Math.min(word.till, length);
                word.from = Math.min(word.from, word.till);
            }
            for (long time : times) {
                final Line copy = line.copy();
                copy.start = time;
                result.lines.add(copy);
            }
        }
        Collections.sort(result.lines, (a, b) -> Long.compare(a.start, b.start));
        for (int i = 0; i < result.lines.size(); i++) {
            final Line line = result.lines.get(i);
            line.end = i + 1 < result.lines.size() ? result.lines.get(i + 1).start : line.start + 6000;
        }
        if (result.lines.isEmpty()) return null;
        for (Line line : result.lines) {
            if (!line.words.isEmpty()) {
                result.byWords = true;
                break;
            }
        }
        if (!result.byWords) {
            for (Line line : result.lines) {
                spreadWords(line, line.start, guessSung(line, line.end));
            }
        }
        return result;
    }

    // ===================================================================== The race of the sources

    private static void finish(String key, String lrc) {
        pending.remove(key);
        none.remove(key);
        try {
            folder().mkdirs();
            if (lrc == null || lrc.trim().isEmpty()) {
                none.add(key);
                write(fileFor(key, ".none3"), String.valueOf(System.currentTimeMillis()));
                FileLog.d("lyrics: none for a song");
            } else {
                write(fileFor(key, ".lrc2"), lrc);
                final Track parsed = parse(lrc);
                if (parsed != null) loaded.put(key, parsed);
                else none.add(key);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        fire();
    }

    // What the sources gave so far decides: NetEase's words at once; else, when both answered, NetEase's lines, then LRCLIB's;
    // LRCLIB's lines are shown in a moment if NetEase is slow (its words replace them later).
    private static void decide(String key) {
        final Race race = races.get(key);
        if (race == null) return;
        if (race.neteaseWords) {
            races.remove(key);
            finish(key, race.netease);
            return;
        }
        if (race.neteaseDone != 0 && race.lrclibDone != 0) {
            // One source not reached (the VPN off after an install, a blocked site) and the other without words:
            // not "none" for days, asked again in a minute.
            final boolean offline = race.neteaseDone == 2 || race.lrclibDone == 2;
            final String text = !race.netease.isEmpty() ? race.netease : race.lrclib;
            races.remove(key);
            if (race.shown && text.isEmpty()) {
                pending.remove(key);
            } else if (offline && text.isEmpty()) {
                // No network: not "none", asked again in a minute.
                pending.remove(key);
                retryAt.put(key, SystemClock.elapsedRealtime() + RETRY_OFFLINE_MS);
                fire();
            } else {
                finish(key, text);
            }
            return;
        }
        if (race.lrclibDone != 0 && !race.lrclib.isEmpty() && !race.shown) {
            AndroidUtilities.runOnUIThread(() -> {
                final Race now = races.get(key);
                if (now == null || now.shown) return;
                now.shown = true;
                FileLog.d("lyrics: LRCLIB first, NetEase is slow");
                finish(key, now.lrclib);
                pending.add(key); // still asked: NetEase's words replace these lines
            }, LRCLIB_FIRST_MS);
        }
    }

    private static void neteaseDone(String key, String text, boolean words, boolean offline) {
        AndroidUtilities.runOnUIThread(() -> {
            Race race = races.get(key);
            if (race == null) return;
            race.netease = text == null ? "" : text;
            race.neteaseWords = words && !race.netease.isEmpty();
            race.neteaseDone = offline ? 2 : 1;
            decide(key);
        });
    }

    private static void lrclibDone(String key, String text, boolean offline) {
        AndroidUtilities.runOnUIThread(() -> {
            Race race = races.get(key);
            if (race == null) return;
            race.lrclib = text == null ? "" : text;
            race.lrclibDone = offline ? 2 : 1;
            decide(key);
        });
    }

    // ===================================================================== Network

    private static class Answer {
        int code; // 0: no network
        String body = "";
    }

    private static Answer get(String url) {
        final Answer answer = new Answer();
        HttpURLConnection connection = null;
        try {
            final boolean netease = url.contains("163.com");
            connection = (HttpURLConnection) new URL(url).openConnection(); // the port's ProxySelector decides the route
            connection.setConnectTimeout(8000);
            connection.setReadTimeout(8000);
            connection.setRequestProperty("User-Agent", netease ? "Mozilla/5.0" : "TGMusic");
            if (netease) connection.setRequestProperty("Referer", "https://music.163.com/");
            // gzip is asked and unpacked by HttpURLConnection itself
            answer.code = connection.getResponseCode();
            final InputStream stream = answer.code >= 400 ? connection.getErrorStream() : connection.getInputStream();
            if (stream != null) {
                try (InputStream in = stream) {
                    final ByteArrayOutputStream out = new ByteArrayOutputStream();
                    final byte[] buffer = new byte[8192];
                    int read;
                    while ((read = in.read(buffer)) > 0) {
                        out.write(buffer, 0, read);
                    }
                    answer.body = out.toString("UTF-8");
                }
            }
        } catch (Exception e) {
            answer.code = 0;
        } finally {
            if (connection != null) connection.disconnect();
        }
        return answer;
    }

    private static String encode(String text) {
        try {
            return URLEncoder.encode(text, "UTF-8");
        } catch (Exception e) {
            return "";
        }
    }

    private static final Pattern BRACKETS = Pattern.compile("\\s*[(\\[][^)\\]]*[)\\]]");

    // "Song (feat. X) [Remix]" is searched as "Song" too.
    private static String cleaned(String title) {
        return BRACKETS.matcher(title).replaceAll("").trim();
    }

    private static String simple(String text) {
        return cleaned(text).toLowerCase(Locale.ROOT).replaceAll("[^\\p{L}\\p{N}]+", "");
    }

    // LRCLIB: the song by its exact names and length, else a search.
    private static void loadLrclib(String key, String performer, String title, long duration) {
        String url = "https://lrclib.net/api/get?artist_name=" + encode(performer) + "&track_name=" + encode(title);
        if (duration > 0) url += "&duration=" + Math.round(duration / 1000.0);
        final Answer answer = get(url);
        String synced = "";
        try {
            if (answer.code == 200) synced = new JSONObject(answer.body).optString("syncedLyrics", "");
        } catch (Exception ignore) {
        }
        if ("null".equals(synced)) synced = "";
        if (answer.code == 0 && synced.isEmpty()) {
            lrclibDone(key, "", true);
            return;
        }
        String search = "https://lrclib.net/api/search?track_name=" + encode(cleaned(title));
        if (!performer.trim().isEmpty()) search += "&artist_name=" + encode(performer);
        final Answer found = get(search);
        if (found.code == 0) {
            lrclibDone(key, synced, synced.isEmpty()); // no network: not "none"
            return;
        }
        final double seconds = duration / 1000.0;
        // Someone may upload the words of one version under the length of another (Korn - Hater: the times of the
        // 3:53 version under 4:29), so the words come 15-30 s off. Words whose times are the same as those of a
        // version of another length are such a copy and are not taken.
        final java.util.HashSet<String> otherVersions = new java.util.HashSet<>();
        final ArrayList<JSONObject> near = new ArrayList<>();
        try {
            final JSONArray array = new JSONArray(found.body);
            for (int i = 0; i < array.length(); i++) {
                final JSONObject object = array.optJSONObject(i);
                if (object == null) continue;
                final String text = object.isNull("syncedLyrics") ? "" : object.optString("syncedLyrics", "");
                if (text.isEmpty()) continue;
                final double delta = duration > 0 ? Math.abs(object.optDouble("duration", 0) - seconds) : 0;
                if (duration > 0 && delta > 8) otherVersions.add(timesOf(text));
                else if (delta <= 4) near.add(object); // as on the computer
            }
        } catch (Exception ignore) {
        }
        String best = "";
        if (!synced.isEmpty() && (duration <= 0 || !otherVersions.contains(timesOf(synced)))) {
            best = synced;
        } else {
            double bestDelta = 1e9;
            for (JSONObject object : near) {
                final String text = object.optString("syncedLyrics", "");
                if (duration > 0 && otherVersions.contains(timesOf(text))) continue; // the times of another version
                final double delta = duration > 0 ? Math.abs(object.optDouble("duration", 0) - seconds) : 0;
                if (delta < bestDelta) {
                    bestDelta = delta;
                    best = text;
                }
            }
        }
        if (best.isEmpty() && !synced.isEmpty()) FileLog.d("lyrics: LRCLIB words of another version, not taken");
        lrclibDone(key, best, false);
    }

    // A slowed or sped up version has no words of its own: the times of the original do not fit it.
    private static final Pattern SPEED = Pattern.compile("\\b(slowed|sped" + "\\s*up|speed" + "\\s*up|nightcore|daycore)\\b", Pattern.CASE_INSENSITIVE);

    // The times of the first lines, to the half second: the same for words copied from one version to another.
    private static String timesOf(String lrc) {
        final StringBuilder out = new StringBuilder();
        int count = 0;
        for (String raw : lrc.split("\n")) {
            final String line = raw.trim();
            final int close = line.indexOf(']');
            if (!line.startsWith("[") || close < 0) continue;
            final long time = parseTime(line.substring(1, close));
            if (time < 0) continue;
            out.append(Math.round(time / 500.0)).append(',');
            if (++count >= 8) break;
        }
        return out.toString();
    }

    // The credits NetEase puts as lines ("作词 : ...", "作曲: ...").
    private static final Pattern CREDITS = Pattern.compile("^\\s*(作词|作曲|编曲|制作人|混音|母带|和声|吉他|贝斯|鼓|录音|监制|出品|OP|SP)\\s*[:：]");
    private static final Pattern YRC_HEAD = Pattern.compile("^\\[(\\d+),(\\d+)\\]");
    private static final Pattern YRC_WORD = Pattern.compile("\\((\\d+),(\\d+),[-\\d]+\\)([^(]*)");

    // "[mm:ss.xx]" / "<mm:ss.xx>" of the enhanced LRC.
    private static String lrcTime(long ms) {
        ms = Math.max(ms, 0);
        return String.format(Locale.US, "%02d:%02d.%02d", ms / 60000, (ms / 1000) % 60, (ms % 1000) / 10);
    }

    // NetEase's words in time: "[start,length](start,length,0)word(...)word" as an enhanced LRC ("[mm:ss.xx]<mm:ss.xx>word").
    private static String fromYrc(String yrc) {
        final StringBuilder result = new StringBuilder();
        if (yrc == null) return "";
        for (String raw : yrc.split("\n")) {
            final String line = raw.trim();
            final Matcher head = YRC_HEAD.matcher(line);
            if (!head.find()) continue; // {"t":..} credits
            final StringBuilder text = new StringBuilder();
            final StringBuilder plain = new StringBuilder();
            final Matcher word = YRC_WORD.matcher(line);
            int from = head.end();
            while (word.find(from)) {
                text.append('<').append(lrcTime(Long.parseLong(word.group(1)))).append('>').append(word.group(3));
                plain.append(word.group(3));
                from = word.end();
                if (from >= line.length()) break;
            }
            if (plain.toString().trim().isEmpty() || CREDITS.matcher(plain).find()) continue;
            result.append('[').append(lrcTime(Long.parseLong(head.group(1)))).append(']').append(text).append('\n');
        }
        return result.toString();
    }

    // NetEase's LRC without its credits lines.
    private static String cleanNeteaseLrc(String lrc) {
        final StringBuilder result = new StringBuilder();
        if (lrc == null) return "";
        for (String raw : lrc.split("\n")) {
            final String line = raw.trim();
            if (!line.startsWith("[")) continue;
            final int close = line.indexOf(']');
            if (close > 0 && CREDITS.matcher(line.substring(close + 1)).find()) continue;
            result.append(line).append('\n');
        }
        return result.toString();
    }

    // NetEase: the words in time for many songs.
    private static void loadNetease(String key, String performer, String title, long duration) {
        final String query = (performer.trim() + " " + cleaned(title)).trim();
        final Answer answer = get("https://music.163.com/api/cloudsearch/pc?s=" + encode(query) + "&type=1&limit=10");
        if (answer.code == 0) {
            neteaseDone(key, "", false, true);
            return;
        }
        final String wantedTitle = simple(title);
        final String wantedArtist = simple(performer);
        long bestId = 0;
        double bestDelta = 1e9;
        try {
            final JSONObject result = new JSONObject(answer.body).optJSONObject("result");
            final JSONArray songs = result != null ? result.optJSONArray("songs") : null;
            for (int i = 0; songs != null && i < songs.length(); i++) {
                final JSONObject song = songs.optJSONObject(i);
                if (song == null) continue;
                final String name = simple(song.optString("name"));
                if (name.isEmpty() || wantedTitle.isEmpty() || (!name.contains(wantedTitle) && !wantedTitle.contains(name))) continue;
                boolean artistOk = wantedArtist.isEmpty();
                final JSONArray artists = song.optJSONArray("ar");
                for (int a = 0; artists != null && a < artists.length(); a++) {
                    final JSONObject artist = artists.optJSONObject(a);
                    final String n = artist != null ? simple(artist.optString("name")) : "";
                    if (!n.isEmpty() && (wantedArtist.contains(n) || n.contains(wantedArtist))) artistOk = true;
                }
                if (!artistOk) continue;
                final double delta = duration > 0 ? Math.abs(song.optDouble("dt", 0) - duration) / 1000.0 : 0;
                if (duration > 0 && delta > 4) continue; // another version: the times differ (4 s, as on the computer)
                if (delta < bestDelta) {
                    bestDelta = delta;
                    bestId = song.optLong("id");
                }
            }
        } catch (Exception ignore) {
        }
        if (bestId == 0) {
            neteaseDone(key, "", false, false);
            return;
        }
        final Answer lyric = get("https://music.163.com/api/song/lyric/v1?id=" + bestId + "&lv=1&yv=1&tv=0&rv=0&kv=0");
        if (lyric.code == 0) {
            neteaseDone(key, "", false, true);
            return;
        }
        try {
            final JSONObject object = new JSONObject(lyric.body);
            final JSONObject yrcObject = object.optJSONObject("yrc");
            final String yrc = fromYrc(yrcObject != null ? yrcObject.optString("lyric") : "");
            if (parse(yrc) != null) {
                FileLog.d("lyrics: NetEase, by words");
                neteaseDone(key, yrc, true, false);
                return;
            }
            final JSONObject lrcObject = object.optJSONObject("lrc");
            final String lrc = cleanNeteaseLrc(lrcObject != null ? lrcObject.optString("lyric") : "");
            if (parse(lrc) != null) {
                FileLog.d("lyrics: NetEase, by lines");
                neteaseDone(key, lrc, false, false);
                return;
            }
        } catch (Exception ignore) {
        }
        neteaseDone(key, "", false, false);
    }

    // ===================================================================== Public

    /** The synced lyrics of a song: null while they are looked for and when the song has none. The search starts on the first call. */
    public static Track get(String performer, String title, long durationMs) {
        if (title == null || title.trim().isEmpty()) return null;
        if (SPEED.matcher(title).find()) return null; // slowed, sped up: no words
        if (performer == null) performer = "";
        final String key = keyFor(performer, title, durationMs);
        final Track known = loaded.get(key);
        if (known != null) return known;
        if (pending.contains(key) || none.contains(key)) return null;
        final Long retry = retryAt.get(key);
        if (retry != null) {
            if (SystemClock.elapsedRealtime() < retry) return null;
            retryAt.remove(key);
        }
        // From the disk first.
        final File cached = fileFor(key, ".lrc2");
        if (cached.exists()) {
            final Track parsed = parse(read(cached));
            if (parsed != null) {
                loaded.put(key, parsed);
                return parsed;
            }
        }
        final File nothing = fileFor(key, ".none3"); // ".none2": of the stricter search, asked again
        if (nothing.exists()) {
            try {
                final long when = Long.parseLong(read(nothing).trim());
                if (System.currentTimeMillis() - when < RETRY_NONE_MS) {
                    none.add(key);
                    return null;
                }
            } catch (Exception ignore) {
            }
        }
        pending.add(key);
        races.put(key, new Race());
        final String artist = performer;
        network.execute(() -> loadNetease(key, artist, title, durationMs));
        network.execute(() -> loadLrclib(key, artist, title, durationMs));
        return null;
    }

    /** True while the lyrics of the song are looked for. */
    public static boolean isLooking(String performer, String title, long durationMs) {
        return title != null && pending.contains(keyFor(performer == null ? "" : performer, title, durationMs));
    }

    public static At find(Track track, long position) {
        final At result = new At();
        final ArrayList<Line> lines = track.lines;
        int index = -1;
        for (int i = 0; i < lines.size(); i++) {
            if (lines.get(i).start <= position) index = i;
            else break;
        }
        if (index < 0) return result;
        result.line = index;
        final Line line = lines.get(index);
        final int letters = line.text.length();
        if (letters == 0) return result;
        if (!line.words.isEmpty()) {
            // By the words: the letters of the sung word fill in its time.
            float lit = 0;
            for (int k = 0; k < line.words.size(); k++) {
                final Word word = line.words.get(k);
                if (word.start > position) break;
                final long till = k + 1 < line.words.size() ? line.words.get(k + 1).start
                        : line.sung > word.start ? Math.min(line.end, line.sung)
                        : Math.min(line.end, word.start + 1500);
                final float part = Math.max(0f, Math.min(1f, (position - word.start) / (float) Math.max(till - word.start, 1)));
                lit = word.from + (word.till - word.from) * part;
            }
            result.lit = lit;
            return result;
        }
        // By the line: its time over the letters (a pause after a line is not sung).
        final long sung = Math.min(line.end - line.start, letters * 220L + 600);
        result.lit = letters * Math.max(0f, Math.min(1f, (position - line.start) / (float) Math.max(sung, 1)));
        return result;
    }

    // ===================================================================== Files

    private static String read(File file) {
        try (FileInputStream in = new FileInputStream(file)) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buffer = new byte[8192];
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
            }
            return out.toString("UTF-8");
        } catch (Exception e) {
            return "";
        }
    }

    private static void write(File file, String text) {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(text.getBytes("UTF-8"));
        } catch (Exception e) {
            FileLog.e(e);
        }
    }
}
