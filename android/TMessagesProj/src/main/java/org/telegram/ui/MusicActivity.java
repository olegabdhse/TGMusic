package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.AnimatorSet;
import android.animation.ObjectAnimator;
import android.animation.ValueAnimator;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.text.Editable;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
import android.view.ViewTreeObserver;
import android.view.inputmethod.EditorInfo;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import androidx.annotation.NonNull;
import androidx.core.graphics.ColorUtils;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowInsetsCompat;
import androidx.recyclerview.widget.DiffUtil;
import androidx.recyclerview.widget.LinearLayoutManager;
import androidx.recyclerview.widget.RecyclerView;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.ApplicationLoader;
import org.telegram.messenger.FileLoader;
import org.telegram.messenger.ImageLocation;
import org.telegram.messenger.LocaleController;
import org.telegram.messenger.MediaController;
import org.telegram.messenger.MessageObject;
import org.telegram.messenger.MusicCast;
import org.telegram.messenger.MusicHub;
import org.telegram.messenger.MusicImport;
import org.telegram.messenger.NotificationCenter;
import org.telegram.messenger.R;
import org.telegram.messenger.SharedConfig;
import org.telegram.messenger.TgLang;
import org.telegram.tgnet.TLObject;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.ActionBar.ActionBar;
import org.telegram.ui.ActionBar.AlertDialog;
import org.telegram.ui.ActionBar.BaseFragment;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.ActionBar.ThemeDescription;
import org.telegram.ui.Components.AvatarDrawable;
import org.telegram.ui.Components.BackupImageView;
import org.telegram.ui.Components.CubicBezierInterpolator;
import org.telegram.ui.Components.EditTextBoldCursor;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.PlayPauseDrawable;
import org.telegram.ui.Components.RadialProgressView;
import org.telegram.ui.Components.RecyclerListView;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;

/**
 * The Music tab, like the desktop side player: search on top, a compact player under it, the rest scrolls.
 * The player of the other Telegram pages stays as it is: this one only shows the same playback here.
 */
public class MusicActivity extends BaseFragment implements NotificationCenter.NotificationCenterDelegate, MainTabsActivity.TabFragmentDelegate, MusicHub.Listener {

    private static final int GAP = 6, SIDE = 14, SHELF_LIMIT = 30;
    // each grid has its own view type, so a shelf keeps its own holder and does not lose the scroll position on updates
    private static final int PATTERN_BIG_FIRST = 0, PATTERN_BIG_SECOND = 1, PATTERN_ROW = 4;
    private static final int TYPE_HEADER = 0, TYPE_MIXES = 2, TYPE_ROW = 3, TYPE_TEXT = 4, TYPE_LOADING = 5, TYPE_PAGE_TOP = 6, TYPE_CHATS = 7, TYPE_SKELETON = 8, TYPE_SHELF = 100;

    private static class Item {
        int type;
        String text, subtitle;
        ArrayList<MusicHub.Track> list;
        MusicHub.Track track;
        MusicHub.Playlist playlist;
        Runnable click;
        String content;
    }

    private MusicHub hub;
    private final ArrayList<Item> items = new ArrayList<>();

    private FrameLayout root;
    private LinearLayout header;
    private EditTextBoldCursor searchField;
    private TextView clearButton;
    private ImageView searchIcon;
    private FrameLayout searchBox;
    private RecyclerListView listView;
    private Adapter adapter;
    private LinearLayoutManager layoutManager;

    private MiniPlayer player;

    private String query = "";
    private ArrayList<MusicHub.Track> foundHistory = new ArrayList<>(), foundBots = new ArrayList<>(), foundTelegram = new ArrayList<>();
    private boolean searching;
    private String pageTitle, pageSubtitle;
    // The top of an opened list (back, title, buttons) stays above the songs, not scrolled away with them.
    private PageTop pinnedTop;
    private boolean pinToggled;
    private ArrayList<MusicHub.Track> pageTracks;
    private MusicHub.Playlist pagePlaylist;

    private int navigationBarHeight, imeHeight;
    private boolean seeking;

    @Override
    public ActionBar createActionBar(Context context) {
        return null;
    }

    @Override
    public boolean onFragmentCreate() {
        hub = MusicHub.getInstance(currentAccount);
        hub.addListener(this);
        MusicCast.getInstance().addListener(forYouListener);
        final NotificationCenter center = getNotificationCenter();
        center.addObserver(this, NotificationCenter.messagePlayingDidStart);
        center.addObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
        center.addObserver(this, NotificationCenter.messagePlayingDidReset);
        center.addObserver(this, NotificationCenter.messagePlayingProgressDidChanged);
        center.addObserver(this, NotificationCenter.musicIdsLoaded);
        hub.loadHome();
        return super.onFragmentCreate();
    }

    @Override
    public void onFragmentDestroy() {
        if (sectionAnimator != null) sectionAnimator.cancel(); // its picture of the old page is freed
        if (listSlide != null) listSlide.cancel();
        hub.removeListener(this);
        MusicCast.getInstance().removeListener(forYouListener);
        final NotificationCenter center = getNotificationCenter();
        center.removeObserver(this, NotificationCenter.messagePlayingDidStart);
        center.removeObserver(this, NotificationCenter.messagePlayingPlayStateChanged);
        center.removeObserver(this, NotificationCenter.messagePlayingDidReset);
        center.removeObserver(this, NotificationCenter.messagePlayingProgressDidChanged);
        center.removeObserver(this, NotificationCenter.musicIdsLoaded);
        super.onFragmentDestroy();
    }

    @Override
    public void onResume() {
        super.onResume();
        if (hub != null) hub.loadHome(); // new favourite artists since the last time
        updatePlayer();
    }

    @Override
    public View createView(Context context) {
        root = new FrameLayout(context);
        root.setBackgroundColor(getThemedColor(Theme.key_windowBackgroundWhite));
        fragmentView = root;

        header = new LinearLayout(context);
        header.setOrientation(LinearLayout.VERTICAL);
        root.addView(header, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.TOP));

