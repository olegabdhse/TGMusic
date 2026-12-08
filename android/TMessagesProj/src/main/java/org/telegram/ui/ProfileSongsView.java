package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewTreeObserver;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import androidx.recyclerview.widget.RecyclerView;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.MediaController;
import org.telegram.messenger.MessageObject;
import org.telegram.messenger.MessagesController;
import org.telegram.messenger.MusicHub;
import org.telegram.messenger.NotificationCenter;
import org.telegram.messenger.R;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.UserConfig;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Components.BackupImageView;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.PlayPauseDrawable;

import java.util.ArrayList;

/**
 * Music in a profile, like on desktop: a card with the song (its blurred cover behind), and when there are several songs,
 * "All songs · N" opens the list right below it. In your own profile the heart removes a song.
 */
public class ProfileSongsView extends LinearLayout implements NotificationCenter.NotificationCenterDelegate {

    private final int account;
    private final Theme.ResourcesProvider resources;
    private final BackupImageView cardBlur, cardCover;
    private final TextView cardTitle, cardArtist, allButton;
    private final ImageView cardPlay;
    private final PlayPauseDrawable playDrawable;
    private final LinearLayout rows;

    private MessagesController.SavedMusicList list;
    private long dialogId;
    private long shownDocument;
    private boolean opened;

    public ProfileSongsView(Context context, int account, Theme.ResourcesProvider resources) {
        super(context);
        this.account = account;
        this.resources = resources;
        setOrientation(VERTICAL);
        setPadding(dp(14), dp(10), dp(14), dp(10));

        final FrameLayout card = new FrameLayout(context);
        MusicActivity.roundCorners(card, dp(18));
        card.setOnClickListener(v -> playFirst());
        addView(card, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 92));

