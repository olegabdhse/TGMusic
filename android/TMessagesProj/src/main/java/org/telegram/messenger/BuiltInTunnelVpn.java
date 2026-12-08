package org.telegram.messenger;

import android.annotation.SuppressLint;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.VpnService;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.Os;
import android.widget.Toast;

import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

import org.json.JSONObject;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.ArrayList;

/**
 * The whole device through the built-in tunnel, this app included: while it is on, the app has no proxy of its own and there is one Xray.
 * That Xray reads the VPN interface and has the same UID as the app, so it cannot be left out of the VPN by the app:
 * the routes of the VPN leave out the addresses of the server instead, otherwise its connections would come back into the interface.
 * There is no IPv6 in the VPN, so Android blocks that family for the device and nothing goes around the tunnel.
 */
@SuppressLint("NewApi") // isSupported() is checked before anything here starts
public class BuiltInTunnelVpn extends VpnService {

    private static final String ACTION_STOP = "org.telegram.messenger.BuiltInTunnelVpn.STOP";
    private static final String CHANNEL = "tgcheck_tunnel_vpn";
    private static final int NOTIFICATION_ID = 7702;
    private static final int MTU = 1500;
    private static final int FAST_EXITS_TO_GIVE_UP = 3;

    private static volatile boolean on;
    private static volatile BuiltInTunnelVpn instance;

    private volatile boolean stopping;
    private volatile Process process;
    private Thread worker;
    private ArrayList<String> excludedAddresses = new ArrayList<>();

    public static boolean isSupported() {
        // inheriting the interface as stdin needs ProcessBuilder.Redirect
        return Build.VERSION.SDK_INT >= 26 && BuiltInTunnel.isAvailable();
    }

    public static boolean isOn() {
        return on;
    }

    public static void start(Context context) {
        ContextCompat.startForegroundService(context, new Intent(context, BuiltInTunnelVpn.class));
    }

