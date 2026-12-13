package org.telegram.messenger;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import android.os.Build;
import android.os.Parcelable;
import android.text.TextUtils;
import android.util.Base64;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.messenger.browser.Browser;
import org.telegram.tgnet.ConnectionsManager;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.ActionBar.AlertDialog;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.security.cert.Certificate;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.CopyOnWriteArrayList;

import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocketFactory;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

/**
 * TG Check: the paid access to the VPN and the proxy. The device has a random code; our server knows by it whether the device
 * has a key (trial, paid, free) and gives the links of the tunnel for it. A device that is not bound yet gets a short "login" key:
 * it reaches only Telegram, enough to sign in and to start the bot. Signed in, the app starts the bot with "d_<code>", and the
 * server binds the device to that profile. Payment is in the bot.
 * Everything here is on only when the build has TG_VPN_API; without it the tunnel works as before.
 * The server is reached directly and only with its own certificate (TG_VPN_PIN).
 */
public class TgVpnAccess {

    public interface Listener {
        void onVpnAccessChanged();
    }

    private static final String PREFS = "tgmusic_vpn";
    private static final String DEFAULT_BOT = "TgMusic_off_bot";
    private static final long REFRESH_EVERY = 5 * 60_000L;
    private static final long POLL_EVERY = 3_000L;
    private static final long LOGIN_RETRY = 60_000L;

    private static final Object NET = new Object();
    private static final Object WAKE = new Object();
    private static final CopyOnWriteArrayList<Listener> listeners = new CopyOnWriteArrayList<>();
    private static final HashSet<Integer> boundThisRun = new HashSet<>();

    private static volatile boolean started;
    private static volatile int version;
    private static volatile long pollUntil;
    private static volatile int watching;
    private static volatile long lastLoginAttempt;
    private static volatile boolean expiredShown;
    private static SSLSocketFactory socketFactory;

    public static boolean enabled() {
        return !TextUtils.isEmpty(BuildConfig.TG_VPN_API) && !TextUtils.isEmpty(BuildConfig.TG_VPN_PIN);
    }

    private static SharedPreferences prefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // ---- what is known about the device ----

    /** The phone (ANDROID_ID), only as a hash: a reinstall replaces its old place in the limit of the devices,
     *  two phones of the same model never do. Empty when the system gives none. */
    private static String machineId() {
        try {
            final String id = android.provider.Settings.Secure.getString(
                ApplicationLoader.applicationContext.getContentResolver(), android.provider.Settings.Secure.ANDROID_ID);
            if (id == null || id.isEmpty()) return "";
            final byte[] hash = java.security.MessageDigest.getInstance("SHA-256")
                .digest(("tgmusic-machine:" + id).getBytes("UTF-8"));
            final StringBuilder hex = new StringBuilder();
            for (int i = 0; i < 16; i++) hex.append(String.format(java.util.Locale.US, "%02x", hash[i]));
            return hex.toString();
        } catch (Throwable e) {
            return "";
        }
    }

    public static synchronized String deviceCode() {
        final SharedPreferences preferences = prefs();
        String code = preferences.getString("code", null);
        if (TextUtils.isEmpty(code)) {
            final byte[] bytes = new byte[32];
            new SecureRandom().nextBytes(bytes);
            code = Base64.encodeToString(bytes, Base64.URL_SAFE | Base64.NO_PADDING | Base64.NO_WRAP);
            preferences.edit().putString("code", code).commit();
        }
        return code;
    }

    /** none, login, trial, paid, exempt, expired, limit; empty until the server has answered once. */
    public static String state() {
        return prefs().getString("state", "");
    }

    /** The end of the key, unix seconds. */
    public static long until() {
        return prefs().getLong("until", 0);
    }

    public static String uuid() {
        return prefs().getString("uuid", "");
    }

