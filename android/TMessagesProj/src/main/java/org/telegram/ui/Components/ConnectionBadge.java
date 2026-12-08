package org.telegram.ui.Components;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.text.TextPaint;
import android.view.View;

import androidx.annotation.NonNull;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.BuiltInTunnel;
import org.telegram.tgnet.ConnectionsManager;
import org.telegram.utils.proxy.ProxySettings;

/**
 * How the app is connected, next to the title: signal bars are a direct connection, a shield with a letter is a proxy
 * (Т the built-in tunnel, П MTProxy, С SOCKS5, В a web proxy). Faded while it is connecting.
 */
public class ConnectionBadge extends View {

    private final Paint shield = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final TextPaint text = new TextPaint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final RectF rect = new RectF();
    private String letter;
    private boolean connected = true;

    public ConnectionBadge(Context context) {
        super(context);
        shield.setStyle(Paint.Style.STROKE);
        shield.setStrokeWidth(dp(1.6f));
        shield.setStrokeJoin(Paint.Join.ROUND);
        text.setTypeface(AndroidUtilities.bold());
        text.setTextSize(dp(9.5f));
        text.setTextAlign(Paint.Align.CENTER);
    }

    public void update(int account, int color, int connectionState) {
        final SharedPreferences preferences = getContext().getSharedPreferences("mainconfig", Context.MODE_PRIVATE);
        String value = null;
        if (preferences.getBoolean("proxy_enabled", false)) {
            final ProxySettings settings = ProxySettings.fromSharedPreferences(preferences);
            if (settings.isValid()) {
                if (BuiltInTunnel.isActive(getContext())) value = "Т";
                else if (settings.getType() == ProxySettings.Type.MTPROTO) value = "П";
                else if (settings.getType() == ProxySettings.Type.WEB) value = "В";
                else value = "С";
            }
        }
        // the whole device is on the tunnel: the app has no proxy of its own then, but it is not a direct connection
        if (org.telegram.messenger.BuiltInTunnelVpn.isOn()) value = "Т";
        letter = value == null ? null : org.telegram.messenger.TgLang.tr(value); // Т, П, В, С: T, P, W, S in English
        connected = connectionState == ConnectionsManager.ConnectionStateConnected || connectionState == ConnectionsManager.ConnectionStateUpdating;
        // faded by the color: the alpha of the view belongs to whoever shows it together with the logo
        final int shown = connected ? color : androidx.core.graphics.ColorUtils.setAlphaComponent(color, 115);
        shield.setColor(shown);
        fill.setColor(shown);
        text.setColor(shown);
        final String described = org.telegram.messenger.TgLang.tr(value == null ? "Подключено напрямую" : value.equals("Т") ? "Подключено через встроенный туннель" : "Подключено через прокси");
        // TG Check: and the state of the paid VPN and proxy
        final String access = org.telegram.messenger.TgVpnAccess.statusText();
        setContentDescription(access != null ? described + ". " + access : described);
        invalidate();
    }

    @Override
    protected void onDraw(@NonNull Canvas canvas) {
        final float side = dp(20);
        final float unit = side / 20f;
        final float left = (getWidth() - side) / 2f, top = (getHeight() - side) / 2f;
        if (letter == null) {
            // the same picture as on desktop: signal bars
            draw(canvas, left + 2 * unit, top + 12 * unit, 3 * unit, 5 * unit);
            draw(canvas, left + 6.5f * unit, top + 9 * unit, 3 * unit, 8 * unit);
            draw(canvas, left + 11 * unit, top + 6 * unit, 3 * unit, 11 * unit);
            draw(canvas, left + 15.5f * unit, top + 3 * unit, 3 * unit, 14 * unit);
            return;
        }
        path.reset();
        path.moveTo(left + 10 * unit, top + 1.2f * unit);
        path.lineTo(left + 17.2f * unit, top + 4 * unit);
        path.lineTo(left + 17.2f * unit, top + 9.4f * unit);
        path.cubicTo(left + 17.2f * unit, top + 13.8f * unit, left + 14.2f * unit, top + 17.2f * unit, left + 10 * unit, top + 18.8f * unit);
        path.cubicTo(left + 5.8f * unit, top + 17.2f * unit, left + 2.8f * unit, top + 13.8f * unit, left + 2.8f * unit, top + 9.4f * unit);
        path.lineTo(left + 2.8f * unit, top + 4 * unit);
        path.close();
        canvas.drawPath(path, shield);
        canvas.drawText(letter, left + 10 * unit, top + 13.4f * unit, text);
    }

    private void draw(Canvas canvas, float x, float y, float width, float height) {
        rect.set(x, y, x + width, y + height);
        canvas.drawRoundRect(rect, dp(1), dp(1), fill);
    }
}
