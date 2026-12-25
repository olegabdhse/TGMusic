package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.animation.ValueAnimator;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.text.TextUtils;

import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Collections;
import android.util.TypedValue;
import android.view.GestureDetector;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.animation.DecelerateInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.OverScroller;
import android.widget.TextView;

import androidx.annotation.NonNull;
import androidx.core.graphics.ColorUtils;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowInsetsCompat;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.ImageLocation;
import org.telegram.messenger.MediaController;
import org.telegram.messenger.MessageObject;
import org.telegram.messenger.MusicCast;
import org.telegram.messenger.MusicHub;
import org.telegram.messenger.MusicLyrics;
import org.telegram.messenger.NotificationCenter;
import org.telegram.messenger.R;
import org.telegram.messenger.SharedConfig;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.UserConfig;
import org.telegram.ui.Components.AudioPlayerAlert;
import org.telegram.ui.Components.BackupImageView;
import org.telegram.ui.Components.CubicBezierInterpolator;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.PlayPauseDrawable;

/**
 * The full-screen player, like the one of Yandex Music: a big cover, the song, the seek line and the buttons on a dark
 * background in the colors of the cover. "Текст" opens the words in time (karaoke): the sung line is lit word by word,
 * a tap on a line goes to it. Opens from the player of the Music tab and from Telegram's player (a tap on the cover);
 * a swipe down or Back closes it.
 */
public class MusicFullPlayer extends Dialog implements NotificationCenter.NotificationCenterDelegate, MusicLyrics.Listener, MusicCast.Listener {

    private static MusicFullPlayer current;

    /** Opens the page over everything for the song that plays now (nothing when no music plays). */
    public static void show(Context context) {
        show(context, null);
    }

    /** from: the small cover it was opened from; the big one comes out of it and goes back into it. */
    public static void show(Context context, View from) {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        if (context == null || (playing == null || !playing.isMusic()) && !remote()) return; // a remote shows the song of its host
        if (current != null && current.isShowing()) return;
        current = new MusicFullPlayer(context);
        current.source = from != null ? new WeakReference<>(from) : null;
        try {
            current.show();
        } catch (Exception e) {
            current = null;
        }
    }

    private static final int DEFAULT_TOP = 0xFF343844, DEFAULT_BOTTOM = 0xFF17191F;
    private static final int LIKED = 0xFFFF4F6B;

    private final Page page;
    private final Backdrop backdrop;
    private final LinearLayout coverPage, lyricsPage;
    private final BackupImageView cover, smallCover;
    private final TextView title, artist, smallTitle, smallArtist, position, duration, lyricsStatus;
    private final MorphPill lyricsButton;
    private final SeekLine seekLine;
    private final MusicVolumeLine volumeLine;
    private final ImageView repeatButton;
    private final Glyph heart;
    private final Glyph nextButton; // hidden while nothing comes after the song
    private Glyph previousButton;
    private final PlayPauseDrawable playDrawable;
    private final LyricsView lyricsView;

    private final LinearLayout castRow;
    private final TextView castText, castAction;
    private MessageObject shown;
    private MusicHub.Track track;
    private boolean lyricsOpen, closing, colorsTaken;
    private int lastSecond = -1;
    private WeakReference<View> source;
    private LinearLayout content;
    private FrameLayout middle, coverBox, smallBox;
    private LinearLayout smallRow;
    private View coverFrame;

