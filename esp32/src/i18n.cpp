#include "i18n.h"
#include <algorithm>
#include <string.h>
#include <vector>

struct Translation {
    const char *en;
    const char *text;
};

// i18n_de.cpp
extern const Translation TRANSLATIONS_DE[];
extern const size_t TRANSLATIONS_DE_COUNT;

// Kept in RTC memory through deep sleep: the screen shown when a sleeping device switches
// itself off is drawn before the SD card (and config.json) is read
RTC_DATA_ATTR static Language rtc_language = LANG_EN;
static volatile Language language = LANG_EN;

void i18n_begin()
{
    i18n_set_language(rtc_language);
}

static void build_index();

void i18n_set_language(Language lang)
{
    if (lang == LANG_DE) build_index();
    language = lang < LANG_COUNT ? lang : LANG_EN;
    rtc_language = language;
}

Language i18n_language()
{
    return language;
}

Language language_from_code(const String &code)
{
    return code == "de" ? LANG_DE : LANG_EN;
}

const char *language_code(Language lang)
{
    return lang == LANG_DE ? "de" : "en";
}

const char *language_name(Language lang)
{
    return lang == LANG_DE ? "Deutsch" : "English";
}

// The German table sorted by its English text (the table itself keeps the order that is
// easiest to read). Built before German is first switched on, so readers never see it
// half done.
static std::vector<uint16_t> sorted_de;

static void build_index()
{
    if (!sorted_de.empty()) return;
    std::vector<uint16_t> index(TRANSLATIONS_DE_COUNT);
    for (size_t i = 0; i < TRANSLATIONS_DE_COUNT; i++) index[i] = i;
    std::sort(index.begin(), index.end(), [](uint16_t a, uint16_t b) {
        return strcmp(TRANSLATIONS_DE[a].en, TRANSLATIONS_DE[b].en) < 0;
    });
    sorted_de.swap(index);
}

const char *T(const char *en)
{
    if (language != LANG_DE || !en || !*en) return en;
    size_t lo = 0, hi = sorted_de.size();
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(TRANSLATIONS_DE[sorted_de[mid]].en, en);
        if (c == 0) return TRANSLATIONS_DE[sorted_de[mid]].text;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return en;
}

String TF(const char *en, const String &a1, const String &a2, const String &a3)
{
    const char *f = T(en);
    String out;
    out.reserve(strlen(f) + a1.length() + a2.length() + a3.length());
    for (const char *p = f; *p; p++) {
        if (p[0] == '%' && p[1] >= '1' && p[1] <= '3') {
            out += p[1] == '1' ? a1 : p[1] == '2' ? a2 : a3;
            p++;
        } else {
            out += *p;
        }
    }
    return out;
}

String TN(int n, const char *one, const char *many)
{
    return TF(n == 1 ? one : many, String(n));
}

String format_time(const char *fmt, const tm &t)
{
    static const char *const DE_DAYS[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};
    String f = fmt;
    if (language == LANG_DE && t.tm_wday >= 0 && t.tm_wday < 7) f.replace("%a", DE_DAYS[t.tm_wday]);
    char buf[64];
    size_t n = strftime(buf, sizeof(buf), f.c_str(), &t);
    buf[n] = 0;
    return buf;
}
