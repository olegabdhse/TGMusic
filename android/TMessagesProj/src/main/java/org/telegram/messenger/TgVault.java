package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextUtils;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.SQLite.SQLiteCursor;
import org.telegram.tgnet.NativeByteBuffer;
import org.telegram.tgnet.TLRPC;
import org.telegram.ui.Components.ColoredImageSpan;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/*
TG Check: the vault, as in the desktop app - the messages deleted by the
others and the previous texts of the edited ones. Telegram tells only the
numbers of the deleted messages, so they are simply not removed: they stay
in the chat (also after a restart), drawn half transparent with "удалено"
and a red trash can at the time. The texts before the edits are kept per
message and shown from its menu.
*/
public class TgVault {

    public static final int RED = 0xFFE53935;
    private static final int MAX_EDITS = 20;

    private static final Object lock = new Object();
    private static final Set<String>[] deleted = new Set[UserConfig.MAX_ACCOUNT_COUNT];
    // deleted from this phone: the server may still report them, they go away as usual
    private static final Set<String>[] mine = new Set[UserConfig.MAX_ACCOUNT_COUNT];

    private static SharedPreferences global() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_ghost", Context.MODE_PRIVATE);
    }

    private static SharedPreferences prefs(int account) {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_vault" + account, Context.MODE_PRIVATE);
    }

    public static boolean enabled() {
        return global().getBoolean("vault", true);
    }

    public static void setEnabled(boolean value) {
        global().edit().putBoolean("vault", value).apply();
    }

    // channelId is 0 for the private chats and the small groups: their message ids are per account
    private static String key(long channelId, int id) {
        return channelId + "_" + id;
    }

    private static long channelOf(MessageObject message) {
        final TLRPC.Message owner = message.messageOwner;
        return owner != null && owner.peer_id != null ? owner.peer_id.channel_id : 0;
    }

    private static Set<String> deletedSet(int account) {
        if (deleted[account] == null) {
            deleted[account] = new HashSet<>(prefs(account).getStringSet("deleted", new HashSet<>()));
            mine[account] = new HashSet<>();
        }
        return deleted[account];
    }

    public static boolean isDeleted(MessageObject message) {
        if (message == null || message.messageOwner == null || message.getId() <= 0 || message.scheduled) {
            return false;
        }
        synchronized (lock) {
            return deletedSet(message.currentAccount).contains(key(channelOf(message), message.getId()));
        }
    }

    public static void deletedByMe(int account, long channelId, ArrayList<Integer> ids) {
        if (ids == null) return;
        synchronized (lock) {
            deletedSet(account);
            boolean changed = false;
            for (int a = 0; a < ids.size(); a++) {
                final String k = key(channelId, ids.get(a));
                mine[account].add(k);
                changed |= deleted[account].remove(k);
            }
            if (changed) save(account);
        }
    }

    // dialogKey as in the updates: 0 or -channelId. Keeps the messages deleted by the others
    // and returns the ids that still must be deleted.
    public static ArrayList<Integer> keep(int account, long dialogKey, ArrayList<Integer> ids) {
        if (!enabled() || ids == null || ids.isEmpty()) {
            return ids;
        }
        final long channelId = -dialogKey;
        final ArrayList<Integer> rest = new ArrayList<>();
        synchronized (lock) {
            final Set<String> set = deletedSet(account);
            for (int a = 0; a < ids.size(); a++) {
                final String k = key(channelId, ids.get(a));
                if (mine[account].remove(k)) {
                    rest.add(ids.get(a));
                } else {
                    set.add(k);
                }
            }
            save(account);
        }
        AndroidUtilities.runOnUIThread(() -> NotificationCenter.getInstance(account).postNotificationName(NotificationCenter.tgcheckVaultChanged));
        return rest;
    }

    private static void save(int account) {
        prefs(account).edit().putStringSet("deleted", new HashSet<>(deleted[account])).apply();
    }

    // "удалено 🗑 " before the time of the message, the trash can red
    public static CharSequence deletedMark(CharSequence time) {
        final SpannableStringBuilder sb = new SpannableStringBuilder(TgLang.tr("удалено") + " ");
        final int start = sb.length();
        sb.append("🗑");
        final ColoredImageSpan span = new ColoredImageSpan(R.drawable.msg_delete);
        span.setOverrideColor(RED);
        span.setScale(0.62f, 0.62f);
        span.translate(0, AndroidUtilities.dp(0.5f));
        sb.setSpan(span, start, sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.append(" ");
        return TextUtils.concat(sb, time);
    }

    // The texts before the edits: read from the local database right before the new one is written.
    public static void rememberEdits(MessagesStorage storage, int account, long dialogId, ArrayList<MessageObject> edited) {
        if (!enabled() || edited == null || edited.isEmpty()) {
            return;
        }
        final ArrayList<TLRPC.Message> fresh = new ArrayList<>();
        for (int a = 0; a < edited.size(); a++) {
            fresh.add(edited.get(a).messageOwner);
        }
        storage.getStorageQueue().postRunnable(() -> {
            boolean changed = false;
            for (int a = 0; a < fresh.size(); a++) {
                final TLRPC.Message now = fresh.get(a);
                if (now == null || now.id <= 0) continue;
                SQLiteCursor cursor = null;
                try {
                    cursor = storage.getDatabase().queryFinalized(String.format(Locale.US, "SELECT data FROM messages_v2 WHERE mid = %d AND uid = %d LIMIT 1", now.id, dialogId));
                    if (cursor.next()) {
                        final NativeByteBuffer data = cursor.byteBufferValue(0);
                        if (data != null) {
                            final TLRPC.Message old = TLRPC.Message.TLdeserialize(data, data.readInt32(false), false);
                            data.reuse();
                            if (old != null && old.message != null && !TextUtils.equals(old.message, now.message)) {
                                final int at = old.edit_date != 0 ? old.edit_date : old.date;
                                addEdit(account, now.peer_id != null ? now.peer_id.channel_id : 0, now.id, at, old.message);
                                changed = true;
                            }
                        }
                    }
                } catch (Exception e) {
                    FileLog.e(e);
                } finally {
                    if (cursor != null) cursor.dispose();
                }
            }
            if (changed) {
                AndroidUtilities.runOnUIThread(() -> NotificationCenter.getInstance(account).postNotificationName(NotificationCenter.tgcheckVaultChanged));
            }
        });
    }

    private static void addEdit(int account, long channelId, int id, int at, String text) {
        synchronized (lock) {
            final SharedPreferences p = prefs(account);
            final String k = "e" + key(channelId, id);
            try {
                final JSONArray list = new JSONArray(p.getString(k, "[]"));
                if (list.length() > 0 && TextUtils.equals(list.getJSONObject(list.length() - 1).optString("text"), text)) {
                    return;
                }
                final JSONObject item = new JSONObject();
                item.put("at", at);
                item.put("text", text);
                list.put(item);
                while (list.length() > MAX_EDITS) list.remove(0);
                p.edit().putString(k, list.toString()).apply();
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
    }

    public static class Edit {
        public int at;
        public String text;
    }

    public static ArrayList<Edit> edits(MessageObject message) {
        final ArrayList<Edit> result = new ArrayList<>();
        if (message == null || message.messageOwner == null) return result;
        final String raw = prefs(message.currentAccount).getString("e" + key(channelOf(message), message.getId()), null);
        if (raw == null) return result;
        try {
            final JSONArray list = new JSONArray(raw);
            for (int a = 0; a < list.length(); a++) {
                final Edit edit = new Edit();
                edit.at = list.getJSONObject(a).optInt("at");
                edit.text = list.getJSONObject(a).optString("text");
                result.add(edit);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return result;
    }

    public static boolean hasEdits(MessageObject message) {
        return message != null && message.messageOwner != null
            && prefs(message.currentAccount).contains("e" + key(channelOf(message), message.getId()));
    }
}