    private MusicFullPlayer(Context context) {
        super(context, R.style.TransparentDialog);

        page = new Page(context);
        backdrop = new Backdrop(context);
        page.addView(backdrop, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        content = new LinearLayout(context);
        content.setOrientation(LinearLayout.VERTICAL);
        page.addView(content, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        ViewCompat.setOnApplyWindowInsetsListener(page, (v, insets) -> {
            final Insets bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() | WindowInsetsCompat.Type.displayCutout());
            content.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return WindowInsetsCompat.CONSUMED;
        });

        // ---- the top: close and "now playing"
        final FrameLayout top = new FrameLayout(context);
        content.addView(top, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 52));
        final Glyph close = new Glyph(context, Glyph.CHEVRON);
        close.setOnClickListener(v -> dismiss());
        top.addView(close, LayoutHelper.createFrame(48, 48, Gravity.LEFT | Gravity.CENTER_VERTICAL, 8, 0, 0, 0));
        final TextView header = text(context, 13, false, 0xB3FFFFFF);
        header.setText(TgLang.tr("Сейчас играет"));
        header.setGravity(Gravity.CENTER);
        top.addView(header, LayoutHelper.createFrame(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER));
        // cast: another device with TGMusic plays, this one is its remote (or the other way round)
        final MusicCastButton castButton = new MusicCastButton(context, 22);
        castButton.setColors(0xFFFFFFFF, 0xFF5FD38A);
        castButton.setBackground(org.telegram.ui.ActionBar.Theme.createSelectorDrawable(0x22FFFFFF, 1));
        top.addView(castButton, LayoutHelper.createFrame(48, 48, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, 8, 0));

        // "Играет на …" / "Управляет … · Отключить" while linked
        castRow = new LinearLayout(context);
        castRow.setOrientation(LinearLayout.HORIZONTAL);
        castRow.setGravity(Gravity.CENTER);
        castRow.setVisibility(View.GONE);
        castRow.setOnClickListener(v -> MusicCastSheet.open(getContext()));
        content.addView(castRow, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 34, 20, 0, 20, 4));
        castText = text(context, 13, true, 0xFF5FD38A);
        castText.setGravity(Gravity.CENTER);
        castRow.addView(castText, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, 1f));
        castAction = text(context, 13, true, 0xFFFFFFFF);
        castAction.setText(TgLang.tr("Отключить"));
        castAction.setPadding(dp(12), dp(5), dp(12), dp(5));
        final GradientDrawable castPill = new GradientDrawable();
        castPill.setColor(0x2EFFFFFF);
        castPill.setCornerRadius(dp(14));
        castAction.setBackground(castPill);
        castAction.setOnClickListener(v -> MusicCast.getInstance().disconnect());
        castRow.addView(castAction, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, 10, 0, 0, 0));

        // ---- the middle: the cover, or the words
        middle = new FrameLayout(context);
        content.addView(middle, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 0, 1f));

        coverPage = new LinearLayout(context);
        coverPage.setOrientation(LinearLayout.VERTICAL);
        middle.addView(coverPage, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        forYouStrip = new ForYouStrip(context);
        coverPage.addView(forYouStrip, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 20, 0, 20, 14));

        final SquareFrame coverFrame = new SquareFrame(context);
        this.coverFrame = coverFrame;
        coverPage.addView(coverFrame, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 0, 1f));
        coverBox = new FrameLayout(context);
        MusicActivity.roundCorners(coverBox, dp(14));
        if (Build.VERSION.SDK_INT >= 21) coverBox.setElevation(dp(10));
        coverFrame.addView(coverBox);
        coverBox.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        cover = new BackupImageView(context);
        MusicActivity.smoothCovers(cover);
        coverBox.addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        // the chosen song starts on the other device: the mark over the cover until it plays there
        starting = new org.telegram.ui.Components.CastStartingView(context);
        starting.setRadius(dp(14));
        coverBox.addView(starting, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        // the colors of the page come from the cover, a sharp one or its small picture
        cover.getImageReceiver().setDelegate((receiver, set, thumb, memCache) -> {
            if (set && receiver.getBitmap() != null) takeColors(receiver.getBitmap(), thumb);
        });

        title = text(context, 22, true, 0xFFFFFFFF);
        coverPage.addView(title, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 28, 18, 28, 0));
        artist = text(context, 16, false, 0xB3FFFFFF);
        // v2.1: the artist, and the volume on its right (the host's while this device is its remote)
        final LinearLayout artistRow = new LinearLayout(context);
        artistRow.setOrientation(LinearLayout.HORIZONTAL);
        artistRow.setGravity(Gravity.CENTER_VERTICAL);
        coverPage.addView(artistRow, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 28, 4, 22, 6));
        artistRow.addView(artist, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f));
        final MusicVolumeLine.Speaker speaker = new MusicVolumeLine.Speaker(context);
        speaker.setColor(0xB3FFFFFF);
        speaker.setOnClickListener(v -> toggleMute());
        artistRow.addView(speaker, LayoutHelper.createLinear(26, 24, 12, 0, 0, 0));
        volumeLine = new MusicVolumeLine(context, false);
        volumeLine.setColors(0xFFFFFFFF, 0x99FFFFFF, 0x40FFFFFF);
        artistRow.addView(volumeLine, LayoutHelper.createLinear(84, 24));

        lyricsPage = new LinearLayout(context);
        lyricsPage.setOrientation(LinearLayout.VERTICAL);
        lyricsPage.setVisibility(View.GONE);
        middle.addView(lyricsPage, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        smallRow = new LinearLayout(context);
        smallRow.setClipChildren(false); // the cover flies in from the big one
        smallRow.setOrientation(LinearLayout.HORIZONTAL);
        smallRow.setGravity(Gravity.CENTER_VERTICAL);
        smallRow.setOnClickListener(v -> setLyricsOpen(false));
        lyricsPage.addView(smallRow, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 24, 4, 24, 8));
        smallBox = new FrameLayout(context);
        MusicActivity.roundCorners(smallBox, dp(8));
        smallRow.addView(smallBox, LayoutHelper.createLinear(48, 48));
        smallBox.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        smallCover = new BackupImageView(context);
        MusicActivity.smoothCovers(smallCover);
        smallBox.addView(smallCover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        smallStarting = new org.telegram.ui.Components.CastStartingView(context);
        smallStarting.setRadius(dp(8));
        smallBox.addView(smallStarting, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        final LinearLayout smallTexts = new LinearLayout(context);
        smallTexts.setOrientation(LinearLayout.VERTICAL);
        smallRow.addView(smallTexts, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f, 12, 0, 0, 0));
        smallTitle = text(context, 15, true, 0xFFFFFFFF);
        smallTexts.addView(smallTitle);
        smallArtist = text(context, 13, false, 0xB3FFFFFF);
        smallTexts.addView(smallArtist);

        final FrameLayout lyricsBox = new FrameLayout(context);
        lyricsPage.addView(lyricsBox, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 0, 1f));
        lyricsView = new LyricsView(context);
        lyricsBox.addView(lyricsView, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        lyricsStatus = text(context, 16, false, 0x99FFFFFF);
        lyricsStatus.setSingleLine(false);
        lyricsStatus.setGravity(Gravity.CENTER);
        lyricsBox.addView(lyricsStatus, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER, 32, 0, 32, 0));

        // ---- the seek line and the times
        seekLine = new SeekLine(context);
        content.addView(seekLine, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 28, 22, 8, 22, 0));
        final FrameLayout times = new FrameLayout(context);
        content.addView(times, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 28, 0, 28, 0));
        position = text(context, 12, false, 0x99FFFFFF);
        times.addView(position, LayoutHelper.createFrame(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.LEFT));
        duration = text(context, 12, false, 0x99FFFFFF);
        times.addView(duration, LayoutHelper.createFrame(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.RIGHT));

        // ---- the buttons: repeat, previous, play, next, heart
        final LinearLayout buttons = new LinearLayout(context);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.CENTER_VERTICAL);
        content.addView(buttons, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 88, 12, 4, 12, 0));

        repeatButton = new ImageView(context);
        repeatButton.setScaleType(ImageView.ScaleType.CENTER);
        repeatButton.setOnClickListener(v -> {
            SharedConfig.setRepeatMode((SharedConfig.repeatMode + 1) % 3);
            updateRepeat();
            if (AudioPlayerAlert.instance != null) AudioPlayerAlert.instance.updateRepeatButton();
        });
        addButton(buttons, repeatButton, 48);

        final Glyph previous = new Glyph(context, Glyph.PREVIOUS);
        previous.setOnClickListener(v -> {
            if (remote()) MusicCast.getInstance().remoteCommand("prev", 0);
            else MediaController.getInstance().playPreviousMessage();
        });
        previousButton = previous;
        addButton(buttons, previous, 56);

        final FrameLayout play = new FrameLayout(context);
        final GradientDrawable circle = new GradientDrawable();
        circle.setShape(GradientDrawable.OVAL);
        circle.setColor(0xFFFFFFFF);
        play.setBackground(circle);
        final ImageView playIcon = new ImageView(context);
        playIcon.setScaleType(ImageView.ScaleType.CENTER);
        playIcon.setImageDrawable(playDrawable = new PlayPauseDrawable(30));
        playIcon.setColorFilter(new PorterDuffColorFilter(0xFF15161A, PorterDuff.Mode.SRC_IN));
        play.addView(playIcon, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        play.setOnClickListener(v -> {
            if (remote()) {
                final MusicCast cast = MusicCast.getInstance();
                cast.remoteCommand(cast.isRemotePlaying() ? "pause" : "play", 0);
                return;
            }
            final MediaController controller = MediaController.getInstance();
            final MessageObject playing = controller.getPlayingMessageObject();
            if (playing == null) return;
            if (controller.isMessagePaused()) controller.playMessage(playing);
            else controller.pauseMessage(playing);
        });
        addButton(buttons, play, 72);

        nextButton = new Glyph(context, Glyph.NEXT);
        nextButton.setOnClickListener(v -> {
            if (remote()) MusicCast.getInstance().remoteCommand("next", 0);
            else MediaController.getInstance().playNextMessage();
        });
        addButton(buttons, nextButton, 56);

        heart = new Glyph(context, Glyph.HEART);
        heart.setOnClickListener(v -> {
            if (remote()) { // the heart of the song of the host
                final MusicCast cast = MusicCast.getInstance();
                cast.remoteCommand("like", cast.isRemoteLiked() ? 0 : 1);
            } else {
                MusicHub.toggleFavoritePlaying();
            }
        });
        addButton(buttons, heart, 48);

        // ---- "Текст"
        lyricsButton = new MorphPill(context, TgLang.tr("Текст"), TgLang.tr("Скрыть текст"));
        lyricsButton.setOnClickListener(v -> setLyricsOpen(!lyricsOpen));
        content.addView(lyricsButton, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL, 0, 6, 0, 18));
        updateLyricsButton();
        for (ViewGroup group : new ViewGroup[]{content, middle, coverPage, coverFrame, lyricsPage}) {
            group.setClipChildren(false);
            group.setClipToPadding(false);
        }
    }

    private static float mutedFrom = 0.5f;

    /** The speaker by the artist: mutes, and gives back the volume it had. */
    private static void toggleMute() {
        final MusicCast cast = MusicCast.getInstance();
        final float v = (float) cast.getVolume();
        if (v > 0.01f) {
            mutedFrom = v;
            cast.setVolume(0);
        } else {
            cast.setVolume(Math.max(0.1f, mutedFrom));
        }
    }

    private static void addButton(LinearLayout row, View button, int size) {
        final FrameLayout cell = new FrameLayout(row.getContext());
        row.addView(cell, LayoutHelper.createLinear(0, LayoutHelper.MATCH_PARENT, 1f));
        cell.addView(button, LayoutHelper.createFrame(size, size, Gravity.CENTER));
    }

    private static TextView text(Context context, int size, boolean bold, int color) {
        final TextView view = new TextView(context);
        view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
        view.setTextColor(color);
        view.setSingleLine(true);
        view.setEllipsize(TextUtils.TruncateAt.END);
        if (bold) view.setTypeface(AndroidUtilities.bold());
        // a soft shade under the letters: readable on any cover color
        view.setShadowLayer(dp(6), 0, dp(1), 0x40000000);
        return view;
    }

    // ===================================================================== The window

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final Window window = getWindow();
        window.setWindowAnimations(R.style.DialogNoAnimation);
        setContentView(page, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        final WindowManager.LayoutParams params = window.getAttributes();
        params.width = ViewGroup.LayoutParams.MATCH_PARENT;
        params.height = ViewGroup.LayoutParams.MATCH_PARENT;
        params.gravity = Gravity.TOP | Gravity.LEFT;
        params.dimAmount = 0;
        params.flags &= ~WindowManager.LayoutParams.FLAG_DIM_BEHIND;
        params.flags |= WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN | WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS;
        AndroidUtilities.applyEdgeToEdgeLayoutParams(params);
        window.setAttributes(params);
        page.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        if (Build.VERSION.SDK_INT < 35) {
            window.setStatusBarColor(Color.TRANSPARENT);
            window.setNavigationBarColor(Color.TRANSPARENT);
        }
        AndroidUtilities.setLightStatusBar(window, false);
        AndroidUtilities.setLightNavigationBar(this, false);

        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            final NotificationCenter center = NotificationCenter.getInstance(a);
            center.addObserver(this, NotificationCenter.messagePlayingDidStart);
            center.addObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
            center.addObserver(this, NotificationCenter.messagePlayingDidReset);
            center.addObserver(this, NotificationCenter.musicIdsLoaded);
        }
        MusicLyrics.addListener(this);
        MusicCast.getInstance().addListener(this);
        hub().addListener(remoteCovers);
        onCastChanged();
        hub().addListener(forYouStrip);
        forYouStrip.onMusicChanged();
        bind();

        // the cover comes out of the small one it was opened from, the rest comes in row by row (as the news do)
        backdrop.setAlpha(0f);
        for (View part : parts(false)) part.setAlpha(0f);
        coverBox.setAlpha(0f);
        onNextDraw(page, this::animateOpen);
        page.post(ticker);
    }

    // v2.1: the volume keys while this device is a remote: the volume of the host
    @Override
    public boolean onKeyDown(int keyCode, @NonNull KeyEvent event) {
        if ((keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN)
                && MusicCast.getInstance().volumeKey(keyCode == KeyEvent.KEYCODE_VOLUME_UP)) {
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, @NonNull KeyEvent event) {
        if ((keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) && remote()) return true;
        return super.onKeyUp(keyCode, event);
    }

    @Override
    public void onBackPressed() {
        dismiss();
    }

    @Override
    public void dismiss() {
        if (closing) return;
        closing = true;
        page.removeCallbacks(ticker);
        // v2.0: the arrow down (and back) take the page down, the way it is hidden; the cover does not fly back
        page.animate().cancel();
        page.animate().translationY(Math.max(page.getHeight(), dp(400))).setDuration(320)
                .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).withEndAction(this::close).start();
    }

    private void close() {
        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            final NotificationCenter center = NotificationCenter.getInstance(a);
            center.removeObserver(this, NotificationCenter.messagePlayingDidStart);
            center.removeObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
            center.removeObserver(this, NotificationCenter.messagePlayingDidReset);
            center.removeObserver(this, NotificationCenter.musicIdsLoaded);
        }
        MusicLyrics.removeListener(this);
        MusicCast.getInstance().removeListener(this);
        hub().removeListener(remoteCovers);
        hub().removeListener(forYouStrip);
        if (current == this) current = null;
        try {
            super.dismiss();
        } catch (Exception ignore) {
        }
    }

    @Override
    public void didReceivedNotification(int id, int account, Object... args) {
        if (closing) return;
        bind();
    }

    private static boolean remote() {
        return MusicCast.getInstance().isElsewhere();
    }

    // a cover of a song of the host was found
    private final MusicHub.Listener remoteCovers = () -> {
        if (!closing && remote()) bind(); // the key holds the cover's address: only a new one is set
    };

    @Override
    public void onCastChanged() {
        if (!closing) bind();
        if (!closing) forYouStrip.onMusicChanged(); // the host's "For you" came, or ours is back
        final MusicCast cast = MusicCast.getInstance();
        final int role = cast.getRole();
        castRow.setVisibility(role == MusicCast.IDLE && !cast.isDevice() ? View.GONE : View.VISIBLE);
        if (cast.isElsewhere()) {
            castText.setText(cast.getElsewhereText());
            castAction.setVisibility(View.GONE);
        } else if (role == MusicCast.HOST) {
            castText.setText(TgLang.tr("Управляет %1", cast.getPeerName()));
            castAction.setVisibility(View.VISIBLE);
        }
    }

    @Override
    public void onLyricsChanged() {
        if (!closing) loadLyrics();
    }

    // ===================================================================== "For you" above the cover

    private final ForYouStrip forYouStrip;

    private static MusicHub hub() {
        return MusicHub.getInstance(UserConfig.selectedAccount);
    }

    // The four songs of "For you" in a row, as on the page: a tap plays them as the page does; when the hub swaps one of
    // them for a new one, its tile fades out and comes back with the new song.
    private class ForYouStrip extends LinearLayout implements MusicHub.Listener {

        private final LinearLayout row;
        private final ForYouTile[] tiles = new ForYouTile[4];

        ForYouStrip(Context context) {
            super(context);
            setOrientation(VERTICAL);
            final TextView header = text(context, 15, true, 0xFFFFFFFF);
            header.setText(TgLang.tr("Для вас"));
            addView(header, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 4, 0, 4, 8));
            row = new LinearLayout(context);
            row.setOrientation(HORIZONTAL);
            addView(row, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));
            for (int i = 0; i < tiles.length; i++) {
                tiles[i] = new ForYouTile(context);
                row.addView(tiles[i], LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f, i == 0 ? 0 : 10, 0, 0, 0));
            }
            setVisibility(GONE);
        }

        @Override
        public void onMusicChanged() {
            if (closing) return;
            final ArrayList<MusicHub.Track> list = MusicCast.getInstance().forYou(hub()); // the host's while a remote
            setVisibility(list.isEmpty() ? GONE : VISIBLE);
            for (int i = 0; i < tiles.length; i++) {
                tiles[i].set(i < list.size() ? list.get(i) : null, list);
            }
        }
    }

    private class ForYouTile extends LinearLayout {

        private final BackupImageView image;
        private final TextView name, by;
        private MusicHub.Track track;
        private String shownKey, shownCover, filledKey; // filledKey: the song the tile really shows (a swap may wait)

        ForYouTile(Context context) {
            super(context);
            setOrientation(VERTICAL);
            final FrameLayout square = new FrameLayout(context) {
                @Override
                protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
                    super.onMeasure(widthMeasureSpec, widthMeasureSpec);
                }
            };
            addView(square, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));
            final FrameLayout box = new FrameLayout(context);
            MusicActivity.roundCorners(box, dp(8));
            square.addView(box, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            box.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            image = new BackupImageView(context);
            MusicActivity.smoothCovers(image);
            box.addView(image, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            name = text(context, 12, true, 0xFFFFFFFF);
            name.setSingleLine(true);
            name.setEllipsize(TextUtils.TruncateAt.END);
            addView(name, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 0, 6, 0, 0));
            by = text(context, 11, false, 0xB3FFFFFF);
            by.setSingleLine(true);
            by.setEllipsize(TextUtils.TruncateAt.END);
            addView(by, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));
        }

        void set(MusicHub.Track value, ArrayList<MusicHub.Track> list) {
            track = value;
            setOnClickListener(value == null ? null : v -> hub().play(list, value));
            final String key = value != null ? value.key() : null;
            final String cover = value != null ? hub().coverFor(value) : null;
            if (TextUtils.equals(key, shownKey)) {
                if (TextUtils.equals(key, filledKey) && !TextUtils.equals(cover, shownCover)) showCover(cover);
                return;
            }
            final boolean first = shownKey == null;
            shownKey = key;
            if (first || getAlpha() == 0f) {
                fill(value, cover);
                return;
            }
            animate().cancel();
            // the new cover is loaded first (with the filter the tile draws it with): the tile never comes back empty
            hub().preloadTrackCover(value, "120_120", () -> { // its final cover, the strict search waited for (3 s at most)
                if (track != value || closing) return;
                animate().cancel();
                setAlpha(1f);
                // v2.0: the old song melts into the new one (no dip to an empty tile)
                MusicActivity.melt(this, 520);
                fill(value, hub().coverFor(value));
            });
        }

        private void fill(MusicHub.Track value, String cover) {
            setVisibility(value == null ? INVISIBLE : VISIBLE);
            setAlpha(1f);
            filledKey = value != null ? value.key() : null;
            if (value == null) return;
            name.setText(value.title);
            by.setText(value.artist);
            showCover(cover);
        }

        private void showCover(String cover) {
            shownCover = cover;
            if (TextUtils.isEmpty(cover)) image.setImageDrawable(null);
            else image.setImage(ImageLocation.getForPath(cover), "120_120", null, null, null, 0, 1, track);
        }
    }

    // ===================================================================== The song

    // While this device is the remote of another one: the song of the host, its words, and the buttons control it.
    private String shownRemote;
    private org.telegram.ui.Components.CastStartingView starting, smallStarting;

    private void bindRemote() {
        final MusicCast cast = MusicCast.getInstance();
        // the chosen song shows at once, with the starting mark, until it plays on the other device
        final MusicCast.Song song = cast.getShownSong();
        final boolean pending = cast.isRemotePending();
        starting.setStarting(pending, true);
        smallStarting.setStarting(pending, true);
        seekLine.setStarting(pending ? cast.getPendingStarted() : 0);
        castText.setText(cast.getElsewhereText());
        final MusicHub hub = hub();
        final String known = song != null ? hub.coverFor(song.track()) : null;
        final String key = song != null ? song.artist + "|" + song.title + "|" + known : "";
        shown = null;
        if (!key.equals(shownRemote)) {
            final boolean sameSong = shownRemote != null && song != null && shownRemote.startsWith(song.artist + "|" + song.title + "|");
            shownRemote = key;
            if (!sameSong) {
                org.telegram.ui.Components.CastStartingView.swapText(title, song != null ? song.title : "…", true);
                org.telegram.ui.Components.CastStartingView.swapText(artist, song != null ? song.artist : "", true);
                smallTitle.setText(song != null ? song.title : "…");
                smallArtist.setText(song != null ? song.artist : "");
            }
            colorsTaken = false;
            if (!TextUtils.isEmpty(known)) {
                cover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, null);
                smallCover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, null);
            } else {
                cover.setImageDrawable(null);
                smallCover.setImageDrawable(null);
                backdrop.setColors(DEFAULT_TOP, DEFAULT_BOTTOM);
            }
            if (!sameSong) {
                track = song != null ? song.track() : null;
                lastSecond = -1;
                loadLyrics();
            }
        }
        duration.setText(AndroidUtilities.formatShortDuration(cast.getRemoteDuration()));
        playDrawable.setPause(cast.isRemotePlaying(), true);
        // another app: it has no heart and no repeat for us (the places stay, the buttons do not move)
        heart.setVisibility(cast.isDevice() ? View.INVISIBLE : View.VISIBLE);
        repeatButton.setVisibility(cast.isDevice() ? View.INVISIBLE : View.VISIBLE);
        heart.setFilled(cast.isRemoteLiked());
        heart.setColor(cast.isRemoteLiked() ? LIKED : 0xFFFFFFFF);
        nextButton.setVisibility(View.VISIBLE);
        nextButton.setAlpha(1f); // never waits: a new choice replaces the last one
        if (previousButton != null) previousButton.setAlpha(1f);
        tick();
    }

    private void bind() {
        if (remote()) {
            bindRemote();
            return;
        }
        if (shownRemote != null) {
            shownRemote = null;
            starting.setStarting(false, false);
            smallStarting.setStarting(false, false);
            seekLine.setStarting(0);
            title.animate().cancel();
            artist.animate().cancel();
            title.setAlpha(1f);
            title.setTranslationY(0);
            artist.setAlpha(1f);
            artist.setTranslationY(0);
            heart.setVisibility(View.VISIBLE);
            repeatButton.setVisibility(View.VISIBLE);
            nextButton.setAlpha(1f);
            if (previousButton != null) previousButton.setAlpha(1f);
        }
        final MediaController controller = MediaController.getInstance();
        final MessageObject playing = controller.getPlayingMessageObject();
        if (playing == null || !playing.isMusic()) {
            dismiss();
            return;
        }
        final boolean same = shown != null && shown.getDocument() != null && playing.getDocument() != null
                && shown.getDocument().id == playing.getDocument().id;
        final boolean another = shown != null && !same; // the next song while the page is open: it flows in
        shown = playing;
        final MusicHub hub = MusicHub.getInstance(playing.currentAccount);
        if (!same) {
            track = hub.fromMessage(playing);
            final String name = !TextUtils.isEmpty(track.title) ? track.title : playing.getMusicTitle();
            final String who = !TextUtils.isEmpty(track.artist) ? track.artist : playing.getMusicAuthor();
            if (another) {
                org.telegram.ui.Components.CastStartingView.swapText(title, name, true);
                org.telegram.ui.Components.CastStartingView.swapText(artist, who, true);
                org.telegram.ui.Components.CastStartingView.swapText(smallTitle, name, true);
                org.telegram.ui.Components.CastStartingView.swapText(smallArtist, who, true);
            } else {
                title.setText(name);
                artist.setText(who);
                smallTitle.setText(name);
                smallArtist.setText(who);
            }
            final String known = hub.coverOf(playing);
            colorsTaken = false;
            if (known != null) {
                cover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, playing);
                smallCover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, playing);
            } else {
                MusicActivity.setCover(cover, playing);
                MusicActivity.setCover(smallCover, playing);
            }
            // no picture at all: the page stays in its own dark colors
            final MessageObject bound = playing;
            AndroidUtilities.runOnUIThread(() -> {
                if (shown == bound && !colorsTaken && cover.getImageReceiver().getBitmap() == null) {
                    backdrop.setColors(DEFAULT_TOP, DEFAULT_BOTTOM);
                }
            }, 1500);
            final int seconds = Math.max(0, (int) playing.getDuration());
            duration.setText(AndroidUtilities.formatShortDuration(seconds));
            lastSecond = -1;
            loadLyrics();
        }
        playDrawable.setPause(!controller.isMessagePaused(), same);
        final boolean favorite = hub.isFavorite(playing);
        heart.setFilled(favorite);
        heart.setColor(favorite ? LIKED : 0xFFFFFFFF);
        nextButton.setVisibility(controller.hasNextMusic() ? View.VISIBLE : View.INVISIBLE);
        updateRepeat();
        tick();
    }

    private void updateRepeat() {
        final int icon;
        switch (SharedConfig.repeatMode) {
            case 1: icon = R.drawable.player_new_repeatall; break;
            case 2: icon = R.drawable.player_new_repeatone; break;
            default: icon = R.drawable.player_new_repeat_off; break;
        }
        repeatButton.setImageResource(icon);
        repeatButton.setColorFilter(new PorterDuffColorFilter(SharedConfig.repeatMode == 0 ? 0x80FFFFFF : 0xFFFFFFFF, PorterDuff.Mode.SRC_IN));
    }

    // The player tells its position a few times a second: between that the position runs on by the clock (as on the
    // desktop), so the lit words move every frame and not in steps.
    private long seenRaw = -1, seenAt;

    private long positionMs() {
        if (remote()) return MusicCast.getInstance().getRemotePositionMs();
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        if (playing == null) return 0;
        long raw = MediaController.getInstance().getProgressMs(playing);
        if (raw < 0) raw = playing.audioProgressSec * 1000L;
        final long now = android.os.SystemClock.elapsedRealtime();
        if (raw != seenRaw) {
            seenRaw = raw;
            seenAt = now;
        }
        if (MediaController.getInstance().isMessagePaused()) {
            return raw;
        }
        return raw + Math.min(now - seenAt, 250); // a short guess only: a stalled player must not run the words ahead
    }

    private long durationMs() {
        if (remote()) return MusicCast.getInstance().getRemoteDuration() * 1000L;
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        long ms = playing != null ? (long) (playing.getDuration() * 1000) : 0;
        if (ms <= 0) ms = Math.max(0, MediaController.getInstance().getDuration());
        return ms;
    }

    // The seek line and the time follow the player smoothly; the words have their own frames.
    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            if (closing) return;
            tick();
            page.postOnAnimationDelayed(this, 50);
        }
    };

    private void tick() {
        if (!remote()) {
            // v2.0: the song of this device loads (not heard yet): the same starting mark as for the other device
            final long since = MusicCast.localStartingSince();
            starting.setStarting(since != 0, true);
            smallStarting.setStarting(since != 0, true);
            seekLine.setStarting(since);
        }
        if (seekLine.dragging) return;
        final long total = durationMs();
        final long at = positionMs();
        seekLine.setProgress(total > 0 ? Math.min(1f, at / (float) total) : 0);
        final int second = (int) (at / 1000);
        if (second != lastSecond) {
            lastSecond = second;
            position.setText(AndroidUtilities.formatShortDuration(second));
        }
    }

    // ===================================================================== The words

    private void loadLyrics() {
        if (track == null) return;
        // the length of the file that plays: the words are matched to this very version of the song
        final long playingMs = durationMs();
        final long lengthMs = playingMs > 0 ? playingMs : track.duration * 1000L;
        final MusicLyrics.Track lyrics = MusicLyrics.get(track.artist, track.title, lengthMs);
        lyricsView.setTrack(lyrics);
        if (lyrics != null) {
            lyricsStatus.setVisibility(View.GONE);
        } else {
            lyricsStatus.setVisibility(View.VISIBLE);
            lyricsStatus.setText(MusicLyrics.isLooking(track.artist, track.title, lengthMs)
                    ? TgLang.tr("Ищем текст…")
                    : TgLang.tr("Для этой песни текста не нашлось"));
        }
    }

    private void updateLyricsButton() {
        lyricsButton.setText(lyricsOpen ? TgLang.tr("Скрыть текст") : TgLang.tr("Текст"), false);
    }

    // The words open: the big cover goes into the small one above them, the words come in from below; and back.
    private void setLyricsOpen(boolean open) {
        if (lyricsOpen == open) return;
        lyricsOpen = open;
        lyricsButton.setText(open ? TgLang.tr("Скрыть текст") : TgLang.tr("Текст"), true); // at once, with the scene
        final View in = open ? lyricsPage : coverPage;
        final View out = open ? coverPage : lyricsPage;
        out.animate().cancel();
        in.animate().cancel();
        in.setVisibility(View.VISIBLE);
        in.setAlpha(1f);
        in.setScaleX(1f);
        in.setScaleY(1f);
        final View flying = open ? smallBox : coverBox;
        final View from = open ? coverBox : smallBox;
        final ArrayList<View> coming = open ? lyricsParts() : coverParts();
        for (View part : coming) part.setAlpha(0f);
        flying.setAlpha(0f);
        if (open) lyricsView.jumpToSung();
        onNextDraw(page, () -> {
            final RectF a = new RectF(), b = new RectF();
            flying.setAlpha(1f);
            if (rectOf(from, a) && rectOf(flying, b)) {
                fly(flying, a, b, 420);
            }
            out.setPivotX(out.getWidth() / 2f);
            out.setPivotY(out.getHeight() / 3f);
            out.animate().alpha(0f).scaleX(.96f).scaleY(.96f).setDuration(220).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
                .withEndAction(() -> {
                    out.setVisibility(View.GONE);
                    out.setScaleX(1f);
                    out.setScaleY(1f);
                }).start();
            cascade(coming, 40);
        });
    }

    // ===================================================================== Opening and closing

    private static final int CASCADE_SHIFT = 24, CASCADE_STEP = 40, CASCADE_MS = 360;

    private void animateOpen() {
        final RectF from = new RectF(), to = new RectF();
        final View src = source != null ? source.get() : null;
        coverBox.setAlpha(1f);
        if (rectOf(src, from) && rectOf(coverBox, to)) {
            backdrop.animate().alpha(1f).setDuration(320).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
            fly(coverBox, from, to, 460);
            cascade(parts(false), 60);
        } else {
            // opened from a chat: the page comes up from below
            backdrop.setAlpha(1f);
            page.setTranslationY(AndroidUtilities.displaySize.y);
            page.animate().translationY(0).setDuration(380).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
            cascade(parts(false), 80);
        }
    }

    // Closed with the button or back (not dragged down): the cover goes back into the small one it came out of.
    private boolean animateClose() {
        final View src = source != null ? source.get() : null;
        final RectF from = new RectF(), to = new RectF();
        if (page.getTranslationY() != 0 || !rectOf(src, to)) return false;
        final View flying = lyricsOpen ? smallBox : coverBox;
        if (!rectOf(flying, from)) return false;
        for (View part : parts(true)) {
            if (part == flying || part == smallRow && lyricsOpen) continue;
            part.animate().cancel();
            part.animate().alpha(0f).translationY(dp(12)).setStartDelay(0).setDuration(160).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
        }
        if (lyricsOpen) {
            for (View part : lyricsParts()) {
                if (part != smallBox) part.animate().alpha(0f).setDuration(160).start();
            }
        }
        backdrop.animate().alpha(0f).setDuration(300).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
        flying.setPivotX(0);
        flying.setPivotY(0);
        flying.animate().cancel();
        flying.animate()
            .translationX(flying.getTranslationX() + to.left - from.left)
            .translationY(flying.getTranslationY() + to.top - from.top)
            .scaleX(flying.getScaleX() * to.width() / Math.max(1f, from.width()))
            .scaleY(flying.getScaleY() * to.height() / Math.max(1f, from.height()))
            .setStartDelay(0).setDuration(340).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
            .withEndAction(this::close).start();
        return true;
    }

    // The parts of the page that come in one after another: everything but the cover (and, with all, the words too).
    private ArrayList<View> parts(boolean all) {
        final ArrayList<View> result = new ArrayList<>();
        for (int i = 0; i < content.getChildCount(); i++) {
            final View child = content.getChildAt(i);
            if (child != middle && child.getVisibility() == View.VISIBLE) result.add(child);
        }
        if (all || !lyricsOpen) result.addAll(coverParts());
        if (all && lyricsOpen) result.addAll(lyricsParts());
        return result;
    }

    private ArrayList<View> coverParts() {
        final ArrayList<View> result = new ArrayList<>();
        for (int i = 0; i < coverPage.getChildCount(); i++) {
            final View child = coverPage.getChildAt(i);
            if (child != coverFrame && child.getVisibility() == View.VISIBLE) result.add(child);
        }
        return result;
    }

    private ArrayList<View> lyricsParts() {
        final ArrayList<View> result = new ArrayList<>();
        for (int i = 0; i < smallRow.getChildCount(); i++) {
            final View child = smallRow.getChildAt(i);
            if (child != smallBox) result.add(child);
        }
        for (int i = 0; i < lyricsPage.getChildCount(); i++) {
            final View child = lyricsPage.getChildAt(i);
            if (child != smallRow) result.add(child);
        }
        return result;
    }

    private static void cascade(ArrayList<View> views, long delay) {
        final ArrayList<View> sorted = new ArrayList<>(views);
        final int[] place = new int[2];
        final java.util.HashMap<View, Integer> tops = new java.util.HashMap<>();
        for (View v : sorted) {
            v.getLocationOnScreen(place);
            tops.put(v, place[1]);
        }
        Collections.sort(sorted, (a, b) -> Integer.compare(tops.get(a), tops.get(b)));
        for (int i = 0; i < sorted.size(); i++) {
            final View v = sorted.get(i);
            v.animate().cancel();
            v.setAlpha(0f);
            v.setTranslationY(dp(CASCADE_SHIFT));
            v.animate().alpha(1f).translationY(0).setStartDelay(delay + i * (long) CASCADE_STEP).setDuration(CASCADE_MS)
                .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
        }
    }

    // The view starts over the rectangle "from" and comes to its own place.
    private static void fly(View view, RectF from, RectF to, long duration) {
        view.animate().cancel();
        view.setPivotX(0);
        view.setPivotY(0);
        view.setScaleX(from.width() / Math.max(1f, to.width()));
        view.setScaleY(from.height() / Math.max(1f, to.height()));
        view.setTranslationX(from.left - to.left);
        view.setTranslationY(from.top - to.top);
        view.animate().scaleX(1f).scaleY(1f).translationX(0).translationY(0).setStartDelay(0).setDuration(duration)
            .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
    }

    // Where the view is on the screen now, as drawn (its own moves not counted).
    private static boolean rectOf(View view, RectF out) {
        if (view == null || !view.isAttachedToWindow() || !view.isShown() || view.getWidth() == 0) return false;
        final int[] place = new int[2];
        view.getLocationOnScreen(place);
        final float x = place[0] - view.getTranslationX(), y = place[1] - view.getTranslationY();
        out.set(x, y, x + view.getWidth(), y + view.getHeight());
        return true;
    }

    private static void onNextDraw(View view, Runnable action) {
        view.getViewTreeObserver().addOnPreDrawListener(new ViewTreeObserver.OnPreDrawListener() {
            @Override
            public boolean onPreDraw() {
                view.getViewTreeObserver().removeOnPreDrawListener(this);
                action.run();
                return true;
            }
        });
        view.invalidate();
    }

    // ===================================================================== The colors of the cover

    private void takeColors(Bitmap bitmap, boolean thumb) {
        if (colorsTaken && thumb) return; // the sharp one already gave them
        final int[] colors = coverColors(bitmap);
        if (colors == null) return;
        if (!thumb) colorsTaken = true;
        backdrop.setColors(colors[0], colors[1]);
    }

    // Two soft dark tones: the upper half and the lower half of the cover, its brighter colors weigh more.
    private static int[] coverColors(Bitmap source) {
        try {
            Bitmap bitmap = source;
            if (Build.VERSION.SDK_INT >= 26 && bitmap.getConfig() == Bitmap.Config.HARDWARE) {
                bitmap = bitmap.copy(Bitmap.Config.ARGB_8888, false);
            }
            final Bitmap small = Bitmap.createScaledBitmap(bitmap, 16, 16, true);
            final int[] pixels = new int[16 * 16];
            small.getPixels(pixels, 0, 16, 0, 0, 16, 16);
            final float[] hsv = new float[3];
            final float[][] sums = new float[2][4];
            for (int i = 0; i < pixels.length; i++) {
                final int c = pixels[i];
                if (Color.alpha(c) < 128) continue;
                Color.colorToHSV(c, hsv);
                final float weight = 0.15f + hsv[1] * hsv[2];
                final float[] sum = sums[i < pixels.length / 2 ? 0 : 1];
                sum[0] += Color.red(c) * weight;
                sum[1] += Color.green(c) * weight;
                sum[2] += Color.blue(c) * weight;
                sum[3] += weight;
            }
            if (sums[0][3] <= 0 || sums[1][3] <= 0) return null;
            final int top = Color.rgb((int) (sums[0][0] / sums[0][3]), (int) (sums[0][1] / sums[0][3]), (int) (sums[0][2] / sums[0][3]));
            final int bottom = Color.rgb((int) (sums[1][0] / sums[1][3]), (int) (sums[1][1] / sums[1][3]), (int) (sums[1][2] / sums[1][3]));
            return new int[]{tone(top, 0.46f), tone(bottom, 0.28f)};
        } catch (Throwable e) {
            return null;
        }
    }

    private static int tone(int color, float maxValue) {
        final float[] hsv = new float[3];
        Color.colorToHSV(color, hsv);
        if (hsv[1] > 0.12f) hsv[1] = Math.max(0.3f, Math.min(hsv[1], 0.7f));
        hsv[2] = Math.max(0.12f, Math.min(hsv[2] * 0.7f, maxValue));
        return Color.HSVToColor(hsv);
    }

    private static class Backdrop extends View {
        private final Paint paint = new Paint();
        private final Paint shade = new Paint();
        private int top = DEFAULT_TOP, bottom = DEFAULT_BOTTOM;
        private int fromTop = DEFAULT_TOP, fromBottom = DEFAULT_BOTTOM, toTop = DEFAULT_TOP, toBottom = DEFAULT_BOTTOM;
        private ValueAnimator animator;
        private int shaderHeight;

        Backdrop(Context context) {
            super(context);
        }

        void setColors(int newTop, int newBottom) {
            if (newTop == toTop && newBottom == toBottom) return;
            if (animator != null) animator.cancel();
            fromTop = top;
            fromBottom = bottom;
            toTop = newTop;
            toBottom = newBottom;
            animator = ValueAnimator.ofFloat(0f, 1f);
            animator.setDuration(450);
            animator.addUpdateListener(a -> {
                final float t = (float) a.getAnimatedValue();
                top = ColorUtils.blendARGB(fromTop, toTop, t);
                bottom = ColorUtils.blendARGB(fromBottom, toBottom, t);
                paint.setShader(null);
                invalidate();
            });
            animator.start();
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final int h = getHeight();
            if (paint.getShader() == null || shaderHeight != h) {
                shaderHeight = h;
                paint.setShader(new LinearGradient(0, 0, 0, h,
                        new int[]{top, bottom, ColorUtils.blendARGB(bottom, 0xFF000000, 0.55f)},
                        new float[]{0f, 0.55f, 1f}, Shader.TileMode.CLAMP));
                // darker under the texts and the buttons, and a little under the status bar
                shade.setShader(new LinearGradient(0, 0, 0, h,
                        new int[]{0x33000000, 0x00000000, 0x00000000, 0x73000000},
                        new float[]{0f, 0.12f, 0.45f, 1f}, Shader.TileMode.CLAMP));
            }
            canvas.drawRect(0, 0, getWidth(), h, paint);
            canvas.drawRect(0, 0, getWidth(), h, shade);
        }
    }

    // ===================================================================== The page and its swipe down

    private class Page extends FrameLayout {
        private final int slop;
        private float startX, startY;
        private boolean dragging, fromLyrics;
        private VelocityTracker velocity;

        Page(Context context) {
            super(context);
            slop = ViewConfiguration.get(context).getScaledTouchSlop();
        }

        private boolean inLyrics(MotionEvent event) {
            if (!lyricsOpen) return false;
            final Rect rect = new Rect();
            return lyricsView.getGlobalVisibleRect(rect) && rect.contains((int) event.getRawX(), (int) event.getRawY());
        }

        // Raw coordinates: the page itself moves under the finger.
        private boolean check(MotionEvent event) {
            final float dy = event.getRawY() - startY, dx = event.getRawX() - startX;
            if (!fromLyrics && dy > slop && dy > Math.abs(dx) * 1.5f) {
                dragging = true;
                startY = event.getRawY();
                if (velocity == null) velocity = VelocityTracker.obtain();
                return true;
            }
            return false;
        }

        @Override
        public boolean onInterceptTouchEvent(MotionEvent event) {
            if (closing) return true;
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    startX = event.getRawX();
                    startY = event.getRawY();
                    dragging = false;
                    fromLyrics = inLyrics(event);
                    return false;
                case MotionEvent.ACTION_MOVE:
                    return dragging || check(event);
            }
            return dragging;
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            if (closing) return true;
            if (velocity != null) {
                final MotionEvent raw = MotionEvent.obtain(event);
                raw.setLocation(event.getRawX(), event.getRawY());
                velocity.addMovement(raw);
                raw.recycle();
            }
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    startX = event.getRawX();
                    startY = event.getRawY();
                    dragging = false;
                    fromLyrics = inLyrics(event);
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (!dragging) check(event);
                    if (dragging) setTranslationY(Math.max(0, event.getRawY() - startY));
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    if (dragging) {
                        float speed = 0;
                        if (velocity != null) {
                            velocity.computeCurrentVelocity(1000);
                            speed = velocity.getYVelocity();
                        }
                        if (getTranslationY() > getHeight() * 0.22f || speed > dp(900)) {
                            dismiss();
                        } else {
                            animate().translationY(0).setDuration(200).setInterpolator(new DecelerateInterpolator()).start();
                        }
                    }
                    dragging = false;
                    if (velocity != null) {
                        velocity.recycle();
                        velocity = null;
                    }
                    return true;
            }
            return true;
        }
    }

    // The cover: a square as big as the place lets, in the middle.
    private static class SquareFrame extends FrameLayout {
        SquareFrame(Context context) {
            super(context);
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            final int w = MeasureSpec.getSize(widthMeasureSpec), h = MeasureSpec.getSize(heightMeasureSpec);
            final int size = Math.max(0, Math.min(w - dp(56), h - dp(24)));
            for (int i = 0; i < getChildCount(); i++) {
                getChildAt(i).measure(MeasureSpec.makeMeasureSpec(size, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(size, MeasureSpec.EXACTLY));
            }
            setMeasuredDimension(w, h);
        }

        @Override
        protected void onLayout(boolean changed, int l, int t, int r, int b) {
            for (int i = 0; i < getChildCount(); i++) {
                final View child = getChildAt(i);
                final int x = (r - l - child.getMeasuredWidth()) / 2, y = (b - t - child.getMeasuredHeight()) / 2;
                child.layout(x, y, x + child.getMeasuredWidth(), y + child.getMeasuredHeight());
            }
        }
    }

    // ===================================================================== Buttons drawn in place

    private static class Glyph extends View {
        static final int PREVIOUS = 0, NEXT = 1, HEART = 2, CHEVRON = 3;
        private final int kind;
        private final Path path = new Path();
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean filled;

        Glyph(Context context, int kind) {
            super(context);
            this.kind = kind;
            filled = kind != HEART;
            paint.setColor(0xFFFFFFFF);
            paint.setStrokeWidth(dp(2));
            paint.setStrokeJoin(Paint.Join.ROUND);
            paint.setStrokeCap(Paint.Cap.ROUND);
            setBackground(org.telegram.ui.ActionBar.Theme.createSelectorDrawable(0x22FFFFFF, 1));
        }

        void setColor(int color) {
            paint.setColor(color);
            invalidate();
        }

        void setFilled(boolean value) {
            filled = value;
            invalidate();
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float cx = getWidth() / 2f, cy = getHeight() / 2f;
            path.reset();
            if (kind == HEART) {
                // the heart of the media notification: the same one everywhere
                final android.graphics.drawable.Drawable icon = androidx.core.content.ContextCompat.getDrawable(getContext(),
                    filled ? org.telegram.messenger.R.drawable.tgcheck_like_filled : org.telegram.messenger.R.drawable.tgcheck_like);
                if (icon != null) {
                    final int half = dp(28) / 2;
                    icon.mutate().setColorFilter(new android.graphics.PorterDuffColorFilter(paint.getColor(), android.graphics.PorterDuff.Mode.SRC_IN));
                    icon.setBounds((int) cx - half, (int) cy - half, (int) cx + half, (int) cy + half);
                    icon.draw(canvas);
                }
                return;
            }
            if (kind == CHEVRON) {
                final float s = dp(7);
                paint.setStyle(Paint.Style.STROKE);
                path.moveTo(cx - s, cy - s * 0.45f);
                path.lineTo(cx, cy + s * 0.55f);
                path.lineTo(cx + s, cy - s * 0.45f);
                canvas.drawPath(path, paint);
                return;
            }
            final float s = dp(11);
            final float dir = kind == NEXT ? 1 : -1;
            paint.setStyle(Paint.Style.FILL_AND_STROKE);
            path.moveTo(cx - dir * s * 0.8f, cy - s * 0.8f);
            path.lineTo(cx + dir * s * 0.5f, cy);
            path.lineTo(cx - dir * s * 0.8f, cy + s * 0.8f);
            path.close();
            canvas.drawPath(path, paint);
            canvas.drawLine(cx + dir * s * 0.85f, cy - s * 0.8f, cx + dir * s * 0.85f, cy + s * 0.8f, paint);
        }
    }

    private class SeekLine extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float progress;
        boolean dragging;
        private long startingSince; // the chosen song starts on the other device: a light runs along the line

        void setStarting(long since) {
            if (startingSince == since) return;
            startingSince = since;
            invalidate();
        }

        SeekLine(Context context) {
            super(context);
        }

        void setProgress(float value) {
            if (dragging || Math.abs(value - progress) < 0.0005f) return;
            progress = value;
            invalidate();
        }

        private float valueAt(MotionEvent event) {
            final float pad = dp(8);
            return Math.max(0, Math.min(1, (event.getX() - pad) / Math.max(1, getWidth() - pad * 2)));
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    dragging = true;
                    getParent().requestDisallowInterceptTouchEvent(true);
                case MotionEvent.ACTION_MOVE:
                    progress = valueAt(event);
                    position.setText(AndroidUtilities.formatShortDuration((int) (progress * durationMs() / 1000)));
                    invalidate();
                    return true;
                case MotionEvent.ACTION_UP: {
                    if (remote()) {
                        MusicCast.getInstance().remoteCommand("seek", (int) (valueAt(event) * MusicCast.getInstance().getRemoteDuration()));
                    } else {
                        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
                        if (playing != null) MediaController.getInstance().seekToProgress(playing, valueAt(event));
                    }
                    lyricsView.followAgain();
                }
                case MotionEvent.ACTION_CANCEL:
                    dragging = false;
                    lastSecond = -1;
                    invalidate();
                    return true;
            }
            return false;
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float pad = dp(8), cy = getHeight() / 2f, h = dp(dragging ? 5 : 3), r = h / 2f;
            final float width = getWidth() - pad * 2;
            paint.setColor(0x40FFFFFF);
            canvas.drawRoundRect(pad, cy - r, pad + width, cy + r, r, r, paint);
            if (startingSince != 0 && !dragging) {
                org.telegram.ui.Components.CastStartingView.drawStartingLine(canvas, pad, cy - r, pad + width, cy + r, 0xFFFFFFFF, startingSince);
                postInvalidateOnAnimation();
                return;
            }
            paint.setColor(0xFFFFFFFF);
            final float x = pad + width * progress;
            if (x > pad) canvas.drawRoundRect(pad, cy - r, x, cy + r, r, r, paint);
            canvas.drawCircle(x, cy, dp(dragging ? 8 : 6), paint);
        }
    }

    // ===================================================================== Karaoke

    private class LyricsView extends View {
        private final TextPaint paint = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        private final OverScroller scroller;
        private final GestureDetector gestures;
        private MusicLyrics.Track lyrics;
        private StaticLayout[] layouts;
        private float[] focus, tops;
        private int layoutWidth;
        private float scroll, total;
        private boolean placed, touching;
        private long lastFrame, userUntil;

        LyricsView(Context context) {
            super(context);
            paint.setTypeface(AndroidUtilities.bold());
            paint.setTextSize(dp(26));
            scroller = new OverScroller(context);
            gestures = new GestureDetector(context, new GestureDetector.SimpleOnGestureListener() {
                @Override
                public boolean onDown(@NonNull MotionEvent e) {
                    scroller.forceFinished(true);
                    return true;
                }

                @Override
                public boolean onScroll(MotionEvent e1, @NonNull MotionEvent e2, float dx, float dy) {
                    scroll = clampScroll(scroll + dy);
                    userUntil = SystemClock.uptimeMillis() + 3000;
                    getParent().requestDisallowInterceptTouchEvent(true);
                    invalidate();
                    return true;
                }

                @Override
                public boolean onFling(MotionEvent e1, @NonNull MotionEvent e2, float vx, float vy) {
                    scroller.fling(0, (int) scroll, 0, (int) -vy, 0, 0, (int) minScroll(), (int) maxScroll());
                    userUntil = SystemClock.uptimeMillis() + 3000;
                    invalidate();
                    return true;
                }

                @Override
                public boolean onSingleTapUp(@NonNull MotionEvent e) {
                    seekToLineAt(e.getY());
                    return true;
                }
            });
        }

        void setTrack(MusicLyrics.Track track) {
            if (lyrics == track) return;
            lyrics = track;
            layouts = null;
            focus = null;
            placed = false;
            userUntil = 0;
            scroller.forceFinished(true);
            invalidate();
        }

        void jumpToSung() {
            placed = false;
            userUntil = 0;
            invalidate();
        }

        void followAgain() {
            userUntil = 0;
            invalidate();
        }

        private float minScroll() {
            return -getHeight() * 0.3f;
        }

        private float maxScroll() {
            return Math.max(minScroll(), total - getHeight() * 0.3f);
        }

        private float clampScroll(float value) {
            return Math.max(minScroll(), Math.min(maxScroll(), value));
        }

        private String shownText(MusicLyrics.Line line) {
            return line.text.isEmpty() ? "♪" : line.text; // a pause in the song
        }

        private void ensureLayouts() {
            final int width = getWidth() - dp(28) * 2;
            if (lyrics == null || width <= 0) return;
            if (layouts != null && layoutWidth == width) return;
            layoutWidth = width;
            final int count = lyrics.lines.size();
            layouts = new StaticLayout[count];
            if (focus == null || focus.length != count) focus = new float[count];
            tops = new float[count];
            for (int i = 0; i < count; i++) {
                layouts[i] = new StaticLayout(shownText(lyrics.lines.get(i)), paint, width, Layout.Alignment.ALIGN_NORMAL, 1.05f, 0, false);
            }
        }

        private float scaleOf(int i) {
            return 0.84f + 0.16f * focus[i];
        }

        private void seekToLineAt(float y) {
            if (layouts == null || tops == null) return;
            for (int i = 0; i < layouts.length; i++) {
                final float top = tops[i] - scroll;
                final float bottom = top + layouts[i].getHeight() * scaleOf(i) + dp(18);
                if (y >= top && y < bottom) {
                    final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
                    if (playing != null) MediaController.getInstance().seekToProgressMs(playing, lyrics.lines.get(i).start);
                    followAgain();
                    return;
                }
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            if (lyrics == null) return false;
            final int action = event.getActionMasked();
            touching = action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_CANCEL;
            gestures.onTouchEvent(event);
            return true;
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            if (lyrics == null || getVisibility() != VISIBLE) return;
            ensureLayouts();
            if (layouts == null) return;
            final long now = SystemClock.uptimeMillis();
            final float dt = lastFrame == 0 ? 0.016f : Math.min(0.1f, (now - lastFrame) / 1000f);
            lastFrame = now;
            final MusicLyrics.At at = MusicLyrics.find(lyrics, positionMs());

            float y = 0;
            for (int i = 0; i < layouts.length; i++) {
                final float target = i == at.line ? 1f : 0f;
                focus[i] = placed ? focus[i] + (target - focus[i]) * Math.min(1f, dt * 9f) : target;
                tops[i] = y;
                y += layouts[i].getHeight() * scaleOf(i) + dp(18);
            }
            total = y;

            if (scroller.computeScrollOffset()) {
                scroll = clampScroll(scroller.getCurrY());
            } else if (!touching && now > userUntil) {
                // the sung line stays a third down the page
                final float target = clampScroll((at.line >= 0 ? tops[at.line] : 0) - getHeight() * 0.3f);
                scroll = placed ? scroll + (target - scroll) * Math.min(1f, dt * 6f) : target;
            }
            placed = true;

            final int height = getHeight();
            final float fade = dp(56);
            for (int i = 0; i < layouts.length; i++) {
                final float s = scaleOf(i);
                final float top = tops[i] - scroll;
                final float bottom = top + layouts[i].getHeight() * s;
                if (bottom < 0 || top > height) continue;
                final float middle = (top + bottom) / 2f;
                final float edge = Math.max(0f, Math.min(1f, Math.min(middle, height - middle) / fade));
                canvas.save();
                canvas.translate(dp(28), top);
                canvas.scale(s, s);
                final int dim = Color.argb((int) (255 * edge * (0.36f + 0.14f * focus[i])), 255, 255, 255);
                paint.setShader(null);
                paint.setColor(dim);
                layouts[i].draw(canvas);
                if (i == at.line) {
                    final boolean pause = lyrics.lines.get(i).text.isEmpty();
                    drawLit(canvas, layouts[i], pause ? 1f : at.lit, edge);
                }
                canvas.restore();
            }
            paint.setShader(null);
            postInvalidateOnAnimation();
        }

        // The sung part bright, with a soft edge about a letter wide running along the letters.
        private void drawLit(Canvas canvas, StaticLayout layout, float lit, float edge) {
            final CharSequence text = layout.getText();
            final int length = text.length();
            if (lit <= 0 || length == 0) return;
            final int bright = Color.argb((int) (255 * edge), 255, 255, 255);
            final int whole = Math.max(0, Math.min(length, (int) Math.floor(lit)));
            if (whole >= length) {
                paint.setShader(null);
                paint.setColor(bright);
                layout.draw(canvas);
                return;
            }
            final float part = lit - whole;
            final int litLine = layout.getLineForOffset(whole);
            final float x = layout.getPrimaryHorizontal(whole) + part * paint.measureText(text, whole, whole + 1);
            final float soft = dp(16);
            for (int l = 0; l <= litLine; l++) {
                canvas.save();
                if (l < litLine) {
                    canvas.clipRect(0, layout.getLineTop(l), layout.getWidth(), layout.getLineBottom(l));
                    paint.setShader(null);
                    paint.setColor(bright);
                } else {
                    canvas.clipRect(0, layout.getLineTop(l), x + soft / 2f, layout.getLineBottom(l));
                    paint.setColor(bright);
                    paint.setShader(new LinearGradient(x - soft / 2f, 0, x + soft / 2f, 0, 0xFFFFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
                }
                layout.draw(canvas);
                canvas.restore();
            }
            paint.setShader(null);
        }
    }

    // v2.0: the "Текст" / "Скрыть текст" button changes as a drop: the pill stretches or narrows (a little past and back),
    // pinched in the middle of the move, the words melt one into the other inside it. Its own size never changes (the
    // widest of its words): no layout on every frame, only the drawing.
    private static class MorphPill extends View {
        private final TextPaint paint = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        private final Paint back = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF rect = new RectF();
        private final String[] all;
        private String text = "", was = "";
        private float progress = 1f, widthFrom, widthTo;
        private ValueAnimator animator;

        MorphPill(Context context, String... all) {
            super(context);
            this.all = all;
            paint.setTextSize(dp(15));
            paint.setTypeface(AndroidUtilities.bold());
            paint.setColor(0xFFFFFFFF);
            back.setColor(0x2EFFFFFF);
        }

        private float pillWidth(String value) {
            return value.isEmpty() ? 0 : paint.measureText(value) + dp(44);
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            float widest = 0;
            for (String one : all) widest = Math.max(widest, pillWidth(one));
            widest = Math.max(widest, pillWidth(text));
            final Paint.FontMetrics metrics = paint.getFontMetrics();
            final int height = (int) Math.ceil(metrics.descent - metrics.ascent) + dp(18);
            setMeasuredDimension(resolveSize((int) Math.ceil(widest) + dp(8), widthMeasureSpec), resolveSize(height, heightMeasureSpec));
        }

        void setText(String value, boolean animated) {
            if (value.equals(text)) return;
            if (animator != null) animator.cancel();
            final float current = currentWidth();
            was = text;
            text = value;
            widthFrom = was.isEmpty() ? pillWidth(value) : current;
            widthTo = pillWidth(value);
            if (!animated || was.isEmpty() || !isAttachedToWindow() || getWidth() == 0) {
                progress = 1f;
                if (getMeasuredWidth() < widthTo) requestLayout();
                invalidate();
                return;
            }
            progress = 0f;
            animator = ValueAnimator.ofFloat(0f, 1f);
            animator.setDuration(460);
            animator.setInterpolator(CubicBezierInterpolator.EASE_OUT_BACK);
            animator.addUpdateListener(a -> {
                progress = (float) a.getAnimatedValue();
                invalidate();
            });
            animator.start();
        }

        private float currentWidth() {
            return widthFrom + (widthTo - widthFrom) * progress;
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float w = Math.min(getWidth(), currentWidth());
            if (w <= 0) return;
            final float h = getHeight(), cx = getWidth() / 2f;
            final float p = Math.max(0f, Math.min(1f, progress));
            final float pinch = (float) Math.sin(Math.PI * p) * dp(1.5f); // the drop thins while it moves
            rect.set(cx - w / 2f, pinch, cx + w / 2f, h - pinch);
            final float radius = rect.height() / 2f;
            canvas.drawRoundRect(rect, radius, radius, back);
            canvas.save();
            canvas.clipRect(rect);
            final Paint.FontMetrics metrics = paint.getFontMetrics();
            final float baseline = h / 2f - (metrics.ascent + metrics.descent) / 2f;
            if (p < 1f && !was.isEmpty()) {
                final float out = Math.max(0f, 1f - p * 2.2f);
                if (out > 0f) drawWord(canvas, was, cx, baseline, out, 1f - .12f * p);
            }
            final float in = was.isEmpty() ? 1f : Math.max(0f, Math.min(1f, (p - .2f) / .8f));
            if (in > 0f) drawWord(canvas, text, cx, baseline, in, .9f + .1f * in);
            canvas.restore();
        }

        private void drawWord(Canvas canvas, String word, float cx, float baseline, float alpha, float scale) {
            paint.setAlpha((int) (255 * alpha));
            canvas.save();
            canvas.scale(scale, scale, cx, getHeight() / 2f);
            canvas.drawText(word, cx - paint.measureText(word) / 2f, baseline, paint);
            canvas.restore();
            paint.setAlpha(255);
        }
    }
}
