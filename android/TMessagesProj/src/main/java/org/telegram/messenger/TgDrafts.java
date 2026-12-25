package org.telegram.messenger;

import android.text.TextUtils;
import android.util.Base64;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.tgnet.SerializedData;
import org.telegram.tgnet.TLObject;
import org.telegram.tgnet.TLRPC;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Iterator;
import java.util.UUID;

/*
TG Check: the drafts of a chat, as in the desktop app (window_drafts.cpp). While the draft mode of a chat is on, all
that is sent there (texts, photos, videos, files, voices, stickers, places) is kept as the parts of a draft instead of
going to Telegram; later the draft is sent as a whole or by parts. The one place everything goes through is the start of
SendMessagesHelper.sendMessage. The files are copied: the ones Telegram makes for sending live in its cache only.
Works on the UI thread, the files are copied on the background queue.
*/
public class TgDrafts {

    public static final int MAX_DRAFTS = 5;
    private static final long MAX_COPY = 300L * 1024 * 1024; // a bigger file of the gallery is taken from its place

    public static class Draft {
        public int id;
        public final ArrayList<JSONObject> parts = new ArrayList<>();
    }

    private static class Active {
        int draft;
        int replace = -1; // the next message takes the place of this part
    }

    private static final HashMap<Long, HashMap<String, ArrayList<Draft>>> loaded = new HashMap<>(); // by the user
    private static final HashMap<String, Active> active = new HashMap<>(); // while the app runs, not over the restarts
    private static final ArrayList<Runnable> listeners = new ArrayList<>();
    private static boolean sending;

    public static void addListener(Runnable listener) {
        if (!listeners.contains(listener)) listeners.add(listener);
    }

    public static void removeListener(Runnable listener) {
        listeners.remove(listener);
    }

    private static void changed() {
        for (Runnable listener : new ArrayList<>(listeners)) listener.run();
    }

    // ===================================================================== The list

    private static long self(int account) {
        return UserConfig.getInstance(account).getClientUserId();
    }

    private static File folder(int account) {
        final File folder = new File(ApplicationLoader.getFilesDirFixed(), "tgcheck_drafts/" + self(account));
        folder.mkdirs();
        return folder;
    }

    private static String chat(long dialogId, long topicId) {
        return dialogId + "_" + topicId;
    }

    private static HashMap<String, ArrayList<Draft>> all(int account) {
        HashMap<String, ArrayList<Draft>> map = loaded.get(self(account));
        if (map != null) return map;
        loaded.put(self(account), map = new HashMap<>());
        final File file = new File(folder(account), "drafts.json");
        if (!file.exists()) return map;
        try (FileInputStream in = new FileInputStream(file)) {
            final byte[] bytes = new byte[(int) file.length()];
            int read = 0;
            while (read < bytes.length) {
                final int n = in.read(bytes, read, bytes.length - read);
                if (n < 0) break;
                read += n;
            }
            final JSONObject json = new JSONObject(new String(bytes, 0, read, StandardCharsets.UTF_8));
            final Iterator<String> keys = json.keys();
            while (keys.hasNext()) {
                final String key = keys.next();
                final JSONArray drafts = json.getJSONArray(key);
                final ArrayList<Draft> list = new ArrayList<>();
                for (int i = 0; i < drafts.length(); i++) {
                    final JSONObject o = drafts.getJSONObject(i);
                    final Draft draft = new Draft();
                    draft.id = o.getInt("id");
                    final JSONArray parts = o.getJSONArray("parts");
                    for (int j = 0; j < parts.length(); j++) draft.parts.add(parts.getJSONObject(j));
                    if (!draft.parts.isEmpty()) list.add(draft);
                }
                if (!list.isEmpty()) map.put(key, list);
            }
        } catch (Exception e) {
            FileLog.e(e);
        }
        return map;
    }