    public static List<String> links() {
        final ArrayList<String> result = new ArrayList<>();
        try {
            final JSONArray array = new JSONArray(prefs().getString("links", "[]"));
            for (int a = 0; a < array.length(); a++) {
                final String link = array.optString(a);
                if (!TextUtils.isEmpty(link)) result.add(link);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return result;
    }

    public static String bot() {
        final String bot = prefs().getString("bot", "");
        return TextUtils.isEmpty(bot) ? DEFAULT_BOT : bot;
    }

    public static int price() {
        return prefs().getInt("price", 100);
    }

    /** Changes each time the key or the links change. */
    public static int version() {
        return version;
    }

    private static boolean isActive(String state) {
        return "trial".equals(state) || "paid".equals(state) || "exempt".equals(state);
    }

    /** The device has a key of its own (not the login one). */
    public static boolean hasDeviceKey() {
        return isActive(state()) && !TextUtils.isEmpty(uuid());
    }

    /**
     * The tunnel can run. Before the server has ever answered the build's link is used as it is.
     * A login key past its end still counts: the loop asks for a new one.
     */
    public static boolean hasKey() {
        if (!enabled()) return true;
        final String state = state();
        if (TextUtils.isEmpty(state)) return true;
        if (isActive(state) || "login".equals(state)) return !TextUtils.isEmpty(uuid());
        return false;
    }

    /** v3: the state of the subscription of the device: its own state, or, while it reaches Telegram with a login key
     *  (no access), the state of its profile ("expired"). */
    public static String accessState() {
        final String state = state();
        final String access = prefs().getString("access", "");
        if (!isActive(state) && !TextUtils.isEmpty(access)) return access;
        return state;
    }

    /** The server said there is no access: it has ended, or the device could not get a login key today. */
    public static boolean needsPayment() {
        if (!enabled()) return false;
        final String state = accessState();
        return "expired".equals(state) || "limit".equals(state);
    }

    private static boolean hasLoginKey() {
        return "login".equals(state()) && !TextUtils.isEmpty(uuid()) && until() * 1000L > System.currentTimeMillis() + 60_000L;
    }

    // ---- the server ----

    /** Asks for the state of the device. Network, call off the main thread. */
    public static boolean refresh() {
        if (!enabled()) return false;
        synchronized (NET) {
            final JSONObject answer = request("/v1/status");
            if (answer == null) return false;
            final String state = answer.optString("state", "");
            // a login key the server knows is kept; "none" alone does not take away a key that may still work
            if (isActive(state) || "expired".equals(state) || "login".equals(state)) apply(answer);
            else saveInfo(answer);
            return true;
        }
    }

    /** Makes sure the device has a key: its own, or else a login key. Network, call off the main thread. */
    public static boolean ensureKey() {
        if (!enabled()) return true;
        synchronized (NET) {
            final JSONObject answer = request("/v1/status");
            if (answer != null) {
                final String state = answer.optString("state", "");
                if (isActive(state) || "expired".equals(state)) {
                    apply(answer);
                } else {
                    // not bound: a login key, a new one when the old is ending
                    saveInfo(answer);
                    if ("login".equals(state) && hasLoginKey()) {
                        apply(answer);
                    } else if (System.currentTimeMillis() - lastLoginAttempt > LOGIN_RETRY) {
                        lastLoginAttempt = System.currentTimeMillis();
                        final JSONObject login = request("/v1/login");
                        if (login != null) apply(login);
                    }
                }
            }
        }
        return hasKey();
    }

    private static void saveInfo(JSONObject answer) {
        final SharedPreferences.Editor editor = prefs().edit();
        if (!TextUtils.isEmpty(answer.optString("bot"))) editor.putString("bot", answer.optString("bot"));
        if (answer.optInt("price", 0) > 0) editor.putInt("price", answer.optInt("price"));
        editor.commit();
    }

    private static void apply(JSONObject answer) {
        final String state = answer.optString("state", "");
        final SharedPreferences preferences = prefs();
        final String oldState = preferences.getString("state", "");
        final long oldUntil = preferences.getLong("until", 0);
        final String oldUuid = preferences.getString("uuid", "");
        final String oldLinks = preferences.getString("links", "[]");

        String uuid = oldUuid;
        String links = oldLinks;
        long until = oldUntil;
        final String newUuid = answer.optString("uuid", "");
        final JSONArray newLinks = answer.optJSONArray("links");
        if (isActive(state) || "login".equals(state)) {
            if (!TextUtils.isEmpty(newUuid)) {
                uuid = newUuid;
                links = newLinks != null ? newLinks.toString() : "[]";
            } else if (!state.equals(oldState)) {
                // the state changed but no key came with it: the old key is of another kind
                uuid = "";
                links = "[]";
            }
            if (answer.has("until")) until = answer.optLong("until");
        } else {
            uuid = "";
            links = "[]";
            until = 0;
        }

        final SharedPreferences.Editor editor = preferences.edit();
        editor.putString("state", state).putLong("until", until).putString("uuid", uuid).putString("links", links);
        editor.putBoolean("unbound", answer.optBoolean("unbound", false)); // unbound by its owner in the bot
        editor.putString("access", isActive(state) ? "" : answer.optString("access", "")); // v3, see accessState()
        editor.putLong("access_until", answer.optLong("access_until", 0));
        if (answer.has("linked")) proveAccounts(answer.optJSONArray("linked"));
        editor.putLong("owner", answer.optLong("user", 0)); // the account that pays for this device (0: none, < 0: the device alone)
        if (answer.has("port")) editor.putInt("port", answer.optInt("port"));
        editor.commit();
        saveInfo(answer);

        final boolean keyChanged = !uuid.equals(oldUuid) || !links.equals(oldLinks);
        if (keyChanged) {
            version++;
            BuiltInTunnel.onKeyChanged();
        }
        if (keyChanged || !state.equals(oldState) || until != oldUntil || answer.has("access")) {
            notifyChanged();
        }
    }

    // Our server only: its certificate is self-signed, so the one and only certificate trusted is the one with the pin.
    private static JSONObject request(String path) {
        return request(path, null);
    }

    private static volatile int lastStatus;

    private static JSONObject request(String path, JSONObject extra) {
        HttpsURLConnection connection = null;
        lastStatus = 0;
        try {
            connection = (HttpsURLConnection) new URL("https://" + BuildConfig.TG_VPN_API.trim() + path).openConnection(Proxy.NO_PROXY);
            connection.setSSLSocketFactory(pinnedFactory());
            connection.setHostnameVerifier(PINNED_HOST);
            connection.setConnectTimeout(8000);
            connection.setReadTimeout(10000);
            connection.setUseCaches(false);
            connection.setRequestMethod("POST");
            connection.setDoOutput(true);
            connection.setRequestProperty("Content-Type", "application/json");
            // what the device is, for the list of the devices in the bot
            final String model = (android.os.Build.MODEL != null && android.os.Build.MANUFACTURER != null
                && !android.os.Build.MODEL.toLowerCase().startsWith(android.os.Build.MANUFACTURER.toLowerCase()))
                ? android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL : android.os.Build.MODEL;
            final byte[] body = new JSONObject()
                .put("code", deviceCode())
                .put("platform", "Android " + android.os.Build.VERSION.RELEASE)
                .put("name", model != null ? model : "")
                .put("app", "TGMusic Android " + BuildConfig.BUILD_VERSION_STRING)
                .put("machine", machineId())
                .put("v", 2) // v3: the subscription on the devices, see the server
                .put("accounts", accountIds()) // the cast: the devices of these accounts, each shown by a start of the bot
                .toString().getBytes("UTF-8");
            byte[] sent = body;
            if (extra != null) {
                final JSONObject merged = new JSONObject(new String(body, "UTF-8"));
                for (java.util.Iterator<String> keys = extra.keys(); keys.hasNext(); ) {
                    final String key = keys.next();
                    merged.put(key, extra.get(key));
                }
                sent = merged.toString().getBytes("UTF-8");
            }
            try (OutputStream out = connection.getOutputStream()) {
                out.write(sent);
            }
            final int code = connection.getResponseCode();
            lastStatus = code;
            if (code == 429 && extra == null) {
                return new JSONObject().put("state", "limit");
            }
            if (extra != null && code != HttpURLConnection.HTTP_OK) {
                // the invite and the join tell why in the body
                try (InputStream in = connection.getErrorStream()) {
                    final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                    final byte[] buffer = new byte[4096];
                    int read;
                    while (in != null && (read = in.read(buffer)) > 0) bytes.write(buffer, 0, read);
                    return bytes.size() > 0 ? new JSONObject(bytes.toString("UTF-8")) : new JSONObject().put("error", "http" + code);
                } catch (Exception e) {
                    return new JSONObject().put("error", "http" + code);
                }
            }
            if (code != HttpURLConnection.HTTP_OK) {
                FileLog.d("vpn access: " + path + " answered " + code);
                return null;
            }
            try (InputStream in = connection.getInputStream()) {
                final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                final byte[] buffer = new byte[4096];
                int read;
                while ((read = in.read(buffer)) > 0) bytes.write(buffer, 0, read);
                return new JSONObject(bytes.toString("UTF-8"));
            }
        } catch (Exception e) {
            FileLog.d("vpn access: " + path + " failed: " + e);
            return null;
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    /** TGMusic cast relay: a POST with the code of this device; null when the server did not answer. "_status" holds the HTTP code. */
    /** v2.0: why the last request of the relay failed (for the journal). */
    public static volatile String castError = "";

    // v2.0: the server is not always reached directly (a mobile network cuts it off): then through the tunnel of the app;
    // the way that worked last goes first.
    private static volatile boolean castViaTunnel;

    public static JSONObject castPost(String path, JSONObject body, int readTimeoutMs) {
        if (!enabled()) return null;
        final Proxy socks = BuiltInTunnel.socksIfListening();
        final boolean tunnelFirst = castViaTunnel && socks != null;
        JSONObject answer = castPostVia(tunnelFirst ? socks : Proxy.NO_PROXY, path, body, readTimeoutMs, !tunnelFirst ? 8000 : 6000);
        if (answer == null && socks != null) {
            final String firstError = castError;
            answer = castPostVia(tunnelFirst ? Proxy.NO_PROXY : socks, path, body, readTimeoutMs, 6000);
            if (answer != null) {
                castViaTunnel = !tunnelFirst;
            } else {
                castError = firstError + " / " + castError;
            }
        }
        return answer;
    }

    /** v3.1: a TLS socket to our server for the WebSocket of the cast: the way that worked last goes first (directly
     *  or through the tunnel of the app); the certificate is checked against the pin. Null when neither way works. */
    public static javax.net.ssl.SSLSocket castSocket() {
        if (!enabled()) return null;
        final Proxy socks = BuiltInTunnel.socksIfListening();
        final boolean tunnelFirst = castViaTunnel && socks != null;
        javax.net.ssl.SSLSocket socket = castSocketVia(tunnelFirst ? socks : Proxy.NO_PROXY, !tunnelFirst ? 8000 : 6000);
        if (socket == null && socks != null) {
            socket = castSocketVia(tunnelFirst ? Proxy.NO_PROXY : socks, 6000);
            if (socket != null) castViaTunnel = !tunnelFirst;
        }
        return socket;
    }

    /** v3.1: "host:port" of the server of the API. */
    public static String castHost() {
        final String api = BuildConfig.TG_VPN_API.trim();
        final int colon = api.lastIndexOf(':');
        return colon > 0 ? api.substring(0, colon) : api;
    }

    private static int castPort() {
        final String api = BuildConfig.TG_VPN_API.trim();
        final int colon = api.lastIndexOf(':');
        try {
            return colon > 0 ? Integer.parseInt(api.substring(colon + 1)) : 443;
        } catch (Exception e) {
            return 443;
        }
    }

    private static javax.net.ssl.SSLSocket castSocketVia(Proxy proxy, int connectTimeoutMs) {
        java.net.Socket raw = null;
        try {
            raw = new java.net.Socket(proxy);
            raw.connect(proxy == Proxy.NO_PROXY
                    ? new java.net.InetSocketAddress(castHost(), castPort())
                    : java.net.InetSocketAddress.createUnresolved(castHost(), castPort()), connectTimeoutMs);
            raw.setTcpNoDelay(true);
            raw.setKeepAlive(true);
            final javax.net.ssl.SSLSocket socket = (javax.net.ssl.SSLSocket) pinnedFactory().createSocket(raw, castHost(), castPort(), true);
            socket.setSoTimeout(connectTimeoutMs);
            socket.startHandshake();
            if (!PINNED_HOST.verify(castHost(), socket.getSession())) {
                socket.close();
                castError = "pin";
                return null;
            }
            return socket;
        } catch (Exception e) {
            castError = e.getClass().getSimpleName() + ": " + e.getMessage();
            try {
                if (raw != null) raw.close();
            } catch (Exception ignore) {
            }
            return null;
        }
    }

    private static JSONObject castPostVia(Proxy proxy, String path, JSONObject body, int readTimeoutMs, int connectTimeoutMs) {
        HttpsURLConnection connection = null;
        try {
            connection = (HttpsURLConnection) new URL("https://" + BuildConfig.TG_VPN_API.trim() + path).openConnection(proxy);
            connection.setSSLSocketFactory(pinnedFactory());
            connection.setHostnameVerifier(PINNED_HOST);
            connection.setConnectTimeout(connectTimeoutMs);
            connection.setReadTimeout(readTimeoutMs);
            connection.setUseCaches(false);
            connection.setRequestMethod("POST");
            connection.setDoOutput(true);
            connection.setRequestProperty("Content-Type", "application/json");
            body.put("code", deviceCode());
            try (OutputStream out = connection.getOutputStream()) {
                out.write(body.toString().getBytes("UTF-8"));
            }
            final int code = connection.getResponseCode();
            final InputStream in = code < 400 ? connection.getInputStream() : connection.getErrorStream();
            final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            if (in != null) {
                try (InputStream stream = in) {
                    final byte[] buffer = new byte[8192];
                    int read;
                    while ((read = stream.read(buffer)) > 0) bytes.write(buffer, 0, read);
                }
            }
            JSONObject answer;
            try {
                answer = new JSONObject(bytes.toString("UTF-8"));
            } catch (Exception e) {
                answer = new JSONObject();
            }
            answer.put("_status", code);
            return answer; // the connection is not closed: the next command goes over it, without a new TLS handshake
        } catch (Exception e) {
            if (connection != null) connection.disconnect();
            castError = e.getClass().getSimpleName() + ": " + e.getMessage();
            return null;
        }
    }

    private static boolean matchesPin(Certificate certificate) {
        try {
            final byte[] hash = MessageDigest.getInstance("SHA-256").digest(certificate.getEncoded());
            final StringBuilder hex = new StringBuilder();
            for (byte b : hash) hex.append(String.format(Locale.US, "%02x", b & 0xff));
            return hex.toString().equalsIgnoreCase(BuildConfig.TG_VPN_PIN.trim());
        } catch (Exception e) {
            return false;
        }
    }

    // the name in the certificate means nothing here: the certificate itself was checked against the pin
    private static final HostnameVerifier PINNED_HOST = (host, session) -> {
        try {
            final Certificate[] chain = session.getPeerCertificates();
            return chain != null && chain.length > 0 && matchesPin(chain[0]);
        } catch (Exception e) {
            return false;
        }
    };

    private static synchronized SSLSocketFactory pinnedFactory() throws Exception {
        if (socketFactory == null) {
            final X509TrustManager trust = new X509TrustManager() {
                @Override
                public void checkClientTrusted(X509Certificate[] chain, String authType) throws CertificateException {
                    throw new CertificateException("no client certificates here");
                }

                @Override
                public void checkServerTrusted(X509Certificate[] chain, String authType) throws CertificateException {
                    if (chain == null || chain.length == 0 || !matchesPin(chain[0])) {
                        throw new CertificateException("not the certificate of our server");
                    }
                }

                @Override
                public X509Certificate[] getAcceptedIssuers() {
                    return new X509Certificate[0];
                }
            };
            final SSLContext context = SSLContext.getInstance("TLS");
            context.init(null, new TrustManager[]{trust}, new SecureRandom());
            socketFactory = context.getSocketFactory();
        }
        return socketFactory;
    }

    // ---- while the app runs ----

    /** Starts the periodic check. Called with the tunnel at the start of the app. */
    public static void start() {
        if (!enabled() || started) return;
        started = true;
        final Thread thread = new Thread(TgVpnAccess::loop, "TgVpnAccess");
        thread.setDaemon(true);
        thread.start();
    }

    private static void loop() {
        boolean first = true;
        while (true) {
            try {
                ensureKey();
                if (first) {
                    first = false;
                    AndroidUtilities.runOnUIThread(() -> {
                        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) archiveBot(a);
                    });
                }
                final long now = System.currentTimeMillis();
                long wait = REFRESH_EVERY;
                if ("login".equals(state())) {
                    // a new login key a bit before the old one ends
                    wait = Math.max(10_000L, Math.min(wait, until() * 1000L - now - 120_000L));
                }
                if ((watching > 0 || now < pollUntil) && !hasDeviceKey()) {
                    wait = POLL_EVERY;
                }
                synchronized (WAKE) {
                    WAKE.wait(wait);
                }
            } catch (InterruptedException e) {
                return;
            } catch (Exception e) {
                FileLog.e(e);
                try {
                    Thread.sleep(10_000);
                } catch (InterruptedException e2) {
                    return;
                }
            }
        }
    }

    private static void wake() {
        synchronized (WAKE) {
            WAKE.notifyAll();
        }
    }

    /** Checks every few seconds for a while: after the bot was started. */
    public static void pollFor(long millis) {
        if (!enabled()) return;
        pollUntil = Math.max(pollUntil, System.currentTimeMillis() + millis);
        wake();
    }

    /** Checks every few seconds while a screen that waits for the payment is shown. */
    public static void setWatching(boolean value) {
        if (!enabled()) return;
        watching = Math.max(0, watching + (value ? 1 : -1));
        if (value) wake();
    }

    public static void addListener(Listener listener) {
        if (!listeners.contains(listener)) listeners.add(listener);
    }

    public static void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    private static void notifyChanged() {
        AndroidUtilities.runOnUIThread(() -> {
            for (Listener listener : listeners) listener.onVpnAccessChanged();
            // the connection badge and the list of proxies follow this
            NotificationCenter.getGlobalInstance().postNotificationName(NotificationCenter.proxySettingsChanged);
        });
    }

    // ---- binding the device to the profile ----

    /** v3: the device is known to the server by itself (no start of the bot): a sign-in only puts the bot away. */
    public static void startBotBinding(int account) {
        archiveBot(account);
    }

    /** The bot of the access is not a chat to look at: its chat goes to the archive, once per run and account. */
    public static void archiveBot(int account) {
        if (!enabled() || account < 0 || account >= UserConfig.MAX_ACCOUNT_COUNT) return;
        if (!UserConfig.getInstance(account).isClientActivated()) return;
        synchronized (boundThisRun) {
            if (!boundThisRun.add(account)) return;
        }
        final TLRPC.TL_contacts_resolveUsername resolve = new TLRPC.TL_contacts_resolveUsername();
        resolve.username = bot();
        ConnectionsManager.getInstance(account).sendRequest(resolve, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.TL_contacts_resolvedPeer)) {
                forget(account);
                return;
            }
            final TLRPC.TL_contacts_resolvedPeer resolved = (TLRPC.TL_contacts_resolvedPeer) response;
            final MessagesController messages = MessagesController.getInstance(account);
            messages.putUsers(resolved.users, false);
            if (resolved.peer == null || resolved.peer.user_id == 0) return;
            archiveBotDialog(account, resolved.peer.user_id, 0);
        }));
    }

    // The dialogs come a moment after the start: the chat of the bot is looked for a few times.
    private static void archiveBotDialog(int account, long botId, int attempt) {
        final MessagesController messages = MessagesController.getInstance(account);
        final TLRPC.Dialog dialog = messages.dialogs_dict.get(botId);
        if (dialog != null) {
            if (dialog.folder_id != 1) messages.addDialogToFolder(botId, 1, -1, 0);
            return;
        }
        if (attempt < 6) AndroidUtilities.runOnUIThread(() -> archiveBotDialog(account, botId, attempt + 1), 5000);
    }

    /** The old binding by a start of the bot (the server before v3). Not used. */
    private static void startBotBindingOld(int account) {
        if (!enabled() || account < 0 || account >= UserConfig.MAX_ACCOUNT_COUNT) return;
        if (!UserConfig.getInstance(account).isClientActivated()) return;
        // a key of its own, or bound and only not paid
        if (hasDeviceKey() || "expired".equals(state())) return;
        // unbound by its owner in the bot: it is not bound again by itself
        if (prefs().getBoolean("unbound", false)) return;
        synchronized (boundThisRun) {
            if (!boundThisRun.add(account)) return;
        }
        final TLRPC.TL_contacts_resolveUsername resolve = new TLRPC.TL_contacts_resolveUsername();
        resolve.username = bot();
        ConnectionsManager.getInstance(account).sendRequest(resolve, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.TL_contacts_resolvedPeer)) {
                FileLog.d("vpn access: no bot " + (error != null ? error.text : ""));
                forget(account);
                return;
            }
            final TLRPC.TL_contacts_resolvedPeer resolved = (TLRPC.TL_contacts_resolvedPeer) response;
            final MessagesController messages = MessagesController.getInstance(account);
            messages.putUsers(resolved.users, false);
            messages.putChats(resolved.chats, false);
            TLRPC.User user = null;
            for (TLRPC.User candidate : resolved.users) {
                if (resolved.peer != null && candidate.id == resolved.peer.user_id) user = candidate;
            }
            if (user == null) {
                forget(account);
                return;
            }
            final TLRPC.TL_messages_startBot start = new TLRPC.TL_messages_startBot();
            start.bot = messages.getInputUser(user);
            start.peer = MessagesController.getInputPeer(user);
            start.random_id = Utilities.random.nextLong();
            start.start_param = "d_" + deviceCode();
            ConnectionsManager.getInstance(account).sendRequest(start, (response2, error2) -> {
                if (response2 instanceof TLRPC.Updates) {
                    messages.processUpdates((TLRPC.Updates) response2, false);
                }
                if (error2 != null) {
                    FileLog.d("vpn access: start bot " + error2.text);
                    forget(account);
                    return;
                }
                // the server binds the device as the bot gets the start: the key comes within a minute or so
                pollFor(90_000L);
            });
        }));
    }

    private static long castLinkAt;

    /**
     * v2.0: the relay of the cast does not know this device (it was never bound, or the VPN binding is gone: a new code
     * after a reinstall, the limit of devices, unbound in the bot). The cast is apart from the VPN: the bot is started
     * with "c_" + the code, the server notes the device for the cast of this profile only and deletes the start.
     */
    public static void startCastLink(int account) {
        if (!enabled() || account < 0 || account >= UserConfig.MAX_ACCOUNT_COUNT) return;
        if (!UserConfig.getInstance(account).isClientActivated()) return;
        final long now = android.os.SystemClock.elapsedRealtime();
        if (castLinkAt != 0 && now - castLinkAt < 10 * 60_000L) return;
        castLinkAt = now;
        final TLRPC.TL_contacts_resolveUsername resolve = new TLRPC.TL_contacts_resolveUsername();
        resolve.username = bot();
        ConnectionsManager.getInstance(account).sendRequest(resolve, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.TL_contacts_resolvedPeer)) {
                castLinkAt = 0;
                return;
            }
            final TLRPC.TL_contacts_resolvedPeer resolved = (TLRPC.TL_contacts_resolvedPeer) response;
            final MessagesController messages = MessagesController.getInstance(account);
            messages.putUsers(resolved.users, false);
            messages.putChats(resolved.chats, false);
            TLRPC.User user = null;
            for (TLRPC.User candidate : resolved.users) {
                if (resolved.peer != null && candidate.id == resolved.peer.user_id) user = candidate;
            }
            if (user == null) {
                castLinkAt = 0;
                return;
            }
            final TLRPC.TL_messages_startBot start = new TLRPC.TL_messages_startBot();
            start.bot = messages.getInputUser(user);
            start.peer = MessagesController.getInputPeer(user);
            start.random_id = Utilities.random.nextLong();
            start.start_param = "c_" + deviceCode();
            ConnectionsManager.getInstance(account).sendRequest(start, (response2, error2) -> {
                if (response2 instanceof TLRPC.Updates) {
                    messages.processUpdates((TLRPC.Updates) response2, false);
                }
                if (error2 != null) castLinkAt = 0;
            });
        }));
    }

    private static void forget(int account) {
        synchronized (boundThisRun) {
            boundThisRun.remove(account);
        }
    }

    // ---- texts and dialogs ----

    // TG Check: the texts in the language of Telegram, see TgLang; %1, %2 are the values
    private static String t(String ru, Object... args) {
        return TgLang.tr(ru, args);
    }

    private static String stars() {
        return price() + " ⭐";
    }

    private static String date(long unix) {
        return new SimpleDateFormat("dd.MM.yyyy", Locale.US).format(new Date(unix * 1000L));
    }

    /** One line about the access, for the screens that show the connection. Null when there is nothing to say. */
    public static String statusText() {
        if (!enabled()) return null;
        final String state = accessState();
        final long left = until() * 1000L - System.currentTimeMillis();
        switch (state) {
            case "trial": {
                final long hours = Math.max(0, (left + 3_599_999L) / 3_600_000L);
                if (hours < 1) return t("VPN и прокси: пробный период, осталось меньше часа");
                if (hours >= 48) {
                    final long days = hours / 24;
                    return t("VPN и прокси: пробный период, осталось %1", t("%1 дн.", days));
                }
                return t("VPN и прокси: пробный период, осталось %1", t("%1 ч", hours));
            }
            case "paid":
                return t("VPN и прокси оплачены · следующая оплата %1", date(until()));
            case "exempt":
                return t("VPN и прокси: бесплатно");
            case "expired":
            case "limit":
                return t("VPN и прокси не оплачены");
            case "login":
            case "none":
                return t("VPN и прокси: подключение…");
            default:
                return null;
        }
    }

    /** The title of the row of the access in the proxy settings. */
    public static String statusTitle() {
        return t("VPN и прокси");
    }

    /** The state in a few words, for the value of that row. Null when there is nothing to say. */
    public static String statusShort() {
        if (!enabled()) return null;
        final long left = until() * 1000L - System.currentTimeMillis();
        switch (accessState()) {
            case "trial": {
                final long hours = Math.max(0, (left + 3_599_999L) / 3_600_000L);
                if (hours < 1) return t("пробный, < 1 ч");
                return t("пробный, %1 ч", hours);
            }
            case "paid":
                return t("до %1", date(until()));
            case "exempt":
                return t("бесплатно");
            case "expired":
            case "limit":
                return t("не оплачены");
            case "login":
            case "none":
                return t("подключение…");
            default:
                return null;
        }
    }

    /** v3: the payment is for this device, whoever pays (its code goes with it). */
    private static String payUrl() {
        return payUrl(false);
    }

    /** q_: the user already agreed here to move the device from the subscription of another account (the bot asks no more). */
    private static String payUrl(boolean confirmed) {
        return "https://t.me/" + bot() + "?start=" + (confirmed ? "q_" : "p_") + deviceCode();
    }

    /** The Telegram account signed in here (0: none): the server groups the cast of devices without a subscription by it. */
    public static long accountId() {
        try {
            final UserConfig config = UserConfig.getInstance(UserConfig.selectedAccount);
            return config.isClientActivated() ? config.getClientUserId() : 0;
        } catch (Exception e) {
            return 0;
        }
    }

    /** Every Telegram account signed in here: the cast reaches the devices of them all, until signed out. */
    public static org.json.JSONArray accountIds() {
        final org.json.JSONArray result = new org.json.JSONArray();
        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            try {
                final UserConfig config = UserConfig.getInstance(a);
                if (config.isClientActivated() && config.getClientUserId() > 0) result.put(config.getClientUserId());
            } catch (Exception ignore) {
            }
        }
        return result;
    }

    // The proof that an account is signed in here: a start of the bot with the code of this device, from that very account
    // (no one else can send it). The server believes the account only if this device also says it is signed in to it.
    // Quiet: the bot answers nothing and takes the start away, its chat stays in the archive. Once per account and device.
    private static final long PROOF_RETRY_MS = 30 * 60_000L;
    private static final java.util.HashMap<Long, Long> proofAsked = new java.util.HashMap<>();

    private static void proveAccounts(JSONArray linked) {
        final HashSet<Long> known = new HashSet<>();
        for (int i = 0; linked != null && i < linked.length(); i++) known.add(linked.optLong(i));
        AndroidUtilities.runOnUIThread(() -> {
            for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
                final UserConfig config = UserConfig.getInstance(a);
                if (!config.isClientActivated() || config.getClientUserId() <= 0) continue;
                final long id = config.getClientUserId();
                if (known.contains(id)) continue;
                synchronized (proofAsked) {
                    final Long asked = proofAsked.get(id);
                    if (asked != null && System.currentTimeMillis() - asked < PROOF_RETRY_MS) continue;
                    proofAsked.put(id, System.currentTimeMillis());
                }
                proveAccount(a);
            }
        });
    }

    private static void proveAccount(int account) {
        final TLRPC.TL_contacts_resolveUsername resolve = new TLRPC.TL_contacts_resolveUsername();
        resolve.username = bot();
        ConnectionsManager.getInstance(account).sendRequest(resolve, (response, error) -> AndroidUtilities.runOnUIThread(() -> {
            if (!(response instanceof TLRPC.TL_contacts_resolvedPeer)) return;
            final TLRPC.TL_contacts_resolvedPeer resolved = (TLRPC.TL_contacts_resolvedPeer) response;
            final MessagesController messages = MessagesController.getInstance(account);
            messages.putUsers(resolved.users, false);
            TLRPC.User user = null;
            for (TLRPC.User candidate : resolved.users) {
                if (resolved.peer != null && candidate.id == resolved.peer.user_id) user = candidate;
            }
            if (user == null) return;
            final long botId = user.id;
            final TLRPC.TL_messages_startBot start = new TLRPC.TL_messages_startBot();
            start.bot = messages.getInputUser(user);
            start.peer = MessagesController.getInputPeer(user);
            start.random_id = Utilities.random.nextLong();
            start.start_param = "l_" + deviceCode();
            ConnectionsManager.getInstance(account).sendRequest(start, (response2, error2) -> {
                if (response2 instanceof TLRPC.Updates) {
                    messages.processUpdates((TLRPC.Updates) response2, false);
                }
                AndroidUtilities.runOnUIThread(() -> {
                    archiveBotDialog(account, botId, 0);
                    pollFor(10_000);
                });
            });
        }));
    }

    /** The subscription of this device is paid from another Telegram account than the one signed in here. */
    public static boolean ownedByOther() {
        if (!enabled() || !paidAccess()) return false;
        final UserConfig config = UserConfig.getInstance(UserConfig.selectedAccount);
        if (!config.isClientActivated()) return false;
        final long owner = prefs().getLong("owner", 0);
        return owner > 0 && owner != config.getClientUserId();
    }

    /** Before paying from this account for a device of another account's subscription. */
    private static void showOwnerWarning(Activity activity) {
        try {
            new AlertDialog.Builder(activity)
                .setTitle(t("VPN и прокси"))
                .setMessage(t("Подписка этого устройства оплачена с другого аккаунта Telegram. Её можно продлить и отсюда: устройство останется в ней.") + "\n\n"
                    + t("Если продолжить с этого аккаунта, устройство перейдёт в его подписку, а прежняя останется без него."))
                .setPositiveButton(t("Продолжить с этого аккаунта"), (dialog, which) -> {
                    pollFor(10 * 60_000L);
                    Browser.openUrl(activity, payUrl(true));
                })
                // or this account renews that subscription (a single payment): the device stays in it
                .setNeutralButton(t("Продлить ту подписку"), (dialog, which) -> {
                    pollFor(10 * 60_000L);
                    Browser.openUrl(activity, "https://t.me/" + bot() + "?start=e_" + deviceCode());
                })
                .setNegativeButton(LocaleController.getString(R.string.Cancel), null)
                .show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    public static boolean isAccessBot(String username) {
        return enabled() && username != null && username.equalsIgnoreCase(bot());
    }

    private static boolean paidAccess() {
        final String state = accessState();
        return "paid".equals(state) || "exempt".equals(state);
    }

    /** v3: the menu of the row of the access: pay, invite another device, the bot. */
    public static void showAccessMenu(Activity activity) {
        if (!enabled() || activity == null || activity.isFinishing()) return;
        final ArrayList<CharSequence> items = new ArrayList<>();
        final ArrayList<Runnable> actions = new ArrayList<>();
        if (!paidAccess()) {
            items.add(t("Оплатить VPN"));
            actions.add(() -> {
                pollFor(10 * 60_000L);
                if (UserConfig.getInstance(UserConfig.selectedAccount).isClientActivated()) openPayInApp(activity);
                else openPayOutside(activity);
            });
        } else {
            items.add(t("Пригласить устройство"));
            actions.add(() -> createInvite(activity));
        }
        items.add(t("Открыть бота"));
        actions.add(() -> openBot(activity));
        try {
            new AlertDialog.Builder(activity)
                .setTitle(t("VPN и прокси"))
                .setItems(items.toArray(new CharSequence[0]), (dialog, which) -> actions.get(which).run())
                .show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    /** v3: a link for another device to join the subscription of this one (a day, once). */
    public static void createInvite(Activity activity) {
        if (!enabled() || activity == null) return;
        Utilities.globalQueue.postRunnable(() -> {
            JSONObject answer;
            synchronized (NET) {
                answer = request("/v1/invite", new JSONObject());
            }
            final JSONObject result = answer;
            AndroidUtilities.runOnUIThread(() -> {
                if (activity.isFinishing()) return;
                final String link = result != null ? result.optString("link", "") : "";
                if (TextUtils.isEmpty(link)) {
                    final String error = result != null ? result.optString("error", "") : "";
                    final String text = "unpaid".equals(error) ? t("Пригласить устройство можно только из оплаченной подписки.")
                        : "limit".equals(error) ? t("В подписке уже %1 устройства. Отвяжите одно в боте, чтобы добавить новое.", 3)
                        : t("Не удалось связаться с сервером, попробуйте позже.");
                    showMessage(activity, text);
                    return;
                }
                try {
                    new AlertDialog.Builder(activity)
                        .setTitle(t("Пригласить устройство"))
                        .setMessage(t("Откройте эту ссылку в TGMusic на устройстве, которое нужно подключить. Ссылка работает сутки и один раз.") + "\n\n" + link)
                        .setPositiveButton(t("Поделиться"), (dialog, which) -> {
                            try {
                                final Intent share = new Intent(Intent.ACTION_SEND);
                                share.setType("text/plain");
                                share.putExtra(Intent.EXTRA_TEXT, link);
                                activity.startActivity(Intent.createChooser(share, t("Пригласить устройство")));
                            } catch (Exception e) {
                                FileLog.e(e);
                            }
                        })
                        .setNeutralButton(t("Копировать"), (dialog, which) -> AndroidUtilities.addToClipboard(link))
                        .setNegativeButton(t("Закрыть"), null)
                        .show();
                } catch (Exception e) {
                    FileLog.e(e);
                }
            });
        });
    }

    /** v3: an invite opened in this app: this device joins that subscription (asked first). */
    public static void joinInvite(Activity activity, String token) {
        if (!enabled() || activity == null || activity.isFinishing() || TextUtils.isEmpty(token)) return;
        try {
            new AlertDialog.Builder(activity)
                .setTitle(t("VPN и прокси"))
                .setMessage(t("Подключить это устройство к подписке по приглашению?"))
                .setPositiveButton(t("Подключить"), (dialog, which) -> Utilities.globalQueue.postRunnable(() -> {
                    JSONObject answer;
                    synchronized (NET) {
                        answer = request("/v1/join", new JSONObjectOf("token", token).get());
                        if (answer != null && lastStatus == HttpURLConnection.HTTP_OK) apply(answer);
                    }
                    final JSONObject result = answer;
                    final int status = lastStatus;
                    AndroidUtilities.runOnUIThread(() -> {
                        final String error = result != null ? result.optString("error", "") : "";
                        final String text = status == HttpURLConnection.HTTP_OK ? t("Устройство подключено к подписке.")
                            : "invite".equals(error) ? t("Приглашение недействительно: оно уже использовано или прошли сутки.")
                            : "limit".equals(error) ? t("В подписке уже %1 устройства. Пусть владелец отвяжет одно в боте.", 3)
                            : "last".equals(error) ? t("Это устройство — последнее в своей оплаченной подписке, перенести его нельзя.")
                            : t("Не удалось связаться с сервером, попробуйте позже.");
                        showMessage(activity, text);
                    });
                }))
                .setNegativeButton(t("Отмена"), null)
                .show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private static final class JSONObjectOf {
        private final JSONObject object = new JSONObject();

        JSONObjectOf(String key, String value) {
            try {
                object.put(key, value);
            } catch (Exception ignore) {
            }
        }

        JSONObject get() {
            return object;
        }
    }

    private static void showMessage(Activity activity, String text) {
        if (activity == null || activity.isFinishing()) return;
        try {
            new AlertDialog.Builder(activity).setTitle(t("VPN и прокси")).setMessage(text).setPositiveButton(t("Закрыть"), null).show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    /** Opens the payment in the bot inside the app: Telegram handles its own links. */
    /** The bot of the access: in the app when an account is signed in, else outside it. */
    public static void openBot(Context context) {
        if (context == null) return;
        if (UserConfig.getInstance(UserConfig.selectedAccount).isClientActivated()) {
            Browser.openUrl(context, "https://t.me/" + bot());
        } else {
            try {
                final Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse("https://t.me/" + bot()));
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(intent);
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
    }

    public static void openPayInApp(Context context) {
        if (context == null) return;
        if (context instanceof Activity && ownedByOther()) {
            showOwnerWarning((Activity) context);
            return;
        }
        pollFor(10 * 60_000L);
        Browser.openUrl(context, payUrl());
    }

    /** Opens the payment outside the app (another Telegram or a browser): this one is not signed in. */
    public static void openPayOutside(Context context) {
        if (context == null) return;
        try {
            final Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(payUrl()));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            // this app takes t.me links itself: it is left out of the choice
            final ArrayList<ComponentName> own = new ArrayList<>();
            final List<ResolveInfo> handlers = context.getPackageManager().queryIntentActivities(intent, PackageManager.MATCH_DEFAULT_ONLY);
            for (ResolveInfo info : handlers) {
                if (info.activityInfo != null && context.getPackageName().equals(info.activityInfo.packageName)) {
                    own.add(new ComponentName(info.activityInfo.packageName, info.activityInfo.name));
                }
            }
            final Intent chooser = Intent.createChooser(intent, t("Оплатить VPN"));
            if (Build.VERSION.SDK_INT >= 24 && !own.isEmpty()) {
                chooser.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS, own.toArray(new Parcelable[0]));
            }
            chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(chooser);
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    public static String payButtonText() {
        return t("Оплатить VPN");
    }

    public static String payNoteText() {
        return "limit".equals(state())
            ? t("Ключ для входа на сегодня закончился. Оплатите VPN в боте — %1 в месяц, до 3 устройств. TGMusic подключится сам после оплаты.", stars())
            : t("Доступ к VPN и прокси закончился. Оплатите его в боте — %1 в месяц, до 3 устройств. TGMusic подключится сам после оплаты.", stars());
    }

    /** The dialog with the payment, signed in. */
    public static void showPayDialog(Activity activity) {
        if (!enabled() || activity == null || activity.isFinishing()) return;
        if (ownedByOther()) {
            showOwnerWarning(activity);
            return;
        }
        final String state = accessState();
        final String text;
        if ("trial".equals(state)) {
            text = t("Пробный период VPN и прокси заканчивается %1. Дальше — %2 в месяц, до 3 устройств.", date(until()), stars());
        } else if ("paid".equals(state)) {
            text = t("Оплаченный доступ к VPN и прокси заканчивается %1. Продлите его, чтобы соединение не прервалось.", date(until()));
        } else if (needsPayment()) {
            text = t("Доступ к VPN и прокси закончился. Оплатите его в боте — %1 в месяц, до 3 устройств.", stars());
        } else {
            return;
        }
        try {
            new AlertDialog.Builder(activity)
                .setTitle(t("VPN и прокси"))
                .setMessage(text)
                .setPositiveButton(t("Оплатить"), (dialog, which) -> {
                    // signed in, Telegram opens the bot itself; on the login screen it can only be opened outside
                    if (UserConfig.getInstance(UserConfig.selectedAccount).isClientActivated()) openPayInApp(activity);
                    else openPayOutside(activity);
                })
                .setNegativeButton(t("Закрыть"), null)
                .show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    /** A day before the end (once per end date) and when it has ended (once per run). Signed in only. */
    public static void checkReminder(Activity activity) {
        if (!enabled() || activity == null || activity.isFinishing()) return;
        if (!UserConfig.getInstance(UserConfig.selectedAccount).isClientActivated()) return;
        final String state = state();
        if ("trial".equals(state) || "paid".equals(state)) {
            final long until = until();
            final long left = until * 1000L - System.currentTimeMillis();
            if (left <= 0 || left > 24 * 3_600_000L) return;
            final SharedPreferences preferences = prefs();
            if (preferences.getLong("reminded_until", 0) == until) return;
            preferences.edit().putLong("reminded_until", until).commit();
            showPayDialog(activity);
        } else if ("expired".equals(accessState())) {
            // v2.1: once per end of the access (kept: an update or a restart of the app does not show it again);
            // "limit" is not about paying (the login keys of an unbound device for today), nothing is offered
            if (expiredShown) return;
            expiredShown = true;
            final SharedPreferences preferences = prefs();
            final long until = TextUtils.isEmpty(prefs().getString("access", "")) ? until() : prefs().getLong("access_until", 0);
            if (preferences.getBoolean("expired_shown", false) && preferences.getLong("expired_shown_until", -1) == until) return;
            preferences.edit().putBoolean("expired_shown", true).putLong("expired_shown_until", until).commit();
            showPayDialog(activity);
        }
    }
}
