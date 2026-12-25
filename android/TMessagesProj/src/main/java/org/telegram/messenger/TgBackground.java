package org.telegram.messenger;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.Build;
import android.os.PowerManager;
import android.provider.Settings;

import org.telegram.tgnet.ConnectionsManager;
import org.telegram.ui.LaunchActivity;

/*
TG Check: the work in the background. A message that came and was deleted while the app was not connected is never sent to
it, nothing can be kept of it. Telegram's own service and its own background connection are used, on by default here; the
service stays in the foreground (a quiet notification), or the phone stops the app some minutes after it is left.
*/
public class TgBackground {

    private static final String CHANNEL = "tgmusic_background";
    private static final int NOTIFICATION_ID = 78412;

    public static boolean enabled() {
        return MessagesController.getGlobalNotificationsSettings().getBoolean("pushService", true);
    }

    public static void setEnabled(boolean value) {
        final SharedPreferences.Editor editor = MessagesController.getGlobalNotificationsSettings().edit();
        editor.putBoolean("pushService", value).putBoolean("pushConnection", value).apply();
        ApplicationLoader.startPushService();
        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            if (UserConfig.getInstance(a).isClientActivated()) ConnectionsManager.getInstance(a).setPushConnectionEnabled(value);
        }
    }

    /** The app is opened: from here the service may always go to the foreground. */
    public static void ensure() {
        if (enabled() && !inForeground) ApplicationLoader.startPushService();
    }

    private static volatile boolean inForeground;

    static void start(Service service) {
        if (!enabled()) return;
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                final NotificationChannel channel = new NotificationChannel(CHANNEL, TgLang.tr("Работа в фоне"), NotificationManager.IMPORTANCE_MIN);
                channel.setShowBadge(false);
                service.getSystemService(NotificationManager.class).createNotificationChannel(channel);
            }
            final Notification.Builder builder = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(service, CHANNEL) : new Notification.Builder(service).setPriority(Notification.PRIORITY_MIN);
            builder.setSmallIcon(R.drawable.tgmusic_glasses)
                .setContentTitle("TGMusic")
                .setContentIntent(PendingIntent.getActivity(service, 0, new Intent(service, LaunchActivity.class).setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER),
                    PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0)))
                .setShowWhen(false)
                .setOngoing(true);
            if (Build.VERSION.SDK_INT >= 34) {
                service.startForeground(NOTIFICATION_ID, builder.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                service.startForeground(NOTIFICATION_ID, builder.build());
            }
            if (!inForeground) MusicJournal.add("background: on");
            inForeground = true;
        } catch (Throwable e) { // started again by the system in the background: it works as a usual service till the app is opened
            FileLog.e(e);
            MusicJournal.add("background: " + e.getClass().getSimpleName());
        }
    }

    static void stopped() {
        inForeground = false;
    }

    // ===================================================================== What the phone must allow

    public static boolean batteryLimited() {
        if (Build.VERSION.SDK_INT < 23) return false;
        final PowerManager power = (PowerManager) ApplicationLoader.applicationContext.getSystemService(Context.POWER_SERVICE);
        return power != null && !power.isIgnoringBatteryOptimizations(ApplicationLoader.applicationContext.getPackageName());
    }

    /** The system's own question about the battery. */
    public static void askBattery(Context context) {
        if (Build.VERSION.SDK_INT < 23) return;
        try {
            context.startActivity(new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, Uri.parse("package:" + context.getPackageName())));
        } catch (Exception e) {
            FileLog.e(e);
            openPage(context, new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS));
        }
    }

    /** Xiaomi, Redmi, Poco: without the autostart the app that was cleared from the recent ones never starts again by itself. */
    public static boolean hasAutostart() {
        final String maker = (Build.MANUFACTURER + " " + Build.BRAND).toLowerCase();
        return maker.contains("xiaomi") || maker.contains("redmi") || maker.contains("poco");
    }

    public static void openAutostart(Context context) {
        openPage(context, new Intent().setComponent(new ComponentName("com.miui.securitycenter", "com.miui.permcenter.autostart.AutoStartManagementActivity")));
    }

    private static void openPage(Context context, Intent intent) {
        try {
            context.startActivity(intent);
        } catch (Exception e) {
            FileLog.e(e);
            try {
                context.startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + context.getPackageName())));
            } catch (Exception ignore) {
            }
        }
    }
}