    private static void save(int account) {
        final JSONObject json = new JSONObject();
        try {
            for (HashMap.Entry<String, ArrayList<Draft>> e : all(account).entrySet()) {
                final JSONArray drafts = new JSONArray();
                for (Draft draft : e.getValue()) {
                    if (draft.parts.isEmpty()) continue;
                    final JSONObject o = new JSONObject();
                    o.put("id", draft.id);
                    o.put("parts", new JSONArray(draft.parts));
                    drafts.put(o);
                }
                if (drafts.length() > 0) json.put(e.getKey(), drafts);
            }
        } catch (Exception e) {
            FileLog.e(e);
            return;
        }
        final String text = json.toString();
        final File folder = folder(account);
        Utilities.globalQueue.postRunnable(() -> {
            // written aside and renamed: a draft is not lost when the app is closed in the middle
            final File file = new File(folder, "drafts.json"), aside = new File(folder, "drafts.new");
            try (FileOutputStream out = new FileOutputStream(aside)) {
                out.write(text.getBytes(StandardCharsets.UTF_8));
                out.getFD().sync();
            } catch (Exception e) {
                FileLog.e(e);
                return;
            }
            if (!aside.renameTo(file)) FileLog.e("drafts: the list was not saved");
        });
    }

    public static ArrayList<Draft> list(int account, long dialogId, long topicId) {
        final ArrayList<Draft> list = all(account).get(chat(dialogId, topicId));
        return list != null ? list : new ArrayList<>();
    }

    public static Draft find(int account, long dialogId, long topicId, int id) {
        for (Draft draft : list(account, dialogId, topicId)) {
            if (draft.id == id) return draft;
        }
        return null;
    }

    /** The draft the messages of the chat go to now, 0 when the mode is off. */
    public static int activeId(int account, long dialogId, long topicId) {
        final Active now = active.get(self(account) + "_" + chat(dialogId, topicId));
        return now != null ? now.draft : 0;
    }

    public static boolean replacing(int account, long dialogId, long topicId) {
        final Active now = active.get(self(account) + "_" + chat(dialogId, topicId));
        return now != null && now.replace >= 0;
    }

    /** Chooses the draft for the messages of the chat; 0 turns the mode off. */
    public static void activate(int account, long dialogId, long topicId, int id) {
        final String key = self(account) + "_" + chat(dialogId, topicId);
        if (id == 0) {
            active.remove(key);
            final ArrayList<Draft> list = all(account).get(chat(dialogId, topicId));
            if (list != null) {
                for (int i = list.size() - 1; i >= 0; i--) {
                    if (list.get(i).parts.isEmpty()) list.remove(i); // nothing was put in it
                }
            }
        } else {
            final Active now = new Active();
            now.draft = id;
            active.put(key, now);
        }
        changed();
    }

    /** A new empty draft with the mode on; false when there are too many. */
    public static boolean create(int account, long dialogId, long topicId) {
        activate(account, dialogId, topicId, 0);
        ArrayList<Draft> list = all(account).get(chat(dialogId, topicId));
        if (list == null) all(account).put(chat(dialogId, topicId), list = new ArrayList<>());
        if (list.size() >= MAX_DRAFTS) {
            toast(TgLang.tr("Не больше %1 черновиков в чате", MAX_DRAFTS));
            return false;
        }
        final Draft draft = new Draft();
        draft.id = 1;
        for (Draft other : list) draft.id = Math.max(draft.id, other.id + 1);
        list.add(draft);
        activate(account, dialogId, topicId, draft.id);
        return true;
    }

    public static void replaceNext(int account, long dialogId, long topicId, int draftId, int part) {
        activate(account, dialogId, topicId, draftId);
        final Active now = active.get(self(account) + "_" + chat(dialogId, topicId));
        if (now != null) now.replace = part;
        changed();
    }

