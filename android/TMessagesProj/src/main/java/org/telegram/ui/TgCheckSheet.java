package org.telegram.ui;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.util.TypedValue;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.telegram.messenger.AndroidUtilities;
import org.telegram.messenger.LocaleController;
import org.telegram.messenger.R;
import org.telegram.messenger.TgBackground;
import org.telegram.messenger.TgDeviceMusic;
import org.telegram.messenger.TgGhost;
import org.telegram.messenger.TgLang;
import org.telegram.messenger.TgVault;
import org.telegram.ui.ActionBar.AlertDialog;
import org.telegram.ui.ActionBar.BaseFragment;
import org.telegram.ui.ActionBar.BottomSheet;
import org.telegram.ui.ActionBar.Theme;
import org.telegram.ui.Cells.CheckBoxCell;
import org.telegram.ui.Cells.HeaderCell;
import org.telegram.ui.Cells.TextCheckCell;
import org.telegram.ui.Cells.TextInfoPrivacyCell;
import org.telegram.ui.Cells.TextSettingsCell;
import org.telegram.ui.Components.LayoutHelper;

/*
TG Check: the settings of the TG Check app on the phone - the ghost mode
and the vault of the deleted and edited messages, as in the desktop app.
The ghost mode is also switched from the "⋮" menu of the chat list; the
first time it shows what it does, with "Больше не показывать".
*/
public class TgCheckSheet {

