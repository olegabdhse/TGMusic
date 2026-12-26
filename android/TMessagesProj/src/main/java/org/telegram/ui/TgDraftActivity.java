package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.media.MediaPlayer;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import androidx.annotation.NonNull;
import androidx.recyclerview.widget.LinearLayoutManager;
import androidx.recyclerview.widget.RecyclerView;

import org.json.JSONObject;
import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.FileLog;
import org.telegram.messenger.ImageReceiver;
import org.telegram.messenger.LocaleController;
import org.telegram.messenger.MediaController;
import org.telegram.messenger.MediaDataController;
import org.telegram.messenger.MessageObject;
import org.telegram.messenger.R;
import org.telegram.messenger.TgDrafts;
import org.telegram.messenger.TgLang;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.ActionBar.ActionBar;
import org.telegram.ui.ActionBar.ActionBarMenuItem;
import org.telegram.ui.ActionBar.AlertDialog;
import org.telegram.ui.ActionBar.BaseFragment;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Cells.ChatMessageCell;
import org.telegram.ui.Components.ChatActivityEnterView;
import org.telegram.ui.Components.EditTextBoldCursor;
import org.telegram.ui.Components.ItemOptions;
import org.telegram.ui.Components.LayoutHelper;
import org.telegram.ui.Components.RecyclerListView;
import org.telegram.ui.Components.SizeNotifierFrameLayout;

import java.io.File;
import java.util.ArrayList;

/** TG Check: a draft of a chat as it will look: send it all or by parts, change, trim, record again, delete. */
public class TgDraftActivity extends BaseFragment {

    private final long dialogId, topicId;
    private final int draftId;
    private final MessageObject thread;

    private SizeNotifierFrameLayout content;
    private RecyclerListView listView;
    private Adapter adapter;
    private final ArrayList<MessageObject> messages = new ArrayList<>();
    private int loadVersion;
    private final Runnable onChanged = this::reload;

    private static final int COLLAPSE = 1, DELETE = 2;

    public TgDraftActivity(long dialogId, long topicId, MessageObject thread, int draftId) {
        this.dialogId = dialogId;
        this.topicId = topicId;
        this.thread = thread;
        this.draftId = draftId;
    }

    private TgDrafts.Draft draft() {
        return TgDrafts.find(currentAccount, dialogId, topicId, draftId);
    }

    @Override
    public boolean onFragmentCreate() {
        TgDrafts.addListener(onChanged);
        return draft() != null;
    }

    @Override
    public void onFragmentDestroy() {
        super.onFragmentDestroy();
        TgDrafts.removeListener(onChanged);
        final MessageObject playing = MediaController.getInstance().getPlayingMessageObject();
        if (playing != null && messages.contains(playing)) MediaController.getInstance().cleanupPlayer(true, true);
    }

    @Override
    public View createView(Context context) {
        actionBar.setBackButtonImage(R.drawable.ic_ab_back);
        actionBar.setAllowOverlayTitle(true);
        actionBar.setTitle(TgLang.tr("Черновик"));
        actionBar.setActionBarMenuOnItemClick(new ActionBar.ActionBarMenuOnItemClick() {
            @Override
            public void onItemClick(int id) {
                if (id == -1) {
                    finishFragment();
                } else if (id == COLLAPSE) {
                    TgDrafts.activate(currentAccount, dialogId, topicId, 0);
                    finishFragment();
                } else if (id == DELETE) {
                    askDelete();
                }
            }
        });
        final ActionBarMenuItem menu = actionBar.createMenu().addItem(0, R.drawable.ic_ab_other);
        menu.addSubItem(COLLAPSE, R.drawable.msg_go_down, TgLang.tr("Свернуть"));
        menu.addSubItem(DELETE, R.drawable.msg_delete, TgLang.tr("Удалить черновик")).setColors(getThemedColor(Theme.key_text_RedRegular), getThemedColor(Theme.key_text_RedRegular));

        content = new SizeNotifierFrameLayout(context) {
            // it lies under the bar, not behind it: the wallpaper starts at its very top
            @Override
            protected boolean isActionBarVisible() {
                return false;
            }

            @Override
            protected boolean isStatusBarVisible() {
                return false;
            }
        };
        content.setBackgroundImage(Theme.getCachedWallpaper(), Theme.isWallpaperMotion());
        fragmentView = content;

        listView = new RecyclerListView(context);
        final LinearLayoutManager layout = new LinearLayoutManager(context);
        layout.setStackFromEnd(true);
        listView.setLayoutManager(layout);
        listView.setSelectorDrawableColor(0);
        listView.setClipToPadding(false);
        listView.setPadding(0, dp(8), 0, dp(70));
        listView.setAdapter(adapter = new Adapter(context));
        listView.setOnItemClickListener((view, position) -> showOptions(view, position));
        listView.setOnItemLongClickListener((view, position) -> {
            showOptions(view, position);
            return true;
        });
        content.addView(listView, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.MATCH_PARENT));

