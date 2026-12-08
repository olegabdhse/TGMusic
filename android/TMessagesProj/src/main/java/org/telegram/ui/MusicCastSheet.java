package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.ImageLocation;
import org.telegram.messenger.MusicCast;
import org.telegram.messenger.MusicHub;
import org.telegram.messenger.R;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.UserConfig;
import org.telegram.ui.ActionBar.BottomSheet;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Components.BackupImageView;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.RadialProgressView;

import java.util.ArrayList;

/**
 * "Слушать на устройстве": the devices that answered (a tap casts the queue there); while this device is a remote, the
 * song of the host with its buttons and queue, "Забрать сюда" and "Отключиться"; while it is a host, who controls it.
 * The sheet is at most 70% of the screen: the header and the buttons below stay, only the list in between scrolls.
 */
public class MusicCastSheet extends BottomSheet implements MusicCast.Listener, MusicHub.Listener {

    private static MusicCastSheet current;

    public static void open(Context context) {
        if (context == null || current != null && current.isShowing()) return;
        current = new MusicCastSheet(context);
        try {
            current.show();
        } catch (Exception e) {
            current = null;
        }
    }

    /** The device that asked was accepted: the sheet closes (a message says it is connected). */
    public static void closeCurrent() {
        final MusicCastSheet sheet = current;
        current = null;
        if (sheet == null) return;
        try {
            sheet.dismiss();
        } catch (Exception ignore) {
        }
    }

    private final LinearLayout header, list, footer;
    private final ScrollView scroll;
    private final MusicCast cast = MusicCast.getInstance();
    private final MusicHub hub = MusicHub.getInstance(UserConfig.selectedAccount);
    private final int textColor, grayColor, accentColor;
    private TextView progressText;
    // the covers shown, with their songs: when a cover is found later, only the pictures are set again
    private final ArrayList<BackupImageView> coverViews = new ArrayList<>();
    private final ArrayList<MusicHub.Track> coverTracks = new ArrayList<>();
    private final ArrayList<String> coverShown = new ArrayList<>();
    private String listKey;

