package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.Color;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.ImageLocation;
import org.telegram.messenger.LocaleController;
import org.telegram.messenger.MediaController;
import org.telegram.messenger.MessageObject;
import org.telegram.messenger.MusicHub;
import org.telegram.messenger.R;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.Utilities;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Components.BackupImageView;
import org.telegram.ui.Components.CheckBox2;
import org.telegram.ui.Components.CubicBezierInterpolator;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.PlayPauseDrawable;
import org.telegram.ui.Components.RadialProgressView;
import org.telegram.ui.Components.RecyclerListView;
import org.telegram.ui.Components.UItem;
import org.telegram.ui.Components.UniversalAdapter;
import org.telegram.ui.Components.UniversalRecyclerView;

/** TG Check: a song of the music page in the attach sheet: a tap on the cover plays it, a tap on the row chooses it. */
public class TgSongCell extends FrameLayout {

    /** A song of the list; the same object while the sheet is open. */
    public static class Song {
        public final MusicHub.Track track;
        public MediaController.AudioEntry entry; // its file, when it is found
        public boolean finding, checked;

        public Song(MusicHub.Track track) {
            this.track = track;
        }
    }

    private final Theme.ResourcesProvider resources;
    private final int account;
    private final BackupImageView cover;
    private final FrameLayout box;
    private final View shade;
    private final PlayPauseDrawable play;
    private final ImageView playView;
    private final RadialProgressView progress;
    private final TextView title, subtitle;
    private final CheckBox2 check;
    private boolean divider;
    private Song song;
    private Utilities.Callback<Song> onPlay;

    public TgSongCell(Context context, int account, Theme.ResourcesProvider resources) {
        super(context);
        this.resources = resources;
        this.account = account;
        final boolean rtl = LocaleController.isRTL;
        final int start = rtl ? Gravity.RIGHT : Gravity.LEFT, end = rtl ? Gravity.LEFT : Gravity.RIGHT;

        box = new FrameLayout(context);
        MusicActivity.roundCorners(box, dp(10));
        addView(box, LayoutHelper.createFrame(46, 46, start | Gravity.CENTER_VERTICAL, rtl ? 0 : 12, 0, rtl ? 12 : 0, 0));
        box.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        cover = new BackupImageView(context);
        box.addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        shade = new View(context);
        shade.setBackgroundColor(0x59000000);
        box.addView(shade, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        play = new PlayPauseDrawable(16);
        playView = new ImageView(context);
        playView.setScaleType(ImageView.ScaleType.CENTER);
        playView.setImageDrawable(play);
        play.setParent(playView);
        box.addView(playView, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        progress = new RadialProgressView(context, resources);
        progress.setSize(dp(24));
        progress.setStrokeWidth(2.2f);
        progress.setProgressColor(Color.WHITE);
        progress.setVisibility(GONE);
        box.addView(progress, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        box.setContentDescription(TgLang.tr("Прослушать"));
        box.setOnClickListener(v -> {
            if (song != null && onPlay != null) onPlay.run(song);
        });

        final LinearLayout texts = new LinearLayout(context);
        texts.setOrientation(LinearLayout.VERTICAL);
        addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_VERTICAL, rtl ? 52 : 70, 0, rtl ? 70 : 52, 0));
        title = text(context, 15);
        title.setTypeface(AndroidUtilities.bold());
        texts.addView(title, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));
        subtitle = text(context, 13);
        texts.addView(subtitle, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 0, 2, 0, 0));