    public static void remove(int account, long dialogId, long topicId, int id) {
        final ArrayList<Draft> list = list(account, dialogId, topicId);
        for (int i = list.size() - 1; i >= 0; i--) {
            if (list.get(i).id != id) continue;
            for (JSONObject part : list.get(i).parts) forget(account, part);
            list.remove(i);
        }
        if (activeId(account, dialogId, topicId) == id) activate(account, dialogId, topicId, 0);
        save(account);
        changed();
    }

    public static void removePart(int account, long dialogId, long topicId, int id, JSONObject part) {
        final Draft draft = find(account, dialogId, topicId, id);
        if (draft == null || !draft.parts.remove(part)) return;
        forget(account, part);
        afterRemoved(account, dialogId, topicId, draft);
    }

    // An emptied draft goes away with its mode.
    private static void afterRemoved(int account, long dialogId, long topicId, Draft draft) {
        final Active now = active.get(self(account) + "_" + chat(dialogId, topicId));
        if (now != null && now.draft == draft.id) now.replace = -1; // the places have moved
        if (draft.parts.isEmpty()) {
            list(account, dialogId, topicId).remove(draft);
            if (now != null && now.draft == draft.id) activate(account, dialogId, topicId, 0);
        }
        save(account);
        changed();
    }

    /** The part was changed in its place (the text, the trimmed voice). */
    public static void edited(int account) {
        save(account);
        changed();
    }

    // ===================================================================== Taking a message

    /** Called for every message right before it is sent; true: it went to the draft. */
    public static boolean capture(int account, SendMessagesHelper.SendMessageParams p) {
        if (sending || active.isEmpty() || p == null || p.retryMessageObject != null || p.peer == 0 || p.scheduleDate != 0) return false;
        if (p.sendingStory != null || p.quick_reply_shortcut != null || p.quick_reply_shortcut_id != 0 || p.monoForumPeer != 0 || p.suggestionParams != null || p.stars != 0) return false;
        final SendMessageChatArguments where = p.sendMessageChatArguments;
        if (where != null && (where.quickReplyShortcut != null || where.quickReplyShortcutId != 0 || where.welcomeMessageChatId != 0)) return false;
        final long topicId = p.replyToTopMsg != null ? p.replyToTopMsg.getId() : 0;
        final Active now = active.get(self(account) + "_" + chat(p.peer, topicId));
        final Draft draft = now != null ? find(account, p.peer, topicId, now.draft) : null;
        if (draft == null) return false;
        final JSONObject part;
        try {
            part = toPart(account, p);
        } catch (Exception e) {
            FileLog.e(e);
            toast(TgLang.tr("Такое сообщение нельзя сохранить в черновик"));
            return true;
        }
        if (part == null) {
            toast(TgLang.tr("Такое сообщение нельзя сохранить в черновик"));
            return true;
        }
        if (now.replace >= 0 && now.replace < draft.parts.size()) {
            forget(account, draft.parts.get(now.replace));
            draft.parts.set(now.replace, part);
            now.replace = -1;
        } else {
            draft.parts.add(part);
        }
        save(account);
        changed();
        return true;
    }

    /** Forwarded messages have nothing to keep them by: held back with the words about it. */
    public static boolean holdForward(int account, long dialogId, MessageObject topMessage) {
        if (sending || active.isEmpty()) return false;
        if (activeId(account, dialogId, topMessage != null ? topMessage.getId() : 0) == 0) return false;
        toast(TgLang.tr("Такое сообщение нельзя сохранить в черновик"));
        return true;
    }