        card.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        cardBlur = new BackupImageView(context);
        card.addView(cardBlur, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        final View shade = new View(context);
        shade.setBackgroundColor(0x73000000);
        card.addView(shade, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        final FrameLayout coverBox = new FrameLayout(context);
        MusicActivity.roundCorners(coverBox, dp(12));
        card.addView(coverBox, LayoutHelper.createFrame(68, 68, Gravity.LEFT | Gravity.CENTER_VERTICAL, 12, 0, 0, 0));
        coverBox.addView(MusicActivity.coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
        cardCover = new BackupImageView(context);
        coverBox.addView(cardCover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        final LinearLayout texts = new LinearLayout(context);
        texts.setOrientation(VERTICAL);
        card.addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_VERTICAL, 92, 0, 56, 0));
        cardTitle = line(context, 17, 0xFFFFFFFF, true);
        texts.addView(cardTitle);
        cardArtist = line(context, 14, 0xB3FFFFFF, false);
        texts.addView(cardArtist, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, 0, 3, 0, 0));

        cardPlay = new ImageView(context);
        cardPlay.setScaleType(ImageView.ScaleType.CENTER);
        cardPlay.setColorFilter(0xFFFFFFFF);
        cardPlay.setImageDrawable(playDrawable = new PlayPauseDrawable(24));
        card.addView(cardPlay, LayoutHelper.createFrame(48, 48, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, 6, 0));
        cardPlay.setClickable(false);

        allButton = new TextView(context);
        allButton.setGravity(Gravity.CENTER);
        allButton.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14);
        allButton.setTypeface(AndroidUtilities.bold());
        allButton.setVisibility(GONE);
        allButton.setOnClickListener(v -> toggle());
        addView(allButton, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 40, 0, 8, 0, 0));

        rows = new LinearLayout(context);
        rows.setOrientation(VERTICAL);
        rows.setVisibility(GONE);
        addView(rows, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 0, 4, 0, 0));
    }

    private static TextView line(Context context, float size, int color, boolean bold) {
        final TextView view = new TextView(context);
        view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
        view.setTextColor(color);
        view.setSingleLine(true);
        view.setEllipsize(TextUtils.TruncateAt.END);
        if (bold) view.setTypeface(AndroidUtilities.bold());
        return view;
    }

    private int color(int key) {
        return Theme.getColor(key, resources);
    }

    public void set(long dialogId, TLRPC.Document first) {
        setBackgroundColor(color(Theme.key_windowBackgroundWhite));
        final GradientDrawable pill = new GradientDrawable();
        pill.setColor(color(Theme.key_windowBackgroundGray));
        pill.setCornerRadius(dp(12));
        allButton.setBackground(pill);
        allButton.setTextColor(color(Theme.key_windowBackgroundWhiteBlackText));
        if (list == null || this.dialogId != dialogId) {
            this.dialogId = dialogId;
            list = new MessagesController.SavedMusicList(account, dialogId);
            if (first != null) list.setup(first);
            else list.load();
            opened = false;
        }
        if (first != null && first.id != shownDocument) {
            shownDocument = first.id;
            final MessageObject message = list.toMessageObject(first);
            final String title = message.getMusicTitle(false);
            cardTitle.setText(title);
            final String artist = message.getMusicAuthor(false);
            cardArtist.setText(artist);
            cardArtist.setVisibility(TextUtils.isEmpty(artist) ? GONE : VISIBLE);
            MusicActivity.setCover(cardCover, message);
            MusicActivity.setBlurredCover(cardBlur, message);
        }
        update();
    }

    private ArrayList<MusicHub.Track> tracks() {
        final MusicHub hub = MusicHub.getInstance(account);
        final ArrayList<MusicHub.Track> tracks = new ArrayList<>();
        if (list != null) {
            for (MessageObject message : list.list) {
                tracks.add(hub.fromMessage(message));
            }
        }
        return tracks;
    }

    private void playFirst() {
        final ArrayList<MusicHub.Track> tracks = tracks();
        if (!tracks.isEmpty()) MusicHub.getInstance(account).play(tracks, tracks.get(0));
    }

    private void toggle() {
        opened = !opened;
        if (opened && list != null && !list.endReached) list.load();
        // The profile keeps its bottom row in place, which moved the card up as the row grew:
        // the card stays where it is and the list goes down from it.
        final int[] place = new int[2];
        getLocationOnScreen(place);
        final int before = place[1];
        getViewTreeObserver().addOnPreDrawListener(new ViewTreeObserver.OnPreDrawListener() {
            @Override
            public boolean onPreDraw() {
                getViewTreeObserver().removeOnPreDrawListener(this);
                getLocationOnScreen(place);
                final int moved = place[1] - before;
                if (moved != 0 && getParent() instanceof RecyclerView) {
                    ((RecyclerView) getParent()).scrollBy(0, moved);
                }
                return true;
            }
        });
        update();
    }

    private void update() {
        if (list == null) return;
        final int count = Math.max(list.totalCount, list.list.size());
        allButton.setVisibility(count > 1 ? VISIBLE : GONE);
        allButton.setText(TgLang.tr(opened ? "Скрыть песни · %1" : "Все песни · %1", count));
        rows.setVisibility(opened ? VISIBLE : GONE);
        final MusicHub hub = MusicHub.getInstance(account);
        final ArrayList<MusicHub.Track> tracks = tracks();
        final boolean firstPlaying = !tracks.isEmpty() && hub.isPlaying(tracks.get(0));
        playDrawable.setPause(firstPlaying && !MediaController.getInstance().isMessagePaused());
        if (opened) fillRows(tracks);
    }

    private String filled;

    private void fillRows(ArrayList<MusicHub.Track> tracks) {
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        final String state = tracks.size() + "|" + (playing != null && playing.getDocument() != null ? playing.getDocument().id : 0);
        if (state.equals(filled)) return; // the same rows are not built again: they would blink
        filled = state;
        rows.removeAllViews();
        final MusicHub hub = MusicHub.getInstance(account);
        final boolean self = dialogId == UserConfig.getInstance(account).getClientUserId();
        for (MusicHub.Track track : tracks) {
            final FrameLayout row = new FrameLayout(getContext());
            row.setBackground(Theme.createRadSelectorDrawable(color(Theme.key_listSelector), 10, 10));
            row.setOnClickListener(v -> hub.play(tracks, track));

            final FrameLayout box = new FrameLayout(getContext());
            MusicActivity.roundCorners(box, dp(10));
            box.addView(MusicActivity.coverPlaceholder(getContext()), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            final BackupImageView cover = new BackupImageView(getContext());
            MusicActivity.setCover(cover, track.message);
            box.addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            row.addView(box, LayoutHelper.createFrame(44, 44, Gravity.LEFT | Gravity.CENTER_VERTICAL, 6, 0, 0, 0));

            final LinearLayout texts = new LinearLayout(getContext());
            texts.setOrientation(VERTICAL);
            final TextView title = line(getContext(), 15, color(hub.isPlaying(track) ? Theme.key_featuredStickers_addButton : Theme.key_windowBackgroundWhiteBlackText), false);
            title.setText(track.title);
            texts.addView(title);
            final TextView artist = line(getContext(), 13, color(Theme.key_windowBackgroundWhiteGrayText), false);
            artist.setText(track.artist);
            texts.addView(artist);
            row.addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_VERTICAL, 60, 0, self ? 92 : 52, 0));

            final TextView time = line(getContext(), 12, color(Theme.key_windowBackgroundWhiteGrayText), false);
            time.setText(track.duration > 0 ? AndroidUtilities.formatShortDuration(track.duration) : "");
            row.addView(time, LayoutHelper.createFrame(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, self ? 44 : 8, 0));

            if (self) {
                final TextView heart = new TextView(getContext());
                heart.setText("♥");
                heart.setGravity(Gravity.CENTER);
                heart.setTextColor(0xFFFF4D6A);
                heart.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 18);
                heart.setOnClickListener(v -> {
                    hub.setFavorite(track.message, false);
                    list.remove(track.message);
                    list.totalCount = Math.max(0, list.totalCount - 1);
                    update();
                });
                row.addView(heart, LayoutHelper.createFrame(40, 56, Gravity.RIGHT | Gravity.CENTER_VERTICAL));
            }
            rows.addView(row, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 56));
        }
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        final NotificationCenter center = NotificationCenter.getInstance(account);
        center.addObserver(this, NotificationCenter.musicListLoaded);
        center.addObserver(this, NotificationCenter.messagePlayingDidStart);
        center.addObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
        center.addObserver(this, NotificationCenter.messagePlayingDidReset);
        update();
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        final NotificationCenter center = NotificationCenter.getInstance(account);
        center.removeObserver(this, NotificationCenter.musicListLoaded);
        center.removeObserver(this, NotificationCenter.messagePlayingDidStart);
        center.removeObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
        center.removeObserver(this, NotificationCenter.messagePlayingDidReset);
    }

    @Override
    public void didReceivedNotification(int id, int acc, Object... args) {
        if (id == NotificationCenter.musicListLoaded) {
            if (args.length == 0 || args[0] != list) return;
            if (opened && !list.endReached) list.load(); // the opened list shows all songs
        }
        update();
    }
}
