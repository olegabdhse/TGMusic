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

    /** The server said there is no access: it has ended, or the device could not get a login key today. */
    public static boolean needsPayment() {
        if (!enabled()) return false;
        final String state = state();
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
        if (answer.has("port")) editor.putInt("port", answer.optInt("port"));
        editor.commit();
        saveInfo(answer);

        final boolean keyChanged = !uuid.equals(oldUuid) || !links.equals(oldLinks);
        if (keyChanged) {
            version++;
            BuiltInTunnel.onKeyChanged();
        }
        if (keyChanged || !state.equals(oldState) || until != oldUntil) {
            notifyChanged();
        }
    }

    // Our server only: its certificate is self-signed, so the one and only certificate trusted is the one with the pin.
    private static JSONObject request(String path) {
        HttpsURLConnection connection = null;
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
                .toString().getBytes("UTF-8");
            try (OutputStream out = connection.getOutputStream()) {
                out.write(body);
            }
            final int code = connection.getResponseCode();
            if (code == 429) {
                return new JSONObject().put("state", "limit");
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
                        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) startBotBinding(a);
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

    /** Signed in and the device has no key of its own: starts the bot with the code of the device, once per run and account. */
    public static void startBotBinding(int account) {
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
        final String state = state();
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
                return t("VPN и прокси: пробный период начнётся после входа");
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
        switch (state()) {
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
                return t("после входа");
            default:
                return null;
        }
    }

    private static String payUrl() {
        return "https://t.me/" + bot() + "?start=pay";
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
        final String state = state();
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
        } else if (needsPayment()) {
            if (expiredShown) return;
            expiredShown = true;
            showPayDialog(activity);
        }
    }
}