    private static JSONObject toPart(int account, SendMessagesHelper.SendMessageParams p) throws Exception {
        if (p.richMessage != null || p.poll != null || p.pollSendParams != null || p.todo != null || p.game != null || p.invoice != null || p.user != null || p.dice_stake != 0) return null;
        final JSONObject o = new JSONObject();
        if (p.message != null) {
            o.put("text", p.message);
        } else if (p.photo != null) {
            o.put("photo", pack(p.photo));
        } else if (p.document != null) {
            o.put("document", pack(p.document));
        } else if (p.location != null) {
            o.put("location", pack(p.location));
        } else {
            return null;
        }
        if (p.caption != null) o.put("caption", p.caption);
        if (p.entities != null && !p.entities.isEmpty()) o.put("entities", packEntities(p.entities));
        if (p.mediaWebPage != null) o.put("web", pack(p.mediaWebPage));
        if (!p.searchLinks) o.put("nolinks", true);
        if (p.path != null) o.put("path", p.path);
        if (p.videoEditedInfo != null) {
            o.put("video", p.videoEditedInfo.getString());
            if (p.videoEditedInfo.originalPath != null) o.put("videoPath", p.videoEditedInfo.originalPath);
        }
        if (p.cover instanceof ImageLoader.PhotoSizeFromPhoto) {
            o.put("coverPhoto", pack(((ImageLoader.PhotoSizeFromPhoto) p.cover).photo));
        } else if (p.cover != null) {
            o.put("cover", pack(p.cover));
        }
        if (p.ttl != 0) o.put("ttl", p.ttl);
        if (p.hasMediaSpoilers) o.put("spoiler", true);
        if (p.invert_media) o.put("invert", true);
        if (p.effect_id != 0) o.put("effect", p.effect_id);
        if (p.sendingHighQuality) o.put("hq", true);
        if (p.isLivePhoto) {
            o.put("live", true);
            o.put("liveAt", p.livePhotoTimestamp);
        }
        if (p.parentObject instanceof String) o.put("parent", p.parentObject);
        if (p.params != null) {
            final JSONObject map = new JSONObject();
            for (HashMap.Entry<String, String> e : p.params.entrySet()) {
                final String key = e.getKey();
                // the answer of a bot lives for minutes: the file or the text itself is sent later
                if (e.getValue() == null || "query_id".equals(key) || "id".equals(key) || "bot".equals(key) || "bot_name".equals(key) || "originalPath".equals(key)) continue;
                map.put(key, e.getValue());
            }
            o.put("params", map);
        }

        final HashSet<String> files = new HashSet<>();
        addFile(files, p.path);
        if (p.videoEditedInfo != null) addFile(files, p.videoEditedInfo.originalPath);
        final FileLoader loader = FileLoader.getInstance(account);
        if (p.photo != null) {
            for (TLRPC.PhotoSize size : p.photo.sizes) addFile(files, loader.getPathToAttach(size, true));
        }
        if (p.document != null) {
            for (TLRPC.PhotoSize size : p.document.thumbs) addFile(files, loader.getPathToAttach(size, true));
            if (p.document.access_hash == 0) addFile(files, loader.getPathToAttach(p.document));
        }
        if (p.cover != null && !(p.cover instanceof ImageLoader.PhotoSizeFromPhoto)) addFile(files, loader.getPathToAttach(p.cover, true));
        if (!files.isEmpty()) {
            final JSONArray array = new JSONArray();
            final ArrayList<File[]> copies = new ArrayList<>();
            for (String path : files) {
                final File source = new File(path);
                if (source.length() > MAX_COPY) continue;
                final String name = UUID.randomUUID().toString();
                array.put(new JSONObject().put("path", path).put("name", name));
                copies.add(new File[] { source, new File(folder(account), name) });
            }
            o.put("files", array);
            Utilities.globalQueue.postRunnable(() -> {
                for (File[] pair : copies) {
                    try {
                        AndroidUtilities.copyFile(pair[0], pair[1]);
                    } catch (Exception e) {
                        FileLog.e(e);
                    }
                }
            });
        }
        return o;
    }

    private static void addFile(HashSet<String> files, Object file) {
        if (file == null || "".equals(file.toString())) return;
        final File f = new File(file.toString());
        if (f.isFile()) files.add(f.getAbsolutePath());
    }

