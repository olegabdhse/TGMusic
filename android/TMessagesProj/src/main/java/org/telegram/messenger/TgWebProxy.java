package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;
import android.text.TextUtils;

import androidx.webkit.ProxyConfig;
import androidx.webkit.ProxyController;
import androidx.webkit.WebViewFeature;

import org.telegram.utils.proxy.ProxySettings;

import java.util.concurrent.Executor;

/**
 * TGMusic: the web views of the app (mini apps of bots, the in-app browser) go through the proxy selected for Telegram
 * when it can carry them: the tunnel or a SOCKS5 without a password. Without this they go directly, and where the sites
 * of the mini apps are blocked (Russia) they do not load although Telegram itself works.
 */
public class TgWebProxy {

    private static String applied; // null: nothing was ever set in this process

    /** The proxy may have changed: applied a moment later on the main thread (it loads the WebView). */
    public static void applyLater() {
        AndroidUtilities.runOnUIThread(TgWebProxy::apply, 1500);
    }

    /** Main thread only. Called right before a web view is made, so that its first page already goes the right way. */
    public static void apply() {
        try {
            final String rule = rule();
            if (rule.equals(applied)) return;
            if (rule.isEmpty() && applied == null) {
                applied = ""; // nothing to clear: the WebView is not loaded for nothing
                return;
            }
            if (!WebViewFeature.isFeatureSupported(WebViewFeature.PROXY_OVERRIDE)) return;
            final Executor now = Runnable::run;
            if (rule.isEmpty()) {
                if (applied != null) ProxyController.getInstance().clearProxyOverride(now, () -> {});
            } else {
                try {
                    ProxyController.getInstance().setProxyOverride(new ProxyConfig.Builder().addProxyRule("socks5://" + rule).addDirect().build(), now, () -> {});
                } catch (IllegalArgumentException e) {
                    ProxyController.getInstance().setProxyOverride(new ProxyConfig.Builder().addProxyRule("socks://" + rule).addDirect().build(), now, () -> {});
                }
            }
            applied = rule;
            FileLog.d("web proxy: " + (rule.isEmpty() ? "direct" : "socks"));
        } catch (Throwable e) {
            FileLog.e(e);
        }
    }

    private static String rule() {
        final SharedPreferences preferences = ApplicationLoader.applicationContext.getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        if (!preferences.getBoolean("proxy_enabled", false)) return "";
        final ProxySettings settings = ProxySettings.fromSharedPreferences(preferences);
        if (settings == null || !settings.isValid() || settings.getType() != ProxySettings.Type.SOCKS5) return "";
        // the browser cannot give a SOCKS password
        if (!TextUtils.isEmpty(settings.getUser()) || !TextUtils.isEmpty(settings.getPassword())) return "";
        final String host = settings.getAddress();
        return (host.contains(":") ? "[" + host + "]" : host) + ":" + settings.getPort();
    }
}
