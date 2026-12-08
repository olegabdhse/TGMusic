package org.telegram.messenger;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Locale;

/*
TG Check: the texts of TG Check and TGMusic in the language chosen in Telegram (not the phone's),
as in the desktop app (window_lang.cpp). The texts are written in Russian in the code; the Russian
text is the key in assets/tgcheck_lang/<language>.json. Russian and Belarusian show the Russian text,
the languages below their own texts, all the others English (en.json). A text missing in a language
falls back to English, then to the Russian text itself.
Placeholders are %1, %2, … as on the desktop: TgLang.tr("Микс %1", number).
*/
public class TgLang {

    private static final String[] LANGUAGES = {
        "uk", "uz", "kk", "tr", "de", "pl", "es", "fr", "it", "pt-br", "id", "ar", "fa",
    };

    private static final HashMap<String, HashMap<String, String>> cache = new HashMap<>();

    /** The language of the texts: "" for Russian, one of LANGUAGES, or "en" for all the others. */
    public static String language() {
        String[] ids = null;
        try {
            final LocaleController.LocaleInfo info = LocaleController.getInstance().getCurrentLocaleInfo();
            if (info != null) {
                ids = new String[] { info.shortName != null ? info.getLangCode() : null, info.getBaseLangCode(), info.pluralLangCode };
            }
        } catch (Throwable ignore) {
        }
        if (ids == null) {
            ids = new String[] { Locale.getDefault().toLanguageTag() };
        }
        for (String id : ids) {
            if (id == null || id.isEmpty()) continue;
            final String lower = id.toLowerCase(Locale.US).replace('_', '-');
            if (lower.startsWith("ru") || lower.startsWith("be")) {
                return "";
            }
            final int dash = lower.indexOf('-');
            final String first = dash > 0 ? lower.substring(0, dash) : lower;
            for (String known : LANGUAGES) {
                // "pt-br" as it is; "de-at", "uk-custom" by the first part
                if (lower.equals(known) || (known.indexOf('-') < 0 && first.equals(known))) {
                    return known;
                }
            }
            // "pt-pt" and the other Portuguese: the Brazilian texts are close
            if (first.equals("pt")) {
                return "pt-br";
            }
        }
        return "en";
    }

    /** True when the texts are shown in Russian. */
    public static boolean russian() {
        return language().isEmpty();
    }

    /** The locale of Telegram's language, for dates in the texts. */
    public static Locale locale() {
        Locale locale = null;
        try {
            locale = LocaleController.getInstance().getCurrentLocale();
        } catch (Throwable ignore) {
        }
        return locale != null ? locale : Locale.getDefault();
    }

    private static synchronized HashMap<String, String> texts(String language) {
        HashMap<String, String> map = cache.get(language);
        if (map == null) {
            map = new HashMap<>();
            try (InputStream stream = ApplicationLoader.applicationContext.getAssets().open("tgcheck_lang/" + language + ".json")) {
                final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                final byte[] buffer = new byte[16384];
                int read;
                while ((read = stream.read(buffer)) > 0) {
                    bytes.write(buffer, 0, read);
                }
                final JSONObject object = new JSONObject(bytes.toString("UTF-8"));
                final java.util.Iterator<String> keys = object.keys();
                while (keys.hasNext()) {
                    final String key = keys.next();
                    final String value = object.optString(key, "");
                    if (!value.isEmpty()) map.put(key, value);
                }
            } catch (Exception e) {
                FileLog.e(e);
            }
            cache.put(language, map);
        }
        return map;
    }

    private static String lookup(String russian, String english) {
        final String language = language();
        if (language.isEmpty()) return russian;
        if (!language.equals("en")) {
            final String text = texts(language).get(russian);
            if (text != null) return text;
        }
        final String text = texts("en").get(russian);
        if (text != null) return text;
        return english != null ? english : russian;
    }

    /** The text for the language of Telegram; the Russian text is the key. */
    public static String tr(String russian) {
        return lookup(russian, null);
    }

    /** The same with %1, %2, … replaced by the values. */
    public static String tr(String russian, Object... args) {
        return fill(lookup(russian, null), args);
    }

    /** For the old helpers with both texts in the code: the English one is used when the files have nothing. */
    public static String trOr(String russian, String english) {
        return lookup(russian, english);
    }

    /**
     * A count with a word: the three Russian forms (1 песня, 2 песни, 5 песен) are the keys, each with %1.
     * Russian and Ukrainian follow the Russian rule, Polish its own, the others one / many.
     */
    public static String plural(int count, String one, String few, String many) {
        final String language = language();
        final int tens = Math.abs(count) % 100, ones = Math.abs(count) % 10;
        final String key;
        if (language.isEmpty() || language.equals("uk")) {
            key = tens >= 11 && tens <= 14 ? many : ones == 1 ? one : ones >= 2 && ones <= 4 ? few : many;
        } else if (language.equals("pl")) {
            key = count == 1 ? one : ones >= 2 && ones <= 4 && !(tens >= 12 && tens <= 14) ? few : many;
        } else {
            key = count == 1 ? one : many;
        }
        return tr(key, count);
    }

    private static String fill(String text, Object[] args) {
        if (args == null) return text;
        // from the last one, so %1 does not take the start of %10
        for (int i = args.length; i >= 1; i--) {
            text = text.replace("%" + i, String.valueOf(args[i - 1]));
        }
        return text;
    }
}