    public static void show(BaseFragment fragment) {
        final Context context = fragment.getParentActivity();
        if (context == null) return;
        final Theme.ResourcesProvider resources = fragment.getResourceProvider();
        // the list scrolls when it is taller than the screen (small screens, a navigation bar); pulling down closes the sheet only from the top
        final ScrollView scroll = new ScrollView(context);
        final BottomSheet sheet = new BottomSheet(context, false, resources) {
            @Override
            protected boolean canDismissWithSwipe() {
                return scroll.getScrollY() <= 0;
            }
        };
        sheet.fixNavigationBar();
        sheet.setTitle("TGMusic", true);

        final LinearLayout list = new LinearLayout(context);
        list.setOrientation(LinearLayout.VERTICAL);

        final HeaderCell ghostHeader = new HeaderCell(context, resources);
        ghostHeader.setText(TgLang.tr("Режим призрака"));
        list.addView(ghostHeader);

        final String[] keys = { "read", "typing", "listened", "stories", "delay", "notice" };
        final String[] titles = {
            TgLang.tr("Не отправлять прочтение"),
            TgLang.tr("Скрывать «печатает»"),
            TgLang.tr("Не отмечать прослушанные голосовые"),
            TgLang.tr("Скрывать просмотр историй"),
            TgLang.tr("Отправлять сообщения с задержкой"),
            TgLang.tr("Показывать предупреждение при включении")
        };
        final boolean[] values = { TgGhost.hideRead(), TgGhost.hideTyping(), TgGhost.hideListened(), TgGhost.hideStoryViews(), TgGhost.delaySends(), TgGhost.showNotice() };
        final TextCheckCell[] details = new TextCheckCell[keys.length];

        final TextCheckCell ghost = check(context, resources, TgLang.tr("Режим призрака"), TgGhost.enabled(), true);
        ghost.setOnClickListener(v -> toggleGhost(fragment, () -> {
            ghost.setChecked(TgGhost.enabled());
            for (TextCheckCell cell : details) cell.setEnabled(TgGhost.enabled(), null);
        }));
        list.addView(ghost);

        for (int a = 0; a < keys.length; a++) {
            final String key = keys[a];
            final TextCheckCell cell = check(context, resources, titles[a], values[a], a + 1 < keys.length);
            cell.setEnabled(TgGhost.enabled(), null);
            cell.setOnClickListener(v -> {
                if (!TgGhost.enabled()) return;
                final boolean value = !cell.isChecked();
                cell.setChecked(value);
                TgGhost.set(key, value);
            });
            details[a] = cell;
            list.addView(cell);
        }
        list.addView(info(context, resources, TgLang.tr("Пока режим включён, «в сети» не отправляется никогда. С задержкой сообщения уходят через 12 секунд, файлы через 30: их публикует сам сервер, поэтому вы не появляетесь в сети. До отправки они видны в отложенных сообщениях чата.")));

        final HeaderCell vaultHeader = new HeaderCell(context, resources);
        vaultHeader.setText(TgLang.tr("Удалённые и изменённые"));
        list.addView(vaultHeader);
        final TextCheckCell vault = check(context, resources, TgLang.tr("Сохранять удалённые сообщения"), TgVault.enabled(), false);
        vault.setOnClickListener(v -> {
            final boolean value = !vault.isChecked();
            vault.setChecked(value);
            TgVault.setEnabled(value);
        });
        list.addView(vault);
        list.addView(info(context, resources, TgLang.tr("Сообщения, удалённые собеседником, остаются в чате полупрозрачными с пометкой «удалено». Прежний текст изменённых сообщений — в меню сообщения, «История изменений».")));

        final HeaderCell backHeader = new HeaderCell(context, resources);
        backHeader.setText(TgLang.tr("Работа в фоне"));
        list.addView(backHeader);
        final TextCheckCell back = check(context, resources, TgLang.tr("Оставаться на связи"), TgBackground.enabled(), true);
        back.setOnClickListener(v -> {
            final boolean value = !back.isChecked();
            back.setChecked(value);
            TgBackground.setEnabled(value);
        });
        list.addView(back);
        if (TgBackground.batteryLimited()) {
            final TextSettingsCell battery = new TextSettingsCell(context, resources);
            battery.setBackground(Theme.getSelectorDrawable(false));
            battery.setText(TgLang.tr("Не ограничивать батарею"), TgBackground.hasAutostart());
            battery.setOnClickListener(v -> TgBackground.askBattery(fragment.getParentActivity()));
            list.addView(battery);
        }
        if (TgBackground.hasAutostart()) {
            final TextSettingsCell autostart = new TextSettingsCell(context, resources);
            autostart.setBackground(Theme.getSelectorDrawable(false));
            autostart.setText(TgLang.tr("Разрешить автозапуск"), false);
            autostart.setOnClickListener(v -> TgBackground.openAutostart(fragment.getParentActivity()));
            list.addView(autostart);
        }
        list.addView(info(context, resources, TgLang.tr("Удалённое сообщение сохранится, только если успело прийти на телефон. Поэтому TGMusic остаётся на связи и показывает тихое уведомление. Если телефон закрывает приложение сам, разрешите автозапуск и снимите ограничение батареи.")));

        final HeaderCell musicHeader = new HeaderCell(context, resources);
        musicHeader.setText(TgLang.tr("Музыка с телефона"));
        list.addView(musicHeader);
        final TextCheckCell device = check(context, resources, TgLang.tr("Сохранять песни из других приложений"), TgDeviceMusic.enabled(), false);
        device.setOnClickListener(v -> {
            if (device.isChecked()) {
                TgDeviceMusic.setEnabled(false);
                device.setChecked(false);
                return;
            }
            TgDeviceMusic.setEnabled(true);
            if (TgDeviceMusic.allowed()) {
                device.setChecked(true);
                return;
            }
            fragment.showDialog(new AlertDialog.Builder(context, resources)
                .setTitle(TgLang.tr("Музыка с телефона"))
                .setMessage(TgLang.tr("Android показывает, что играет в других приложениях, только с доступом к уведомлениям. Откроются настройки: включите доступ для TGMusic. Сами уведомления не читаются, данные остаются на телефоне.")
                    + (android.os.Build.VERSION.SDK_INT >= 33 ? "\n\n" + TgLang.tr("Если переключатель серый: настройки телефона → Приложения → TGMusic → ⋮ → «Разрешить ограниченные настройки».") : ""))
                .setPositiveButton(TgLang.tr("Включить"), (d, w) -> {
                    try {
                        fragment.getParentActivity().startActivity(TgDeviceMusic.accessIntent());
                    } catch (Exception e) {
                        org.telegram.messenger.FileLog.e(e);
                        fragment.getParentActivity().startActivity(new android.content.Intent("android.settings.ACTION_NOTIFICATION_LISTENER_SETTINGS"));
                    }
                })
                .setNegativeButton(LocaleController.getString(R.string.Cancel), null).create());
        });
        list.addView(device);
        list.addView(info(context, resources, TgLang.tr("Песня, которую вы слушали полминуты в Spotify, Яндекс Музыке, YouTube и других приложениях, попадёт в плейлист этого приложения на странице музыки.")));

        // the paid VPN and proxy: the state, a tap opens the payment
        final String access = org.telegram.messenger.TgVpnAccess.statusText();
        if (access != null) {
            final HeaderCell accessHeader = new HeaderCell(context, resources);
            accessHeader.setText(TgLang.tr("VPN и прокси"));
            list.addView(accessHeader);
            final TextInfoPrivacyCell accessCell = info(context, resources, access);
            accessCell.setOnClickListener(v -> {
                sheet.dismiss();
                org.telegram.messenger.TgVpnAccess.showPayDialog(fragment.getParentActivity());
            });
            list.addView(accessCell);
        }

        list.setPadding(0, 0, 0, AndroidUtilities.dp(8));
        scroll.setVerticalScrollBarEnabled(false);
        scroll.addView(list, new ScrollView.LayoutParams(ScrollView.LayoutParams.MATCH_PARENT, ScrollView.LayoutParams.WRAP_CONTENT));
        sheet.setCustomView(scroll);
        fragment.showDialog(sheet);
    }

