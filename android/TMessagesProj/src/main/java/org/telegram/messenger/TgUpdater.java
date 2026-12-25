package org.telegram.messenger;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.text.TextUtils;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;

import androidx.core.content.FileProvider;

import org.json.JSONArray;
import org.json.JSONObject;
import org.telegram.ui.ActionBar.AlertDialog;
import org.telegram.ui.ActionBar.Theme;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.Locale;

/*
TGMusic: updates come from the GitHub releases of the app (olegabdhse/TGMusic), not from Telegram. The newest release is
looked at on start and then at most every 6 hours; when its tag vX.Y.Z is newer than this build, a dialog shows its notes
with "Обновить": TGMusic.apk is downloaded into the cache (checked against TGMusic.apk.sha256 when the release has it) and
given to the system installer.
*/
public class TgUpdater {

    private static final String LATEST = "https://api.github.com/repos/olegabdhse/TGMusic/releases/latest";
    // a phone (or an install) of 32 bits has a build of its own: the usual one is of 64 bits and is not installed there
    private static final String APK = android.os.Process.is64Bit() ? "TGMusic.apk" : "TGMusic-armv7.apk", SHA = APK + ".sha256";
    private static final long CHECK_EVERY_MS = 6L * 60 * 60 * 1000, ASK_AGAIN_MS = 24L * 60 * 60 * 1000;

    private static boolean checking, downloading;
    private static File readyApk; // downloaded and checked, waits for the permission to install apps

    private static SharedPreferences prefs() {
        return ApplicationLoader.applicationContext.getSharedPreferences("tgmusic_update", Context.MODE_PRIVATE);
    }