    private static void forget(int account, JSONObject part) {
        final JSONArray files = part.optJSONArray("files");
        if (files == null) return;
        final File folder = folder(account);
        Utilities.globalQueue.postRunnable(() -> {
            for (int i = 0; i < files.length(); i++) {
                final String name = files.optJSONObject(i).optString("name");
                if (!TextUtils.isEmpty(name)) new File(folder, name).delete();
            }
        });
    }

    // ===================================================================== What a part holds

    public static JSONObject params(JSONObject part) {
        final JSONObject params = part.optJSONObject("params");
        return params != null ? params : new JSONObject();
    }

    /** The album of the part, 0 for a message of its own. */
    public static long group(JSONObject part) {
        return Utilities.parseLong(params(part).optString("groupId", "0"));
    }

    public static boolean isText(JSONObject part) {
        return part.has("text");
    }

    public static boolean isVoice(JSONObject part) {
        final TLRPC.Document document = document(part);
        return document != null && MessageObject.isVoiceDocument(document);
    }

    public static boolean canEdit(JSONObject part) {
        if (part.has("text")) return true;
        if (part.has("photo")) return true;
        final TLRPC.Document document = document(part);
        return document != null && !MessageObject.isStickerDocument(document) && !MessageObject.isAnimatedStickerDocument(document, true)
            && !MessageObject.isVideoSticker(document) && !MessageObject.isRoundVideoDocument(document) && !MessageObject.isVoiceDocument(document);
    }

    public static TLRPC.Document document(JSONObject part) {
        final SerializedData data = unpack(part, "document");
        return data != null ? TLRPC.Document.TLdeserialize(data, data.readInt32(false), false) : null;
    }

    public static TLRPC.Photo photo(JSONObject part) {
        final SerializedData data = unpack(part, "photo");
        return data != null ? TLRPC.Photo.TLdeserialize(data, data.readInt32(false), false) : null;
    }

    private static TLRPC.MessageMedia media(JSONObject part, String key) {
        final SerializedData data = unpack(part, key);
        return data != null ? TLRPC.MessageMedia.TLdeserialize(data, data.readInt32(false), false) : null;
    }

    public static ArrayList<TLRPC.MessageEntity> entities(JSONObject part) {
        final ArrayList<TLRPC.MessageEntity> result = new ArrayList<>();
        final JSONArray array = part.optJSONArray("entities");
        for (int i = 0; array != null && i < array.length(); i++) {
            final SerializedData data = new SerializedData(Base64.decode(array.optString(i), Base64.NO_WRAP));
            final TLRPC.MessageEntity entity = TLRPC.MessageEntity.TLdeserialize(data, data.readInt32(false), false);
            if (entity != null) result.add(entity);
        }
        return result;
    }