    // Switches the ghost mode; switching it on first explains it, unless "Больше не показывать" was chosen.
    public static void toggleGhost(BaseFragment fragment, Runnable done) {
        final Context context = fragment.getParentActivity();
        if (context == null) return;
        if (TgGhost.enabled()) {
            TgGhost.setEnabled(false);
            Toast.makeText(context, TgLang.tr("Режим призрака выключен"), Toast.LENGTH_SHORT).show();
            if (done != null) done.run();
            return;
        }
        if (!TgGhost.showNotice()) {
            enableGhost(context, done);
            return;
        }
        final Theme.ResourcesProvider resources = fragment.getResourceProvider();
        final LinearLayout layout = new LinearLayout(context);
        layout.setOrientation(LinearLayout.VERTICAL);

        final TextView text = new TextView(context);
        text.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 16);
        text.setTextColor(Theme.getColor(Theme.key_dialogTextBlack, resources));
        text.setText(TgLang.tr("Пока режим включён:") + "\n\n"
            + "• " + TgLang.tr("«в сети» не отправляется, вы всегда не в сети;") + "\n"
            + (TgGhost.hideRead() ? "• " + TgLang.tr("прочтение сообщений не отправляется, у собеседника остаётся одна галочка;") + "\n" : "")
            + (TgGhost.hideTyping() ? "• " + TgLang.tr("«печатает» не видно;") + "\n" : "")
            + (TgGhost.hideListened() ? "• " + TgLang.tr("голосовые не отмечаются прослушанными;") + "\n" : "")
            + (TgGhost.hideStoryViews() ? "• " + TgLang.tr("ваши просмотры историй не видны;") + "\n" : "")
            + (TgGhost.delaySends() ? "• " + TgLang.tr("сообщения уходят с задержкой 12 секунд, файлы 30.") + "\n" : "")
            + "\n" + TgLang.tr("Настроить можно в Настройках → TGMusic."));
        layout.addView(text, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, LayoutHelper.WRAP_CONTENT, 24, 4, 24, 4));

        final CheckBoxCell never = new CheckBoxCell(context, 1, resources);
        never.setBackground(Theme.getSelectorDrawable(false));
        never.setText(TgLang.tr("Больше не показывать"), "", false, false);
        never.setPadding(AndroidUtilities.dp(LocaleController.isRTL ? 16 : 8), 0, AndroidUtilities.dp(LocaleController.isRTL ? 8 : 16), 0);
        never.setOnClickListener(v -> never.setChecked(!never.isChecked(), true));
        layout.addView(never, LayoutHelper.createLinear(LayoutHelper.MATCH_PARENT, 48, 0, 8, 0, 0));

        final AlertDialog dialog = new AlertDialog.Builder(context, resources)
            .setTitle(TgLang.tr("Режим призрака"))
            .setView(layout)
            .setPositiveButton(TgLang.tr("Включить"), (d, w) -> {
                if (never.isChecked()) TgGhost.set("notice", false);
                enableGhost(context, done);
            })
            .setNegativeButton(LocaleController.getString(R.string.Cancel), null)
            .create();
        fragment.showDialog(dialog);
    }

    private static void enableGhost(Context context, Runnable done) {
        TgGhost.setEnabled(true);
        Toast.makeText(context, TgLang.tr("Режим призрака включён: вас не видно в сети"), Toast.LENGTH_SHORT).show();
        if (done != null) done.run();
    }

    // the ghost of Telegram's icons, at the size of the menu icons
    public static Drawable ghostIcon(Context context) {
        final Bitmap source = BitmapFactory.decodeResource(context.getResources(), R.drawable.ghost);
        final int size = AndroidUtilities.dp(24);
        return new BitmapDrawable(context.getResources(), Bitmap.createScaledBitmap(source, size, size, true));
    }

    private static TextCheckCell check(Context context, Theme.ResourcesProvider resources, String text, boolean checked, boolean divider) {
        final TextCheckCell cell = new TextCheckCell(context, resources);
        cell.setBackground(Theme.getSelectorDrawable(false));
        cell.setTextAndCheck(text, checked, divider);
        return cell;
    }

    private static TextInfoPrivacyCell info(Context context, Theme.ResourcesProvider resources, String text) {
        final TextInfoPrivacyCell cell = new TextInfoPrivacyCell(context, resources);
        cell.setText(text);
        return cell;
    }
}