        final TextView send = new TextView(context);
        send.setText(TgLang.tr("Отправить всё"));
        send.setGravity(Gravity.CENTER);
        send.setTextColor(getThemedColor(Theme.key_featuredStickers_buttonText));
        send.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 15);
        send.setTypeface(AndroidUtilities.bold());
        send.setBackground(Theme.createSimpleSelectorRoundRectDrawable(dp(24), getThemedColor(Theme.key_featuredStickers_addButton), getThemedColor(Theme.key_featuredStickers_addButtonPressed)));
        send.setOnClickListener(v -> {
            final TgDrafts.Draft draft = draft();
            if (draft == null || draft.parts.isEmpty()) return;
            TgDrafts.send(currentAccount, dialogId, topicId, thread, draft, draft.parts);
        });
        content.addView(send, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, 48, Gravity.BOTTOM, 14, 0, 14, 12));

        reload();
        return fragmentView;
    }

    private void reload() {
        final TgDrafts.Draft draft = draft();
        if (draft == null || draft.parts.isEmpty()) {
            loadVersion++;
            if (fragmentView != null) finishFragment(); // sent or deleted
            return;
        }
        if (actionBar != null) actionBar.setSubtitle(TgLang.tr("В черновике: %1 сообщ.", draft.parts.size()));
        final int version = ++loadVersion;
        TgDrafts.messages(currentAccount, dialogId, draft, result -> {
            if (version != loadVersion || adapter == null) return;
            messages.clear();
            messages.addAll(result);
            adapter.notifyDataSetChanged();
        });
    }

    private void askDelete() {
        showDialog(new AlertDialog.Builder(getParentActivity(), getResourceProvider())
            .setTitle(TgLang.tr("Удалить черновик"))
            .setMessage(TgLang.tr("В черновике: %1 сообщ.", draft() != null ? draft().parts.size() : 0))
            .setPositiveButton(LocaleController.getString(R.string.Delete), (d, w) -> TgDrafts.remove(currentAccount, dialogId, topicId, draftId))
            .setNegativeButton(LocaleController.getString(R.string.Cancel), null).create());
    }

    private void showOptions(View view, int position) {
        final TgDrafts.Draft draft = draft();
        if (draft == null || position < 0 || position >= draft.parts.size() || position >= messages.size()) return;
        final JSONObject part = draft.parts.get(position);
        final ItemOptions options = ItemOptions.makeOptions(this, view);
        options.add(R.drawable.msg_send, LocaleController.getString(R.string.Send), () -> {
            final ArrayList<JSONObject> chosen = new ArrayList<>();
            final long group = TgDrafts.group(part);
            for (JSONObject other : draft.parts) { // an album goes whole
                if (other == part || group != 0 && TgDrafts.group(other) == group) chosen.add(other);
            }
            TgDrafts.send(currentAccount, dialogId, topicId, thread, draft, chosen);
        });
        if (TgDrafts.canEdit(part)) {
            options.add(R.drawable.msg_edit, LocaleController.getString(R.string.Edit), () -> showEdit(part));
        }
        if (TgDrafts.isVoice(part)) {
            options.add(R.drawable.msg_edit, TgLang.tr("Обрезать"), () -> showTrim(part));
            options.add(R.drawable.msg_retry, TgLang.tr("Перезаписать"), () -> {
                TgDrafts.replaceNext(currentAccount, dialogId, topicId, draftId, draft.parts.indexOf(part));
                finishFragment();
            });
        }
        options.add(R.drawable.msg_delete, LocaleController.getString(R.string.Delete), true, () -> TgDrafts.removePart(currentAccount, dialogId, topicId, draftId, part));
        options.show();
    }

    private void showEdit(JSONObject part) {
        final Context context = getParentActivity();
        if (context == null) return;
        final boolean text = TgDrafts.isText(part);
        final EditTextBoldCursor field = new EditTextBoldCursor(context);
        field.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 16);
        field.setTextColor(getThemedColor(Theme.key_dialogTextBlack));
        field.setHintTextColor(getThemedColor(Theme.key_dialogTextHint));
        field.setCursorColor(getThemedColor(Theme.key_dialogTextBlack));
        field.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
        field.setMaxLines(8);
        field.setHint(LocaleController.getString(text ? R.string.TypeMessage : R.string.AddCaption));
        field.setBackground(null);
        field.setLineColors(getThemedColor(Theme.key_dialogInputField), getThemedColor(Theme.key_dialogInputFieldActivated), getThemedColor(Theme.key_text_RedBold));
        field.setText(ChatActivityEnterView.applyMessageEntities(TgDrafts.entities(part), part.optString(text ? "text" : "caption"), field.getPaint().getFontMetricsInt()));
        field.setSelection(field.length());
        final FrameLayout box = new FrameLayout(context);
        box.addView(field, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, Gravity.TOP, 24, 0, 24, 0));
        final AlertDialog dialog = new AlertDialog.Builder(context, getResourceProvider())
            .setTitle(LocaleController.getString(R.string.Edit))
            .setView(box)
            .setPositiveButton(LocaleController.getString(R.string.Save), (d, w) -> {
                final CharSequence[] value = { AndroidUtilities.getTrimmedString(field.getText()) };
                if (text && value[0].length() == 0) return; // an empty message is not one
                final ArrayList<TLRPC.MessageEntity> entities = MediaDataController.getInstance(currentAccount).getEntities(value, true);
                TgDrafts.setText(currentAccount, part, value[0].toString(), entities);
            })
            .setNegativeButton(LocaleController.getString(R.string.Cancel), null).create();
        dialog.setOnShowListener(d -> AndroidUtilities.runOnUIThread(() -> {
            field.requestFocus();
            AndroidUtilities.showKeyboard(field);
        }, 100));
        showDialog(dialog);
    }

    private void showTrim(JSONObject part) {
        final Context context = getParentActivity();
        final File file = TgDrafts.storedFile(currentAccount, part);
        final TLRPC.Document document = TgDrafts.document(part);
        if (context == null || file == null || document == null) return;
        MediaController.getInstance().cleanupPlayer(true, true);
        byte[] waveform = null;
        double duration = 0;
        for (TLRPC.DocumentAttribute attribute : document.attributes) {
            if (attribute instanceof TLRPC.TL_documentAttributeAudio) {
                waveform = attribute.waveform;
                duration = attribute.duration;
            }
        }
        final TrimView trim = new TrimView(context, file, waveform, (long) (duration * 1000));
        final LinearLayout box = new LinearLayout(context);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(trim, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 84, 20, 4, 20, 0));
        final AlertDialog dialog = new AlertDialog.Builder(context, getResourceProvider())
            .setTitle(TgLang.tr("Обрезка голосового"))
            .setView(box)
            .setPositiveButton(LocaleController.getString(R.string.Save), (d, w) -> {
                trim.stop();
                if (!trim.changed()) return;
                if (TgDrafts.trimVoice(currentAccount, part, trim.fromMs(), trim.tillMs())) {
                    TgDrafts.edited(currentAccount);
                } else {
                    Toast.makeText(context, LocaleController.getString(R.string.ErrorOccurred), Toast.LENGTH_SHORT).show();
                }
            })
            .setNegativeButton(LocaleController.getString(R.string.Cancel), null).create();
        dialog.setOnDismissListener(d -> trim.stop());
        showDialog(dialog, d -> trim.stop());
    }

    // The wave of a voice with two handles; a tap between them plays what stays.
    private class TrimView extends View {
        private final File file;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint label = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float[] bars = new float[100];
        private long duration;
        private float from = 0f, till = 1f;
        private int drag; // 1 the start, 2 the end
        private MediaPlayer player;

        TrimView(Context context, File file, byte[] waveform, long duration) {
            super(context);
            this.file = file;
            try { // the exact length: the attribute has whole seconds
                final MediaPlayer probe = new MediaPlayer();
                probe.setDataSource(file.getAbsolutePath());
                probe.prepare();
                if (probe.getDuration() > 0) duration = probe.getDuration();
                probe.release();
            } catch (Exception e) {
                FileLog.e(e);
            }
            this.duration = Math.max(duration, 1);
            for (int i = 0; i < bars.length; i++) { // five bits for each of the hundred
                final int bit = i * 5, at = bit / 8;
                if (waveform == null || at >= waveform.length) continue;
                final int two = (waveform[at] & 0xff) | (at + 1 < waveform.length ? (waveform[at + 1] & 0xff) << 8 : 0);
                bars[i] = (two >> (bit % 8) & 31) / 31f;
            }
            label.setTextSize(dp(12));
            label.setColor(getThemedColor(Theme.key_dialogTextGray3));
        }

        boolean changed() {
            return from > .001f || till < .999f;
        }

        long fromMs() {
            return (long) (from * duration);
        }

        long tillMs() {
            return (long) (till * duration);
        }

        void stop() {
            if (player == null) return;
            try {
                player.release();
            } catch (Exception e) {
                FileLog.e(e);
            }
            player = null;
            invalidate();
        }

        private void play() {
            stop();
            try {
                player = new MediaPlayer();
                player.setDataSource(file.getAbsolutePath());
                player.setOnCompletionListener(p -> stop());
                player.prepare();
                player.seekTo((int) fromMs());
                player.start();
            } catch (Exception e) {
                FileLog.e(e);
                stop();
            }
            invalidate();
        }

        private float left() {
            return dp(10);
        }

        private float width() {
            return getWidth() - dp(20);
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            final float at = Math.max(0f, Math.min(1f, (event.getX() - left()) / width()));
            // at least a second stays
            final float min = Math.min(1f, 1000f / duration);
            switch (event.getAction()) {
                case MotionEvent.ACTION_DOWN:
                    getParent().requestDisallowInterceptTouchEvent(true);
                    final float near = dp(26) / width();
                    final float a = Math.abs(at - from), b = Math.abs(at - till);
                    drag = Math.min(a, b) > near ? 0 : a < b ? 1 : 2;
                    if (drag != 0) stop();
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (drag == 1) from = Math.max(0f, Math.min(at, till - min));
                    if (drag == 2) till = Math.min(1f, Math.max(at, from + min));
                    invalidate();
                    return true;
                case MotionEvent.ACTION_UP:
                    if (drag == 0) {
                        if (player != null) stop();
                        else play();
                    }
                    drag = 0;
                    return true;
                case MotionEvent.ACTION_CANCEL:
                    drag = 0;
                    return true;
            }
            return false;
        }

        @Override
        protected void onDraw(Canvas canvas) {
            final int accent = getThemedColor(Theme.key_featuredStickers_addButton);
            final float h = dp(52), step = width() / bars.length, x0 = left();
            float now = -1;
            if (player != null) {
                try {
                    now = player.getCurrentPosition() / (float) duration;
                } catch (Exception ignore) {
                }
                if (now >= till) {
                    post(this::stop);
                } else {
                    postInvalidateOnAnimation();
                }
            }
            for (int i = 0; i < bars.length; i++) {
                final float t = (i + .5f) / bars.length, x = x0 + t * width();
                final float bar = Math.max(dp(3), bars[i] * (h - dp(10)));
                final boolean kept = t >= from && t <= till;
                paint.setColor(kept ? accent : getThemedColor(Theme.key_dialogTextGray3));
                paint.setAlpha(kept ? (now >= 0 && t > now ? 130 : 255) : 80);
                canvas.drawRoundRect(x - step * .3f, h / 2 - bar / 2, x + step * .3f, h / 2 + bar / 2, step * .3f, step * .3f, paint);
            }
            paint.setColor(accent);
            for (float handle : new float[] { from, till }) {
                final float x = x0 + handle * width();
                canvas.drawRoundRect(x - dp(1.5f), 0, x + dp(1.5f), h, dp(1.5f), dp(1.5f), paint);
                canvas.drawCircle(x, h / 2, dp(6), paint);
            }
            label.setTextAlign(Paint.Align.LEFT);
            canvas.drawText(time(fromMs()), x0, h + dp(20), label);
            label.setTextAlign(Paint.Align.RIGHT);
            canvas.drawText(time(tillMs()), x0 + width(), h + dp(20), label);
        }

        private String time(long ms) {
            return AndroidUtilities.formatShortDuration((int) (ms / 1000));
        }
    }

    // The photo flies out of its message and back into it; without the place the message was not told to show it again.
    private final PhotoViewer.PhotoViewerProvider viewerProvider = new PhotoViewer.EmptyPhotoViewerProvider() {
        @Override
        public PhotoViewer.PlaceProviderObject getPlaceForPhoto(MessageObject message, TLRPC.FileLocation fileLocation, int index, boolean needPreview, boolean closing) {
            if (message == null || listView == null) return null;
            for (int i = 0; i < listView.getChildCount(); i++) {
                final View view = listView.getChildAt(i);
                if (!(view instanceof ChatMessageCell)) continue;
                final ChatMessageCell cell = (ChatMessageCell) view;
                if (cell.getMessageObject() == null || cell.getMessageObject().getId() != message.getId()) continue;
                final ImageReceiver image = cell.getPhotoImage();
                if (image == null) return null;
                final int[] at = new int[2];
                view.getLocationInWindow(at);
                final PhotoViewer.PlaceProviderObject place = new PhotoViewer.PlaceProviderObject();
                place.viewX = at[0];
                place.viewY = at[1] + view.getPaddingTop();
                place.parentView = listView;
                place.imageReceiver = image;
                if (needPreview) place.thumb = image.getBitmapSafe();
                place.radius = image.getRoundRadius(true);
                return place;
            }
            return null;
        }

        @Override
        public void willHidePhotoViewer() {
            showImagesAgain();
        }
    };

    // The cells hide the photo the viewer shows and find out that it is closed only when they are drawn.
    private void showImagesAgain() {
        if (listView == null) return;
        for (int i = 0; i < listView.getChildCount(); i++) {
            final View view = listView.getChildAt(i);
            if (view instanceof ChatMessageCell) {
                final ImageReceiver image = ((ChatMessageCell) view).getPhotoImage();
                if (image != null) image.setVisible(true, true);
            }
            view.invalidate();
        }
    }

    private class Adapter extends RecyclerListView.SelectionAdapter {
        private final Context context;

        Adapter(Context context) {
            this.context = context;
        }

        @Override
        public boolean isEnabled(RecyclerView.ViewHolder holder) {
            return true;
        }

        @Override
        public int getItemCount() {
            return messages.size();
        }

        @NonNull
        @Override
        public RecyclerView.ViewHolder onCreateViewHolder(@NonNull ViewGroup parent, int viewType) {
            final ChatMessageCell cell = new ChatMessageCell(context, currentAccount, false, null, getResourceProvider());
            cell.setLayoutParams(new RecyclerView.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            cell.setDelegate(new ChatMessageCell.ChatMessageCellDelegate() {
                @Override
                public boolean canPerformActions() {
                    return true;
                }

                @Override
                public void didLongPress(ChatMessageCell cell, float x, float y) {
                    showOptions(cell, listView.getChildAdapterPosition(cell));
                }

                @Override
                public boolean needPlayMessage(ChatMessageCell cell, MessageObject message, boolean muted) {
                    return MediaController.getInstance().playMessage(message, muted);
                }

                @Override
                public void didPressImage(ChatMessageCell cell, float x, float y, boolean fullPreview) {
                    final MessageObject message = cell.getMessageObject();
                    if (message.type == MessageObject.TYPE_PHOTO || message.isVideo() || message.isGif()) {
                        PhotoViewer.getInstance().setParentActivity(TgDraftActivity.this);
                        PhotoViewer.getInstance().openPhoto(message, null, 0, 0, 0, viewerProvider);
                    } else {
                        showOptions(cell, listView.getChildAdapterPosition(cell));
                    }
                }
            });
            return new RecyclerListView.Holder(cell);
        }

        @Override
        public void onBindViewHolder(@NonNull RecyclerView.ViewHolder holder, int position) {
            ((ChatMessageCell) holder.itemView).setMessageObject(messages.get(position), null, false, false, false);
        }
    }
}
