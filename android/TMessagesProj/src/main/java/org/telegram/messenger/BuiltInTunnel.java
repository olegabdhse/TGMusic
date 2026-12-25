package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.text.TextUtils;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.tgnet.ConnectionsManager;
import org.telegram.utils.proxy.ProxySettings;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.ProxySelector;
import java.net.Socket;
import java.net.SocketAddress;
import java.net.URI;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * The tunnel of the desktop TG Check (VLESS + Reality) as a built-in proxy. Telegram here speaks SOCKS5 to a local Xray, which
 * picks the fastest of the server's entries by itself and moves to another when one stops answering. On the first start it is
 * turned on, unless the user has a proxy of their own; after that it is an ordinary row in the proxy settings and can be turned off there.
 * The settings come from local.properties at build time: TG_XRAY (the link), TG_XRAY_ALT ("port:domain" entries), TG_RESERVE_HOST.
 * With the paid access (TG_VPN_API) the entries are the links our server gives for the key of the device (TgVpnAccess);
 * the build's link is then only a template until the server has answered. Without a key Xray is not run and Telegram goes directly.
 */
public class BuiltInTunnel {

    private static final int LOCAL_PORT = 28917;
    private static final String SET_KEY = "tgcheck_tunnel_set2"; // new name: turned on once more where the proxy error message had turned it off
    private static final String RESTORE_KEY = "tgcheck_proxy_back_after_vpn";
    private static volatile boolean started;
    private static volatile boolean paused;
    private static volatile Process running;