    public static void stop(Context context) {
        context.startService(new Intent(context, BuiltInTunnelVpn.class).setAction(ACTION_STOP));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopTunnel();
            return START_NOT_STICKY;
        }
        showNotification();
        // started again by the system after the process was killed: permission may be gone by then
        if (intent == null && VpnService.prepare(this) != null) {
            finish();
            return START_NOT_STICKY;
        }
        if (worker == null) {
            stopping = false;
            BuiltInTunnel.handOverToVpn(this);
            setOn(true);
            worker = new Thread(this::run, "BuiltInTunnelVpn");
            worker.start();
        }
        return START_STICKY;
    }

    @Override
    public void onRevoke() {
        // another VPN was turned on, or this one was turned off in the system settings
        stopTunnel();
    }

    @Override
    public void onDestroy() {
        stopping = true;
        final Process running = process;
        if (running != null) running.destroy();
        BuiltInTunnel.takeBackFromVpn(this);
        setOn(false);
        super.onDestroy();
    }

    private void stopTunnel() {
        stopping = true;
        final Process running = process;
        if (running != null) running.destroy();
        if (worker != null) {
            worker.interrupt();
        } else {
            finish();
        }
    }

    private void run() {
        boolean failed = false;
        ParcelFileDescriptor tun = null;
        try {
            final File binary = new File(getApplicationInfo().nativeLibraryDir, "libxray.so");
            // TG Check paid access: without a key the interface would only swallow the traffic of the device
            if (!TgVpnAccess.hasKey()) {
                failed = !stopping;
                return;
            }
            final File config = new File(getFilesDir(), "xray-vpn.json");
            writeConfig(config);
            final ArrayList<String> server = BuiltInTunnel.serverAddresses();
            if (server.isEmpty()) {
                throw new IllegalStateException("no address of the server");
            }
            excludedAddresses = server;
            instance = this;
            final long[] excluded = new long[server.size()];
            for (int a = 0; a < excluded.length; a++) {
                excluded[a] = toLong(server.get(a));
            }
            final Builder builder = new Builder()
                    .setSession("TGMusic")
                    .setMtu(MTU)
                    .addAddress("172.19.0.1", 30)
                    .addDnsServer("1.1.1.1")
                    .addDnsServer("8.8.8.8");
            addRoutes(builder, excluded, 0, 0);
            tun = builder.establish();
            if (tun == null) {
                failed = !stopping;
                return;
            }
            final byte[] buffer = new byte[4096];
            int fastExits = 0;
            while (!stopping) {
                final long startedAt = SystemClock.elapsedRealtime();
                final Process running = process = launch(binary, config, tun);
                try (InputStream in = running.getInputStream()) {
                    while (in.read(buffer) > 0) {
                        // only so that its output does not fill up and stop it
                    }
                }
                FileLog.d("tunnel vpn: xray stopped with " + running.waitFor());
                if (stopping) break;
                // without a working Xray the interface swallows all traffic of the device: better to give up and give the internet back
                fastExits = SystemClock.elapsedRealtime() - startedAt < 10_000 ? fastExits + 1 : 0;
                if (fastExits >= FAST_EXITS_TO_GIVE_UP) {
                    failed = true;
                    break;
                }
                Thread.sleep(2000);
            }
        } catch (InterruptedException e) {
            // turned off
        } catch (Exception e) {
            FileLog.e(e);
            failed = !stopping;
        } finally {
            if (instance == this) instance = null;
            final Process running = process;
            if (running != null) running.destroy();
            process = null;
            if (tun != null) {
                try {
                    tun.close();
                } catch (Exception e) {
                    FileLog.e(e);
                }
            }
            final boolean showError = failed;
            AndroidUtilities.runOnUIThread(() -> {
                worker = null;
                finish();
                if (showError) {
                    Toast.makeText(ApplicationLoader.applicationContext, !TgVpnAccess.hasKey() ? TgLang.tr("VPN и прокси не оплачены") : TgLang.tr("Не удалось пустить трафик устройства через туннель"), Toast.LENGTH_LONG).show();
                }
            });
        }
    }

    private static void writeConfig(File config) throws Exception {
        final JSONObject inbound = new JSONObject();
        inbound.put("tag", "tun");
        inbound.put("protocol", "tun");
        inbound.put("settings", new JSONObject().put("name", "xray0").put("MTU", MTU));
        final byte[] bytes = BuiltInTunnel.buildConfig(inbound).toString().getBytes("UTF-8");
        try (FileOutputStream out = new FileOutputStream(config)) {
            out.write(bytes);
        }
    }

    /**
     * TG Check: the key or the links of the paid access changed. With the same server addresses the config is written again and Xray
     * restarted (the loop starts it); new addresses are not left out of the routes yet, so the VPN is started anew; with no key it is stopped.
     */
    static void reload() {
        final BuiltInTunnelVpn service = instance;
        if (service == null || service.stopping) return;
        Utilities.globalQueue.postRunnable(() -> {
            try {
                if (!TgVpnAccess.hasKey()) {
                    service.stopTunnelFromAnyThread(false);
                    return;
                }
                if (service.excludedAddresses.containsAll(BuiltInTunnel.serverAddresses())) {
                    writeConfig(new File(service.getFilesDir(), "xray-vpn.json"));
                    final Process running = service.process;
                    if (running != null) running.destroy();
                } else {
                    service.stopTunnelFromAnyThread(true);
                }
            } catch (Exception e) {
                FileLog.e(e);
            }
        });
    }

    private void stopTunnelFromAnyThread(boolean startAgain) {
        AndroidUtilities.runOnUIThread(() -> {
            stopTunnel();
            if (startAgain) {
                // after the old one has given the interface back
                AndroidUtilities.runOnUIThread(() -> {
                    if (VpnService.prepare(ApplicationLoader.applicationContext) == null) start(ApplicationLoader.applicationContext);
                }, 3000);
            }
        });
    }

    // all of IPv4 without the given addresses
    private static void addRoutes(Builder builder, long[] excluded, long base, int prefix) {
        final long size = 1L << (32 - prefix);
        boolean hasExcluded = false;
        for (long address : excluded) {
            if (address >= base && address < base + size) {
                hasExcluded = true;
                break;
            }
        }
        if (!hasExcluded) {
            builder.addRoute(toText(base), prefix);
        } else if (prefix < 32) {
            addRoutes(builder, excluded, base, prefix + 1);
            addRoutes(builder, excluded, base + size / 2, prefix + 1);
        }
    }

    private static long toLong(String address) {
        final String[] parts = address.split("\\.");
        long value = 0;
        for (String part : parts) {
            value = value << 8 | Integer.parseInt(part);
        }
        return value;
    }

    private static String toText(long address) {
        return (address >> 24 & 255) + "." + (address >> 16 & 255) + "." + (address >> 8 & 255) + "." + (address & 255);
    }

    // A started process keeps only descriptors 0, 1 and 2, and Xray takes the interface from descriptor 0 by default.
    // So the interface is put there just for the moment of the start.
    private static synchronized Process launch(File binary, File config, ParcelFileDescriptor tun) throws Exception {
        final ProcessBuilder builder = new ProcessBuilder(binary.getPath(), "run", "-c", config.getPath());
        builder.environment().put("XRAY_LOCATION_ASSET", config.getParent());
        builder.environment().put("XRAY_TUN_FD", "0");
        builder.redirectInput(ProcessBuilder.Redirect.INHERIT);
        builder.redirectErrorStream(true);
        final FileDescriptor saved = Os.dup(FileDescriptor.in);
        try {
            Os.dup2(tun.getFileDescriptor(), 0);
            return builder.start();
        } finally {
            Os.dup2(saved, 0);
            Os.close(saved);
        }
    }

    private void finish() {
        BuiltInTunnel.takeBackFromVpn(this);
        setOn(false);
        stopForeground(true);
        stopSelf();
    }

    private static void setOn(boolean value) {
        if (on == value) return;
        on = value;
        AndroidUtilities.runOnUIThread(() -> NotificationCenter.getGlobalInstance().postNotificationName(NotificationCenter.proxySettingsChanged));
    }

    private void showNotification() {
        if (Build.VERSION.SDK_INT >= 26) {
            final NotificationChannel channel = new NotificationChannel(CHANNEL, TgLang.tr("Туннель для устройства"), NotificationManager.IMPORTANCE_LOW);
            getSystemService(NotificationManager.class).createNotificationChannel(channel);
        }
        final PendingIntent turnOff = PendingIntent.getService(this, 0, new Intent(this, BuiltInTunnelVpn.class).setAction(ACTION_STOP), PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        final NotificationCompat.Builder notification = new NotificationCompat.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.tgmusic_notification)
                .setContentTitle(TgLang.tr("Весь трафик устройства идёт через туннель"))
                .setOngoing(true)
                .addAction(0, TgLang.tr("Выключить"), turnOff);
        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIFICATION_ID, notification.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        } else {
            startForeground(NOTIFICATION_ID, notification.build());
        }
    }
}