        check = new CheckBox2(context, 22, resources);
        check.setColor(Theme.key_checkbox, Theme.key_checkboxDisabled, Theme.key_checkboxCheck);
        check.setDrawUnchecked(true);
        check.setDrawBackgroundAsArc(10);
        addView(check, LayoutHelper.createFrame(24, 24, end | Gravity.CENTER_VERTICAL, rtl ? 16 : 0, 0, rtl ? 0 : 16, 0));
        setWillNotDraw(false);
    }

    private static TextView text(Context context, int size) {
        final TextView view = new TextView(context);
        view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
        view.setSingleLine(true);
        view.setEllipsize(TextUtils.TruncateAt.END);
        view.setGravity(LocaleController.isRTL ? Gravity.RIGHT : Gravity.LEFT);
        return view;
    }

    public Song song() {
        return song;
    }

    public void set(Song value, Utilities.Callback<Song> play, boolean divider) {
        final boolean other = song != value;
        song = value;
        onPlay = play;
        this.divider = divider;
        title.setText(value.track.title);
        final String length = value.track.duration > 0 ? AndroidUtilities.formatShortDuration(value.track.duration) : "";
        final String artist = value.track.artist;
        subtitle.setText(artist.isEmpty() ? length : length.isEmpty() ? artist : artist + " • " + length);
        subtitle.setTextColor(Theme.getColor(Theme.key_windowBackgroundWhiteGrayText, resources));
        if (other) {
            final String known = MusicHub.getInstance(account).coverFor(value.track);
            if (!TextUtils.isEmpty(known)) cover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, value.track);
            else if (value.track.message != null) MusicActivity.setCover(cover, value.track.message);
            else cover.setImageDrawable(null);
        }
        update(!other);
        invalidate();
    }

    /** What plays, what is being found, what is chosen. */
    public void update(boolean animated) {
        if (song == null) return;
        final MessageObject message = song.entry != null ? song.entry.messageObject : null;
        final boolean on = message != null && MediaController.getInstance().isPlayingMessage(message);
        play.setPause(on && !MediaController.getInstance().isMessagePaused(), animated);
        title.setTextColor(Theme.getColor(on ? Theme.key_featuredStickers_addButton : Theme.key_windowBackgroundWhiteBlackText, resources));
        check.setChecked(song.checked, animated);
        show(playView, !song.finding, animated);
        show(progress, song.finding, animated);
    }

    private static void show(View view, boolean shown, boolean animated) {
        if (view.getTag() != null && (boolean) view.getTag() == shown) return;
        view.setTag(shown);
        view.animate().cancel();
        if (!animated) {
            view.setVisibility(shown ? VISIBLE : GONE);
            view.setAlpha(1f);
            view.setScaleX(1f);
            view.setScaleY(1f);
            return;
        }
        if (shown) {
            view.setVisibility(VISIBLE);
            view.setAlpha(0f);
            view.setScaleX(.6f);
            view.setScaleY(.6f);
        }
        view.animate().alpha(shown ? 1f : 0f).scaleX(shown ? 1f : .6f).scaleY(shown ? 1f : .6f).setDuration(180)
            .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
            .withEndAction(() -> {
                if (!shown) view.setVisibility(GONE);
            }).start();
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        super.onMeasure(MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(widthMeasureSpec), MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(dp(62), MeasureSpec.EXACTLY));
    }

    @Override
    protected void onDraw(android.graphics.Canvas canvas) {
        super.onDraw(canvas);
        if (!divider) return;
        final boolean rtl = LocaleController.isRTL;
        canvas.drawLine(rtl ? 0 : dp(70), getHeight() - 1, getWidth() - (rtl ? dp(70) : 0), getHeight() - 1, Theme.getThemePaint(Theme.key_paint_divider, resources));
    }

    @Override
    public void onInitializeAccessibilityNodeInfo(android.view.accessibility.AccessibilityNodeInfo info) {
        super.onInitializeAccessibilityNodeInfo(info);
        if (song == null) return;
        info.setText(song.track.artist + " - " + song.track.title);
        info.setCheckable(true);
        info.setChecked(song.checked);
    }

    public static final class Factory extends UItem.UItemFactory<TgSongCell> {
        static { setup(new Factory()); }

        @Override
        public TgSongCell createView(Context context, RecyclerListView listView, int currentAccount, int classGuid, Theme.ResourcesProvider resourcesProvider) {
            return new TgSongCell(context, currentAccount, resourcesProvider);
        }

        @SuppressWarnings("unchecked")
        @Override
        public void bindView(View view, UItem item, boolean divider, UniversalAdapter adapter, UniversalRecyclerView listView) {
            ((TgSongCell) view).set((Song) item.object, (Utilities.Callback<Song>) item.object2, divider);
        }

        public static UItem as(Song song, Utilities.Callback<Song> play) {
            final UItem item = UItem.ofFactory(Factory.class);
            item.object = song;
            item.object2 = play;
            return item;
        }

        @Override
        public boolean equals(UItem a, UItem b) {
            return a.object == b.object;
        }

        @Override
        public boolean contentsEquals(UItem a, UItem b) {
            return a.object == b.object; // the cells are told themselves what changed
        }
    }
}