    /** Call before ConnectionsManager reads the proxy settings. */
    public static void start(Context context) {
        if (started || TextUtils.isEmpty(BuildConfig.TG_XRAY)) return;
        started = true;
        TgVpnAccess.start();
        try {
            final File binary = new File(context.getApplicationInfo().nativeLibraryDir, "libxray.so");
            if (!binary.exists()) {
                FileLog.d("tunnel: no xray for this device");
                return;
            }
            final File config = new File(context.getFilesDir(), "xray-tunnel.json");
            try {
                writeConfig(config);
            } catch (Exception e) {
                // no entry to write yet: the thread below writes it when the key comes
                FileLog.e(e);
            }
            // the process died while the whole device was on the tunnel: the app must not stay without its proxy
            final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
            if (preferences.getBoolean(RESTORE_KEY, false)) {
                preferences.edit().remove(RESTORE_KEY).putBoolean("proxy_enabled", true).commit();
            }
            turnOnFirstTime(context);
            // the access is known to have ended: Telegram starts directly, ConnectionsManager reads this a moment later
            if (!TgVpnAccess.hasKey()) setNoKey(context, true, false);
            installProxySelector(context);
            final Thread thread = new Thread(() -> keepRunning(binary, config, context.getFilesDir()), "BuiltInTunnel");
            thread.setDaemon(true);
            thread.start();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private static final String NO_KEY_KEY = "tgcheck_proxy_back_after_pay";
    private static volatile int writtenVersion = -1;

    private static synchronized void writeConfig(File config) throws Exception {
        final int version = TgVpnAccess.version();
        final JSONObject inbound = new JSONObject();
        inbound.put("listen", "127.0.0.1");
        inbound.put("port", LOCAL_PORT);
        inbound.put("protocol", "socks");
        inbound.put("settings", new JSONObject().put("udp", false));
        final byte[] bytes = buildConfig(inbound).toString().getBytes("UTF-8");
        try (FileOutputStream out = new FileOutputStream(config)) {
            out.write(bytes);
        }
        writtenVersion = version;
    }

    /** The key or the links of the paid access changed: the running Xray is stopped, the loop writes the new config and starts it again. */
    static void onKeyChanged() {
        final Process process = running;
        if (process != null) process.destroy();
        BuiltInTunnelVpn.reload();
    }

    // No key (the access has ended, or no login key today): there is nothing to run, Telegram goes directly.
    // When a key comes, the tunnel is selected again, unless another proxy was chosen meanwhile.
    private static void setNoKey(Context context, boolean value, boolean apply) {
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (value) {
            if (preferences.getBoolean(NO_KEY_KEY, false) || !isActive(context)) return;
            preferences.edit().putBoolean(NO_KEY_KEY, true).putBoolean("proxy_enabled", false).commit();
            if (apply) {
                AndroidUtilities.runOnUIThread(() -> {
                    ConnectionsManager.setProxySettings(false, null);
                    NotificationCenter.getGlobalInstance().postNotificationName(NotificationCenter.proxySettingsChanged);
                });
            }
        } else {
            if (!preferences.getBoolean(NO_KEY_KEY, false)) return;
            final boolean selectedAnother = preferences.getBoolean("proxy_enabled", false);
            preferences.edit().remove(NO_KEY_KEY).commit();
            if (selectedAnother || !isBuiltIn(ProxySettings.fromSharedPreferences(preferences))) return;
            preferences.edit().putBoolean("proxy_enabled", true).commit();
            AndroidUtilities.runOnUIThread(() -> {
                ConnectionsManager.setProxySettings(true, settings());
                NotificationCenter.getGlobalInstance().postNotificationName(NotificationCenter.proxySettingsChanged);
            });
        }
    }

    /** The app goes through the built-in tunnel and its connections hang: Xray is stopped, the loop starts it again. */
    public static void restartIfUsed(Context context) {
        final Process process = running;
        if (process == null) return;
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (!preferences.getBoolean("proxy_enabled", false) || !isBuiltIn(ProxySettings.fromSharedPreferences(preferences))) return;
        process.destroy();
    }

    public static final String TITLE = "Туннель TGMusic";

    /** This build has the tunnel: it is then always in the list of proxies, on a row of its own that cannot be edited or deleted. */
    public static boolean isAvailable() {
        return !TextUtils.isEmpty(BuildConfig.TG_XRAY);
    }

    public static boolean isBuiltIn(ProxySettings settings) {
        return settings != null && settings.getType() == ProxySettings.Type.SOCKS5 && "127.0.0.1".equals(settings.getAddress()) && settings.getPort() == LOCAL_PORT;
    }

    public static ProxySettings settings() {
        return ProxySettings.builder().setType(ProxySettings.Type.SOCKS5).setAddress("127.0.0.1").setPort(LOCAL_PORT).build();
    }

    /** The whole device goes through the VPN now: the app inside it needs neither a proxy of its own nor the second Xray. */
    static void handOverToVpn(Context context) {
        paused = true;
        final Process process = running;
        if (process != null) process.destroy();
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (preferences.getBoolean("proxy_enabled", false)) {
            preferences.edit().putBoolean(RESTORE_KEY, true).putBoolean("proxy_enabled", false).commit();
            ConnectionsManager.setProxySettings(false, null);
        }
    }

    /** The VPN is off: everything is as it was before it. A proxy selected during the VPN stays selected. */
    static void takeBackFromVpn(Context context) {
        paused = false;
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (!preferences.getBoolean(RESTORE_KEY, false)) return;
        final boolean selectedAnother = preferences.getBoolean("proxy_enabled", false);
        preferences.edit().remove(RESTORE_KEY).putBoolean("proxy_enabled", true).commit();
        if (!selectedAnother) {
            ConnectionsManager.setProxySettings(true, ProxySettings.fromSharedPreferences(preferences));
        }
    }

    // the numeric address: inside the VPN the name of the server could not be resolved without the server
    private static String ipv4(String host) {
        try {
            for (InetAddress address : InetAddress.getAllByName(host)) {
                if (address instanceof Inet4Address) return address.getHostAddress();
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return null;
    }

    private static ArrayList<String> hosts(Uri link) {
        final ArrayList<String> hosts = new ArrayList<>();
        if (!TextUtils.isEmpty(BuildConfig.TG_RESERVE_HOST)) hosts.add(BuildConfig.TG_RESERVE_HOST.trim());
        hosts.add(link.getHost());
        return hosts;
    }

    /** IPv4 addresses of the server: of every entry, and of the API of the paid access, which is always reached directly. */
    static ArrayList<String> serverAddresses() {
        final ArrayList<String> addresses = new ArrayList<>();
        for (Entry entry : entries()) {
            final String address = ipv4(entry.host);
            if (address != null && !addresses.contains(address)) addresses.add(address);
        }
        if (TgVpnAccess.enabled()) {
            final String api = BuildConfig.TG_VPN_API.trim();
            final int colon = api.lastIndexOf(':');
            final String address = ipv4(colon > 0 ? api.substring(0, colon) : api);
            if (address != null && !addresses.contains(address)) addresses.add(address);
        }
        return addresses;
    }

    // One way to the server: the link it comes from (the build's or one the server gave), the user id, the address, the port and the Reality name.
    private static class Entry {
        final Uri link;
        final String id;
        final String host;
        final int port;
        final String domain;
        final boolean template;

        Entry(Uri link, String id, String host, int port, String domain, boolean template) {
            this.link = link;
            this.id = id;
            this.host = host;
            this.port = port;
            this.domain = domain;
            this.template = template;
        }
    }

    // The links the server gave for the key of the device (or the login key). Before the server has ever given links,
    // the build's link with its "port:domain" entries, with the device's uuid in it when there is one.
    private static ArrayList<Entry> entries() {
        final ArrayList<Entry> entries = new ArrayList<>();
        if (TgVpnAccess.enabled()) {
            for (String text : TgVpnAccess.links()) {
                try {
                    final Uri link = Uri.parse(text.trim());
                    final String id = Uri.decode(link.getEncodedUserInfo());
                    if (link.getHost() == null || link.getPort() <= 0 || TextUtils.isEmpty(id)) continue;
                    final String sni = link.getQueryParameter("sni");
                    entries.add(new Entry(link, id, link.getHost(), link.getPort(), sni != null ? sni : link.getHost(), false));
                } catch (Exception e) {
                    FileLog.e(e);
                }
            }
            if (!entries.isEmpty()) return entries;
        }
        final Uri link = Uri.parse(BuildConfig.TG_XRAY.trim());
        final String uuid = TgVpnAccess.enabled() ? TgVpnAccess.uuid() : "";
        final String id = !TextUtils.isEmpty(uuid) ? uuid : Uri.decode(link.getEncodedUserInfo());
        final String[] pairs = TextUtils.isEmpty(BuildConfig.TG_XRAY_ALT) ? new String[]{link.getPort() + ":" + link.getQueryParameter("sni")} : BuildConfig.TG_XRAY_ALT.split(",");
        for (String pair : pairs) {
            final String[] parts = pair.trim().split(":", 2);
            if (parts.length != 2) continue;
            for (String host : hosts(link)) {
                try {
                    entries.add(new Entry(link, id, host, Integer.parseInt(parts[0].trim()), parts[1].trim(), true));
                } catch (NumberFormatException e) {
                    FileLog.e(e);
                }
            }
        }
        return entries;
    }

    /** The tunnel is the proxy selected now. */
    public static boolean isActive(Context context) {
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        return preferences.getBoolean("proxy_enabled", false) && "127.0.0.1".equals(preferences.getString("proxy_ip", "")) && preferences.getInt("proxy_port", 0) == LOCAL_PORT;
    }

    // The selected connection carries everything: what the app loads over http (Deezer, covers, playlists by a link) follows the proxy
    // chosen for Telegram. Only SOCKS5 and the tunnel can carry it: MTProxy serves Telegram alone, so with it such requests go directly.
    // If the proxy does not answer, the request also goes directly.
    private static void installProxySelector(Context context) {
        final List<Proxy> direct = Collections.singletonList(Proxy.NO_PROXY);
        ProxySelector.setDefault(new ProxySelector() {
            @Override
            public List<Proxy> select(URI uri) {
                final String scheme = uri != null ? uri.getScheme() : null;
                final String host = uri != null ? uri.getHost() : null;
                final boolean web = "http".equalsIgnoreCase(scheme) || "https".equalsIgnoreCase(scheme);
                final boolean local = host == null || "localhost".equalsIgnoreCase(host) || host.startsWith("127.");
                if (!web || local) return direct;
                final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
                if (!preferences.getBoolean("proxy_enabled", false)) return direct;
                final ProxySettings settings = ProxySettings.fromSharedPreferences(preferences);
                if (!settings.isValid() || settings.getType() != ProxySettings.Type.SOCKS5) return direct;
                return Arrays.asList(new Proxy(Proxy.Type.SOCKS, new InetSocketAddress(settings.getAddress(), settings.getPort())), Proxy.NO_PROXY);
            }

            @Override
            public void connectFailed(URI uri, SocketAddress address, IOException e) {
            }
        });
    }

    // TGMusic: a new install goes directly, as on the PC; the tunnel is selected only when Telegram does not connect so
    // (see watchDirect). Those without blocks never go through it.
    private static final String AUTO_KEY = "tgcheck_tunnel_auto";
    private static final long NO_CONNECTION_MS = 15_000;
    private static long lastConnected;

    private static void turnOnFirstTime(Context context) {
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (!preferences.getBoolean(SET_KEY, false)) {
            final SharedPreferences.Editor editor = preferences.edit();
            editor.putBoolean(SET_KEY, true);
            if (!preferences.getBoolean("proxy_enabled", false)) editor.putBoolean(AUTO_KEY, true);
            editor.commit();
        }
        if (preferences.getBoolean(AUTO_KEY, false)) {
            lastConnected = android.os.SystemClock.elapsedRealtime();
            AndroidUtilities.runOnUIThread(() -> watchDirect(context), 2000);
        }
    }

    // Every 2 s while the connection is direct: no connection for 15 s with a network there, and the tunnel takes it up.
    // A proxy chosen by the user meanwhile ends the watching.
    private static void watchDirect(Context context) {
        final SharedPreferences preferences = context.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (!preferences.getBoolean(AUTO_KEY, false)) return;
        if (preferences.getBoolean("proxy_enabled", false) || BuiltInTunnelVpn.isOn()) {
            preferences.edit().remove(AUTO_KEY).commit();
            return;
        }
        final long now = android.os.SystemClock.elapsedRealtime();
        final int state = ConnectionsManager.getInstance(UserConfig.selectedAccount).getConnectionState();
        if (state == ConnectionsManager.ConnectionStateConnected || state == ConnectionsManager.ConnectionStateUpdating
                || state == ConnectionsManager.ConnectionStateWaitingForNetwork) {
            lastConnected = now;
        } else if (now - lastConnected >= NO_CONNECTION_MS && (!TgVpnAccess.enabled() || TgVpnAccess.hasKey())) {
            FileLog.d("tunnel: no direct connection, the tunnel");
            final SharedPreferences.Editor editor = preferences.edit().remove(AUTO_KEY);
            settings().toSharedPreferences(editor);
            editor.putBoolean("proxy_enabled", true).commit();
            ConnectionsManager.setProxySettings(true, settings());
            NotificationCenter.getGlobalInstance().postNotificationName(NotificationCenter.proxySettingsChanged);
            return;
        }
        AndroidUtilities.runOnUIThread(() -> watchDirect(context), 2000);
    }

    /** v2.0: the local SOCKS of the tunnel answers (for the relay of the cast when the server is not reached directly). */
    public static java.net.Proxy socksIfListening() {
        if (!isAvailable() || !isListening()) return null;
        return new java.net.Proxy(java.net.Proxy.Type.SOCKS, new InetSocketAddress("127.0.0.1", LOCAL_PORT));
    }

    private static boolean isListening() {
        try (Socket socket = new Socket()) {
            socket.connect(new InetSocketAddress("127.0.0.1", LOCAL_PORT), 300);
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    // Xray is started again if it stops. A copy left from before (the port answers) is used as it is.
    private static void keepRunning(File binary, File config, File assets) {
        final byte[] buffer = new byte[4096];
        boolean asked = false;
        while (true) {
            try {
                if (paused) {
                    Thread.sleep(500);
                    continue;
                }
                // TG Check paid access: a key first (the server is asked once here, then by TgVpnAccess every few minutes)
                if (TgVpnAccess.enabled()) {
                    if (!asked) {
                        asked = true;
                        TgVpnAccess.ensureKey();
                    }
                    final Context context = ApplicationLoader.applicationContext;
                    if (!TgVpnAccess.hasKey()) {
                        setNoKey(context, true, true);
                        Thread.sleep(3000);
                        continue;
                    }
                    setNoKey(context, false, true);
                    if (writtenVersion != TgVpnAccess.version()) writeConfig(config);
                }
                if (isListening()) {
                    Thread.sleep(5_000);
                    continue;
                }
                final ProcessBuilder builder = new ProcessBuilder(binary.getPath(), "run", "-c", config.getPath());
                builder.environment().put("XRAY_LOCATION_ASSET", assets.getPath());
                builder.redirectErrorStream(true);
                final Process process = running = builder.start();
                if (paused) process.destroy();
                try (InputStream in = process.getInputStream()) {
                    while (in.read(buffer) > 0) {
                        // only so that its output does not fill up and stop it
                    }
                }
                FileLog.d("tunnel: xray stopped with " + process.waitFor());
                running = null;
                Thread.sleep(paused ? 500 : 3000);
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

    static JSONObject buildConfig(JSONObject inbound) throws Exception {
        final boolean device = "tun".equals(inbound.optString("protocol"));

        final JSONArray outbounds = new JSONArray();
        final ArrayList<String> added = new ArrayList<>();
        final java.util.HashMap<String, String> resolved = new java.util.HashMap<>();
        int number = 0;
        for (Entry entry : entries()) {
            String host = entry.host;
            // TGMusic: also on 32-bit ARM, where the Xray is the Linux build: it has no resolver of Android (no resolv.conf)
            if (device || !android.os.Process.is64Bit()) {
                // the numeric address: inside the VPN the name of the server could not be resolved without the server
                if (!resolved.containsKey(host)) resolved.put(host, ipv4(host));
                host = resolved.get(host);
                if (host == null) continue;
            }
            final String key = host + ":" + entry.port + ":" + entry.domain + ":" + entry.id;
            if (added.contains(key)) continue;
            added.add(key);
            final JSONObject outbound = outbound("t" + (++number), entry, host);
            if (device && !"xhttp".equals(network(entry))) {
                // The whole device sends a lot of small UDP (DNS above all): without this each flow is one more connection to the server.
                // TCP stays as it is, the Vision flow needs that. XHTTP has streams of its own and goes without it.
                outbound.put("mux", new JSONObject().put("enabled", true).put("concurrency", -1).put("xudpConcurrency", 16).put("xudpProxyUDP443", "reject"));
            }
            outbounds.put(outbound);
        }
        if (outbounds.length() == 0) {
            throw new IllegalStateException("no entry of the server");
        }

        final JSONObject rule = new JSONObject();
        rule.put("type", "field");
        rule.put("network", "tcp,udp");
        rule.put("balancerTag", "b");
        final JSONArray rules = new JSONArray();
        if (device) {
            // TGMusic: QUIC (UDP 443) through the tunnel stalls the browsers until they give up on it; refused at once,
            // they go over TCP right away
            outbounds.put(new JSONObject().put("tag", "block").put("protocol", "blackhole"));
            rules.put(new JSONObject().put("type", "field").put("network", "udp").put("port", "443").put("outboundTag", "block"));
        }
        rules.put(rule);

        final JSONObject balancer = new JSONObject();
        balancer.put("tag", "b");
        balancer.put("selector", new JSONArray().put("t"));
        balancer.put("strategy", new JSONObject().put("type", "leastPing"));

        final JSONObject observatory = new JSONObject();
        observatory.put("subjectSelector", new JSONArray().put("t"));
        observatory.put("probeUrl", "https://www.google.com/generate_204");
        observatory.put("probeInterval", "1m");
        observatory.put("enableConcurrency", true);

        final JSONObject config = new JSONObject();
        config.put("log", new JSONObject().put("loglevel", "warning"));
        config.put("inbounds", new JSONArray().put(inbound));
        config.put("outbounds", outbounds);
        config.put("routing", new JSONObject().put("balancers", new JSONArray().put(balancer)).put("rules", rules));
        config.put("observatory", observatory);
        return config;
    }

    private static String network(Entry entry) {
        final String network = entry.link.getQueryParameter("type");
        return TextUtils.isEmpty(network) ? "tcp" : network;
    }

    // An outbound from a vless:// link: Reality over TCP with the Vision flow, or over XHTTP (path, mode, host from the link).
    private static JSONObject outbound(String tag, Entry entry, String host) throws Exception {
        final Uri link = entry.link;
        final String network = network(entry);

        final JSONObject user = new JSONObject();
        user.put("id", entry.id);
        user.put("encryption", "none");
        String flow = link.getQueryParameter("flow");
        if (flow == null && entry.template) flow = "xtls-rprx-vision";
        // Vision is a TCP thing only
        if (!TextUtils.isEmpty(flow) && "tcp".equals(network)) user.put("flow", flow);

        final JSONObject server = new JSONObject();
        server.put("address", host);
        server.put("port", entry.port);
        server.put("users", new JSONArray().put(user));

        final String fingerprint = link.getQueryParameter("fp");
        final JSONObject stream = new JSONObject();
        stream.put("network", network);
        final String security = link.getQueryParameter("security");
        if ("tls".equals(security)) {
            final JSONObject tls = new JSONObject();
            tls.put("serverName", entry.domain);
            tls.put("fingerprint", fingerprint != null ? fingerprint : "chrome");
            stream.put("security", "tls");
            stream.put("tlsSettings", tls);
        } else {
            final JSONObject reality = new JSONObject();
            reality.put("serverName", entry.domain);
            reality.put("fingerprint", fingerprint != null ? fingerprint : "chrome");
            reality.put("publicKey", link.getQueryParameter("pbk"));
            final String shortId = link.getQueryParameter("sid");
            reality.put("shortId", shortId != null ? shortId : "");
            final String spiderX = link.getQueryParameter("spx");
            if (!TextUtils.isEmpty(spiderX)) reality.put("spiderX", spiderX);
            stream.put("security", "reality");
            stream.put("realitySettings", reality);
        }
        if ("xhttp".equals(network)) {
            final JSONObject xhttp = new JSONObject();
            final String path = link.getQueryParameter("path");
            xhttp.put("path", TextUtils.isEmpty(path) ? "/" : path);
            final String mode = link.getQueryParameter("mode");
            // TGMusic: one stream both ways over REALITY (the server's "auto" takes it) and the connections kept and reused:
            // a new site does not wait for a new TLS handshake (measured: the first request 3 s -> 0.9 s)
            xhttp.put("mode", TextUtils.isEmpty(mode) || "auto".equals(mode) ? (security == null || "reality".equals(security) ? "stream-one" : "auto") : mode);
            xhttp.put("extra", new JSONObject().put("xmux", new JSONObject()
                .put("maxConcurrency", "16-32")
                .put("cMaxReuseTimes", 0)
                .put("hMaxRequestTimes", "600-900")
                .put("hMaxReusableSecs", "1800-3000")
                .put("hKeepAlivePeriod", 30)));
            final String xhttpHost = link.getQueryParameter("host");
            if (!TextUtils.isEmpty(xhttpHost)) xhttp.put("host", xhttpHost);
            stream.put("xhttpSettings", xhttp);
        }

        final JSONObject outbound = new JSONObject();
        outbound.put("tag", tag);
        outbound.put("protocol", "vless");
        outbound.put("settings", new JSONObject().put("vnext", new JSONArray().put(server)));
        outbound.put("streamSettings", stream);
        return outbound;
    }
}
