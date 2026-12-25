package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.R;
import org.telegram.messenger.TgDrafts;
import org.telegram.messenger.TgLang;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Components.LayoutHelper;

import java.util.ArrayList;

/** TG Check: the bar over the field of a chat: its drafts and the draft mode. Shown only when there is a draft. */
public class TgDraftsBar extends FrameLayout {

    public static final int HEIGHT = 44; // with the gap under it

    public interface Delegate {
        void open(int draftId);
        void create();
        void off();
    }

    private final Theme.ResourcesProvider resources;
    private final Delegate delegate;
    private final LinearLayout chips;
    private final TextView state;
    private final ImageView close;
    private String shown;

    public TgDraftsBar(Context context, Theme.ResourcesProvider resources, Delegate delegate) {
        super(context);
        this.resources = resources;
        this.delegate = delegate;
        final LinearLayout row = new LinearLayout(context);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(5), 0, dp(4), 0);
        addView(row, LayoutHelper.createFrame(LayoutHelper.MATCH_PARENT, HEIGHT - 6, Gravity.TOP));

        final HorizontalScrollView scroll = new HorizontalScrollView(context);
        scroll.setHorizontalScrollBarEnabled(false);
        scroll.setOverScrollMode(OVER_SCROLL_NEVER);
        chips = new LinearLayout(context);
        chips.setGravity(Gravity.CENTER_VERTICAL);
        scroll.addView(chips, new HorizontalScrollView.LayoutParams(LayoutHelper.WRAP_CONTENT, LayoutHelper.MATCH_PARENT));
        row.addView(scroll, LayoutHelper.createLinear(0, LayoutHelper.MATCH_PARENT, 1.2f));

        state = new TextView(context);
        state.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12);
        state.setMaxLines(2);
        state.setEllipsize(TextUtils.TruncateAt.END);
        state.setGravity(Gravity.RIGHT | Gravity.CENTER_VERTICAL);
        row.addView(state, LayoutHelper.createLinear(0, LayoutHelper.MATCH_PARENT, 1f, 6, 0, 2, 0));

        close = new ImageView(context);
        close.setScaleType(ImageView.ScaleType.CENTER);
        close.setImageResource(R.drawable.ic_close_white);
        close.setContentDescription(TgLang.tr("Свернуть"));
        close.setOnClickListener(v -> delegate.off());
        row.addView(close, LayoutHelper.createLinear(34, 34));
        setClickable(true); // a touch between the chips does not go to the messages under the bar
    }

    /** True when there is something to show. */
    public boolean update(ArrayList<TgDrafts.Draft> drafts, int active, boolean replacing) {
        final StringBuilder key = new StringBuilder().append(active).append(replacing);
        for (TgDrafts.Draft draft : drafts) key.append('|').append(draft.id).append(':').append(draft.parts.size());
        if (key.toString().equals(shown)) return !drafts.isEmpty();
        shown = key.toString();
        if (drafts.isEmpty()) return false; // it goes away with what it showed

        chips.removeAllViews();
        int count = 0;
        for (int i = 0; i < drafts.size(); i++) {
            final TgDrafts.Draft draft = drafts.get(i);
            final boolean on = draft.id == active;
            if (on) count = draft.parts.size();
            final String name = TgLang.tr("Черновик") + (drafts.size() > 1 ? " " + (i + 1) : "");
            addChip(on || draft.parts.isEmpty() ? name : name + " · " + draft.parts.size(), on, v -> delegate.open(draft.id));
        }
        if (drafts.size() < TgDrafts.MAX_DRAFTS) addChip("+", false, v -> delegate.create());

        final boolean mode = active != 0;
        state.setVisibility(mode ? VISIBLE : GONE);
        close.setVisibility(mode ? VISIBLE : GONE);
        state.setText(replacing ? TgLang.tr("Чтобы перезаписать, просто запишите новое")
            : count > 0 ? TgLang.tr("В черновике: %1 сообщ.", count)
            : TgLang.tr("Новый черновик: отправленное сохранится сюда"));
        updateColors(mode);
        return true;
    }

    private void addChip(String text, boolean on, View.OnClickListener listener) {
        final int accent = Theme.getColor(Theme.key_chat_messagePanelSend, resources);
        final TextView chip = new TextView(getContext());
        chip.setText(text);
        chip.setSingleLine(true);
        chip.setGravity(Gravity.CENTER);
        chip.setTypeface(AndroidUtilities.bold());
        chip.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13);
        chip.setTextColor(on || "+".equals(text) ? accent : Theme.getColor(Theme.key_chat_messagePanelText, resources));
        chip.setPadding(dp(12), 0, dp(12), 0);
        final int back = on ? Theme.multAlpha(accent, .2f) : Theme.multAlpha(Theme.getColor(Theme.key_chat_messagePanelText, resources), .08f);
        chip.setBackground(Theme.createSimpleSelectorRoundRectDrawable(dp(14), back, Theme.multAlpha(accent, .3f)));
        chip.setOnClickListener(listener);
        chips.addView(chip, LayoutHelper.createLinear(LayoutHelper.WRAP_CONTENT, 28, 0, 0, 6, 0));
    }

    private void updateColors(boolean mode) {
        final int accent = Theme.getColor(Theme.key_chat_messagePanelSend, resources);
        final int panel = Theme.getColor(Theme.key_chat_messagePanelBackground, resources) | 0xff000000;
        final GradientDrawable back = new GradientDrawable();
        // the draft mode is seen at once: the bar is tinted
        back.setColor(mode ? androidx.core.graphics.ColorUtils.blendARGB(panel, accent, .1f) : panel);
        back.setCornerRadius(dp(19));
        getChildAt(0).setBackground(back);
        state.setTextColor(accent);
        close.setColorFilter(new android.graphics.PorterDuffColorFilter(Theme.getColor(Theme.key_chat_messagePanelIcons, resources), android.graphics.PorterDuff.Mode.SRC_IN));
        close.setBackground(Theme.createSelectorDrawable(Theme.multAlpha(accent, .2f), Theme.RIPPLE_MASK_CIRCLE_20DP));
    }
}
