package org.telegram.messenger;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.os.SystemClock;
import android.support.v4.media.MediaMetadataCompat;
import android.support.v4.media.session.MediaSessionCompat;
import android.support.v4.media.session.PlaybackStateCompat;

import org.telegram.ui.LaunchActivity;

/**
 * While this device is the remote of another one, its own player is paused: Telegram's music service stops and nothing
 * would keep the app (and its connection, which brings the commands) alive in the background. This service shows
 * "Играет на <n>" with the song of the host as a media notification with its own media session: the lock screen,
 * the media controls of the system and the buttons of a headset control the host. It also keeps the app running.
 */
public class MusicCastService extends Service {

    private static final String ACTION_PREV = "com.tgcheck.android.cast.prev";
    private static final String ACTION_TOGGLE = "com.tgcheck.android.cast.toggle";
    private static final String ACTION_NEXT = "com.tgcheck.android.cast.next";
    private static final String ACTION_STOP = "com.tgcheck.android.cast.stop";
    private static final String ACTION_LIKE = "com.tgcheck.android.cast.like";
    private static final String CHANNEL = "tgcheck_cast_remote";
    private static final int NOTIFICATION_ID = 0x7c458;

    private static MusicCastService running;
    private static boolean starting;

    private MediaSessionCompat session;
    // v2.1: the volume of the host: the volume keys and the system's volume panel move it while this device is a remote
    private androidx.media.VolumeProviderCompat volumeProvider;