    private MusicCastSheet(Context context) {
        super(context, false);
        textColor = Theme.getColor(Theme.key_dialogTextBlack);
        grayColor = Theme.getColor(Theme.key_dialogTextGray2);
        accentColor = Theme.getColor(Theme.key_featuredStickers_addButton);

        final CappedLayout root = new CappedLayout(context);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(0, dp(8), 0, dp(12));
        header = new LinearLayout(context);
        header.setOrientation(LinearLayout.VERTICAL);
        root.addView(header, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        scroll = new ScrollView(context);
        list = new LinearLayout(context);
        list.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(list, new ScrollView.LayoutParams(ScrollView.LayoutParams.MATCH_PARENT, ScrollView.LayoutParams.WRAP_CONTENT));
        root.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        footer = new LinearLayout(context);
        footer.setOrientation(LinearLayout.VERTICAL);
        root.addView(footer, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        root.scroll = scroll;
        setCustomView(root);

        cast.addListener(this);
        hub.addListener(this);
        if (cast.getRole() == MusicCast.IDLE && cast.getWaitingName() == null) cast.startSearch();
        rebuild();
        header.postDelayed(ticker, 1000);
    }

    /** Wraps its content, but never taller than 70% of the screen: then the list in the middle takes what is left. */
    private static class CappedLayout extends LinearLayout {
        ScrollView scroll;

        CappedLayout(Context context) {
            super(context);
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            final int cap = (int) (AndroidUtilities.displaySize.y * 0.7f);
            final LayoutParams params = (LayoutParams) scroll.getLayoutParams();
            params.height = LayoutParams.WRAP_CONTENT;
            params.weight = 0;
            super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED));
            if (getMeasuredHeight() > cap) {
                params.height = 0;
                params.weight = 1;
                super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(cap, MeasureSpec.EXACTLY));
            }
        }
    }

    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            if (progressText != null) progressText.setText(progressLine());
            header.postDelayed(this, 1000);
        }
    };

    @Override
    public void dismiss() {
        cast.removeListener(this);
        hub.removeListener(this);
        header.removeCallbacks(ticker);
        if (current == this) current = null;
        super.dismiss();
    }

    @Override
    public void onCastChanged() {
        rebuild();
    }

    @Override
    public void onMusicChanged() {
        // a cover was found: only the pictures that changed are set
        for (int k = 0; k < coverViews.size(); k++) {
            final String known = hub.coverFor(coverTracks.get(k));
            if (!TextUtils.equals(known, coverShown.get(k))) {
                coverShown.set(k, known);
                setCover(coverViews.get(k), known);
            }
        }
    }

    // What the sheet shows: when a change of the link leaves it the same, nothing is built again (the covers stay loaded,
    // only the position line moves with the ticker).
    private String shownContent;

    private String contentKey() {
        final StringBuilder b = new StringBuilder();
        final int role = cast.getRole();
        b.append(role).append('|').append(cast.getPeerName()).append('|');
        if (role == MusicCast.REMOTE) {
            final MusicCast.Song now = cast.getRemoteSong();
            b.append(cast.getRemoteIndex()).append('|').append(cast.isRemoteBusy()).append('|').append(cast.isRemotePlaying())
                    .append('|').append(now != null ? now.artist + "|" + now.title : "-");
            for (MusicCast.Song song : cast.remoteQueue) b.append(';').append(song.artist).append('|').append(song.title);
        } else if (role != MusicCast.HOST) {
            b.append(cast.getWaitingName()).append('|').append(cast.isSearching()).append('|').append(cast.isNobody());
            for (MusicCast.Device device : cast.devices) {
                b.append(';').append(device.id).append('|').append(device.name).append('|').append(device.nowArtist)
                        .append('|').append(device.nowTitle).append('|').append(device.playing);
            }
        }
        return b.toString();
    }

    private void rebuild() {
        final String content = contentKey();
        if (content.equals(shownContent)) {
            if (progressText != null) progressText.setText(progressLine());
            return;
        }
        shownContent = content;
        // the list keeps its place when the same list is built again (a state of the host comes on every change)
        final int scrolled = scroll.getScrollY();
        header.removeAllViews();
        list.removeAllViews();
        footer.removeAllViews();
        coverViews.clear();
        coverTracks.clear();
        coverShown.clear();
        progressText = null;
        final int role = cast.getRole();
        final String key;
        if (role == MusicCast.REMOTE) {
            buildRemote();
            key = "remote";
        } else if (role == MusicCast.HOST) {
            header.addView(title(TgLang.tr("Управляет %1", cast.getPeerName())));
            footer.addView(button(TgLang.tr("Отключить"), v -> {
                cast.disconnect();
                dismiss();
            }), LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 46, 16, 12, 16, 0));
            key = "host";
        } else {
            buildDevices();
            key = "devices";
        }
        if (key.equals(listKey)) {
            scroll.post(() -> scroll.scrollTo(0, scrolled));
        } else {
            scroll.scrollTo(0, 0);
        }
        listKey = key;
    }

    private void buildDevices() {
        header.addView(title(TgLang.tr("Слушать на устройстве")));
        final String waiting = cast.getWaitingName();
        if (waiting != null) {
            final LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(21), dp(12), dp(21), dp(12));
            row.addView(spinner(), LayoutHelper.createLinear(24, 24));
            final TextView text = line(15, textColor);
            text.setText(TgLang.tr("Ждём ответа на %1…", waiting));
            row.addView(text, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f, 14, 0, 0, 0));
            header.addView(row);
            return;
        }
        for (MusicCast.Device device : cast.devices) {
            final LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(LinearLayout.VERTICAL);
            row.setPadding(dp(21), dp(10), dp(21), dp(10));
            row.setBackground(Theme.getSelectorDrawable(false));
            final TextView name = line(16, textColor);
            name.setText(device.name);
            row.addView(name);
            final TextView now = line(13, grayColor);
            if (device.nowTitle == null) {
                now.setText(TgLang.tr("Ничего не играет"));
            } else {
                final String song = MusicCast.songText(device.nowArtist, device.nowTitle);
                now.setText(device.playing ? song : TgLang.tr("На паузе: %1", song));
            }
            row.addView(now);
            row.setOnClickListener(v -> cast.castTo(device));
            list.addView(row);
        }
        if (cast.isSearching()) {
            final FrameLayout box = new FrameLayout(getContext());
            box.addView(spinner(), LayoutHelper.createFrame(28, 28, Gravity.CENTER));
            footer.addView(box, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 56));
        } else if (cast.isNobody()) {
            final TextView empty = line(14, grayColor);
            empty.setSingleLine(false);
            empty.setGravity(Gravity.CENTER);
            empty.setText(TgLang.tr("Других открытых устройств нет. Откройте TGMusic на телефоне или компьютере с этим же аккаунтом."));
            footer.addView(empty, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 24, 12, 24, 12));
        }
    }

    private void buildRemote() {
        header.addView(title(TgLang.tr("Играет на %1", cast.getPeerName())));
        final boolean busy = cast.isRemoteBusy();
        final int index = cast.getRemoteIndex();
        final MusicCast.Song song = cast.getRemoteSong(); // v1.5: what the host says plays, not only the place in the list

        final LinearLayout now = new LinearLayout(getContext());
        now.setOrientation(LinearLayout.HORIZONTAL);
        now.setGravity(Gravity.CENTER_VERTICAL);
        if (song != null) now.addView(cover(song, 8), LayoutHelper.createLinear(56, 56, 0, 0, 12, 0));
        final LinearLayout texts = new LinearLayout(getContext());
        texts.setOrientation(LinearLayout.VERTICAL);
        now.addView(texts, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f));
        final TextView songTitle = line(16, textColor);
        songTitle.setTypeface(AndroidUtilities.bold());
        songTitle.setText(song != null ? song.title : "…");
        texts.addView(songTitle);
        final TextView songArtist = line(14, grayColor);
        songArtist.setText(song != null ? song.artist : "");
        texts.addView(songArtist);
        progressText = line(13, grayColor);
        progressText.setText(progressLine());
        texts.addView(progressText);
        header.addView(now, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 21, 4, 21, 0));

        final LinearLayout buttons = new LinearLayout(getContext());
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.CENTER);
        buttons.addView(icon(R.drawable.ic_action_previous, busy, v -> cast.remoteCommand("prev", 0)), LayoutHelper.createLinear(56, 56));
        buttons.addView(icon(cast.isRemotePlaying() ? R.drawable.ic_action_pause : R.drawable.ic_action_play, false,
                v -> cast.remoteCommand(cast.isRemotePlaying() ? "pause" : "play", 0)), LayoutHelper.createLinear(56, 56, 24, 0, 24, 0));
        buttons.addView(icon(R.drawable.ic_action_next, busy, v -> cast.remoteCommand("next", 0)), LayoutHelper.createLinear(56, 56));
        header.addView(buttons, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 64, 0, 6, 0, 6));

        for (int k = 0; k < cast.remoteQueue.size(); k++) {
            final MusicCast.Song s = cast.remoteQueue.get(k);
            final LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(21), dp(6), dp(21), dp(6));
            row.addView(cover(s, 6), LayoutHelper.createLinear(40, 40, 0, 0, 12, 0));
            final LinearLayout rowTexts = new LinearLayout(getContext());
            rowTexts.setOrientation(LinearLayout.VERTICAL);
            row.addView(rowTexts, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f));
            final TextView rowTitle = line(15, k == index ? accentColor : textColor);
            if (k == index) rowTitle.setTypeface(AndroidUtilities.bold());
            rowTitle.setText(s.title);
            rowTexts.addView(rowTitle);
            final TextView rowArtist = line(13, grayColor);
            rowArtist.setText(s.artist);
            rowTexts.addView(rowArtist);
            final int place = k;
            if (busy) {
                row.setAlpha(k == index ? 1f : 0.5f); // locked until the host confirms the last command
            } else {
                row.setBackground(Theme.getSelectorDrawable(false));
                row.setOnClickListener(v -> cast.remoteCommand("jump", place));
            }
            list.addView(row, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));
        }

        final LinearLayout actions = new LinearLayout(getContext());
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.addView(button(TgLang.tr("Забрать сюда"), v -> {
            cast.takeHere();
            dismiss();
        }), LayoutHelper.createLinear(0, 42, 1f, 0, 0, 6, 0));
        actions.addView(button(TgLang.tr("Отключиться"), v -> {
            cast.disconnect();
            dismiss();
        }), LayoutHelper.createLinear(0, 42, 1f, 6, 0, 0, 0));
        footer.addView(actions, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 16, 10, 16, 0));
    }

    /** The cover of a song of the host: the one known for its performer and title, or looked for by them (set when found). */
    private View cover(MusicCast.Song song, int radius) {
        final FrameLayout box = new FrameLayout(getContext());
        MusicActivity.roundCorners(box, dp(radius));
        box.addView(MusicActivity.coverPlaceholder(getContext()), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        final BackupImageView image = new BackupImageView(getContext());
        box.addView(image, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        final MusicHub.Track track = song.track();
        final String known = hub.coverFor(track);
        setCover(image, known);
        coverViews.add(image);
        coverTracks.add(track);
        coverShown.add(known);
        return box;
    }

    private static void setCover(BackupImageView image, String url) {
        if (TextUtils.isEmpty(url)) {
            image.setImageDrawable(null);
        } else {
            image.setImage(ImageLocation.getForPath(url), null, null, null, null, 0, 1, null);
        }
    }

    private String progressLine() {
        final int duration = cast.getRemoteDuration();
        final String at = AndroidUtilities.formatShortDuration(cast.getRemotePosition());
        return duration > 0 ? at + " / " + AndroidUtilities.formatShortDuration(duration) : at;
    }

    private TextView title(String text) {
        final TextView view = line(20, textColor);
        view.setTypeface(AndroidUtilities.bold());
        view.setText(text);
        view.setPadding(dp(21), dp(10), dp(21), dp(8));
        return view;
    }

    private TextView line(int size, int color) {
        final TextView view = new TextView(getContext());
        view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
        view.setTextColor(color);
        view.setSingleLine(true);
        view.setEllipsize(TextUtils.TruncateAt.END);
        return view;
    }

    private TextView button(String text, View.OnClickListener click) {
        final TextView view = line(15, Theme.getColor(Theme.key_featuredStickers_buttonText));
        view.setTypeface(AndroidUtilities.bold());
        view.setGravity(Gravity.CENTER);
        view.setText(text);
        final GradientDrawable back = new GradientDrawable();
        back.setColor(accentColor);
        back.setCornerRadius(dp(10));
        view.setBackground(back);
        view.setOnClickListener(click);
        return view;
    }

    /** A round button; a locked one is dimmed and takes no taps until the host confirms the last command. */
    private ImageView icon(int resource, boolean locked, View.OnClickListener click) {
        final ImageView view = new ImageView(getContext());
        view.setScaleType(ImageView.ScaleType.CENTER);
        view.setImageResource(resource);
        view.setColorFilter(new PorterDuffColorFilter(textColor, PorterDuff.Mode.SRC_IN));
        if (locked) {
            view.setAlpha(0.35f);
        } else {
            view.setBackground(Theme.createSelectorDrawable(Theme.getColor(Theme.key_listSelector), 1));
            view.setOnClickListener(click);
        }
        return view;
    }

    private RadialProgressView spinner() {
        final RadialProgressView view = new RadialProgressView(getContext());
        view.setSize(dp(22));
        view.setProgressColor(accentColor);
        return view;
    }
}