        // the search, and the cast button beside it while no player is shown (the device list needs no song)
        final LinearLayout searchRow = new LinearLayout(context);
        searchRow.setOrientation(LinearLayout.HORIZONTAL);
        searchRow.setGravity(Gravity.CENTER_VERTICAL);
        header.addView(searchRow, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 42, SIDE, 8, SIDE, 8));
        searchBox = new FrameLayout(context);
        searchRow.addView(searchBox, LayoutHelper.createLinear(0, 42, 1f));
        headerCast = new MusicCastButton(context, 20);
        headerCast.setBackground(Theme.createSelectorDrawable(getThemedColor(Theme.key_listSelector), 1));
        searchRow.addView(headerCast, LayoutHelper.createLinear(42, 42, 6, 0, 0, 0));

        searchIcon = new ImageView(context);
        searchIcon.setImageResource(R.drawable.smiles_inputsearch);
        searchIcon.setScaleType(ImageView.ScaleType.CENTER);
        searchBox.addView(searchIcon, LayoutHelper.createFrame(42, 42, Gravity.LEFT | Gravity.CENTER_VERTICAL));

        searchField = new EditTextBoldCursor(context);
        searchField.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 16);
        searchField.setSingleLine(true);
        searchField.setBackground(null);
        searchField.setPadding(0, 0, 0, 0);
        searchField.setHint(TgLang.tr("Поиск музыки"));
        searchField.setImeOptions(EditorInfo.IME_ACTION_SEARCH | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        searchField.setCursorSize(dp(20));
        searchField.setCursorWidth(1.5f);
        searchField.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {
            }

            @Override
            public void onTextChanged(CharSequence s, int start, int before, int count) {
            }

            @Override
            public void afterTextChanged(Editable s) {
                onQueryChanged(s.toString());
            }
        });
        searchField.setOnEditorActionListener((v, actionId, event) -> {
            AndroidUtilities.hideKeyboard(searchField);
            return actionId == EditorInfo.IME_ACTION_SEARCH;
        });
        searchBox.addView(searchField, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT, Gravity.LEFT, 42, 0, 40, 0));

        clearButton = new TextView(context);
        clearButton.setText("✕");
        clearButton.setGravity(Gravity.CENTER);
        clearButton.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        clearButton.setVisibility(View.GONE);
        clearButton.setOnClickListener(v -> {
            searchField.setText("");
            AndroidUtilities.hideKeyboard(searchField);
        });
        searchBox.addView(clearButton, LayoutHelper.createFrame(40, 42, Gravity.RIGHT | Gravity.CENTER_VERTICAL));

        player = new MiniPlayer(context);
        header.addView(player, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, SIDE, 0, SIDE, 8));

        pinnedTop = new PageTop(context);
        pinnedTop.setVisibility(View.GONE);
        header.addView(pinnedTop, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 60));

        listView = new RecyclerListView(context);
        listView.setClipToPadding(false);
        listView.setVerticalScrollBarEnabled(false);
        listView.setItemAnimator(null);
        listView.setLayoutManager(layoutManager = new LinearLayoutManager(context, RecyclerView.VERTICAL, false));
        listView.setAdapter(adapter = new Adapter());
        listView.setOnItemClickListener((view, position) -> {
            if (position < 0 || position >= items.size()) return;
            final Item item = items.get(position);
            if (item.type == TYPE_ROW) {
                rememberTappedCover(view);
                AndroidUtilities.hideKeyboard(searchField);
                if (query.length() > 0) {
                    // As on the desktop: the search closes once a song is chosen; it plays alone, then "For you"
                    searchField.setText("");
                    hub.playAlone(item.track);
                } else {
                    hub.play(item.list, item.track);
                }
            } else if (item.click != null) {
                item.click.run();
            }
        });
        listView.setOnScrollListener(new RecyclerView.OnScrollListener() {
            @Override
            public void onScrollStateChanged(@NonNull RecyclerView recyclerView, int newState) {
                if (newState == RecyclerView.SCROLL_STATE_DRAGGING) {
                    AndroidUtilities.hideKeyboard(searchField);
                }
            }
        });
        root.addView(listView, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        header.addOnLayoutChangeListener((v, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> {
            if (bottom - top != oldBottom - oldTop) {
                final int delta = (bottom - top) - (oldBottom - oldTop);
                final boolean slide = oldBottom - oldTop > 0 && !pinToggled;
                pinToggled = false;
                header.post(() -> { // not during layout: the new margin would be lost
                    applyPaddings();
                    if (slide) slideList(-delta);
                });
            }
        });

        ViewCompat.setOnApplyWindowInsetsListener(root, (v, insets) -> {
            final Insets systemInsets = AndroidUtilities.getDefaultWindowInsets(insets, false);
            final Insets ime = insets.getInsets(WindowInsetsCompat.Type.ime());
            navigationBarHeight = systemInsets.bottom;
            imeHeight = ime.bottom;
            header.setPadding(systemInsets.left, systemInsets.top, systemInsets.right, 0);
            applyPaddings();
            return WindowInsetsCompat.CONSUMED;
        });

        updateColors();
        rebuild();
        updatePlayer();
        return root;
    }

    private void applyPaddings() {
        if (listView == null || header == null) return;
        final int bottom = Math.max(imeHeight, navigationBarHeight + dp(DialogsActivity.MAIN_TABS_HEIGHT_WITH_MARGINS)) + dp(8);
        final FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) listView.getLayoutParams();
        if (lp.topMargin != header.getHeight()) {
            lp.topMargin = header.getHeight();
            listView.setLayoutParams(lp);
        }
        listView.setPadding(0, dp(2), 0, bottom);
    }

    private void updateColors() {
        final int text = getThemedColor(Theme.key_windowBackgroundWhiteBlackText);
        final int secondary = getThemedColor(Theme.key_windowBackgroundWhiteGrayText);
        final int field = getThemedColor(Theme.key_windowBackgroundGray);
        if (root == null) return;
        root.setBackgroundColor(getThemedColor(Theme.key_windowBackgroundWhite));
        final GradientDrawable box = new GradientDrawable();
        box.setColor(field);
        box.setCornerRadius(dp(21));
        searchBox.setBackground(box);
        searchIcon.setColorFilter(new PorterDuffColorFilter(secondary, PorterDuff.Mode.SRC_IN));
        searchField.setTextColor(text);
        searchField.setHintTextColor(secondary);
        searchField.setCursorColor(text);
        clearButton.setTextColor(secondary);
        headerCast.setColors(secondary, getThemedColor(Theme.key_featuredStickers_addButton));
        player.updateColors();
        if (adapter != null) adapter.notifyDataSetChanged();
    }

    @Override
    public ArrayList<ThemeDescription> getThemeDescriptions() {
        final ArrayList<ThemeDescription> descriptions = new ArrayList<>();
        final ThemeDescription.ThemeDescriptionDelegate delegate = this::updateColors;
        descriptions.add(new ThemeDescription(null, 0, null, null, null, delegate, Theme.key_windowBackgroundWhite));
        return descriptions;
    }

    @Override
    public boolean isLightStatusBar() {
        return ColorUtils.calculateLuminance(getThemedColor(Theme.key_windowBackgroundWhite)) > 0.7f;
    }

    @Override
    public boolean isSupportEdgeToEdge() {
        return true;
    }

    @Override
    public boolean onBackPressed(boolean invoked) {
        if (query.length() > 0) {
            if (invoked) searchField.setText("");
            return false;
        }
        if (pageTracks != null) {
            if (invoked) closePage();
            return false;
        }
        return super.onBackPressed(invoked);
    }

    @Override
    public boolean canParentTabsSlide(MotionEvent ev, boolean forward) {
        if (seeking) return false;
        if (ev == null || listView == null) return true;
        // a shelf under the finger scrolls itself; the tabs change only when it reached its end
        final int[] place = new int[2];
        for (int i = 0; i < listView.getChildCount(); i++) {
            final View child = listView.getChildAt(i);
            if (!(child instanceof HorizontalScrollView)) continue;
            child.getLocationOnScreen(place);
            if (ev.getRawY() >= place[1] && ev.getRawY() < place[1] + child.getHeight() && child.canScrollHorizontally(forward ? 1 : -1)) {
                return false;
            }
        }
        return true;
    }

    @Override
    public void onParentScrollToTop() {
        if (listView != null) listView.smoothScrollToPosition(0);
    }

    @Override
    public void didReceivedNotification(int id, int account, Object... args) {
        if (id == NotificationCenter.messagePlayingProgressDidChanged) {
            if (player != null) player.updateProgress();
        } else {
            updatePlayer();
            updateOnAir();
        }
    }

    @Override
    public void onMusicChanged() {
        rebuild();
        updatePlayer();
    }

    private void updatePlayer() {
        if (player != null) player.update();
        if (headerCast != null && player != null) {
            headerCast.setVisibility(player.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
        }
    }

    private MusicCastButton headerCast;

    // Only the mark of the song that is on moves: the tiles are not drawn again.
    private void updateOnAir() {
        if (listView == null) return;
        for (int i = 0; i < listView.getChildCount(); i++) {
            final View child = listView.getChildAt(i);
            if (child instanceof Shelf) ((Shelf) child).grid.updateOnAir();
            else if (child instanceof Row) ((Row) child).updateOnAir();
        }
    }

    // ===================================================================== Pages

    private void onQueryChanged(String text) {
        // a link to music pasted into the search: offer to add it
        if (MusicImport.isMusicLink(text)) {
            final String link = text.trim();
            searchField.post(() -> {
                searchField.setText("");
                AndroidUtilities.hideKeyboard(searchField);
                showImportDialog(link);
            });
            return;
        }
        final boolean modeChanges = (query.length() > 0) != (text.trim().length() > 0);
        if (modeChanges) {
            switchSection(0, () -> applyQuery(text));
        } else {
            applyQuery(text);
        }
    }

    private void applyQuery(String text) {
        query = text.trim();
        clearButton.setVisibility(text.length() > 0 ? View.VISIBLE : View.GONE);
        foundHistory = new ArrayList<>();
        foundBots = new ArrayList<>();
        foundTelegram = new ArrayList<>();
        searching = query.length() >= 2;
        hub.search(query, (history, bots, telegram, loading) -> {
            foundHistory = history;
            foundBots = bots;
            foundTelegram = telegram;
            searching = loading;
            rebuild();
        });
        rebuild();
        if (layoutManager != null) layoutManager.scrollToPositionWithOffset(0, 0);
    }

    private void openPage(String title, String subtitle, ArrayList<MusicHub.Track> tracks) {
        openPage(title, subtitle, tracks, null);
    }

    private void openPage(String title, String subtitle, ArrayList<MusicHub.Track> tracks, MusicHub.Playlist playlist) {
        switchSection(1, () -> {
            pageTitle = title;
            pageSubtitle = subtitle;
            pageTracks = tracks;
            pagePlaylist = playlist;
            rebuild();
            layoutManager.scrollToPositionWithOffset(0, 0);
        });
    }

    // "You listened" and the user's own playlists (those of the apps too) give their songs away; the picked ones do not.
    private Runnable removal(MusicHub.Track track, ArrayList<MusicHub.Track> list) {
        if (track == null || list == null) return null;
        if (list == hub.heard) return () -> hub.removeHeard(track);
        final MusicHub.Playlist playlist = pagePlaylist;
        if (list != pageTracks || playlist == null || !MusicHub.KIND_IMPORTED.equals(playlist.kind)) return null;
        return () -> {
            hub.removeFromPlaylist(playlist, track);
            if (pagePlaylist != playlist) return;
            if (playlist.tracks.isEmpty()) {
                closePage();
            } else {
                pageSubtitle = playlist.caption + " · " + MusicHub.songsText(playlist.tracks.size());
                rebuild();
            }
        };
    }

    private boolean showRemoveMenu(View view, MusicHub.Track track, ArrayList<MusicHub.Track> list) {
        final Runnable remove = removal(track, list);
        if (remove == null) return false;
        view.performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS);
        org.telegram.ui.Components.ItemOptions.makeOptions(this, view)
            .add(R.drawable.msg_delete, list == hub.heard ? TgLang.tr("Убрать из «Вы слушали»") : TgLang.tr("Убрать из плейлиста"), true, remove)
            .show();
        return true;
    }

    private void openPlaylist(MusicHub.Playlist playlist) {
        final boolean counted = MusicHub.KIND_CHAT.equals(playlist.kind); // already says how many
        openPage(playlist.title, counted ? playlist.caption : playlist.caption + " · " + MusicHub.songsText(playlist.tracks.size()), playlist.tracks, playlist);
    }

    private void closePage() {
        switchSection(-1, () -> {
            pageTracks = null;
            pagePlaylist = null;
            rebuild();
            layoutManager.scrollToPositionWithOffset(0, 0);
        });
    }

    // ===================================================================== Transitions

    // As in the news: what was shown fades out where it is (sliding a little to the side it leaves to), the new content
    // comes in row by row from below (24dp, 40 ms apart, 360 ms, EASE_OUT_QUINT).
    private View ghost;
    private Bitmap ghostBitmap;
    private AnimatorSet sectionAnimator;
    private ValueAnimator listSlide;
    private boolean revealArmed;
    private final HashSet<View> revealed = new HashSet<>();

    private boolean animationsOn() {
        return listView != null && listView.getWidth() > 0 && listView.getHeight() > 0 && listView.isAttachedToWindow()
            && (android.os.Build.VERSION.SDK_INT < android.os.Build.VERSION_CODES.O || ValueAnimator.areAnimatorsEnabled());
    }

    /** dir: 1 a page opens, -1 it closes, 0 another state of the same place (search). */
    private void switchSection(int dir, Runnable change) {
        if (sectionAnimator != null) sectionAnimator.end();
        // v2.0: the trace of the press goes at once, it does not stay on the new page for half a second
        if (listView != null) {
            listView.cancelClickRunnables(true);
            listView.hideSelector(false);
            clearPressed(listView);
        }
        if (!animationsOn()) {
            change.run();
            return;
        }
        Bitmap shot = null;
        try {
            shot = Bitmap.createBitmap(listView.getWidth(), listView.getHeight(), Bitmap.Config.ARGB_8888);
            listView.draw(new Canvas(shot));
        } catch (Throwable e) {
            if (shot != null) shot.recycle();
            shot = null;
        }
        change.run();
        cascade();
        if (shot == null) return;
        ghostBitmap = shot;
        final Bitmap drawn = shot;
        ghost = new View(listView.getContext()) {
            @Override
            protected void onDraw(Canvas canvas) {
                if (!drawn.isRecycled()) canvas.drawBitmap(drawn, 0, 0, null);
            }
        };
        final FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(listView.getWidth(), listView.getHeight(), Gravity.TOP | Gravity.LEFT);
        lp.topMargin = ((FrameLayout.LayoutParams) listView.getLayoutParams()).topMargin;
        root.addView(ghost, root.indexOfChild(listView) + 1, lp);
        ghost.setPivotX(listView.getWidth() / 2f);
        ghost.setPivotY(0);
        final View leaving = ghost;
        final AnimatorSet set = new AnimatorSet();
        if (dir != 0) {
            set.playTogether(
                ObjectAnimator.ofFloat(leaving, View.ALPHA, 1f, 0f),
                ObjectAnimator.ofFloat(leaving, View.TRANSLATION_X, 0, -dir * dp(40)),
                ObjectAnimator.ofFloat(leaving, View.SCALE_X, 1f, .97f),
                ObjectAnimator.ofFloat(leaving, View.SCALE_Y, 1f, .97f),
                ObjectAnimator.ofFloat(listView, View.TRANSLATION_X, dir * dp(56), 0));
            set.setDuration(360);
        } else {
            set.playTogether(
                ObjectAnimator.ofFloat(leaving, View.ALPHA, 1f, 0f),
                ObjectAnimator.ofFloat(leaving, View.SCALE_X, 1f, .98f),
                ObjectAnimator.ofFloat(leaving, View.SCALE_Y, 1f, .98f));
            set.setDuration(220);
        }
        set.setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT);
        set.addListener(new AnimatorListenerAdapter() {
            @Override
            public void onAnimationEnd(Animator animation) {
                if (sectionAnimator == set) sectionAnimator = null;
                listView.setTranslationX(0);
                root.removeView(leaving);
                if (ghost == leaving) {
                    ghost = null;
                    ghostBitmap = null;
                }
                drawn.recycle();
            }
        });
        sectionAnimator = set;
        set.start();
    }

    // The rows on screen come in one after another, as the news feed's do.
    private void cascade() {
        if (!animationsOn()) return;
        revealArmed = false;
        revealed.clear();
        onNextDraw(() -> {
            final ArrayList<View> children = new ArrayList<>();
            for (int i = 0; i < listView.getChildCount(); i++) children.add(listView.getChildAt(i));
            reveal(children);
        });
    }

    // Only the rows bound since (the songs that came in place of the loading mark) come in; the rest stays where it is.
    private void armReveal() {
        if (!animationsOn() || sectionAnimator != null) return;
        revealArmed = true;
        revealed.clear();
        onNextDraw(() -> {
            revealArmed = false;
            final ArrayList<View> children = new ArrayList<>();
            for (int i = 0; i < listView.getChildCount(); i++) {
                final View child = listView.getChildAt(i);
                if (revealed.contains(child)) children.add(child);
            }
            revealed.clear();
            reveal(children);
        });
    }

    private void onNextDraw(Runnable action) {
        listView.getViewTreeObserver().addOnPreDrawListener(new ViewTreeObserver.OnPreDrawListener() {
            @Override
            public boolean onPreDraw() {
                listView.getViewTreeObserver().removeOnPreDrawListener(this);
                action.run();
                return true;
            }
        });
        listView.invalidate();
    }

    private static void reveal(ArrayList<View> children) {
        Collections.sort(children, (a, b) -> Integer.compare(a.getTop(), b.getTop()));
        for (int i = 0; i < children.size(); i++) {
            final View child = children.get(i);
            child.animate().cancel();
            child.setAlpha(0f);
            child.setTranslationY(dp(24));
            child.animate().alpha(1f).translationY(0).setStartDelay(Math.min(i, 10) * 40L).setDuration(360)
                .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT).start();
        }
    }

    // The player shows or goes: the list follows it instead of jumping.
    // v2.0: the cover of the chosen song flies into the player (when it shows that song within a few seconds).
    private Bitmap tappedCover;
    private final android.graphics.RectF tappedRect = new android.graphics.RectF();
    private long tappedAt;
    private float tappedRadius;

    private void rememberTappedCover(View row) {
        rememberTappedCover(row, dp(10));
    }

    private void rememberTappedCover(View row, float radius) {
        tappedRadius = radius;
        tappedCover = null;
        if (root == null) return;
        final BackupImageView image = findImage(row);
        if (image == null || image.getWidth() <= 0) return;
        final Bitmap bitmap = image.getImageReceiver().getBitmap();
        if (bitmap == null || bitmap.isRecycled()) return;
        final int[] at = new int[2], base = new int[2];
        image.getLocationInWindow(at);
        root.getLocationInWindow(base);
        tappedRect.set(at[0] - base[0], at[1] - base[1], at[0] - base[0] + image.getWidth(), at[1] - base[1] + image.getHeight());
        tappedCover = bitmap;
        tappedAt = android.os.SystemClock.elapsedRealtime();
    }

    private static void clearPressed(View view) {
        if (view.isPressed()) view.setPressed(false);
        final android.graphics.drawable.Drawable background = view.getBackground();
        if (background != null) background.jumpToCurrentState();
        if (view instanceof ViewGroup) {
            final ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) clearPressed(group.getChildAt(i));
        }
    }

    private static BackupImageView findImage(View view) {
        if (view instanceof BackupImageView) return (BackupImageView) view;
        if (view instanceof ViewGroup) {
            final ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) {
                final BackupImageView found = findImage(group.getChildAt(i));
                if (found != null) return found;
            }
        }
        return null;
    }

    private void flyTappedCover(View target, View player) {
        final Bitmap bitmap = tappedCover;
        tappedCover = null;
        if (bitmap == null || bitmap.isRecycled() || root == null || !animationsOn()
                || android.os.SystemClock.elapsedRealtime() - tappedAt > 4000) return;
        final android.graphics.RectF from = new android.graphics.RectF(tappedRect);
        target.setAlpha(0f);
        root.post(() -> { // after the layout with the player in it
            if (target.getWidth() <= 0 || bitmap.isRecycled()) {
                target.setAlpha(1f);
                return;
            }
            // where the cover will stand: the player unfolds from its top left corner, which does not move
            final int[] at = new int[2], base = new int[2];
            player.getLocationInWindow(at);
            root.getLocationInWindow(base);
            float x = at[0] - base[0], y = at[1] - base[1];
            for (View v = target; v != player && v != null; v = (View) v.getParent()) {
                x += v.getLeft();
                y += v.getTop();
            }
            final ImageView flying = new ImageView(root.getContext());
            flying.setScaleType(ImageView.ScaleType.CENTER_CROP);
            flying.setImageBitmap(bitmap);
            // the corners go from those of the tapped cover to those of the player, whatever the scale on the way
            final float startRadius = tappedRadius, endRadius = dp(12);
            final float[] radius = {startRadius};
            flying.setOutlineProvider(new ViewOutlineProvider() {
                @Override
                public void getOutline(View v, Outline outline) {
                    outline.setRoundRect(0, 0, v.getWidth(), v.getHeight(), radius[0]);
                }
            });
            flying.setClipToOutline(true);
            root.addView(flying, new FrameLayout.LayoutParams((int) from.width(), (int) from.height()));
            flying.setPivotX(0);
            flying.setPivotY(0);
            flying.setTranslationX(from.left);
            flying.setTranslationY(from.top);
            flying.animate().translationX(x).translationY(y)
                .scaleX(target.getWidth() / Math.max(1f, from.width()))
                .scaleY(target.getHeight() / Math.max(1f, from.height()))
                .setDuration(460).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
                .setUpdateListener(a -> {
                    final float f = a.getAnimatedFraction();
                    final float scale = Math.max(0.05f, flying.getScaleX());
                    radius[0] = (startRadius + (endRadius - startRadius) * f) / scale;
                    flying.invalidateOutline();
                })
                .withEndAction(() -> {
                    target.setAlpha(1f);
                    root.removeView(flying);
                }).start();
        });
    }

    private void slideList(float from) {
        if (listSlide != null) listSlide.cancel();
        if (!animationsOn() || from == 0) return;
        final float start = listView.getTranslationY() + from;
        listView.setTranslationY(start);
        listSlide = ValueAnimator.ofFloat(start, 0);
        listSlide.addUpdateListener(a -> listView.setTranslationY((float) a.getAnimatedValue()));
        listSlide.setDuration(320);
        listSlide.setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT);
        listSlide.start();
    }

    private void showImportDialog(String prefilled) {
        final Context context = getContext();
        if (context == null) return;
        String start = prefilled;
        if (start == null) {
            // a copied link to music fills itself in
            final ClipboardManager clipboard = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
            final ClipData clip = clipboard != null ? clipboard.getPrimaryClip() : null;
            final CharSequence copied = clip != null && clip.getItemCount() > 0 ? clip.getItemAt(0).getText() : null;
            start = copied != null && MusicImport.isMusicLink(copied.toString()) ? copied.toString().trim() : "";
        }
        final EditTextBoldCursor input = new EditTextBoldCursor(context);
        input.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        input.setTextColor(getThemedColor(Theme.key_dialogTextBlack));
        input.setHintTextColor(getThemedColor(Theme.key_dialogTextHint));
        input.setHint(TgLang.tr("Ссылка или песни: «Исполнитель — Название», по одной в строке"));
        input.setMaxLines(6);
        input.setText(start);
        input.setCursorColor(getThemedColor(Theme.key_dialogTextBlack));
        input.setCursorSize(dp(20));
        input.setCursorWidth(1.5f);
        input.setBackground(null);
        final FrameLayout box = new FrameLayout(context);
        box.setPadding(dp(24), dp(4), dp(24), dp(8));
        box.addView(input, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));

        final AlertDialog.Builder builder = new AlertDialog.Builder(context);
        builder.setTitle(TgLang.tr("Добавить плейлист"));
        builder.setMessage(TgLang.tr("Spotify, Яндекс Музыка, Apple Music, Deezer, YouTube. Плейлист должен быть открытым."));
        builder.setView(box);
        builder.setPositiveButton(TgLang.tr("Добавить"), (dialog, which) -> runImport(input.getText().toString()));
        builder.setNegativeButton(LocaleController.getString(R.string.Cancel), null);
        showDialog(builder.create());
        AndroidUtilities.runOnUIThread(() -> {
            input.requestFocus();
            AndroidUtilities.showKeyboard(input);
        }, 200);
    }

    private void showAddSongDialog(MusicHub.Playlist playlist) {
        final Context context = getContext();
        if (context == null) return;
        final ClipboardManager clipboard = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
        final ClipData clip = clipboard != null ? clipboard.getPrimaryClip() : null;
        final CharSequence copied = clip != null && clip.getItemCount() > 0 ? clip.getItemAt(0).getText() : null;
        final String start = copied != null && MusicImport.isMusicLink(copied.toString()) ? copied.toString().trim() : "";
        final EditTextBoldCursor input = new EditTextBoldCursor(context);
        input.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        input.setTextColor(getThemedColor(Theme.key_dialogTextBlack));
        input.setHintTextColor(getThemedColor(Theme.key_dialogTextHint));
        input.setHint(TgLang.tr("Название или ссылка"));
        input.setMaxLines(6);
        input.setText(start);
        input.setCursorColor(getThemedColor(Theme.key_dialogTextBlack));
        input.setCursorSize(dp(20));
        input.setCursorWidth(1.5f);
        input.setBackground(null);
        final FrameLayout box = new FrameLayout(context);
        box.setPadding(dp(24), dp(4), dp(24), dp(8));
        box.addView(input, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));

        final AlertDialog.Builder builder = new AlertDialog.Builder(context);
        builder.setTitle(TgLang.tr("Добавить трек"));
        builder.setMessage(TgLang.tr("Название песни («Исполнитель — Название») или ссылка на трек Spotify, Яндекс Музыки, Deezer или YouTube."));
        builder.setView(box);
        builder.setPositiveButton(TgLang.tr("Добавить"), (dialog, which) -> {
            Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr("Ищем песню…"), Toast.LENGTH_SHORT).show();
            hub.addToPlaylist(playlist, input.getText().toString(), (added, last, error) -> {
                if (error != null) {
                    if (getContext() != null) {
                        showDialog(new AlertDialog.Builder(getContext())
                                .setTitle(TgLang.tr("Не получилось"))
                                .setMessage(error)
                                .setPositiveButton(LocaleController.getString(R.string.OK), null)
                                .create());
                    }
                    return;
                }
                Toast.makeText(ApplicationLoader.applicationContext, added == 0
                        ? TgLang.tr("Эти песни уже есть в плейлисте")
                        : added == 1 ? TgLang.tr("Добавлено: %1", last) : TgLang.tr("Добавлено песен: %1", String.valueOf(added)), Toast.LENGTH_SHORT).show();
                if (added > 0 && fragmentView != null && pagePlaylist == playlist) {
                    pageSubtitle = playlist.caption + " · " + MusicHub.songsText(playlist.tracks.size());
                    rebuild();
                }
            });
        });
        builder.setNegativeButton(LocaleController.getString(R.string.Cancel), null);
        showDialog(builder.create());
        AndroidUtilities.runOnUIThread(() -> {
            input.requestFocus();
            AndroidUtilities.showKeyboard(input);
        }, 200);
    }

    private void runImport(String text) {
        Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr("Добавляю плейлист…"), Toast.LENGTH_SHORT).show();
        hub.importPlaylist(text, (playlist, error) -> {
            if (playlist != null) {
                Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr("«%1» добавлен", playlist.title), Toast.LENGTH_SHORT).show();
                if (fragmentView != null) openPlaylist(playlist);
            } else if (getContext() != null) {
                showDialog(new AlertDialog.Builder(getContext())
                        .setTitle(TgLang.tr("Не получилось"))
                        .setMessage(error)
                        .setPositiveButton(LocaleController.getString(R.string.OK), null)
                        .create());
            }
        });
    }

    // the cover known for the same song anywhere counts too: a tile is bound again when it becomes known
    private String coverKey(MusicHub.Track track) {
        final String known = hub.coverFor(track);
        final String artwork = known == null && track.message != null ? track.message.getArtworkUrl(false) : null;
        // the message too: the profile music shown from the disk has old file references, and the fresh list that comes a
        // moment later has to bind the tile again, or the picture of the old file (which no longer loads) stays empty
        final int message = track.message != null ? track.message.getId() : 0;
        return track.key() + "|" + track.duration + "|" + (known != null ? known : artwork) + "|" + message;
    }

    private void appendPlaylists(StringBuilder out, ArrayList<MusicHub.Playlist> playlists) {
        for (MusicHub.Playlist p : playlists) {
            if (MusicHub.deviceSourceOf(p) != null) { // its picture is the one of its newest song
                final MusicHub.Track covered = hub.coveredOf(p);
                if (covered != null) out.append(covered.key()).append('|').append(hub.coverFor(covered)).append('|');
            }
            out.append(p.title).append('|').append(p.caption).append('|').append(p.cover).append('|').append(p.tracks.size()).append(';');
        }
    }

    // What the item shows: an item with the same text is not touched at all.
    private String contentOf(Item item) {
        final StringBuilder out = new StringBuilder();
        out.append(item.text).append('|').append(item.subtitle).append('|').append(item.click != null);
        if (item.track != null) out.append('|').append(coverKey(item.track));
        if (item.type == TYPE_MIXES) appendPlaylists(out, hub.playlists);
        if (item.type == TYPE_CHATS) appendPlaylists(out, hub.chatMixes);
        if (item.type >= TYPE_SHELF && item.list != null) {
            for (int i = 0; i < item.list.size() && i < SHELF_LIMIT; i++) {
                out.append(coverKey(item.list.get(i))).append(';');
            }
        }
        return out.toString();
    }

    private void rebuild() {
        if (adapter == null) return;
        final boolean pinned = query.length() == 0 && pageTracks != null;
        if ((pinnedTop.getVisibility() == View.VISIBLE) != pinned) {
            pinToggled = true;
            pinnedTop.setVisibility(pinned ? View.VISIBLE : View.GONE);
        }
        final ArrayList<Item> before = new ArrayList<>(items);
        final int waitingBefore = countWaiting(before);
        items.clear();
        if (query.length() > 0) {
            addRows(TgLang.tr("Вы слушали"), foundHistory);
            addRows(TgLang.tr("Музыкальные боты"), foundBots);
            addRows(TgLang.tr("В Telegram"), foundTelegram);
            if (searching) add(TYPE_LOADING, null);
            else if (foundHistory.isEmpty() && foundBots.isEmpty() && foundTelegram.isEmpty()) {
                add(TYPE_TEXT, query.length() < 2 ? TgLang.tr("Введите хотя бы две буквы") : TgLang.tr("Ничего не нашлось"));
            }
        } else if (pageTracks != null) {
            final Item top = new Item();
            top.type = TYPE_PAGE_TOP;
            top.text = pageTitle;
            top.subtitle = pageSubtitle;
            top.list = pageTracks;
            top.playlist = pagePlaylist;
            pinnedTop.bind(top);
            for (MusicHub.Track t : pageTracks) {
                final Item row = add(TYPE_ROW, null);
                row.track = t;
                row.list = pageTracks;
            }
        } else {
            addForYou();
            addPlaylists();
            addShelf(TgLang.tr("Вы слушали"), hub.heard, PATTERN_ROW);
            addShelf(TgLang.tr("Любимые"), hub.favorites, PATTERN_BIG_SECOND);
            if (!hub.chatMixes.isEmpty()) {
                add(TYPE_HEADER, TgLang.tr("Слушают в чатах"));
                add(TYPE_CHATS, null);
            } else if (hub.chatsLoading) {
                add(TYPE_HEADER, TgLang.tr("Слушают в чатах"));
                add(TYPE_LOADING, null);
            }
        }
        for (Item item : items) {
            item.content = contentOf(item);
        }
        // Only what really changed is bound again; the rest of the page is left alone.
        DiffUtil.calculateDiff(new DiffUtil.Callback() {
            @Override
            public int getOldListSize() {
                return before.size();
            }

            @Override
            public int getNewListSize() {
                return items.size();
            }

            @Override
            public boolean areItemsTheSame(int oldPosition, int newPosition) {
                final Item a = before.get(oldPosition), b = items.get(newPosition);
                if (a.type != b.type) return false;
                if (a.type == TYPE_ROW) return a.track.key().equals(b.track.key());
                if (a.type == TYPE_HEADER || a.type == TYPE_TEXT || a.type == TYPE_SKELETON) return TextUtils.equals(a.text, b.text);
                return true;
            }

            @Override
            public boolean areContentsTheSame(int oldPosition, int newPosition) {
                return before.get(oldPosition).content.equals(items.get(newPosition).content);
            }
        }, false).dispatchUpdatesTo(adapter);
        if (waitingBefore > countWaiting(items)) armReveal();
    }

    private static int countWaiting(ArrayList<Item> list) {
        int count = 0;
        for (Item item : list) {
            if (item.type == TYPE_LOADING || item.type == TYPE_SKELETON) count++;
        }
        return count;
    }

    private Item add(int type, String text) {
        final Item item = new Item();
        item.type = type;
        item.text = text;
        items.add(item);
        return item;
    }

    // While this device is the remote of another one, "For you" is the host's (a tap plays it there)
    private ArrayList<MusicHub.Track> shownForYou;
    private final MusicCast.Listener forYouListener = () -> {
        final ArrayList<MusicHub.Track> now = MusicCast.getInstance().forYou(hub);
        if (now == shownForYou) return;
        if (pageTracks != null && pageTracks == shownForYou) pageTracks = now; // its full list follows
        shownForYou = now;
        rebuild();
    };

    private void addForYou() {
        final ArrayList<MusicHub.Track> list = MusicCast.getInstance().forYou(hub);
        shownForYou = list;
        final Item title = add(TYPE_HEADER, TgLang.tr("Для вас"));
        // v2.0: "Для вас" is not opened as a page (its few songs change as you listen); only its tiles play
        if (!list.isEmpty()) {
            add(TYPE_SHELF + PATTERN_BIG_FIRST, null).list = list;
        } else if (hub.forYouLoading || MusicCast.getInstance().isForYouShared()) {
            add(TYPE_SKELETON, null);
        } else {
            add(TYPE_TEXT, TgLang.tr("Начните слушать музыку, чтобы мы могли подобрать треки для вас"));
        }
    }

    private void addShelf(String title, ArrayList<MusicHub.Track> list, int pattern) {
        if (list.isEmpty()) return;
        final Item header = add(TYPE_HEADER, title);
        header.click = () -> openPage(title, null, list);
        add(TYPE_SHELF + pattern, null).list = list;
    }

    private void addPlaylists() {
        add(TYPE_HEADER, TgLang.tr("Миксы и плейлисты"));
        if (hub.mixesLoading()) add(TYPE_SKELETON, "mixes");
        else add(TYPE_MIXES, null);
    }

    private void addRows(String title, ArrayList<MusicHub.Track> list) {
        if (list.isEmpty()) return;
        add(TYPE_HEADER, title);
        for (MusicHub.Track t : list) {
            final Item row = add(TYPE_ROW, null);
            row.track = t;
            row.list = list;
        }
    }

    // ===================================================================== Pictures

    /** What stands behind a cover, and in its place when there is none: the Telegram plane. */
    static View coverPlaceholder(Context context) {
        final ImageView view = new ImageView(context);
        view.setBackground(new GradientDrawable(GradientDrawable.Orientation.TL_BR, new int[]{0xFF37AEE2, 0xFF1E96C8}));
        view.setScaleType(ImageView.ScaleType.FIT_CENTER);
        view.setImageResource(R.drawable.icon_plane);
        return view;
    }

    // One picture per song on every screen: its own big cover, or the one already known for the same artist and title
    // (the image cache keeps it by its address), and only then Telegram's lookup by the name of the file.
    private void setCover(BackupImageView view, MusicHub.Track track) {
        final String known = hub.coverFor(track);
        if (!TextUtils.isEmpty(known)) {
            view.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, track);
        } else if (track != null && track.message != null) {
            setCover(view, track.message);
        } else {
            view.setImageDrawable(null);
        }
    }

    static void setCover(BackupImageView view, MessageObject message) {
        final TLRPC.Document document = message.getDocument();
        TLRPC.PhotoSize thumb = document != null ? FileLoader.getClosestPhotoSizeWithSize(document.thumbs, 360) : null;
        if (!(thumb instanceof TLRPC.TL_photoSize) && !(thumb instanceof TLRPC.TL_photoSizeProgressive)) {
            thumb = null;
        }
        ImageLocation small = thumb != null ? ImageLocation.getForDocument(thumb, document) : null;
        if (small == null && message.getArtworkUrl(true) != null) {
            small = ImageLocation.getForPath(message.getArtworkUrl(true));
        }
        // the big cover already found for this song (here, in the profile, in the player) before Telegram's own lookup by name
        final String known = MusicHub.getInstance(message.currentAccount).coverOf(message);
        final String big = !TextUtils.isEmpty(known) ? known : message.getArtworkUrl(false);
        if (!TextUtils.isEmpty(big)) {
            view.setImage(ImageLocation.getForPath(big), null, small, null, null, 0, 1, message);
        } else if (small != null) {
            view.setImage(null, null, small, null, null, 0, 1, message);
        } else {
            view.setImageDrawable(null);
        }
    }

    /** The song's own picture, blurred: the background of the profile card. */
    static void setBlurredCover(BackupImageView view, MessageObject message) {
        final TLRPC.Document document = message.getDocument();
        TLRPC.PhotoSize thumb = document != null ? FileLoader.getClosestPhotoSizeWithSize(document.thumbs, 360) : null;
        if (!(thumb instanceof TLRPC.TL_photoSize) && !(thumb instanceof TLRPC.TL_photoSizeProgressive)) {
            thumb = null;
        }
        final ImageLocation location = thumb != null ? ImageLocation.getForDocument(thumb, document)
                : message.getArtworkUrl(true) != null ? ImageLocation.getForPath(message.getArtworkUrl(true)) : null;
        if (location != null) {
            view.setImage(location, "100_100_b", null, null, null, 0, 1, message);
        } else {
            view.setImageDrawable(null);
        }
    }

    // v2.0: a cover that comes or changes flows over the one before it, never a sharp swap.
    static void smoothCovers(BackupImageView view) {
        view.getImageReceiver().setCrossfadeWithOldImage(true);
        view.getImageReceiver().setCrossfadeDuration(320);
    }

    // v2.0: what the view shows now melts away over what it shows next (a picture of it in its overlay: no layout).
    static void melt(View view, long duration) {
        if (view.getWidth() <= 0 || view.getHeight() <= 0) return;
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O && !ValueAnimator.areAnimatorsEnabled()) return;
        final Bitmap picture;
        try {
            picture = Bitmap.createBitmap(view.getWidth(), view.getHeight(), Bitmap.Config.ARGB_8888);
            view.draw(new Canvas(picture));
        } catch (Throwable e) {
            return;
        }
        final android.graphics.drawable.BitmapDrawable old = new android.graphics.drawable.BitmapDrawable(view.getResources(), picture);
        old.setBounds(0, 0, view.getWidth(), view.getHeight());
        view.getOverlay().add(old);
        final ValueAnimator fade = ValueAnimator.ofFloat(1f, 0f);
        fade.setDuration(duration);
        fade.setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT);
        fade.addUpdateListener(a -> {
            old.setAlpha((int) (255 * (float) a.getAnimatedValue()));
            view.invalidate();
        });
        fade.addListener(new android.animation.AnimatorListenerAdapter() {
            @Override
            public void onAnimationEnd(android.animation.Animator animation) {
                view.getOverlay().remove(old);
                picture.recycle();
            }
        });
        fade.start();
    }

    static void roundCorners(View view, float radius) {
        view.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View v, Outline outline) {
                outline.setRoundRect(0, 0, v.getWidth(), v.getHeight(), radius);
            }
        });
        view.setClipToOutline(true);
    }

    // ===================================================================== Compact player

    private static class IconButton extends View {
        static final int PREVIOUS = 0, NEXT = 1, HEART = 2;
        private final int kind;
        private final Path path = new Path();
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean filled = true;

        IconButton(Context context, int kind) {
            super(context);
            this.kind = kind;
            paint.setStrokeWidth(dp(1.8f));
            paint.setStrokeJoin(Paint.Join.ROUND);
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
            final float cx = getWidth() / 2f, cy = getHeight() / 2f, s = dp(8);
            path.reset();
            if (kind == HEART) {
                // the heart of the media notification: the same one everywhere
                final android.graphics.drawable.Drawable icon = androidx.core.content.ContextCompat.getDrawable(getContext(),
                    filled ? org.telegram.messenger.R.drawable.tgcheck_like_filled : org.telegram.messenger.R.drawable.tgcheck_like);
                if (icon != null) {
                    final int half = dp(22) / 2;
                    icon.mutate().setColorFilter(new android.graphics.PorterDuffColorFilter(paint.getColor(), android.graphics.PorterDuff.Mode.SRC_IN));
                    icon.setBounds((int) cx - half, (int) cy - half, (int) cx + half, (int) cy + half);
                    icon.draw(canvas);
                }
                return;
            }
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
        private boolean dragging;
        private int back, front;
        private long startingSince; // the chosen song starts on the other device: a light runs along the line

        void setStarting(long since) {
            if (startingSince == since) return;
            startingSince = since;
            invalidate();
        }

        SeekLine(Context context) {
            super(context);
        }

        void setColors(int back, int front) {
            this.back = back;
            this.front = front;
            invalidate();
        }

        void setProgress(float value) {
            if (dragging) return;
            progress = value;
            invalidate();
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            final float inset = dp(7);
            final float value = Math.max(0, Math.min(1, (event.getX() - inset) / Math.max(1, getWidth() - 2 * inset)));
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    dragging = seeking = true;
                    getParent().requestDisallowInterceptTouchEvent(true);
                case MotionEvent.ACTION_MOVE:
                    progress = value;
                    invalidate();
                    return true;
                case MotionEvent.ACTION_UP: {
                    final MusicCast cast = MusicCast.getInstance();
                    if (cast.isElsewhere()) {
                        cast.remoteCommand("seek", (int) (value * cast.getRemoteDuration())); // the song plays on the host
                    } else {
                        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
                        if (playing != null) MediaController.getInstance().seekToProgress(playing, value);
                    }
                }
                case MotionEvent.ACTION_CANCEL:
                    dragging = seeking = false;
                    return true;
            }
            return false;
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float cy = getHeight() / 2f, h = dp(dragging ? 5 : 3), r = h / 2f;
            // v2.0: the line stands in by the knob's size: at 0:00 and at the end the knob is whole, not cut by the times
            final float left = dp(7), right = getWidth() - dp(7);
            paint.setColor(back);
            canvas.drawRoundRect(left, cy - r, right, cy + r, r, r, paint);
            if (startingSince != 0 && !dragging) {
                org.telegram.ui.Components.CastStartingView.drawStartingLine(canvas, left, cy - r, right, cy + r, front, startingSince);
                postInvalidateOnAnimation();
                return;
            }
            paint.setColor(front);
            final float x = left + (right - left) * progress;
            if (x > left) canvas.drawRoundRect(left, cy - r, x, cy + r, r, r, paint);
            canvas.drawCircle(x, cy, dp(dragging ? 7 : 5), paint);
        }
    }

    private class MiniPlayer extends LinearLayout {
        private LinearLayout seekGroup;
        private MusicVolumeLine volumeLine;
        private MusicVolumeLine.Speaker speaker;
        private final Runnable hideVolume = () -> showVolume(false);

        private void showVolume(boolean show) {
            removeCallbacks(hideVolume);
            final View in = show ? volumeLine : seekGroup, out = show ? seekGroup : volumeLine;
            if (in.getVisibility() == VISIBLE && out.getVisibility() != VISIBLE) return;
            out.animate().cancel();
            in.animate().cancel();
            out.animate().alpha(0f).setDuration(150).withEndAction(() -> out.setVisibility(GONE)).start();
            in.setAlpha(0f);
            in.setVisibility(VISIBLE);
            in.animate().alpha(1f).setDuration(200).start();
            if (show) postDelayed(hideVolume, 4000);
        }
        private final BackupImageView cover;
        private final TextView title, artist, position, duration;
        private final ImageView playButton, repeatButton, closeButton;
        // v2.0: closed with the cross: the song paused and the player away, until a song plays again
        private String closedKey;
        private boolean hiding;
        private FrameLayout coverBox;
        private final LinearLayout textsBox;
        private final PlayPauseDrawable playDrawable;
        private final IconButton previous, next, heart;
        private final MusicCastButton castButton;
        private final ImageView appIcon; // another app plays: its icon on the cover
        private String shownCover;
        private final SeekLine line;
        private MessageObject shown;
        private final org.telegram.ui.Components.CastStartingView starting;

        MiniPlayer(Context context) {
            super(context);
            setOrientation(VERTICAL);
            setPadding(dp(10), dp(10), dp(6), dp(6));

            final LinearLayout top = new LinearLayout(context);
            top.setOrientation(HORIZONTAL);
            top.setGravity(Gravity.CENTER_VERTICAL);
            addView(top, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT));

            coverBox = new FrameLayout(context);
            roundCorners(coverBox, dp(12));
            top.addView(coverBox, LayoutHelper.createLinear(52, 52));
            coverBox.addView(coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            cover = new BackupImageView(context);
            smoothCovers(cover);
            coverBox.addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            appIcon = new ImageView(context);
            appIcon.setScaleType(ImageView.ScaleType.FIT_CENTER);
            appIcon.setVisibility(GONE);
            coverBox.addView(appIcon, LayoutHelper.createFrame(20, 20, Gravity.RIGHT | Gravity.BOTTOM, 0, 0, 3, 3));
            starting = new org.telegram.ui.Components.CastStartingView(context);
            starting.setRadius(dp(12));
            coverBox.addView(starting, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

            final LinearLayout texts = textsBox = new LinearLayout(context);
            texts.setOrientation(VERTICAL);
            top.addView(texts, LayoutHelper.createLinear(0, LayoutHelper.WRAP_CONTENT, 1f, 10, 0, 4, 0));
            title = line(context, 15, true);
            texts.addView(title);
            artist = line(context, 13, false);
            texts.addView(artist);
            // the cover or the song opens the full-screen player with the words
            coverBox.setOnClickListener(v -> MusicFullPlayer.show(getParentActivity(), coverBox));
            texts.setOnClickListener(v -> MusicFullPlayer.show(getParentActivity(), coverBox));

            heart = new IconButton(context, IconButton.HEART);
            heart.setOnClickListener(v -> {
                if (isRemote()) { // the heart of the song of the host
                    final MusicCast cast = MusicCast.getInstance();
                    cast.remoteCommand("like", cast.isRemoteLiked() ? 0 : 1);
                    return;
                }
                final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
                if (playing != null) hub.setFavorite(playing, !hub.isFavorite(playing));
            });
            top.addView(heart, LayoutHelper.createLinear(36, 40));

            previous = new IconButton(context, IconButton.PREVIOUS);
            previous.setOnClickListener(v -> {
                if (isRemote()) MusicCast.getInstance().remoteCommand("prev", 0);
                else MediaController.getInstance().playPreviousMessage();
            });
            top.addView(previous, LayoutHelper.createLinear(34, 40));

            playButton = new ImageView(context);
            playButton.setScaleType(ImageView.ScaleType.CENTER);
            playButton.setImageDrawable(playDrawable = new PlayPauseDrawable(24));
            playButton.setOnClickListener(v -> {
                if (isRemote()) {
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
            top.addView(playButton, LayoutHelper.createLinear(40, 40));

            next = new IconButton(context, IconButton.NEXT);
            next.setOnClickListener(v -> {
                if (isRemote()) MusicCast.getInstance().remoteCommand("next", 0);
                else MediaController.getInstance().playNextMessage();
            });
            top.addView(next, LayoutHelper.createLinear(34, 40));

            closeButton = new ImageView(context);
            closeButton.setScaleType(ImageView.ScaleType.CENTER);
            closeButton.setImageResource(R.drawable.ic_close_white);
            closeButton.setOnClickListener(v -> closeByUser());
            top.addView(closeButton, LayoutHelper.createLinear(32, 40));

            final LinearLayout bottom = new LinearLayout(context);
            bottom.setOrientation(HORIZONTAL);
            bottom.setGravity(Gravity.CENTER_VERTICAL);
            addView(bottom, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 28, 0, 2, 0, 0));
            // v2.1: the seek line, or (the speaker pressed) the volume in its place: the player keeps its height
            final FrameLayout slot = new FrameLayout(context);
            bottom.addView(slot, LayoutHelper.createLinear(0, LayoutHelper.MATCH_PARENT, 1f));
            seekGroup = new LinearLayout(context);
            seekGroup.setOrientation(HORIZONTAL);
            seekGroup.setGravity(Gravity.CENTER_VERTICAL);
            slot.addView(seekGroup, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            position = line(context, 11, false);
            seekGroup.addView(position, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT));
            line = new SeekLine(context);
            seekGroup.addView(line, LayoutHelper.createLinear(0, LayoutHelper.MATCH_PARENT, 1f, 2, 0, 2, 0));
            duration = line(context, 11, false);
            seekGroup.addView(duration, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT));
            volumeLine = new MusicVolumeLine(context, false);
            volumeLine.setVisibility(GONE);
            volumeLine.setOnTouched(() -> {
                removeCallbacks(hideVolume);
                postDelayed(hideVolume, 4000);
            });
            slot.addView(volumeLine, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            speaker = new MusicVolumeLine.Speaker(context);
            speaker.setOnClickListener(v -> showVolume(volumeLine.getVisibility() != VISIBLE));
            bottom.addView(speaker, LayoutHelper.createLinear(32, 28));
            castButton = new MusicCastButton(context, 17);
            bottom.addView(castButton, LayoutHelper.createLinear(32, 28));
            repeatButton = new ImageView(context);
            repeatButton.setScaleType(ImageView.ScaleType.CENTER);
            repeatButton.setImageResource(R.drawable.player_new_repeatone);
            repeatButton.setOnClickListener(v -> {
                SharedConfig.setRepeatMode(SharedConfig.repeatMode == 2 ? 0 : 2);
                updateColors();
            });
            bottom.addView(repeatButton, LayoutHelper.createLinear(32, 28));

            setVisibility(GONE);
        }

        // v2.0: the place of the player opens at once and the list below slides down by itself (one smooth move, no
        // layout on every frame: that was the lag); the player unfolds from its top left corner, where the cover is.
        private void appear() {
            if (getVisibility() == VISIBLE && !hiding) return;
            final boolean wasHidden = getVisibility() != VISIBLE || hiding;
            hiding = false;
            setVisibility(VISIBLE);
            if (headerCast != null) headerCast.setVisibility(View.GONE);
            if (!wasHidden) return;
            if (!animationsOn()) {
                resetLook();
                return;
            }
            animate().cancel();
            setPivotX(0);
            setPivotY(0);
            setAlpha(0f);
            setScaleX(.55f);
            setScaleY(.55f);
            reveal(0f);
            animate().alpha(1f).scaleX(1f).scaleY(1f).setStartDelay(90).setDuration(420)
                .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
                .setUpdateListener(a -> reveal(a.getAnimatedFraction()))
                .withEndAction(this::resetLook).start();
        }

        private void disappear() {
            if (getVisibility() != VISIBLE || hiding) return;
            hiding = true;
            if (!animationsOn()) {
                hidden();
                return;
            }
            animate().cancel();
            setPivotX(0);
            setPivotY(0);
            animate().alpha(0f).scaleX(.55f).scaleY(.55f).setStartDelay(0).setDuration(240)
                .setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
                .setUpdateListener(a -> reveal(1f - a.getAnimatedFraction()))
                .withEndAction(this::hidden).start();
        }

        // The card opens from the left to the right, as a drop growing out of the cover.
        private void reveal(float t) {
            final int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            final int min = dp(72);
            setClipBounds(new android.graphics.Rect(0, 0, Math.min(w, (int) (min + (w - min) * t)), h));
        }

        private void hidden() {
            if (!hiding) return;
            hiding = false;
            setVisibility(GONE);
            resetLook();
            if (headerCast != null) headerCast.setVisibility(View.VISIBLE);
        }

        private void resetLook() {
            animate().setUpdateListener(null);
            setClipBounds(null);
            setAlpha(1f);
            setScaleX(1f);
            setScaleY(1f);
        }

        // The cross: the song pauses and the player goes away; it comes back when a song plays again.
        private void closeByUser() {
            final MusicCast cast = MusicCast.getInstance();
            if (isRemote()) {
                final MusicCast.Song song = cast.getShownSong();
                closedKey = "r:" + (song != null ? song.artist + "|" + song.title : "");
                cast.closePlayer(); // the pause with the cross: the player of the host goes away too
            } else {
                final MediaController controller = MediaController.getInstance();
                final MessageObject playing = controller.getPlayingMessageObject();
                if (playing != null && !controller.isMessagePaused()) controller.pauseMessage(playing);
                closedKey = keyOf(playing);
                cast.closePlayer(); // the host: its remote closes its player too
            }
            disappear();
        }

        private String keyOf(MessageObject message) {
            return message != null && message.getDocument() != null ? "l:" + message.getDocument().id : "";
        }

        // Closed by the user and still the same paused song: the player stays away.
        private boolean staysClosed(String key, boolean playing) {
            if (closedKey == null) return false;
            if (playing || !closedKey.equals(key)) {
                closedKey = null;
                return false;
            }
            return true;
        }

        private TextView line(Context context, int size, boolean bold) {
            final TextView view = new TextView(context);
            view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
            view.setSingleLine(true);
            view.setEllipsize(TextUtils.TruncateAt.END);
            if (bold) view.setTypeface(AndroidUtilities.bold());
            return view;
        }

        void updateColors() {
            final int text = getThemedColor(Theme.key_windowBackgroundWhiteBlackText);
            final int secondary = getThemedColor(Theme.key_windowBackgroundWhiteGrayText);
            final int accent = getThemedColor(Theme.key_featuredStickers_addButton);
            final GradientDrawable card = new GradientDrawable();
            card.setColor(getThemedColor(Theme.key_windowBackgroundGray));
            card.setCornerRadius(dp(18));
            setBackground(card);
            title.setTextColor(text);
            artist.setTextColor(secondary);
            position.setTextColor(secondary);
            duration.setTextColor(secondary);
            previous.setColor(text);
            next.setColor(text);
            playButton.setColorFilter(new PorterDuffColorFilter(text, PorterDuff.Mode.SRC_IN));
            closeButton.setColorFilter(new PorterDuffColorFilter(secondary, PorterDuff.Mode.SRC_IN));
            repeatButton.setColorFilter(new PorterDuffColorFilter(SharedConfig.repeatMode == 2 ? accent : secondary, PorterDuff.Mode.SRC_IN));
            castButton.setColors(secondary, accent);
            line.setColors(ColorUtils.setAlphaComponent(text, 40), accent);
            volumeLine.setColors(accent, secondary, ColorUtils.setAlphaComponent(text, 40));
            speaker.setColor(secondary);
            heart.setColor(shown != null && hub != null && hub.isFavorite(shown) ? 0xFFE5484D : secondary);
        }

        private boolean isRemote() {
            return MusicCast.getInstance().isElsewhere();
        }

        // While this device is the remote of another one: the song of the host, its position, and the buttons control it.
        private String shownRemote;
        private final Runnable localTicker = new Runnable() {
            @Override
            public void run() {
                removeCallbacks(this);
                if (isRemote()) return;
                final long since = MusicCast.localStartingSince();
                starting.setStarting(since != 0, isAttachedToWindow());
                line.setStarting(since);
                if (since != 0 && isAttachedToWindow()) postDelayed(this, 250);
            }
        };

        private final Runnable remoteTicker = new Runnable() {
            @Override
            public void run() {
                removeCallbacks(this);
                if (!isRemote() || !isAttachedToWindow()) return;
                updateProgress();
                postDelayed(this, 500);
            }
        };
        private final MusicCast.Listener castListener = () -> {
            updatePlayer(); // the header's cast button too
            updateColors(); // the repeat: changed in another player or by the other device of a cast
        };
        private final MusicHub.Listener coverListener = () -> {
            if (isRemote()) update(); // the key holds the cover's address: only a found one is set
        };

        @Override
        protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            MusicCast.getInstance().addListener(castListener);
            if (hub != null) hub.addListener(coverListener);
            updatePlayer();
        }

        @Override
        protected void onDetachedFromWindow() {
            super.onDetachedFromWindow();
            MusicCast.getInstance().removeListener(castListener);
            if (hub != null) hub.removeListener(coverListener);
            removeCallbacks(remoteTicker);
            removeCallbacks(localTicker);
        }

        private void updateRemote() {
            final MusicCast cast = MusicCast.getInstance();
            final MusicCast.Song closedSong = cast.getShownSong();
            final String remoteKey = "r:" + (closedSong != null ? closedSong.artist + "|" + closedSong.title : "");
            if (cast.isRemoteClosed() && closedKey == null) closedKey = remoteKey; // closed on the host
            if (staysClosed(remoteKey, cast.isRemotePlaying() || cast.isRemotePending())) {
                disappear();
                return;
            }
            appear();
            shown = null;
            // the chosen song shows at once, with the starting mark, until it plays on the other device
            final MusicCast.Song song = cast.getShownSong();
            final boolean pending = cast.isRemotePending();
            final String cover = song != null ? hub.coverFor(song.track()) : null;
            final String key = song != null ? song.artist + "|" + song.title + "|" + cover : "";
            starting.setStarting(pending, true);
            line.setStarting(pending ? cast.getPendingStarted() : 0);
            org.telegram.ui.Components.CastStartingView.swapText(artist, pending
                    ? TgLang.tr("Включается на %1", cast.getPeerName())
                    : (song != null ? song.artist : "") + (cast.isDevice() ? " · " + cast.getDeviceSource() : ""), true);
            if (!key.equals(shownRemote)) {
                final boolean sameSong = shownRemote != null && song != null && shownRemote.startsWith(song.artist + "|" + song.title + "|");
                shownRemote = key;
                shownCover = null;
                if (!sameSong) org.telegram.ui.Components.CastStartingView.swapText(title, song != null ? song.title : "…", true);
                if (!TextUtils.isEmpty(cover)) {
                    this.cover.setImage(ImageLocation.getForPath(cover), null, null, null, null, 0, 1, null);
                } else {
                    this.cover.setImageDrawable(null);
                }
            }
            duration.setText(AndroidUtilities.formatShortDuration(cast.getRemoteDuration()));
            playDrawable.setPause(cast.isRemotePlaying());
            next.animate().cancel();
            next.setTag(null);
            next.setVisibility(VISIBLE);
            // another app: it has no heart and no repeat for us
            heart.setVisibility(cast.isDevice() ? GONE : VISIBLE);
            repeatButton.setVisibility(cast.isDevice() ? GONE : VISIBLE);
            final String source = cast.isDevice() ? cast.getDeviceSource() : null;
            if (!TextUtils.equals(source, (String) appIcon.getTag())) {
                appIcon.setTag(source);
                final Drawable icon = org.telegram.messenger.TgDeviceMusic.icon(source);
                appIcon.setImageDrawable(icon);
                appIcon.setVisibility(icon != null ? VISIBLE : GONE);
            }
            heart.setFilled(cast.isRemoteLiked());
            heart.setColor(cast.isRemoteLiked() ? 0xFFE5484D : getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            previous.setAlpha(1f); // never waits: a new choice replaces the last one
            next.setAlpha(1f);
            updateProgress();
            removeCallbacks(remoteTicker);
            postDelayed(remoteTicker, 500);
        }

        void update() {
            if (isRemote()) {
                updateRemote();
                return;
            }
            shownRemote = null;
            // v2.0: the song of this device loads (not heard yet): the same starting mark as for the other device
            localTicker.run();
            artist.animate().cancel();
            title.animate().cancel();
            artist.setAlpha(1f);
            artist.setTranslationY(0);
            title.setAlpha(1f);
            title.setTranslationY(0);
            heart.setVisibility(VISIBLE);
            repeatButton.setVisibility(VISIBLE);
            appIcon.setTag(null);
            appIcon.setVisibility(GONE);
            previous.setAlpha(1f);
            final MediaController controller = MediaController.getInstance();
            final MessageObject playing = controller.getPlayingMessageObject();
            final MusicHub.Track chosen = hub.tapped;
            if (chosen != null) {
                showChosen(chosen);
                return;
            }
            shownChosen = null;
            if (playing == null || !playing.isMusic()) {
                shown = null;
                disappear();
                return;
            }
            if (MusicCast.getInstance().isHostClosed() && closedKey == null && controller.isMessagePaused()) {
                closedKey = keyOf(playing); // closed on the remote
            }
            if (staysClosed(keyOf(playing), !controller.isMessagePaused())) {
                disappear();
                return;
            }
            appear();
            final boolean same = shown != null && shown.getDocument() != null && playing.getDocument() != null && shown.getDocument().id == playing.getDocument().id;
            shown = playing;
            if (!same) flowToNext();
            if (!same) flyTappedCover(coverBox, this);
            // the cover is set again when one is found for the song a moment after it started
            final String known = hub.coverOf(playing);
            if (!same || !android.text.TextUtils.equals(known, shownCover)) {
                // another song: the cover of the one before does not stay while the new one loads (or never loads)
                if (!same) cover.setImageDrawable(null);
                shownCover = known;
                if (known != null) {
                    cover.setImage(ImageLocation.getForPath(known), null, null, null, null, 0, 1, playing);
                } else {
                    setCover(cover, playing);
                }
            }
            if (!same) {
                final String name = playing.getMusicTitle(false);
                title.setText(name);
                artist.setText(playing.getMusicAuthor(false));
                duration.setText(AndroidUtilities.formatShortDuration((int) playing.getDuration()));
                shownTotalSec = (int) playing.getDuration();
            }
            playDrawable.setPause(!controller.isMessagePaused());
            fade(next, controller.hasNextMusic()); // hidden while nothing comes after the song
            final boolean favorite = hub.isFavorite(playing);
            heart.setFilled(favorite);
            heart.setColor(favorite ? 0xFFE5484D : getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            updateProgress();
        }

        private MusicHub.Track shownChosen;

        // Another song: its cover and names flow over the ones before, no sharp swap.
        private void flowToNext() {
            if (hiding || getVisibility() != VISIBLE || getAlpha() < 1f || !animationsOn()) return;
            melt(coverBox, 360);
            melt(textsBox, 300);
        }

        private void fade(View view, boolean show) {
            if ((view.getVisibility() == VISIBLE) == show && view.getTag() == null) return;
            if (view.getTag() != null && view.getTag().equals(show)) return;
            view.animate().cancel();
            if (!animationsOn()) {
                view.setTag(null);
                view.setAlpha(1f);
                view.setVisibility(show ? VISIBLE : INVISIBLE);
                return;
            }
            view.setTag(show);
            if (show && view.getVisibility() != VISIBLE) {
                view.setAlpha(0f);
                view.setVisibility(VISIBLE);
            }
            view.animate().alpha(show ? 1f : 0f).setDuration(180).withEndAction(() -> {
                view.setTag(null);
                view.setAlpha(1f);
                view.setVisibility(show ? VISIBLE : INVISIBLE);
            }).start();
        }

        // The song just chosen, before its file is found: shown at once with the loading mark, the one before goes.
        private void showChosen(MusicHub.Track chosen) {
            closedKey = null;
            appear();
            starting.setStarting(true, isAttachedToWindow());
            if (shownChosen == chosen) return;
            final boolean first = shownChosen == null;
            shownChosen = chosen;
            shown = null; // the song, once it starts, is put in as a new one
            shownCover = null;
            flowToNext();
            if (first) flyTappedCover(coverBox, this);
            cover.setImageDrawable(null);
            setCover(cover, chosen);
            title.setText(chosen.title);
            artist.setText(chosen.artist);
            duration.setText(chosen.duration > 0 ? AndroidUtilities.formatShortDuration(chosen.duration) : "");
            position.setText(AndroidUtilities.formatShortDuration(0));
            line.setProgress(0);
            playDrawable.setPause(true);
            final boolean favorite = chosen.message != null && hub.isFavorite(chosen.message);
            heart.setFilled(favorite);
            heart.setColor(favorite ? 0xFFE5484D : getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
        }

        void updateProgress() {
            if (isRemote()) {
                final MusicCast cast = MusicCast.getInstance();
                final long at = cast.getRemotePositionMs(), total = cast.getRemoteDuration() * 1000L;
                line.setProgress(total > 0 ? Math.min(1f, at / (float) total) : 0);
                position.setText(AndroidUtilities.formatShortDuration((int) (at / 1000)));
                shownTotalSec = -1;
                return;
            }
            // Any audio (the songs of the bots are often not marked as music): the position from the player itself.
            final MediaController controller = MediaController.getInstance();
            final MessageObject playing = controller.getPlayingMessageObject();
            if (playing == null) return;
            long at = controller.getProgressMs(playing);
            if (at < 0) at = playing.audioProgressSec * 1000L;
            long total = (long) (playing.getDuration() * 1000);
            if (total <= 0) total = Math.max(0, controller.getDuration());
            line.setProgress(total > 0 ? Math.min(1f, at / (float) total) : playing.audioProgress);
            position.setText(AndroidUtilities.formatShortDuration((int) (at / 1000)));
            // the length of a song is often known only once the player opened it: shown then, not left at 0:00
            final int totalSec = (int) (total / 1000);
            if (totalSec != shownTotalSec) {
                shownTotalSec = totalSec;
                duration.setText(AndroidUtilities.formatShortDuration(Math.max(0, totalSec)));
            }
        }

        private int shownTotalSec = -1;
    }

    // ===================================================================== Tiles

    private class Tile extends FrameLayout {
        private ImageView appIcon; // the playlist of another app: its small icon on the picture
        private final View shade;
        private final TextView title, subtitle, onAir;
        private final BackupImageView cover;
        private MusicHub.Track track;
        private String bound; // what is shown: the same is not set again, otherwise the picture blinks

        Tile(Context context) {
            super(context);
            roundCorners(this, dp(14));
            addView(coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            cover = new BackupImageView(context);
            smoothCovers(cover);
            addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            shade = new View(context);
            shade.setBackground(new GradientDrawable(GradientDrawable.Orientation.BOTTOM_TOP, new int[]{0xCC000000, 0x00000000}));
            addView(shade, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, 70, Gravity.BOTTOM));
            final LinearLayout texts = new LinearLayout(context);
            texts.setOrientation(LinearLayout.VERTICAL);
            addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.BOTTOM, 8, 0, 8, 6));
            title = tileText(context, 12.5f, true);
            texts.addView(title);
            subtitle = tileText(context, 11, false);
            subtitle.setAlpha(0.8f);
            texts.addView(subtitle);
            onAir = new TextView(context);
            onAir.setTextColor(0xFFFFFFFF);
            onAir.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            onAir.setGravity(Gravity.CENTER);
            onAir.setText("♪");
            final GradientDrawable dot = new GradientDrawable();
            dot.setShape(GradientDrawable.OVAL);
            dot.setColor(0x99000000);
            onAir.setBackground(dot);
            onAir.setVisibility(GONE);
            addView(onAir, LayoutHelper.createFrame(24, 24, Gravity.TOP | Gravity.RIGHT, 0, 6, 6, 0));
        }

        private TextView tileText(Context context, float size, boolean bold) {
            final TextView view = new TextView(context);
            view.setTextColor(0xFFFFFFFF);
            view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
            view.setSingleLine(true);
            view.setEllipsize(TextUtils.TruncateAt.END);
            if (bold) view.setTypeface(AndroidUtilities.bold());
            return view;
        }

        private String coverShown; // the cover is asked only for a tile on the screen or close to it

        void bind(MusicHub.Track value, ArrayList<MusicHub.Track> list, boolean near, boolean fade) {
            track = value;
            final String key = coverKey(value);
            if (!key.equals(bound)) {
                if (fade && bound != null && coverShown != null) crossfade(); // a song swapped in the same shelf
                bound = key;
                title.setText(value.title);
                subtitle.setText(value.artist);
                if (coverShown != null) {
                    // another song in the tile: the old picture goes (its melt above shows the change), so a cover that
                    // loads slowly or never does not leave the old song's one on it
                    coverShown = null;
                    cover.setImageDrawable(null);
                }
            }
            if (near) showCover();
            updateOnAir();
            setOnClickListener(v -> {
                rememberTappedCover(this, dp(14));
                hub.play(list, value);
            });
            setOnLongClickListener(list == hub.heard ? v -> showRemoveMenu(this, value, list) : null);
            setLongClickable(list == hub.heard);
        }

        // v2.0: a tile that gets another song while it is on the screen flows from the old one into the new one: a picture of
        // the old tile over it melts away (one bitmap and one alpha on the video card: nothing to lay out, no lag).
        private void crossfade() {
            // the picture of the old tile in its overlay, faded by a plain animator: it runs even while the list has the
            // tile off the screen for a moment (an animation of a view did not start then, and the old song stayed on top)
            melt(this, 520);
        }

        void showCover() {
            if (track == null || bound == null || bound.equals(coverShown)) return;
            coverShown = bound;
            setCover(cover, track);
        }

        void updateOnAir() {
            final int visibility = track != null && hub.isPlaying(track) ? VISIBLE : GONE;
            if (onAir.getVisibility() == visibility) return;
            onAir.animate().cancel();
            onAir.setVisibility(visibility);
            onAir.setAlpha(visibility == VISIBLE && animationsOn() ? 0f : 1f);
            if (visibility == VISIBLE && animationsOn()) onAir.animate().alpha(1f).setDuration(220).start();
        }

        private void setAppIcon(String source) {
            final Drawable icon = org.telegram.messenger.TgDeviceMusic.icon(source);
            if (icon == null) {
                if (appIcon != null) appIcon.setVisibility(GONE);
                return;
            }
            if (appIcon == null) {
                appIcon = new ImageView(getContext());
                appIcon.setScaleType(ImageView.ScaleType.FIT_CENTER);
                addView(appIcon, LayoutHelper.createFrame(28, 28, Gravity.TOP | Gravity.RIGHT, 0, 7, 7, 0));
            }
            appIcon.setVisibility(VISIBLE);
            if (!source.equals(appIcon.getTag())) {
                appIcon.setTag(source);
                appIcon.setImageDrawable(icon);
            }
        }

        void bind(MusicHub.Playlist playlist) {
            track = null;
            setOnClickListener(v -> openPlaylist(playlist));
            setOnLongClickListener(null);
            setLongClickable(false);
            onAir.setVisibility(GONE);
            final String source = MusicHub.deviceSourceOf(playlist);
            final MusicHub.Track covered = source != null ? hub.coveredOf(playlist) : null;
            final String key = playlist.title + "|" + playlist.caption + "|" + playlist.cover + "|" + playlist.dialogId + "|" + playlist.tracks.size()
                + (covered != null ? "|" + covered.key() + "|" + hub.coverFor(covered) : "");
            setAppIcon(source);
            if (key.equals(bound)) return;
            bound = key;
            coverShown = null;
            title.setText(playlist.title);
            subtitle.setText(playlist.caption);
            if (MusicHub.KIND_CHAT.equals(playlist.kind)) {
                // a chat looks like a chat: its avatar
                final TLObject peer = playlist.dialogId > 0 ? getMessagesController().getUser(playlist.dialogId) : getMessagesController().getChat(-playlist.dialogId);
                if (peer != null) {
                    final AvatarDrawable avatar = new AvatarDrawable();
                    if (peer instanceof TLRPC.User) avatar.setInfo((TLRPC.User) peer);
                    else avatar.setInfo((TLRPC.Chat) peer);
                    cover.setForUserOrChat(peer, avatar);
                } else {
                    cover.setImageDrawable(null);
                }
            } else if (!TextUtils.isEmpty(playlist.cover)) {
                cover.setImage(ImageLocation.getForPath(playlist.cover), null, null, null, null, 0, 1, playlist);
            } else if (covered != null) {
                setCover(cover, covered);
            } else {
                MusicHub.Track first = null;
                for (MusicHub.Track t : playlist.tracks) {
                    if (!TextUtils.isEmpty(t.coverBig) || t.message != null) {
                        first = t;
                        break;
                    }
                }
                setCover(cover, first);
            }
        }
    }

    /**
     * A shelf that scrolls sideways; every shelf has its own grid. Blocks go one after another:
     * a big tile takes four cells, a stack is two small tiles one above the other, a row is one line of small tiles.
     */
    private class Shelf extends HorizontalScrollView {
        private final Grid grid;

        Shelf(Context context, int pattern) {
            super(context);
            setHorizontalScrollBarEnabled(false);
            setOverScrollMode(OVER_SCROLL_NEVER);
            grid = new Grid(context, pattern);
            addView(grid, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        void bind(ArrayList<MusicHub.Track> list, String key) {
            grid.bind(list, getScrollX(), key);
        }

        @Override
        protected void onScrollChanged(int l, int t, int oldl, int oldt) {
            super.onScrollChanged(l, t, oldl, oldt);
            grid.showCoversNear(l);
        }
    }

    private class Grid extends ViewGroup {
        private final int pattern;
        private final ArrayList<Tile> tiles = new ArrayList<>();
        private int count;

        Grid(Context context, int pattern) {
            super(context);
            this.pattern = pattern;
            setPadding(dp(SIDE), 0, dp(SIDE), dp(10));
        }

        void updateOnAir() {
            for (int i = 0; i < count; i++) {
                tiles.get(i).updateOnAir();
            }
        }

        private String shelfKey;

        void bind(ArrayList<MusicHub.Track> list, int scrollX, String key) {
            final boolean sameShelf = key != null && key.equals(shelfKey);
            shelfKey = key;
            final int before = count;
            count = Math.min(SHELF_LIMIT, list.size());
            while (tiles.size() < count) {
                final Tile tile = new Tile(getContext());
                tiles.add(tile);
                addView(tile);
            }
            final int[][] slots = new int[count][];
            place(slots, cellSize());
            final int near = nearEdge(scrollX);
            for (int i = 0; i < tiles.size(); i++) {
                if (i < count) {
                    tiles.get(i).setVisibility(VISIBLE);
                    tiles.get(i).bind(list.get(i), list, getPaddingLeft() + slots[i][0] < near, sameShelf);
                } else {
                    tiles.get(i).setVisibility(GONE);
                }
            }
            if (count != before) requestLayout();
        }

        // The covers of the tiles on the screen and of one more screen to the right; the rest are asked when the shelf
        // scrolls to them. All thirty tiles of four shelves at once kept the visible ones waiting in the image loader's queue.
        private int nearEdge(int scrollX) {
            return scrollX + getResources().getDisplayMetrics().widthPixels * 2;
        }

        void showCoversNear(int scrollX) {
            if (count == 0) return;
            final int[][] slots = new int[count][];
            place(slots, cellSize());
            final int near = nearEdge(scrollX);
            for (int i = 0; i < count; i++) {
                if (getPaddingLeft() + slots[i][0] < near) tiles.get(i).showCover();
            }
        }

        private boolean isBig(int block) {
            return pattern == PATTERN_BIG_FIRST ? block % 2 == 0 : pattern == PATTERN_BIG_SECOND && block % 2 == 1;
        }

        // Fills {x, y, size} for each tile, returns the width of the whole grid.
        private int place(int[][] slots, int cell) {
            final int gap = dp(GAP);
            final int bigSide = cell * 2 + gap;
            int x = 0, index = 0, block = 0;
            while (index < count) {
                if (pattern == PATTERN_ROW) {
                    slots[index++] = new int[]{x, 0, cell};
                    x += cell + gap;
                } else if (isBig(block)) {
                    slots[index++] = new int[]{x, 0, bigSide};
                    x += bigSide + gap;
                } else {
                    slots[index++] = new int[]{x, 0, cell};
                    if (index < count) slots[index++] = new int[]{x, cell + gap, cell};
                    x += cell + gap;
                }
                block++;
            }
            return Math.max(0, x - gap);
        }

        private int cellSize() {
            // about three cells on the screen: the next ones peek from the edge and show that the shelf goes on
            final int screen = getResources().getDisplayMetrics().widthPixels;
            return (screen - dp(SIDE) * 2 - dp(GAP) * 2) * 10 / 31;
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            final int cell = cellSize();
            final int[][] slots = new int[count][];
            final int width = place(slots, cell);
            for (int i = 0; i < count; i++) {
                final int side = MeasureSpec.makeMeasureSpec(slots[i][2], MeasureSpec.EXACTLY);
                tiles.get(i).measure(side, side);
            }
            final int height = pattern == PATTERN_ROW ? cell : cell * 2 + dp(GAP);
            setMeasuredDimension(width + getPaddingLeft() + getPaddingRight(), height + getPaddingBottom());
        }

        @Override
        protected void onLayout(boolean changed, int l, int t, int r, int b) {
            final int[][] slots = new int[count][];
            place(slots, cellSize());
            for (int i = 0; i < count; i++) {
                final int x = getPaddingLeft() + slots[i][0], y = slots[i][1], side = slots[i][2];
                tiles.get(i).layout(x, y, x + side, y + side);
            }
        }
    }

    /** Mixes and added playlists in one line that scrolls sideways, the last tile adds a new one. */
    private class MixShelf extends HorizontalScrollView {
        private final LinearLayout line;
        private final TextView add;
        private final ArrayList<Tile> tiles = new ArrayList<>();
        private final int tileWidth;

        MixShelf(Context context, boolean canAdd) {
            super(context);
            tileWidth = canAdd ? 150 : 112;
            setHorizontalScrollBarEnabled(false);
            setOverScrollMode(OVER_SCROLL_NEVER);
            line = new LinearLayout(context);
            line.setOrientation(LinearLayout.HORIZONTAL);
            line.setPadding(dp(SIDE), 0, dp(SIDE), dp(10));
            addView(line, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            add = new TextView(context);
            add.setText(TgLang.tr("＋\nДобавить\nплейлист"));
            add.setGravity(Gravity.CENTER);
            add.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            add.setTypeface(AndroidUtilities.bold());
            add.setOnClickListener(v -> showImportDialog(null));
            add.setVisibility(canAdd ? VISIBLE : GONE);
            line.addView(add, LayoutHelper.createLinear(112, 112));
        }

        void bind(ArrayList<MusicHub.Playlist> playlists) {
            while (tiles.size() < playlists.size()) {
                final Tile tile = new Tile(getContext());
                tiles.add(tile);
                line.addView(tile, tiles.size() - 1, LayoutHelper.createLinear(tileWidth, 112, 0, 0, GAP, 0));
            }
            for (int i = 0; i < tiles.size(); i++) {
                if (i < playlists.size()) {
                    tiles.get(i).setVisibility(VISIBLE);
                    tiles.get(i).bind(playlists.get(i));
                } else {
                    tiles.get(i).setVisibility(GONE);
                }
            }
            add.setTextColor(getThemedColor(Theme.key_featuredStickers_addButton));
            final GradientDrawable back = new GradientDrawable();
            back.setColor(getThemedColor(Theme.key_windowBackgroundGray));
            back.setCornerRadius(dp(14));
            add.setBackground(back);
        }
    }

    /** While "For you" is being gathered: the shape of the shelf, softly pulsing. */
    private class Skeleton extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean mixes; // the line of mixes instead of the grid of songs

        Skeleton(Context context) {
            super(context);
        }

        void bind(boolean mixes) {
            if (this.mixes == mixes) return;
            this.mixes = mixes;
            requestLayout();
            invalidate();
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            if (mixes) {
                setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), dp(112 + 10));
                return;
            }
            final int cell = (MeasureSpec.getSize(widthMeasureSpec) - dp(SIDE) * 2 - dp(GAP) * 2) * 10 / 31;
            setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), cell * 2 + dp(GAP) + dp(10));
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float wave = (float) (0.5 + 0.5 * Math.sin(System.currentTimeMillis() / 400.0));
            paint.setColor(ColorUtils.setAlphaComponent(getThemedColor(Theme.key_windowBackgroundWhiteGrayText), (int) (25 + 25 * wave)));
            final int gap = dp(GAP), side = dp(SIDE), radius = dp(14);
            if (mixes) {
                for (int left = side; left < getWidth(); left += dp(150) + gap) {
                    canvas.drawRoundRect(left, 0, left + dp(150), dp(112), radius, radius, paint);
                }
                postInvalidateDelayed(50);
                return;
            }
            final int cell = (getWidth() - side * 2 - gap * 2) * 10 / 31;
            final int big = cell * 2 + gap;
            int x = side;
            canvas.drawRoundRect(x, 0, x + big, big, radius, radius, paint);
            x += big + gap;
            canvas.drawRoundRect(x, 0, x + cell, cell, radius, radius, paint);
            canvas.drawRoundRect(x, cell + gap, x + cell, big, radius, radius, paint);
            x += cell + gap;
            canvas.drawRoundRect(x, 0, x + big, big, radius, radius, paint);
            postInvalidateDelayed(50);
        }
    }

    private class Row extends FrameLayout {
        private final BackupImageView cover;
        private final TextView title, subtitle, time, drop;
        private final LinearLayout texts;
        private MusicHub.Track track;
        private String bound;

        Row(Context context) {
            super(context);
            final FrameLayout box = new FrameLayout(context);
            roundCorners(box, dp(10));
            addView(box, LayoutHelper.createFrame(46, 46, Gravity.LEFT | Gravity.CENTER_VERTICAL, SIDE, 0, 0, 0));
            box.addView(coverPlaceholder(context), LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            cover = new BackupImageView(context);
            box.addView(cover, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));
            texts = new LinearLayout(context);
            texts.setOrientation(LinearLayout.VERTICAL);
            addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_VERTICAL, SIDE + 46 + 10, 0, 58, 0));
            title = new TextView(context);
            title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
            title.setSingleLine(true);
            title.setEllipsize(TextUtils.TruncateAt.END);
            texts.addView(title);
            subtitle = new TextView(context);
            subtitle.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            subtitle.setSingleLine(true);
            subtitle.setEllipsize(TextUtils.TruncateAt.END);
            texts.addView(subtitle);
            time = new TextView(context);
            time.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12);
            addView(time, LayoutHelper.createFrame(LayoutHelper.WRAP_CONTENT, LayoutHelper.WRAP_CONTENT, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, SIDE, 0));
            drop = new TextView(context);
            drop.setText("✕");
            drop.setGravity(Gravity.CENTER);
            drop.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14);
            drop.setContentDescription(TgLang.tr("Убрать из плейлиста"));
            drop.setVisibility(GONE);
            addView(drop, LayoutHelper.createFrame(44, LayoutHelper.MATCH_PARENT, Gravity.RIGHT, 0, 0, 2, 0));
        }

        void bind(MusicHub.Track value, ArrayList<MusicHub.Track> list) {
            final Runnable remove = removal(value, list);
            final boolean could = drop.getVisibility() == VISIBLE;
            drop.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            drop.setOnClickListener(remove == null ? null : v -> remove.run());
            if (could != (remove != null)) {
                drop.setVisibility(remove != null ? VISIBLE : GONE);
                ((MarginLayoutParams) time.getLayoutParams()).rightMargin = dp(remove != null ? 46 : SIDE);
                ((MarginLayoutParams) texts.getLayoutParams()).rightMargin = dp(remove != null ? 92 : 58);
                requestLayout();
            }
            track = value;
            updateOnAir();
            subtitle.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            time.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            final String key = coverKey(value);
            if (key.equals(bound)) return;
            bound = key;
            title.setText(value.title);
            subtitle.setText(value.artist);
            time.setText(value.duration > 0 ? AndroidUtilities.formatShortDuration(value.duration) : "");
            setCover(cover, value);
        }

        void updateOnAir() {
            title.setTextColor(getThemedColor(track != null && hub.isPlaying(track) ? Theme.key_featuredStickers_addButton : Theme.key_windowBackgroundWhiteBlackText));
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(dp(62), MeasureSpec.EXACTLY));
        }
    }

    private class PageTop extends FrameLayout {
        private final TextView back, title, subtitle, listen, remove, addSong;

        PageTop(Context context) {
            super(context);
            back = new TextView(context);
            back.setText("‹");
            back.setGravity(Gravity.CENTER);
            back.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 30);
            back.setOnClickListener(v -> closePage());
            addView(back, LayoutHelper.createFrame(44, 56, Gravity.LEFT | Gravity.CENTER_VERTICAL, 4, 0, 0, 0));
            final LinearLayout texts = new LinearLayout(context);
            texts.setOrientation(LinearLayout.VERTICAL);
            addView(texts, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.CENTER_VERTICAL, 50, 0, 180, 0));
            title = new TextView(context);
            title.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 17);
            title.setTypeface(AndroidUtilities.bold());
            title.setSingleLine(true);
            title.setEllipsize(TextUtils.TruncateAt.END);
            texts.addView(title);
            subtitle = new TextView(context);
            subtitle.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12.5f);
            subtitle.setSingleLine(true);
            subtitle.setEllipsize(TextUtils.TruncateAt.END);
            texts.addView(subtitle);
            listen = new TextView(context);
            listen.setText(TgLang.tr("Слушать"));
            listen.setGravity(Gravity.CENTER);
            listen.setTextColor(0xFFFFFFFF);
            listen.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
            listen.setTypeface(AndroidUtilities.bold());
            addView(listen, LayoutHelper.createFrame(88, 34, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, SIDE, 0));
            remove = new TextView(context);
            remove.setText("✕");
            remove.setGravity(Gravity.CENTER);
            remove.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
            addView(remove, LayoutHelper.createFrame(36, 44, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, SIDE + 88 + 2, 0));
            addSong = new TextView(context);
            addSong.setText("+");
            addSong.setGravity(Gravity.CENTER);
            addSong.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 24);
            addView(addSong, LayoutHelper.createFrame(36, 44, Gravity.RIGHT | Gravity.CENTER_VERTICAL, 0, 0, SIDE + 88 + 2 + 36, 0));
        }

        void bind(Item item) {
            back.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteBlackText));
            title.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteBlackText));
            subtitle.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            title.setText(item.text);
            final Drawable app = org.telegram.messenger.TgDeviceMusic.icon(MusicHub.deviceSourceOf(item.playlist));
            if (app != null) app.setBounds(0, 0, dp(20), dp(20));
            title.setCompoundDrawables(app, null, null, null);
            title.setCompoundDrawablePadding(dp(6));
            subtitle.setText(item.subtitle);
            subtitle.setVisibility(TextUtils.isEmpty(item.subtitle) ? GONE : VISIBLE);
            final GradientDrawable pill = new GradientDrawable();
            pill.setColor(getThemedColor(Theme.key_featuredStickers_addButton));
            pill.setCornerRadius(dp(17));
            listen.setBackground(pill);
            listen.setOnClickListener(v -> {
                if (!item.list.isEmpty()) hub.play(item.list, item.list.get(0));
            });
            final MusicHub.Playlist playlist = item.playlist;
            final boolean canRemove = playlist != null && MusicHub.KIND_IMPORTED.equals(playlist.kind);
            remove.setVisibility(canRemove ? VISIBLE : GONE);
            remove.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
            remove.setOnClickListener(canRemove ? v -> {
                hub.removePlaylist(playlist);
                closePage();
            } : null);
            // the user's own playlist takes more songs; the mixes and the chats do not
            addSong.setVisibility(canRemove ? VISIBLE : GONE);
            addSong.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteBlackText));
            addSong.setOnClickListener(canRemove ? v -> showAddSongDialog(playlist) : null);
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(dp(60), MeasureSpec.EXACTLY));
        }
    }

    private class Adapter extends RecyclerListView.SelectionAdapter {
        @Override
        public boolean isEnabled(RecyclerView.ViewHolder holder) {
            // the list turns off an item that is not enabled, with its own click listener too: tiles inside mosaics take their clicks themselves
            final int position = holder.getAdapterPosition();
            if (position < 0 || position >= items.size()) return false;
            final Item item = items.get(position);
            return item.type == TYPE_ROW || item.click != null;
        }

        @Override
        public int getItemCount() {
            return items.size();
        }

        @Override
        public int getItemViewType(int position) {
            return items.get(position).type;
        }

        @NonNull
        @Override
        public RecyclerView.ViewHolder onCreateViewHolder(@NonNull ViewGroup parent, int viewType) {
            final Context context = parent.getContext();
            final View view;
            if (viewType >= TYPE_SHELF) {
                final Shelf shelf = new Shelf(context, viewType - TYPE_SHELF);
                shelf.setLayoutParams(new RecyclerView.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
                return new RecyclerListView.Holder(shelf);
            }
            switch (viewType) {
                case TYPE_HEADER: {
                    final TextView text = new TextView(context);
                    text.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 16);
                    text.setTypeface(AndroidUtilities.bold());
                    text.setPadding(dp(SIDE + 2), dp(10), dp(SIDE), dp(8));
                    view = text;
                    break;
                }
                case TYPE_MIXES:
                    view = new MixShelf(context, true);
                    break;
                case TYPE_CHATS:
                    view = new MixShelf(context, false);
                    break;
                case TYPE_SKELETON:
                    view = new Skeleton(context);
                    break;
                case TYPE_ROW:
                    view = new Row(context);
                    break;
                case TYPE_PAGE_TOP:
                    view = new PageTop(context);
                    break;
                case TYPE_LOADING: {
                    final FrameLayout box = new FrameLayout(context);
                    final RadialProgressView progress = new RadialProgressView(context);
                    progress.setSize(dp(24));
                    progress.setProgressColor(getThemedColor(Theme.key_featuredStickers_addButton));
                    box.addView(progress, LayoutHelper.createFrame(36, 36, Gravity.CENTER, 0, 8, 0, 8));
                    view = box;
                    break;
                }
                default: {
                    final TextView text = new TextView(context);
                    text.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13.5f);
                    text.setPadding(dp(SIDE + 2), dp(2), dp(SIDE), dp(12));
                    view = text;
                    break;
                }
            }
            view.setLayoutParams(new RecyclerView.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            return new RecyclerListView.Holder(view);
        }

        @Override
        public void onBindViewHolder(@NonNull RecyclerView.ViewHolder holder, int position) {
            final Item item = items.get(position);
            if (revealArmed && item.type != TYPE_HEADER) revealed.add(holder.itemView);
            if (item.type >= TYPE_SHELF) {
                // the shelf is known by the title above it: its tiles flow into new songs only within the same shelf
                final String key = position > 0 ? items.get(position - 1).text : null;
                ((Shelf) holder.itemView).bind(item.list, key);
                return;
            }
            switch (item.type) {
                case TYPE_HEADER: {
                    final TextView text = (TextView) holder.itemView;
                    text.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteBlackText));
                    text.setText(item.click != null ? item.text + "  ›" : item.text);
                    break;
                }
                case TYPE_MIXES:
                    ((MixShelf) holder.itemView).bind(hub.playlists);
                    break;
                case TYPE_SKELETON:
                    ((Skeleton) holder.itemView).bind(item.text != null);
                    break;
                case TYPE_CHATS:
                    ((MixShelf) holder.itemView).bind(hub.chatMixes);
                    break;
                case TYPE_ROW:
                    ((Row) holder.itemView).bind(item.track, item.list);
                    break;
                case TYPE_PAGE_TOP:
                    ((PageTop) holder.itemView).bind(item);
                    break;
                case TYPE_TEXT: {
                    final TextView text = (TextView) holder.itemView;
                    text.setTextColor(getThemedColor(Theme.key_windowBackgroundWhiteGrayText));
                    text.setText(item.text);
                    break;
                }
            }
        }
    }
}
