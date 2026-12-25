package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.SystemClock;
import android.text.TextPaint;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.telegram.messenger.LocaleController;
import org.telegram.messenger.TgActivity;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.UserObject;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.ActionBar.BaseFragment;
import org.telegram.ui.ActionBar.BottomSheet;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Components.LayoutHelper;

import java.text.DateFormatSymbols;

/** TG Check: the activity map of a contact: the days of the week by the hours, brighter where they are online more. */
public class TgActivitySheet {

    public static void show(BaseFragment fragment, TLRPC.User user) {
        final Context context = fragment.getParentActivity();
        if (context == null || user == null) return;
        final Theme.ResourcesProvider resources = fragment.getResourceProvider();
        final BottomSheet sheet = new BottomSheet(context, false, resources);
        sheet.fixNavigationBar();
        sheet.setTitle(TgLang.tr("Карта активности"), true);

        final LinearLayout layout = new LinearLayout(context);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(0, 0, 0, dp(16));

        final TextView who = text(context, 14, Theme.getColor(Theme.key_dialogTextGray3, resources));
        who.setSingleLine(true);
        who.setEllipsize(TextUtils.TruncateAt.END);
        who.setText(user.self ? UserObject.getUserName(user) : UserObject.getUserName(user) + " · " + LocaleController.formatUserStatus(fragment.getCurrentAccount(), user));
        layout.addView(who, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 22, 0, 22, 10));

        final MapView map = new MapView(context, resources);
        layout.addView(map, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 7 * 24 + 24, 16, 0, 16, 0));

        final TextView summary = text(context, 16, Theme.getColor(Theme.key_dialogTextBlack, resources));
        summary.setText(TgLang.tr("Загрузка…"));
        layout.addView(summary, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 22, 12, 22, 0));

        final boolean hidden = !user.self && (user.status == null || user.status instanceof TLRPC.TL_userStatusRecently
            || user.status instanceof TLRPC.TL_userStatusLastWeek || user.status instanceof TLRPC.TL_userStatusLastMonth || user.status instanceof TLRPC.TL_userStatusEmpty);
        final TextView hint = text(context, 13, Theme.getColor(Theme.key_dialogTextGray3, resources));
        hint.setText(TgLang.tr(hidden ? "Время захода скрыто: карта строится по сообщениям." : "Время в сети запоминается, пока TGMusic открыт; карта точнее со временем."));
        layout.addView(hint, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 22, 6, 22, 0));

        sheet.setCustomView(layout);
        fragment.showDialog(sheet);

        TgActivity.load(fragment.getCurrentAccount(), user.id, stats -> {
            map.show(stats);
            final int best = stats.bestHour();
            summary.setText(best < 0 ? TgLang.tr("Пока мало данных.")
                : TgLang.tr("Чаще всего в сети: %1", best + ":00–" + (best + 3) % 24 + ":00"));
        });
    }

    private static TextView text(Context context, int size, int color) {
        final TextView view = new TextView(context);
        view.setTextSize(TypedValue.COMPLEX_UNIT_DIP, size);
        view.setTextColor(color);
        view.setGravity(LocaleController.isRTL ? Gravity.RIGHT : Gravity.LEFT);
        return view;
    }

    private static class MapView extends View {
        private final Paint cell = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final TextPaint label = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        private final int accent, empty;
        private final String[] days = new String[7];
        private TgActivity.Stats stats;
        private long shownAt;

        MapView(Context context, Theme.ResourcesProvider resources) {
            super(context);
            accent = Theme.getColor(Theme.key_featuredStickers_addButton, resources);
            empty = Theme.multAlpha(Theme.getColor(Theme.key_dialogTextGray3, resources), .16f);
            label.setColor(Theme.getColor(Theme.key_dialogTextGray3, resources));
            label.setTextSize(dp(11));
            final String[] names = new DateFormatSymbols(TgLang.locale()).getShortWeekdays(); // 1 is Sunday
            for (int i = 0; i < 7; i++) days[i] = names[(i + 1) % 7 + 1];
        }

        void show(TgActivity.Stats stats) {
            this.stats = stats;
            shownAt = SystemClock.elapsedRealtime();
            invalidate();
        }

        @Override
        protected void onDraw(Canvas canvas) {
            final float left = dp(30), w = (getWidth() - left) / 24f, h = dp(24), r = dp(3), gap = dp(1);
            final long now = SystemClock.elapsedRealtime();
            final float max = stats != null ? stats.max() : 0;
            // the colours come in softly over the cells of the loading
            final float shown = stats != null ? Math.min(1f, (now - shownAt) / 350f) : 0f;
            label.setTextAlign(Paint.Align.LEFT);
            for (int day = 0; day < 7; day++) {
                final float y = day * h;
                canvas.drawText(days[day], 0, y + h / 2f - (label.ascent() + label.descent()) / 2f, label);
                for (int hour = 0; hour < 24; hour++) {
                    final float x = left + hour * w;
                    cell.setColor(empty);
                    if (stats == null) {
                        final double wave = .5 + .5 * Math.sin(now / 450. - hour * .25 - day * .15);
                        cell.setAlpha((int) (cell.getAlpha() * (.5 + .9 * wave)));
                    }
                    canvas.drawRoundRect(x + gap, y + gap, x + w - gap, y + h - gap, r, r, cell);
                    if (stats == null || max <= 0) continue;
                    final float k = (float) Math.sqrt(stats.grid[day][hour] / max);
                    if (k <= .02f) continue;
                    cell.setColor(accent);
                    cell.setAlpha((int) (255 * (.12f + .88f * k) * shown));
                    canvas.drawRoundRect(x + gap, y + gap, x + w - gap, y + h - gap, r, r, cell);
                }
            }
            final float base = 7 * h + dp(4) - label.ascent();
            for (int hour = 0; hour <= 24; hour += 6) {
                label.setTextAlign(hour == 0 ? Paint.Align.LEFT : hour == 24 ? Paint.Align.RIGHT : Paint.Align.CENTER);
                canvas.drawText(hour % 24 + ":00", left + hour * w, base, label);
            }
            if (stats == null || shown < 1f) postInvalidateOnAnimation();
        }
    }
}
