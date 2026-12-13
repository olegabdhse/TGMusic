package org.telegram.messenger;

import android.content.Context;
import android.content.SharedPreferences;

import org.telegram.tgnet.TLObject;
import org.telegram.tgnet.TLRPC;
import org.telegram.tgnet.tl.TL_account;
import org.telegram.tgnet.tl.TL_stories;

/*
TG Check: the ghost mode, as in the desktop app: what is not sent to Telegram.
"Online" is never sent while it is on; the read marks, the typing, the
listened marks of voice messages and the story views each can be shown or
hidden. Everything is decided at one place, right before a request leaves
for the server, so no screen of the app has to know about it.
*/
public class TgGhost {

    private static SharedPreferences prefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgcheck_ghost", Context.MODE_PRIVATE);
    }

    public static boolean enabled() {
        return prefs().getBoolean("enabled", false);
    }

    // Telegram shows you online after your actions on its own (a message sent, a chat opened): while the mode is on,
    // "offline" goes again every 10 seconds, as the desktop app does.
    private static boolean keeperStarted;

    private static void ensureKeeper() {
        if (keeperStarted) return;
        keeperStarted = true;
        final Runnable[] tick = new Runnable[1];
        tick[0] = () -> {
            if (enabled()) {
                for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
                    if (!UserConfig.getInstance(a).isClientActivated()) continue;
                    final TL_account.updateStatus req = new TL_account.updateStatus();
                    req.offline = true;
                    org.telegram.tgnet.ConnectionsManager.getInstance(a).sendRequest(req, null);
                }
            }
            AndroidUtilities.runOnUIThread(tick[0], 10_000);
        };
        AndroidUtilities.runOnUIThread(tick[0], 1_000);
    }

    // An action of the user (a message, a reaction, a vote, an edit, a join...) makes Telegram show the user online
    // on its own: "offline" goes right after it and once more a moment later, so the online is not seen.
    private static final Runnable offlineNow = () -> {
        for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
            if (!UserConfig.getInstance(a).isClientActivated()) continue;
            final TL_account.updateStatus req = new TL_account.updateStatus();
            req.offline = true;
            org.telegram.tgnet.ConnectionsManager.getInstance(a).sendRequest(req, null);
        }
    };

    private static boolean isAction(TLObject req) {
        final String name = req.getClass().getSimpleName().toLowerCase();
        if (name.contains("upload") || name.contains("savefilepart") || name.contains("getfile")) return false;
        return name.contains("send") || name.contains("edit") || name.contains("forward") || name.contains("reaction")
            || name.contains("vote") || name.contains("join") || name.contains("importchatinvite") || name.contains("delete")
            || name.contains("pin") || name.contains("savedraft") || name.contains("requestcall") || name.contains("acceptcall");
    }

    private static void offlineAfterAction() {
        AndroidUtilities.cancelRunOnUIThread(offlineNow);
        AndroidUtilities.runOnUIThread(offlineNow, 150);
        AndroidUtilities.runOnUIThread(() -> offlineNow.run(), 1_200);
    }

    public static void setEnabled(boolean value) {
        prefs().edit().putBoolean("enabled", value).apply();
        if (value) {
            ensureKeeper();
            // the online already sent goes away at once
            for (int a = 0; a < UserConfig.MAX_ACCOUNT_COUNT; a++) {
                if (!UserConfig.getInstance(a).isClientActivated()) continue;
                final TL_account.updateStatus req = new TL_account.updateStatus();
                req.offline = true;
                org.telegram.tgnet.ConnectionsManager.getInstance(a).sendRequest(req, null);
            }
        }
    }

    public static boolean hideRead() {
        return prefs().getBoolean("read", true);
    }

    public static boolean hideTyping() {
        return prefs().getBoolean("typing", true);
    }

    public static boolean hideListened() {
        return prefs().getBoolean("listened", true);
    }

    public static boolean hideStoryViews() {
        return prefs().getBoolean("stories", true);
    }

    public static boolean delaySends() {
        return prefs().getBoolean("delay", true);
    }

    public static boolean showNotice() {
        return prefs().getBoolean("notice", true);
    }

    // The date the message goes at: 12 s later, 30 s for files (their upload takes time), as in the desktop app.
    public static int delayedDate(int account, int scheduleDate, long peer, boolean allowed, boolean file) {
        if (scheduleDate != 0 || !allowed || !enabled() || !delaySends()) {
            return scheduleDate;
        }
        if (peer == 0 || DialogObject.isEncryptedDialog(peer) || peer == UserConfig.getInstance(account).getClientUserId()) {
            return scheduleDate;
        }
        return org.telegram.tgnet.ConnectionsManager.getInstance(account).getCurrentTime() + (file ? 30 : 12);
    }

    // A message the ghost mode delayed (its date is the 12 or 30 s of the delay): the chat stays open, the screen of the
    // scheduled messages is not opened for it as for a message scheduled by hand.
    public static boolean isDelayedSend(int account, MessageObject message) {
        if (message == null || message.messageOwner == null || !enabled() || !delaySends()) return false;
        final int now = org.telegram.tgnet.ConnectionsManager.getInstance(account).getCurrentTime();
        return message.messageOwner.date - now <= 40;
    }

    // a delayed file can finish uploading after its date: the date is moved a little forward
    private static void keepFuture(TLObject req) {
        final int now = org.telegram.tgnet.ConnectionsManager.getInstance(UserConfig.selectedAccount).getCurrentTime();
        if (req instanceof TLRPC.TL_messages_sendMedia) {
            final TLRPC.TL_messages_sendMedia send = (TLRPC.TL_messages_sendMedia) req;
            if (send.schedule_date != 0 && send.schedule_date < now + 8) send.schedule_date = now + 8;
        } else if (req instanceof TLRPC.TL_messages_sendMultiMedia) {
            final TLRPC.TL_messages_sendMultiMedia send = (TLRPC.TL_messages_sendMultiMedia) req;
            if (send.schedule_date != 0 && send.schedule_date < now + 8) send.schedule_date = now + 8;
        } else if (req instanceof TLRPC.TL_messages_sendMessage) {
            final TLRPC.TL_messages_sendMessage send = (TLRPC.TL_messages_sendMessage) req;
            if (send.schedule_date != 0 && send.schedule_date < now + 8) send.schedule_date = now + 8;
        }
    }

    public static void set(String key, boolean value) {
        prefs().edit().putBoolean(key, value).apply();
    }

    // True when the request must not reach the server; some are changed instead.
    public static boolean blocks(TLObject req) {
        if (req == null || !enabled()) {
            return false;
        }
        ensureKeeper();
        if (delaySends()) {
            keepFuture(req);
        }
        if (req instanceof TL_account.updateStatus) {
            ((TL_account.updateStatus) req).offline = true;
            return false;
        }
        if (isAction(req)) {
            offlineAfterAction();
        }
        if (req instanceof TLRPC.TL_messages_setTyping) {
            return hideTyping();
        }
        if (req instanceof TLRPC.TL_messages_readHistory
                || req instanceof TLRPC.TL_channels_readHistory
                || req instanceof TLRPC.TL_messages_readDiscussion
                || req instanceof TLRPC.TL_messages_readSavedHistory) {
            return hideRead();
        }
        if (req instanceof TLRPC.TL_messages_getMessagesViews) {
            if (hideRead()) {
                ((TLRPC.TL_messages_getMessagesViews) req).increment = false;
            }
            return false;
        }
        if (req instanceof TLRPC.TL_messages_readMessageContents
                || req instanceof TLRPC.TL_channels_readMessageContents) {
            return hideListened();
        }
        if (req instanceof TL_stories.TL_stories_readStories
                || req instanceof TL_stories.TL_stories_incrementStoryViews) {
            return hideStoryViews();
        }
        return false;
    }
}
