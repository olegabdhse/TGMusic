package org.telegram.messenger;

import android.text.Html;
import android.text.TextUtils;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.HashSet;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Playlists from other services: by the link they share (no login), or as a list of songs in text.
 * Only titles, artists and covers are taken from there: the files are found in Telegram when a song starts.
 * Port of PlaylistImport from the desktop TG Check.
 */
public class MusicImport {

    /** The text is shown to the user as it is. */
    // 451: the service does not serve the country the request came from
    private static class RegionException extends IOException {
    }

    public static class ImportException extends Exception {
        public ImportException(String message) {
            super(message);
        }
    }

    private static final int MAX_TRACKS = 500;
    private static final String AGENT = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0 Safari/537.36";

    private static final Pattern SPOTIFY = Pattern.compile("open\\.spotify\\.com/(?:[a-z-]+/)?(?:embed/)?(playlist|album|track)/([A-Za-z0-9]+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern YANDEX_PLAYLIST = Pattern.compile("music\\.yandex\\.[a-z]+/users/([^/?#]+)/playlists/(\\d+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern YANDEX_UUID = Pattern.compile("music\\.yandex\\.[a-z]+/playlists?/([0-9a-z.-]{8,})", Pattern.CASE_INSENSITIVE);
    private static final Pattern YANDEX_ALBUM = Pattern.compile("music\\.yandex\\.[a-z]+/album/(\\d+)(?:/track/(\\d+))?", Pattern.CASE_INSENSITIVE);
    private static final Pattern APPLE = Pattern.compile("music\\.apple\\.com/\\S+", Pattern.CASE_INSENSITIVE);
    private static final Pattern DEEZER = Pattern.compile("deezer\\.com/(?:[a-z]{2}/)?(playlist|album|track)/(\\d+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern DEEZER_SHORT = Pattern.compile("(?:deezer\\.page\\.link|link\\.deezer\\.com)/\\S+", Pattern.CASE_INSENSITIVE);
    private static final Pattern YOUTUBE = Pattern.compile("(?:youtube\\.com|youtu\\.be)/\\S*[?&]list=([A-Za-z0-9_-]+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern CLOSED = Pattern.compile("(?:vk\\.com|vk\\.ru|soundcloud\\.com|boom\\.ru|tidal\\.com|music\\.amazon)\\S*", Pattern.CASE_INSENSITIVE);
    private static final Pattern ANY_URL = Pattern.compile("https?://\\S+", Pattern.CASE_INSENSITIVE);

    private static final Pattern NUMBERING = Pattern.compile("^\\s*(?:\\d+[.)]\\s*|[-•*]\\s+)");
    private static final Pattern SEPARATOR = Pattern.compile("\\s+[-–—]\\s+");

    private static final Pattern NEXT_DATA = Pattern.compile("<script id=\"__NEXT_DATA__\"[^>]*>(.+?)</script>", Pattern.DOTALL);
    private static final Pattern JSON_LD = Pattern.compile("<script[^>]*application/ld\\+json[^>]*>(.+?)</script>", Pattern.DOTALL);
    private static final Pattern OG_IMAGE = Pattern.compile("<meta[^>]+property=\"?og:image\"?[^>]+content=\"([^\"]+)");
    private static final Pattern APPLE_SONG = Pattern.compile("\"artistName\":\"((?:[^\"\\\\]|\\\\.)*)\".{0,400}?\"name\":\"((?:[^\"\\\\]|\\\\.)*)\",\"impressionType\"", Pattern.DOTALL);
    private static final Pattern YOUTUBE_TITLE = Pattern.compile("\"lockupMetadataViewModel\":\\{\"title\":\\{\"content\":\"((?:[^\"\\\\]|\\\\.)*)\"");
    private static final Pattern YOUTUBE_NAME = Pattern.compile("<meta property=\"og:title\" content=\"([^\"]*)");
    private static final Pattern YOUTUBE_NOISE = Pattern.compile("\\s*[(\\[][^)\\]]*(?:official|video|audio|lyric|клип|hd|4k)[^)\\]]*[)\\]]", Pattern.CASE_INSENSITIVE);

    /** Looks like a link to music: pasted into the search, it offers to add a playlist. */
    public static boolean isMusicLink(String text) {
        if (TextUtils.isEmpty(text)) return false;
        final String t = text.trim();
        return t.indexOf('\n') < 0 && (SPOTIFY.matcher(t).find() || YANDEX_PLAYLIST.matcher(t).find() || YANDEX_UUID.matcher(t).find() || YANDEX_ALBUM.matcher(t).find()
                || APPLE.matcher(t).find() || DEEZER.matcher(t).find() || DEEZER_SHORT.matcher(t).find() || YOUTUBE.matcher(t).find() || CLOSED.matcher(t).find());
    }

    /** Blocking: call it off the UI thread. */
    public static MusicHub.Playlist load(String input) throws ImportException {
        String text = input == null ? "" : input.trim();
        if (text.length() == 0) throw new ImportException(TgLang.tr("Вставьте ссылку или список песен."));
        if (text.indexOf('\n') >= 0 || (!ANY_URL.matcher(text).find() && !isMusicLink(text))) {
            return fromText(text);
        }
        final MusicHub.Playlist parsed;
        try {
            if (DEEZER_SHORT.matcher(text).find()) {
                final Matcher url = ANY_URL.matcher(text);
                if (url.find()) text = follow(url.group());
            }
            parsed = parse(text);
        } catch (RegionException e) {
            throw new ImportException(TgLang.tr("Площадка не открывается из этой страны. Скопируйте песни списком: «Исполнитель — Название», по одной в строке."));
        } catch (IOException | JSONException e) {
            FileLog.e(e);
            throw new ImportException(TgLang.tr("Площадка не ответила. Проверьте ссылку: плейлист должен быть открытым."));
        }
        if (parsed == null || parsed.tracks.isEmpty()) {
            throw new ImportException(TgLang.tr("В плейлисте не нашлось песен. Он должен быть открытым."));
        }
        parsed.link = text;
        return distinct(parsed);
    }

    private static MusicHub.Playlist parse(String text) throws IOException, JSONException, ImportException {
        Matcher m;
        if ((m = SPOTIFY.matcher(text)).find()) return spotify(m.group(1).toLowerCase(Locale.ROOT), m.group(2));
        if ((m = YANDEX_PLAYLIST.matcher(text)).find()) return yandexPlaylist("users/" + m.group(1) + "/playlists/" + m.group(2));
        if ((m = YANDEX_ALBUM.matcher(text)).find()) return yandexAlbum(m.group(1), m.group(2));
        if ((m = YANDEX_UUID.matcher(text)).find()) return yandexPlaylist("playlist/" + m.group(1));
        if ((m = DEEZER.matcher(text)).find()) return deezer(m.group(1).toLowerCase(Locale.ROOT), m.group(2));
        if ((m = APPLE.matcher(text)).find()) return apple("https://" + m.group());
        if ((m = YOUTUBE.matcher(text)).find()) return youtube(m.group(1));
        if (CLOSED.matcher(text).find()) {
            throw new ImportException(TgLang.tr("Эта площадка не показывает плейлисты без входа. Скопируйте песни списком: «Исполнитель — Название», по одной в строке."));
        }
        throw new ImportException(TgLang.tr("Такие ссылки пока не поддерживаются: Spotify, Яндекс Музыка, Apple Music, Deezer и YouTube."));
    }

    private static MusicHub.Playlist playlist(String title, String source, String cover) {
        final MusicHub.Playlist playlist = new MusicHub.Playlist();
        playlist.title = title;
        playlist.caption = source;
        playlist.cover = cover;
        playlist.kind = MusicHub.KIND_IMPORTED;
        return playlist;
    }

    private static void add(MusicHub.Playlist playlist, String artist, String title, int duration, String cover) {
        if (TextUtils.isEmpty(title)) return;
        final MusicHub.Track track = new MusicHub.Track();
        track.artist = artist == null ? "" : artist;
        track.title = title;
        track.duration = duration;
        track.coverBig = cover;
        playlist.tracks.add(track);
    }

    private static MusicHub.Playlist distinct(MusicHub.Playlist playlist) {
        final ArrayList<MusicHub.Track> unique = new ArrayList<>();
        final HashSet<String> seen = new HashSet<>();
        for (MusicHub.Track t : playlist.tracks) {
            if (unique.size() < MAX_TRACKS && seen.add(t.key())) unique.add(t);
        }
        playlist.tracks = unique;
        return playlist;
    }

    // ---- a list of songs in text

    private static MusicHub.Playlist fromText(String text) throws ImportException {
        final MusicHub.Playlist playlist = playlist(TgLang.tr("Мой плейлист · %1", new SimpleDateFormat("d MMMM", TgLang.locale()).format(new Date())), TgLang.tr("Из списка"), null);
        for (String raw : text.split("\n")) {
            final String line = NUMBERING.matcher(raw.trim()).replaceFirst("").trim();
            if (line.length() == 0 || ANY_URL.matcher(line).find()) continue;
            final String[] parts = SEPARATOR.split(line, 2);
            if (parts.length == 2) add(playlist, parts[0].trim(), parts[1].trim(), 0, null);
            else add(playlist, "", line, 0, null);
        }
        if (playlist.tracks.isEmpty()) {
            throw new ImportException(TgLang.tr("Не нашлось ни одной песни: нужна ссылка или строки «Исполнитель — Название»."));
        }
        return distinct(playlist);
    }

    // ---- services

    // v2.0: Yandex Music answers only to Russian addresses (451 to the rest): its requests go around the tunnel and the VPN
    // of the device, over the phone's own network (the app owns the VPN, so it may use the network under it).
    private static boolean aroundTunnel(URL url) {
        final String host = url.getHost() == null ? "" : url.getHost().toLowerCase(Locale.ROOT);
        return host.endsWith("yandex.net") || host.endsWith("yandex.ru") || host.endsWith("yandex.com") || host.endsWith("yandex.by") || host.endsWith("yandex.kz");
    }

    private static android.net.Network networkUnderVpn() {
        try {
            final android.net.ConnectivityManager manager = (android.net.ConnectivityManager) ApplicationLoader.applicationContext.getSystemService(android.content.Context.CONNECTIVITY_SERVICE);
            if (manager == null) return null;
            for (android.net.Network network : manager.getAllNetworks()) {
                final android.net.NetworkCapabilities caps = manager.getNetworkCapabilities(network);
                if (caps != null && caps.hasCapability(android.net.NetworkCapabilities.NET_CAPABILITY_INTERNET)
                        && caps.hasCapability(android.net.NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                        && !caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_VPN)) {
                    return network;
                }
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return null;
    }

    private static HttpURLConnection open(String url) throws IOException {
        final URL address = new URL(url);
        HttpURLConnection connection = null;
        if (aroundTunnel(address)) {
            final android.net.Network network = networkUnderVpn();
            if (network != null) {
                try {
                    connection = (HttpURLConnection) network.openConnection(address, java.net.Proxy.NO_PROXY);
                } catch (Exception e) {
                    FileLog.e(e);
                }
            }
            if (connection == null) connection = (HttpURLConnection) address.openConnection(java.net.Proxy.NO_PROXY);
        } else {
            connection = (HttpURLConnection) address.openConnection();
        }
        connection.setConnectTimeout(15_000);
        connection.setReadTimeout(20_000);
        connection.setRequestProperty("User-Agent", AGENT); // the pages give data to an ordinary browser
        return connection;
    }

    private static String get(String url) throws IOException {
        final HttpURLConnection connection = open(url);
        if (connection.getResponseCode() == 451) {
            connection.disconnect();
            throw new RegionException();
        }
        try (InputStream in = connection.getInputStream()) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buffer = new byte[16384];
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
            }
            return out.toString("UTF-8");
        } finally {
            connection.disconnect();
        }
    }

    private static String follow(String url) throws IOException {
        final HttpURLConnection connection = open(url);
        try {
            connection.getResponseCode();
            return connection.getURL().toString();
        } finally {
            connection.disconnect();
        }
    }

    private static String str(JSONObject o, String name) {
        return o != null && o.opt(name) instanceof String ? o.optString(name) : null;
    }

    private static String firstNonEmpty(String... values) {
        for (String value : values) {
            if (!TextUtils.isEmpty(value)) return value;
        }
        return null;
    }

    private static MusicHub.Playlist spotify(String kind, String id) throws IOException, JSONException {
        final Matcher m = NEXT_DATA.matcher(get("https://open.spotify.com/embed/" + kind + "/" + id));
        if (!m.find()) return null;
        final JSONObject root = new JSONObject(m.group(1));
        final JSONObject props = root.optJSONObject("props");
        final JSONObject page = props != null ? props.optJSONObject("pageProps") : null;
        final JSONObject state = page != null ? page.optJSONObject("state") : null;
        final JSONObject data = state != null ? state.optJSONObject("data") : null;
        final JSONObject entity = data != null ? data.optJSONObject("entity") : null;
        if (entity == null) return null;
        final String title = firstNonEmpty(str(entity, "title"), str(entity, "name"), TgLang.tr("Плейлист"));
        String cover = null;
        final JSONObject art = entity.optJSONObject("coverArt");
        final JSONArray sources = art != null ? art.optJSONArray("sources") : null;
        for (int i = 0; sources != null && cover == null && i < sources.length(); i++) {
            cover = str(sources.optJSONObject(i), "url");
        }
        final MusicHub.Playlist playlist = playlist(title, "Spotify", cover);
        final JSONArray list = entity.optJSONArray("trackList");
        if (list != null) {
            for (int i = 0; i < list.length(); i++) {
                final JSONObject t = list.optJSONObject(i);
                if (t == null) continue;
                final String artist = str(t, "subtitle");
                add(playlist, artist != null ? artist.replace(' ', ' ') : "", str(t, "title"), t.optInt("duration") / 1000, "playlist".equals(kind) ? null : cover);
            }
        } else if ("track".equals(kind)) {
            add(playlist, str(entity, "subtitle"), title, entity.optInt("duration") / 1000, cover);
        }
        return playlist;
    }

    private static String yandexCover(JSONObject o, String name) {
        final String uri = str(o, name);
        return TextUtils.isEmpty(uri) ? null : "https://" + uri.replace("%%", "400x400");
    }

    private static void addYandex(MusicHub.Playlist playlist, JSONObject t) {
        if (t == null) return;
        final ArrayList<String> names = new ArrayList<>();
        final JSONArray artists = t.optJSONArray("artists");
        for (int i = 0; artists != null && i < artists.length(); i++) {
            final String name = str(artists.optJSONObject(i), "name");
            if (!TextUtils.isEmpty(name)) names.add(name);
        }
        String title = str(t, "title");
        final String version = str(t, "version");
        if (title != null && !TextUtils.isEmpty(version)) title += " (" + version + ")";
        add(playlist, TextUtils.join(", ", names), title, t.optInt("durationMs") / 1000, yandexCover(t, "coverUri"));
    }

    private static MusicHub.Playlist yandexPlaylist(String path) throws IOException, JSONException {
        final JSONObject result = new JSONObject(get("https://api.music.yandex.net/" + path)).optJSONObject("result");
        if (result == null) return null;
        final MusicHub.Playlist playlist = playlist(firstNonEmpty(str(result, "title"), TgLang.tr("Плейлист")), TgLang.tr("Яндекс Музыка"), yandexCover(result, "ogImage"));
        final JSONArray list = result.optJSONArray("tracks");
        for (int i = 0; list != null && i < list.length(); i++) {
            final JSONObject item = list.optJSONObject(i);
            if (item != null) addYandex(playlist, item.optJSONObject("track"));
        }
        return playlist;
    }

    private static MusicHub.Playlist yandexAlbum(String album, String track) throws IOException, JSONException {
        if (!TextUtils.isEmpty(track)) {
            final JSONArray one = new JSONObject(get("https://api.music.yandex.net/tracks/" + track)).optJSONArray("result");
            if (one == null || one.length() == 0) return null;
            final JSONObject first = one.optJSONObject(0);
            final MusicHub.Playlist playlist = playlist(firstNonEmpty(str(first, "title"), TgLang.tr("Песня")), TgLang.tr("Яндекс Музыка"), yandexCover(first, "coverUri"));
            addYandex(playlist, first);
            return playlist;
        }
        final JSONObject result = new JSONObject(get("https://api.music.yandex.net/albums/" + album + "/with-tracks")).optJSONObject("result");
        if (result == null) return null;
        final MusicHub.Playlist playlist = playlist(firstNonEmpty(str(result, "title"), TgLang.tr("Альбом")), TgLang.tr("Яндекс Музыка"), yandexCover(result, "coverUri"));
        final JSONArray volumes = result.optJSONArray("volumes");
        for (int v = 0; volumes != null && v < volumes.length(); v++) {
            final JSONArray volume = volumes.optJSONArray(v);
            for (int i = 0; volume != null && i < volume.length(); i++) {
                addYandex(playlist, volume.optJSONObject(i));
            }
        }
        return playlist;
    }

    private static void addDeezer(MusicHub.Playlist playlist, JSONObject t, String fallback) {
        if (t == null) return;
        final JSONObject album = t.optJSONObject("album");
        final String cover = firstNonEmpty(str(album, "cover_big"), str(album, "cover_medium"), fallback);
        add(playlist, str(t.optJSONObject("artist"), "name"), firstNonEmpty(str(t, "title_short"), str(t, "title")), t.optInt("duration"), cover);
    }

    private static MusicHub.Playlist deezer(String kind, String id) throws IOException, JSONException {
        final JSONObject r = new JSONObject(get("https://api.deezer.com/" + kind + "/" + id + ("track".equals(kind) ? "" : "?limit=" + MAX_TRACKS)));
        if (r.has("error")) return null;
        if ("track".equals(kind)) {
            final MusicHub.Playlist playlist = playlist(firstNonEmpty(str(r, "title_short"), str(r, "title"), TgLang.tr("Песня")), "Deezer", null);
            addDeezer(playlist, r, null);
            if (!playlist.tracks.isEmpty()) playlist.cover = playlist.tracks.get(0).coverBig;
            return playlist;
        }
        final String big = firstNonEmpty(str(r, "picture_big"), str(r, "cover_big"));
        final MusicHub.Playlist playlist = playlist(firstNonEmpty(str(r, "title"), TgLang.tr("Плейлист")), "Deezer", big);
        final JSONObject tracks = r.optJSONObject("tracks");
        final JSONArray data = tracks != null ? tracks.optJSONArray("data") : null;
        for (int i = 0; data != null && i < data.length(); i++) {
            addDeezer(playlist, data.optJSONObject(i), big);
        }
        return playlist;
    }

    private static String unescape(String text) {
        try {
            return new JSONArray("[\"" + text + "\"]").getString(0);
        } catch (JSONException e) {
            return text;
        }
    }

    private static MusicHub.Playlist apple(String url) throws IOException {
        final String html = get(url.replaceAll("[.,)]+$", ""));
        String title = "Apple Music";
        final Matcher ld = JSON_LD.matcher(html);
        while (ld.find()) {
            try {
                final String name = str(new JSONObject(ld.group(1)), "name");
                if (!TextUtils.isEmpty(name)) {
                    title = name;
                    break;
                }
            } catch (JSONException ignore) {
                // another block
            }
        }
        final Matcher og = OG_IMAGE.matcher(html);
        final MusicHub.Playlist playlist = playlist(title, "Apple Music", og.find() ? Html.fromHtml(og.group(1)).toString() : null);
        final Matcher song = APPLE_SONG.matcher(html);
        while (song.find()) {
            add(playlist, unescape(song.group(1)), unescape(song.group(2)), 0, null);
        }
        return playlist;
    }

    private static MusicHub.Playlist youtube(String list) throws IOException {
        final String html = get("https://www.youtube.com/playlist?list=" + list + "&hl=ru");
        final Matcher name = YOUTUBE_NAME.matcher(html);
        final MusicHub.Playlist playlist = playlist(name.find() ? Html.fromHtml(name.group(1)).toString() : "YouTube", "YouTube", null);
        final Matcher video = YOUTUBE_TITLE.matcher(html);
        while (video.find()) {
            final String title = YOUTUBE_NOISE.matcher(unescape(video.group(1))).replaceAll("").trim();
            final String[] parts = SEPARATOR.split(title, 2);
            if (parts.length == 2) add(playlist, parts[0].trim(), parts[1].trim(), 0, null);
            else add(playlist, "", title, 0, null);
        }
        return playlist;
    }
}