    /** Called on every change of the cast: starts, refreshes or stops the notification. */
    public static void update() {
        final Context context = ApplicationLoader.applicationContext;
        // v1.7: while linked in either role the app stays in front for Android (the host too), so it keeps getting updates
        final boolean remote = MusicCast.getInstance().getRole() != MusicCast.IDLE;
        try {
            if (remote && running == null && !starting) {
                starting = true;
                final Intent intent = new Intent(context, MusicCastService.class);
                if (Build.VERSION.SDK_INT >= 26) {
                    context.startForegroundService(intent);
                } else {
                    context.startService(intent);
                }
            } else if (remote && running != null) {
                running.refresh();
            } else if (!remote && (running != null || starting)) {
                starting = false;
                context.stopService(new Intent(context, MusicCastService.class));
            }
        } catch (Exception e) {
            starting = false;
            FileLog.e(e); // started from the background where Android does not allow it: the link still works while the app lives
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        running = this;
        starting = false;
        if (Build.VERSION.SDK_INT >= 26) {
            final NotificationChannel channel = new NotificationChannel(CHANNEL, TgLang.tr("Пульт другого устройства"), NotificationManager.IMPORTANCE_LOW);
            channel.setShowBadge(false);
            getSystemService(NotificationManager.class).createNotificationChannel(channel);
        }
        ensureSession();
        try {
            final Notification notification = build();
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    // The media session (lock screen, headset) is the remote's only: on the host Telegram's own player has it.
    private void ensureSession() {
        final boolean remote = MusicCast.getInstance().getRole() == MusicCast.REMOTE;
        if (!remote) {
            if (session != null) {
                try {
                    session.setActive(false);
                    session.release();
                } catch (Exception ignore) {
                }
                session = null;
                volumeProvider = null;
            }
            return;
        }
        if (session != null) return;
        try {
            session = new MediaSessionCompat(getApplicationContext(), "tgcheckCastRemote");
            session.setCallback(new MediaSessionCompat.Callback() {
                @Override
                public void onPlay() {
                    MusicCast.getInstance().remoteCommand("play", 0);
                }

                @Override
                public void onPause() {
                    MusicCast.getInstance().remoteCommand("pause", 0);
                }

                @Override
                public void onSkipToNext() {
                    MusicCast.getInstance().remoteCommand("next", 0);
                }

                @Override
                public void onSkipToPrevious() {
                    MusicCast.getInstance().remoteCommand("prev", 0);
                }

                @Override
                public void onSeekTo(long pos) {
                    MusicCast.getInstance().remoteCommand("seek", (int) (pos / 1000));
                }

                @Override
                public void onStop() {
                    MusicCast.getInstance().disconnect();
                }
            });
            volumeProvider = new androidx.media.VolumeProviderCompat(androidx.media.VolumeProviderCompat.VOLUME_CONTROL_ABSOLUTE, 100,
                    (int) Math.round(MusicCast.getInstance().getVolume() * 100)) {
                @Override
                public void onSetVolumeTo(int volume) {
                    MusicCast.getInstance().setVolume(volume / 100.0);
                    setCurrentVolume(Math.max(0, Math.min(100, volume)));
                }

                @Override
                public void onAdjustVolume(int direction) {
                    if (direction == 0) return;
                    MusicCast.getInstance().volumeKey(direction > 0);
                    setCurrentVolume((int) Math.round(MusicCast.getInstance().getVolume() * 100));
                }
            };
            session.setPlaybackToRemote(volumeProvider);
            session.setActive(true);
        } catch (Exception e) {
            FileLog.e(e);
            session = null;
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        final MusicCast cast = MusicCast.getInstance();
        final String action = intent != null ? intent.getAction() : null;
        if (action != null) {
            switch (action) {
                case ACTION_PREV:
                    cast.remoteCommand("prev", 0);
                    break;
                case ACTION_TOGGLE:
                    cast.remoteCommand(cast.isRemotePlaying() ? "pause" : "play", 0);
                    break;
                case ACTION_NEXT:
                    cast.remoteCommand("next", 0);
                    break;
                case ACTION_STOP:
                    cast.disconnect();
                    break;
                case ACTION_LIKE:
                    cast.remoteCommand("like", cast.isRemoteLiked() ? 0 : 1);
                    break;
            }
        }
        if (cast.getRole() == MusicCast.IDLE) {
            stopSelf();
        } else {
            refresh();
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        if (running == this) running = null;
        if (session != null) {
            try {
                session.setActive(false);
                session.release();
            } catch (Exception ignore) {
            }
            session = null;
        }
        try {
            stopForeground(true);
        } catch (Exception ignore) {
        }
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // The cover of the song of the host (found by performer and title, as everywhere): loaded once in the background, then
    // the notification and the lock screen are refreshed with it.
    private static String coverUrl, coverLoading;
    private static android.graphics.Bitmap coverPicture;

    private static android.graphics.Bitmap coverBitmap(MusicCast.Song song) {
        if (song == null) return null;
        final String url = MusicHub.getInstance(UserConfig.selectedAccount).coverFor(song.track());
        if (url == null || !url.startsWith("http")) return null;
        if (url.equals(coverUrl)) return coverPicture;
        if (!url.equals(coverLoading)) {
            coverLoading = url;
            Utilities.globalQueue.postRunnable(() -> {
                android.graphics.Bitmap bitmap = null;
                try {
                    final java.net.HttpURLConnection connection = (java.net.HttpURLConnection) new java.net.URL(url).openConnection();
                    connection.setConnectTimeout(10_000);
                    connection.setReadTimeout(15_000);
                    try (java.io.InputStream in = connection.getInputStream()) {
                        bitmap = android.graphics.BitmapFactory.decodeStream(in);
                    }
                    if (bitmap != null && Math.max(bitmap.getWidth(), bitmap.getHeight()) > 512) {
                        final float scale = 512f / Math.max(bitmap.getWidth(), bitmap.getHeight());
                        bitmap = android.graphics.Bitmap.createScaledBitmap(bitmap, Math.round(bitmap.getWidth() * scale), Math.round(bitmap.getHeight() * scale), true);
                    }
                } catch (Throwable e) {
                    FileLog.e(e);
                }
                final android.graphics.Bitmap loaded = bitmap;
                AndroidUtilities.runOnUIThread(() -> {
                    if (!url.equals(coverLoading)) return;
                    coverLoading = null;
                    coverUrl = url;
                    coverPicture = loaded;
                    if (running != null) running.refresh();
                });
            });
        }
        return null;
    }

    private void refresh() {
        if (volumeProvider != null && MusicCast.getInstance().getRole() == MusicCast.REMOTE) {
            final int volume = (int) Math.round(MusicCast.getInstance().getVolume() * 100);
            if (volumeProvider.getCurrentVolume() != volume) volumeProvider.setCurrentVolume(volume);
        }
        try {
            ((NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE)).notify(NOTIFICATION_ID, build());
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private PendingIntent action(String action, int code) {
        final Intent intent = new Intent(this, MusicCastService.class).setAction(action);
        return PendingIntent.getService(this, code, intent, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    /** The song of the host in the media session (lock screen, system controls) and in the notification. */
    private Notification build() {
        final MusicCast cast = MusicCast.getInstance();
        ensureSession();
        if (cast.getRole() == MusicCast.HOST) {
            // the host: one quiet line while the link lasts, "Отключить" ends it
            final Intent open = new Intent(this, LaunchActivity.class).setAction("com.tmessages.openplayer").addCategory(Intent.CATEGORY_LAUNCHER);
            final PendingIntent content = PendingIntent.getActivity(this, 3, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
            final Notification.Builder host = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this);
            host.setSmallIcon(R.drawable.tgmusic_notification)
                    .setContentTitle(TgLang.tr("Управляет %1", cast.getPeerName() != null ? cast.getPeerName() : ""))
                    .setContentIntent(content)
                    .setOngoing(true)
                    .setOnlyAlertOnce(true)
                    .setShowWhen(false)
                    .addAction(new Notification.Action.Builder(0, TgLang.tr("Отключить"), action(ACTION_STOP, 13)).build());
            return host.build();
        }
        final MusicCast.Song song = cast.getShownSong();
        final boolean playing = cast.isRemotePlaying(), busy = cast.isRemoteBusy();
        final String title = TgLang.tr("Играет на %1", cast.getPeerName() != null ? cast.getPeerName() : "");
        final String text = song != null ? MusicCast.songText(song.artist, song.title) : "";
        if (session != null) {
            final MediaMetadataCompat.Builder meta = new MediaMetadataCompat.Builder()
                    .putString(MediaMetadataCompat.METADATA_KEY_TITLE, song != null ? song.title : "")
                    .putString(MediaMetadataCompat.METADATA_KEY_ARTIST, song != null ? song.artist : "")
                    .putString(MediaMetadataCompat.METADATA_KEY_ALBUM, title)
                    .putLong(MediaMetadataCompat.METADATA_KEY_DURATION, cast.getRemoteDuration() * 1000L);
            final android.graphics.Bitmap art = coverBitmap(song);
            if (art != null) meta.putBitmap(MediaMetadataCompat.METADATA_KEY_ALBUM_ART, art);
            session.setMetadata(meta.build());
            long actions = PlaybackStateCompat.ACTION_PLAY | PlaybackStateCompat.ACTION_PAUSE | PlaybackStateCompat.ACTION_PLAY_PAUSE | PlaybackStateCompat.ACTION_STOP;
            if (!busy) {
                actions |= PlaybackStateCompat.ACTION_SKIP_TO_NEXT | PlaybackStateCompat.ACTION_SKIP_TO_PREVIOUS | PlaybackStateCompat.ACTION_SEEK_TO;
            }
            session.setPlaybackState(new PlaybackStateCompat.Builder()
                    .setState(playing ? PlaybackStateCompat.STATE_PLAYING : PlaybackStateCompat.STATE_PAUSED, cast.getRemotePositionMs(),
                            playing ? 1f : 0f, SystemClock.elapsedRealtime())
                    .setActions(actions)
                    .build());
        }
        final Intent open = new Intent(this, LaunchActivity.class).setAction("com.tmessages.openplayer").addCategory(Intent.CATEGORY_LAUNCHER);
        final PendingIntent content = PendingIntent.getActivity(this, 3, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        final Notification.Builder builder = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this);
        builder.setSmallIcon(R.drawable.tgmusic_notification)
                .setContentTitle(song != null ? song.title : title)
                .setContentText(song != null ? song.artist : "")
                .setSubText(title)
                .setContentIntent(content)
                .setDeleteIntent(action(ACTION_STOP, 13))
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .addAction(new Notification.Action.Builder(cast.isRemoteLiked() ? R.drawable.tgcheck_like_filled : R.drawable.tgcheck_like,
                        cast.isRemoteLiked() ? TgLang.tr("Убрать из музыки профиля") : TgLang.tr("Нравится"), action(ACTION_LIKE, 14)).build())
                .addAction(new Notification.Action.Builder(R.drawable.ic_action_previous, TgLang.tr("Предыдущая"), action(ACTION_PREV, 10)).build())
                .addAction(new Notification.Action.Builder(playing ? R.drawable.ic_action_pause : R.drawable.ic_action_play,
                        playing ? TgLang.tr("Пауза") : TgLang.tr("Играть"), action(ACTION_TOGGLE, 11)).build())
                .addAction(new Notification.Action.Builder(R.drawable.ic_action_next, TgLang.tr("Следующая"), action(ACTION_NEXT, 12)).build())
                .addAction(new Notification.Action.Builder(0, TgLang.tr("Отключиться"), action(ACTION_STOP, 13)).build());
        final android.graphics.Bitmap picture = coverBitmap(song);
        if (picture != null) builder.setLargeIcon(picture);
        final Notification.MediaStyle style = new Notification.MediaStyle().setShowActionsInCompactView(1, 2, 3);
        if (session != null) style.setMediaSession((android.media.session.MediaSession.Token) session.getSessionToken().getToken());
        builder.setStyle(style);
        return builder.build();
    }
}