    public static String currentVersion() {
        try {
            final Context context = ApplicationLoader.applicationContext;
            return context.getPackageManager().getPackageInfo(context.getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "0.0.0";
        }
    }

    /** -1, 0, 1: a is older, the same, newer than b ("v1.2.3", "1.2.3-beta" are fine). */
    static int compare(String a, String b) {
        final int[] x = parse(a), y = parse(b);
        for (int i = 0; i < 3; i++) {
            if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
        }
        return 0;
    }

    private static int[] parse(String version) {
        final int[] out = new int[3];
        if (version == null) return out;
        String v = version.trim();
        if (v.startsWith("v") || v.startsWith("V")) v = v.substring(1);
        final int cut = indexOfAny(v, "-+ ");
        if (cut >= 0) v = v.substring(0, cut);
        final String[] parts = v.split("\\.");
        for (int i = 0; i < 3 && i < parts.length; i++) {
            try {
                out[i] = Integer.parseInt(parts[i]);
            } catch (Exception ignore) {
            }
        }
        return out;
    }

    private static int indexOfAny(String text, String chars) {
        for (int i = 0; i < text.length(); i++) {
            if (chars.indexOf(text.charAt(i)) >= 0) return i;
        }
        return -1;
    }

    /** On start and on every return to the app: a ready file is installed, a new release is asked for (every 6 h). */
    public static void check(Activity activity, boolean force) {
        if (activity == null) return;
        if (readyApk != null && readyApk.exists() && canInstall(activity)) {
            final File file = readyApk;
            readyApk = null;
            install(activity, file);
            return;
        }
        if (checking || downloading) return;
        final SharedPreferences prefs = prefs();
        final long now = System.currentTimeMillis();
        if (!force && now - prefs.getLong("checkedAt", 0) < CHECK_EVERY_MS) return;
        checking = true;
        prefs.edit().putLong("checkedAt", now).apply();
        Utilities.globalQueue.postRunnable(() -> {
            Release release = null;
            try {
                release = latest();
            } catch (Throwable e) {
                FileLog.e(e);
            }
            final Release found = release;
            AndroidUtilities.runOnUIThread(() -> {
                checking = false;
                if (found == null || compare(found.tag, currentVersion()) <= 0 || found.apkUrl == null) return;
                final SharedPreferences p = prefs();
                if (!force && found.tag.equals(p.getString("askedTag", "")) && System.currentTimeMillis() - p.getLong("askedAt", 0) < ASK_AGAIN_MS) {
                    return; // "Позже" was chosen for this version today
                }
                p.edit().putString("askedTag", found.tag).putLong("askedAt", System.currentTimeMillis()).apply();
                offer(activity, found);
            });
        });
    }

    /** The button of the settings: asks for the latest release at once, whatever the timer; then the usual offer,
     *  download and install. Says it when there is nothing newer or the check failed. */
    public static void checkNow(Activity activity) {
        if (activity == null) return;
        if (downloading) {
            toast(activity, TgLang.tr("Обновление уже загружается"));
            return;
        }
        if (checking) return;
        checking = true;
        prefs().edit().putLong("checkedAt", System.currentTimeMillis()).apply();
        toast(activity, TgLang.tr("Проверяю обновление…"));
        Utilities.globalQueue.postRunnable(() -> {
            Release release = null;
            boolean failed = false;
            try {
                release = latest();
            } catch (Throwable e) {
                FileLog.e(e);
                failed = true;
            }
            final Release found = release;
            final boolean error = failed;
            AndroidUtilities.runOnUIThread(() -> {
                checking = false;
                if (error) {
                    toast(activity, TgLang.tr("Не удалось проверить обновление"));
                } else if (found == null || found.apkUrl == null || compare(found.tag, currentVersion()) <= 0) {
                    toast(activity, TgLang.tr("Установлена последняя версия") + " " + currentVersion());
                } else {
                    prefs().edit().putString("askedTag", found.tag).putLong("askedAt", System.currentTimeMillis()).apply();
                    offer(activity, found);
                }
            });
        });
    }

    private static void toast(Activity activity, String text) {
        try {
            android.widget.Toast.makeText(activity, text, android.widget.Toast.LENGTH_SHORT).show();
        } catch (Exception ignore) {
        }
    }

    private static class Release {
        String tag, notes, apkUrl, shaUrl;
        long size;
    }

    private static Release latest() throws Exception {
        final JSONObject o = new JSONObject(new String(get(LATEST, 64 * 1024), "UTF-8"));
        final Release r = new Release();
        r.tag = o.optString("tag_name", "");
        r.notes = o.optString("body", "");
        if (o.optBoolean("draft") || o.optBoolean("prerelease") || TextUtils.isEmpty(r.tag)) return null;
        final JSONArray assets = o.optJSONArray("assets");
        for (int i = 0; assets != null && i < assets.length(); i++) {
            final JSONObject a = assets.optJSONObject(i);
            if (a == null) continue;
            final String name = a.optString("name");
            if (APK.equals(name)) {
                r.apkUrl = a.optString("browser_download_url", null);
                r.size = a.optLong("size");
            } else if (SHA.equals(name)) {
                r.shaUrl = a.optString("browser_download_url", null);
            }
        }
        return r;
    }

    private static HttpURLConnection open(String url) throws Exception {
        final HttpURLConnection connection = (HttpURLConnection) new URL(url).openConnection();
        connection.setConnectTimeout(15_000);
        connection.setReadTimeout(30_000);
        connection.setInstanceFollowRedirects(true);
        connection.setRequestProperty("User-Agent", "TGMusic-Android");
        connection.setRequestProperty("Accept", url.startsWith("https://api.github.com") ? "application/vnd.github+json" : "*/*");
        return connection;
    }

    private static byte[] get(String url, int limit) throws Exception {
        final HttpURLConnection connection = open(url);
        try (InputStream in = connection.getInputStream()) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buffer = new byte[8192];
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
                if (out.size() > limit) break;
            }
            return out.toByteArray();
        } finally {
            connection.disconnect();
        }
    }

    private static void offer(Activity activity, Release release) {
        if (activity.isFinishing()) return;
        try {
            final String version = release.tag.startsWith("v") ? release.tag.substring(1) : release.tag;
            final AlertDialog.Builder builder = new AlertDialog.Builder(activity);
            builder.setTopImage(R.drawable.tgmusic_logo, 0xFF07080E);
            builder.setTitle(TgLang.tr("Доступна версия %1", "TGMusic " + version));
            builder.setMessage(TextUtils.isEmpty(release.notes) ? TgLang.tr("Новая версия TGMusic готова к установке.") : notesText(release.notes));
            builder.setPositiveButton(TgLang.tr("Обновить"), (d, w) -> download(activity, release));
            builder.setNegativeButton(TgLang.tr("Позже"), null);
            builder.show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    // The notes of a release are Markdown: "###" a heading, "- " a point, **bold**, `name`. Shown as such, not as marks.
    static CharSequence notesText(String markdown) {
        final android.text.SpannableStringBuilder out = new android.text.SpannableStringBuilder();
        final String[] lines = markdown.replace("\r", "").trim().split("\n");
        boolean first = true;
        for (String raw : lines) {
            String line = raw.trim();
            if (line.isEmpty()) continue;
            if (line.startsWith("## ") && first) { // "## TGMusic 1.0.2": the title already says it
                first = false;
                continue;
            }
            first = false;
            final boolean heading = line.startsWith("#");
            final boolean point = line.startsWith("- ") || line.startsWith("* ");
            if (heading) line = line.replaceFirst("^#+\\s*", "");
            if (point) line = line.substring(2).trim();
            if (out.length() > 0) out.append(heading ? "\n\n" : "\n");
            final int start = out.length();
            if (point) out.append("•  ");
            appendInline(out, line);
            if (heading) {
                out.setSpan(new android.text.style.StyleSpan(android.graphics.Typeface.BOLD), start, out.length(), android.text.Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                out.setSpan(new android.text.style.RelativeSizeSpan(1.08f), start, out.length(), android.text.Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            } else if (point) {
                // the lines of a long point stand under its text, not under the dot
                out.setSpan(new android.text.style.LeadingMarginSpan.Standard(0, AndroidUtilities.dp(14)), start, out.length(), android.text.Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        }
        return out;
    }

    private static void appendInline(android.text.SpannableStringBuilder out, String text) {
        int i = 0;
        while (i < text.length()) {
            if (text.startsWith("**", i)) {
                final int end = text.indexOf("**", i + 2);
                if (end > i + 2) {
                    final int start = out.length();
                    out.append(text, i + 2, end);
                    out.setSpan(new android.text.style.StyleSpan(android.graphics.Typeface.BOLD), start, out.length(), android.text.Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                    i = end + 2;
                    continue;
                }
            } else if (text.charAt(i) == '`') {
                final int end = text.indexOf('`', i + 1);
                if (end > i + 1) {
                    final int start = out.length();
                    out.append(text, i + 1, end);
                    out.setSpan(new android.text.style.TypefaceSpan("monospace"), start, out.length(), android.text.Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                    i = end + 1;
                    continue;
                }
            }
            out.append(text.charAt(i));
            i++;
        }
    }

    private static void download(Activity activity, Release release) {
        if (downloading) return;
        downloading = true;
        final LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(AndroidUtilities.dp(24), AndroidUtilities.dp(8), AndroidUtilities.dp(24), AndroidUtilities.dp(8));
        final ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        box.addView(bar);
        final TextView label = new TextView(activity);
        label.setTextColor(Theme.getColor(Theme.key_dialogTextBlack));
        label.setText("0%");
        box.addView(label);
        final AlertDialog dialog = new AlertDialog.Builder(activity)
                .setTitle(TgLang.tr("Загрузка обновления…"))
                .setView(box)
                .create();
        dialog.setCanceledOnTouchOutside(false);
        final boolean[] cancelled = {false};
        dialog.setOnCancelListener(d -> cancelled[0] = true);
        try {
            dialog.show();
        } catch (Exception ignore) {
        }
        final File dir = new File(activity.getCacheDir(), "updates");
        Utilities.globalQueue.postRunnable(() -> {
            String failure = null;
            File file = null;
            try {
                dir.mkdirs();
                file = new File(dir, APK);
                file.delete();
                final HttpURLConnection connection = open(release.apkUrl);
                long total = connection.getContentLength() > 0 ? connection.getContentLength() : release.size;
                final MessageDigest sha = MessageDigest.getInstance("SHA-256");
                try (InputStream in = connection.getInputStream(); FileOutputStream out = new FileOutputStream(file)) {
                    final byte[] buffer = new byte[64 * 1024];
                    long got = 0;
                    int read, shown = -1;
                    while ((read = in.read(buffer)) > 0) {
                        if (cancelled[0]) throw new InterruptedException();
                        out.write(buffer, 0, read);
                        sha.update(buffer, 0, read);
                        got += read;
                        final int percent = total > 0 ? (int) (got * 100 / total) : 0;
                        if (percent != shown) {
                            shown = percent;
                            final long mb = got / (1024 * 1024);
                            AndroidUtilities.runOnUIThread(() -> {
                                bar.setProgress(percent);
                                label.setText(percent + "% · " + mb + " MB");
                            });
                        }
                    }
                } finally {
                    connection.disconnect();
                }
                if (release.shaUrl != null) {
                    final String expected = new String(get(release.shaUrl, 4096), "UTF-8").trim().split("\\s+")[0].toLowerCase(Locale.ROOT);
                    final StringBuilder hex = new StringBuilder();
                    for (byte b : sha.digest()) hex.append(String.format(Locale.US, "%02x", b & 0xff));
                    if (!hex.toString().equals(expected)) {
                        failure = TgLang.tr("Файл обновления повреждён");
                        file.delete();
                    }
                }
            } catch (InterruptedException e) {
                failure = "";
                if (file != null) file.delete();
            } catch (Throwable e) {
                FileLog.e(e);
                failure = TgLang.tr("Не удалось загрузить обновление");
                if (file != null) file.delete();
            }
            final String error = failure;
            final File done = file;
            AndroidUtilities.runOnUIThread(() -> {
                downloading = false;
                try {
                    dialog.dismiss();
                } catch (Exception ignore) {
                }
                if (error != null) {
                    if (error.length() > 0) Toast.makeText(ApplicationLoader.applicationContext, error, Toast.LENGTH_LONG).show();
                    return;
                }
                if (canInstall(activity)) {
                    install(activity, done);
                } else {
                    askPermission(activity, done);
                }
            });
        });
    }

    private static boolean canInstall(Context context) {
        return Build.VERSION.SDK_INT < 26 || context.getPackageManager().canRequestPackageInstalls();
    }

    // Android asks once to let the app install apps; the file waits and is installed when the user comes back.
    private static void askPermission(Activity activity, File file) {
        readyApk = file;
        try {
            new AlertDialog.Builder(activity)
                    .setTitle(TgLang.tr("Обновить"))
                    .setMessage(TgLang.tr("Разрешите TGMusic устанавливать приложения, чтобы обновиться."))
                    .setPositiveButton(TgLang.tr("Открыть настройки"), (d, w) -> {
                        try {
                            activity.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                                    Uri.parse("package:" + activity.getPackageName())));
                        } catch (Exception e) {
                            FileLog.e(e);
                        }
                    })
                    .setNegativeButton(TgLang.tr("Позже"), null)
                    .show();
        } catch (Exception e) {
            FileLog.e(e);
        }
    }

    private static void install(Activity activity, File file) {
        try {
            final Uri uri = FileProvider.getUriForFile(activity, activity.getPackageName() + ".provider", file);
            final Intent intent = new Intent(Intent.ACTION_VIEW)
                    .setDataAndType(uri, "application/vnd.android.package-archive")
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            activity.startActivity(intent);
        } catch (Exception e) {
            FileLog.e(e);
            Toast.makeText(ApplicationLoader.applicationContext, TgLang.tr("Не удалось загрузить обновление"), Toast.LENGTH_LONG).show();
        }
    }
}