    public static void setText(int account, JSONObject part, String text, ArrayList<TLRPC.MessageEntity> entities) {
        try {
            part.put(part.has("text") ? "text" : "caption", text);
            if (entities != null && !entities.isEmpty()) part.put("entities", packEntities(entities));
            else part.remove("entities");
            edited(account);
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    /** The file of a voice: the trimming works on the copy of the draft. */
    public static File storedFile(int account, JSONObject part) {
        final JSONArray files = part.optJSONArray("files");
        for (int i = 0; files != null && i < files.length(); i++) {
            final JSONObject o = files.optJSONObject(i);
            if (o != null && TextUtils.equals(o.optString("path"), part.optString("path"))) return new File(folder(account), o.optString("name"));
        }
        return null;
    }

    public static boolean trimVoice(int account, JSONObject part, long fromMs, long tillMs) {
        final File file = storedFile(account, part);
        final TLRPC.Document document = document(part);
        if (file == null || !file.exists() || document == null) return false;
        final File cut = new File(file.getPath() + ".cut");
        if (!MediaController.cropOpusFile(file.getAbsolutePath(), cut.getAbsolutePath(), fromMs, tillMs) || cut.length() == 0 || !cut.renameTo(file)) {
            cut.delete();
            return false;
        }
        document.size = file.length();
        for (TLRPC.DocumentAttribute attribute : document.attributes) {
            if (attribute instanceof TLRPC.TL_documentAttributeAudio) {
                attribute.duration = Math.max(1, Math.round((tillMs - fromMs) / 1000f));
                attribute.waveform = MediaController.getWaveform(file.getAbsolutePath());
                if (attribute.waveform != null) attribute.flags |= 4;
                break;
            }
        }
        // the old file in the cache is not the message any more
        new File(part.optString("path")).delete();
        try {
            part.put("document", pack(document));
        } catch (Exception e) {
            FileLog.e(e);
        }
        return true;
    }

    private static SerializedData unpack(JSONObject part, String key) {
        final String text = part.optString(key, null);
        return TextUtils.isEmpty(text) ? null : new SerializedData(Base64.decode(text, Base64.NO_WRAP));
    }

    private static String pack(TLObject object) {
        final SerializedData data = new SerializedData(object.getObjectSize());
        object.serializeToStream(data);
        final String result = Base64.encodeToString(data.toByteArray(), Base64.NO_WRAP);
        data.cleanup();
        return result;
    }

    private static JSONArray packEntities(ArrayList<TLRPC.MessageEntity> entities) {
        final JSONArray array = new JSONArray();
        for (TLRPC.MessageEntity entity : entities) array.put(pack(entity));
        return array;
    }

    // ===================================================================== Showing and sending

    // The files of Telegram's cache may be cleared since then: put back from the copies. On the background queue.
    private static void restoreFiles(File folder, JSONObject part, HashMap<String, String> moved) {
        final JSONArray files = part.optJSONArray("files");
        for (int i = 0; files != null && i < files.length(); i++) {
            final JSONObject o = files.optJSONObject(i);
            if (o == null) continue;
            final File original = new File(o.optString("path")), stored = new File(folder, o.optString("name"));
            if (original.exists() || !stored.exists()) continue;
            boolean copied = false;
            try {
                if (original.getParentFile() != null) original.getParentFile().mkdirs();
                copied = AndroidUtilities.copyFile(stored, original);
            } catch (Exception ignore) { // a place of the gallery the app may not write to
            }
            if (copied) continue;
            String extension = "";
            final int dot = original.getName().lastIndexOf('.');
            if (dot >= 0) extension = original.getName().substring(dot);
            final File cached = new File(FileLoader.getDirectory(FileLoader.MEDIA_DIR_CACHE), stored.getName() + extension);
            try {
                if (cached.exists() || AndroidUtilities.copyFile(stored, cached)) moved.put(original.getAbsolutePath(), cached.getAbsolutePath());
            } catch (Exception e) {
                FileLog.e(e);
            }
        }
    }

    private static String moved(HashMap<String, String> moved, String path) {
        final String now = path != null ? moved.get(path) : null;
        return now != null ? now : path;
    }

    public interface Messages {
        void run(ArrayList<MessageObject> messages);
    }

    /** The parts as messages of the chat; comes on the UI thread, one for each part in the same order. */
    public static void messages(int account, long dialogId, Draft draft, Messages done) {
        final ArrayList<JSONObject> parts = new ArrayList<>(draft.parts);
        final File folder = folder(account);
        Utilities.globalQueue.postRunnable(() -> {
            final HashMap<String, String> moved = new HashMap<>();
            for (JSONObject part : parts) restoreFiles(folder, part, moved);
            AndroidUtilities.runOnUIThread(() -> {
                final ArrayList<MessageObject> result = new ArrayList<>();
                for (int i = 0; i < parts.size(); i++) result.add(message(account, dialogId, parts.get(i), i, moved));
                done.run(result);
            });
        });
    }

    private static MessageObject message(int account, long dialogId, JSONObject part, int index, HashMap<String, String> moved) {
        final TLRPC.TL_message m = new TLRPC.TL_message();
        m.id = -1_000_000 - index; // never the id of a real message
        m.out = true;
        m.unread = false;
        m.date = org.telegram.tgnet.ConnectionsManager.getInstance(account).getCurrentTime();
        m.dialog_id = dialogId;
        m.peer_id = MessagesController.getInstance(account).getPeer(dialogId);
        m.from_id = new TLRPC.TL_peerUser();
        m.from_id.user_id = self(account);
        m.flags |= TLRPC.MESSAGE_FLAG_HAS_FROM_ID | TLRPC.MESSAGE_FLAG_HAS_MEDIA;
        m.message = part.has("text") ? part.optString("text") : part.optString("caption", "");
        m.entities = entities(part);
        if (!m.entities.isEmpty()) m.flags |= TLRPC.MESSAGE_FLAG_HAS_ENTITIES;
        m.media = new TLRPC.TL_messageMediaEmpty();
        final TLRPC.Photo photo = photo(part);
        final TLRPC.Document document = photo == null ? document(part) : null;
        if (photo != null) {
            m.media = new TLRPC.TL_messageMediaPhoto();
            m.media.flags |= 3;
            m.media.photo = photo;
            m.media.spoiler = part.optBoolean("spoiler");
            if (!photo.sizes.isEmpty()) m.attachPath = FileLoader.getInstance(account).getPathToAttach(photo.sizes.get(photo.sizes.size() - 1), true).toString();
        } else if (document != null) {
            m.media = new TLRPC.TL_messageMediaDocument();
            m.media.flags |= 3;
            m.media.document = document;
            m.media.spoiler = part.optBoolean("spoiler");
            m.attachPath = moved(moved, part.optString("path", ""));
        } else if (part.has("location")) {
            final TLRPC.MessageMedia location = media(part, "location");
            if (location != null) m.media = location;
        } else if (part.has("web")) {
            final TLRPC.MessageMedia web = media(part, "web");
            if (web != null) m.media = web;
        }
        if (m.attachPath == null) m.attachPath = "";
        final MessageObject object = new MessageObject(account, m, true, true);
        object.setIsRead();
        return object;
    }

    /** Sends the parts (all of the draft or some of them); they leave the draft. */
    public static void send(int account, long dialogId, long topicId, MessageObject thread, Draft draft, ArrayList<JSONObject> chosen) {
        final ArrayList<JSONObject> parts = new ArrayList<>(chosen);
        final boolean whole = parts.size() == draft.parts.size();
        draft.parts.removeAll(parts);
        afterRemoved(account, dialogId, topicId, draft);
        final File folder = folder(account);
        Utilities.globalQueue.postRunnable(() -> {
            final HashMap<String, String> moved = new HashMap<>();
            for (JSONObject part : parts) restoreFiles(folder, part, moved);
            AndroidUtilities.runOnUIThread(() -> {
                // the albums go with new ids, the last photo of each one closes it
                final HashMap<Long, Integer> left = new HashMap<>();
                final HashMap<Long, Long> ids = new HashMap<>();
                for (JSONObject part : parts) {
                    final long group = group(part);
                    if (group == 0) continue;
                    left.put(group, (left.containsKey(group) ? left.get(group) : 0) + 1);
                }
                for (Long group : left.keySet()) ids.put(group, left.get(group) > 1 ? Utilities.random.nextLong() : 0L);
                sending = true;
                try {
                    for (JSONObject part : parts) {
                        final long group = group(part);
                        final int after = group != 0 ? left.get(group) - 1 : 0;
                        if (group != 0) left.put(group, after);
                        final SendMessagesHelper.SendMessageParams p = params(part, dialogId, thread, moved, group != 0 ? ids.get(group) : 0, after == 0);
                        if (p != null) SendMessagesHelper.getInstance(account).sendMessage(p);
                        forget(account, part); // the files are back in their places
                    }
                } catch (Exception e) {
                    FileLog.e(e);
                } finally {
                    sending = false;
                }
                if (whole) toast(TgLang.tr("Черновик отправлен"));
            });
        });
    }

    private static SendMessagesHelper.SendMessageParams params(JSONObject part, long dialogId, MessageObject thread, HashMap<String, String> moved, long group, boolean last) {
        final HashMap<String, String> map = new HashMap<>();
        final JSONObject own = params(part);
        final Iterator<String> keys = own.keys();
        while (keys.hasNext()) {
            final String key = keys.next();
            if (!"groupId".equals(key) && !"final".equals(key) && !"ve".equals(key)) map.put(key, own.optString(key));
        }
        if (group != 0) {
            map.put("groupId", String.valueOf(group));
            if (last) map.put("final", "1");
        }
        final ArrayList<TLRPC.MessageEntity> entities = entities(part);
        final SendMessagesHelper.SendMessageParams p = SendMessagesHelper.SendMessageParams.of(part.has("text") ? part.optString("text") : null, dialogId);
        p.replyToMsg = thread;
        p.replyToTopMsg = thread;
        p.notify = true;
        p.params = map;
        p.entities = entities.isEmpty() ? null : entities;
        p.searchLinks = !part.optBoolean("nolinks");
        if (part.has("text")) {
            final TLRPC.MessageMedia web = part.has("web") ? media(part, "web") : null;
            if (web instanceof TLRPC.TL_messageMediaWebPage) p.mediaWebPage = (TLRPC.TL_messageMediaWebPage) web;
        } else {
            p.caption = part.optString("caption", "");
        }
        final TLRPC.Photo photo = photo(part);
        if (photo instanceof TLRPC.TL_photo) p.photo = (TLRPC.TL_photo) photo;
        final TLRPC.Document document = document(part);
        if (document instanceof TLRPC.TL_document) p.document = (TLRPC.TL_document) document;
        if (part.has("location")) p.location = media(part, "location");
        if (p.message == null && p.photo == null && p.document == null && p.location == null) return null;
        if (part.has("path")) p.path = moved(moved, part.optString("path"));
        if (part.has("video")) {
            final VideoEditedInfo info = new VideoEditedInfo();
            if (info.parseString(part.optString("video"))) {
                info.originalPath = moved(moved, part.optString("videoPath", info.originalPath));
                info.roundVideo = document != null && MessageObject.isRoundVideoDocument(document);
                p.videoEditedInfo = info;
            }
        }
        if (part.has("coverPhoto")) {
            final SerializedData data = unpack(part, "coverPhoto");
            final TLRPC.Photo cover = data != null ? TLRPC.Photo.TLdeserialize(data, data.readInt32(false), false) : null;
            if (cover != null) p.cover = new ImageLoader.PhotoSizeFromPhoto(cover);
        } else if (part.has("cover")) {
            final SerializedData data = unpack(part, "cover");
            if (data != null) p.cover = TLRPC.PhotoSize.TLdeserialize(0, 0, 0, data, data.readInt32(false), false);
        }
        p.ttl = part.optInt("ttl");
        p.hasMediaSpoilers = part.optBoolean("spoiler");
        p.invert_media = part.optBoolean("invert");
        p.effect_id = part.optLong("effect");
        p.sendingHighQuality = part.optBoolean("hq");
        p.isLivePhoto = part.optBoolean("live");
        p.livePhotoTimestamp = part.optLong("liveAt");
        if (part.has("parent")) p.parentObject = part.optString("parent");
        else if (document != null) p.parentObject = MessageObject.getInputStickerSet(document); // a fresh link to an old sticker is asked by its set
        return p;
    }

    private static void toast(String text) {
        AndroidUtilities.runOnUIThread(() -> Toast.makeText(ApplicationLoader.applicationContext, text, Toast.LENGTH_SHORT).show());
    }
}
