#pragma once

#include <Arduino.h>
#include <time.h>

// The language of the device's screens. English text in the code is the key: T("Settings")
// returns the German text while German is chosen, and the English text itself otherwise
// (or when no translation exists). The translations are in i18n_de.cpp.
//
// Text with values in it uses %1, %2 and %3 as placeholders, so a translation can put
// them where its grammar wants them: TF("Connected to %1", ssid).
//
// Some widgets translate their texts themselves, so constant texts can be passed as they
// are: hint(), draw_title(), draw_button(), make_message(), make_confirm(), make_menu()
// (titles and options; the callback still gets the English option), TextView headers and
// field labels, and ListView::empty_text. scripts/check_i18n.py lists texts without a
// German translation.
//
// The web page and log output stay English.

enum Language : uint8_t {
    LANG_EN,
    LANG_DE,
    LANG_COUNT
};

void i18n_begin();                                 // the language from before deep sleep
void i18n_set_language(Language lang);
Language i18n_language();
Language language_from_code(const String &code);   // "de" -> LANG_DE; unknown: English
const char *language_code(Language lang);          // "en", "de"
const char *language_name(Language lang);          // in its own language: "English", "Deutsch"

const char *T(const char *en);
String TF(const char *en, const String &a1, const String &a2 = String(), const String &a3 = String());
// "1 recording" / "2 recordings": `one` and `many` are English keys with %1 for the count
String TN(int n, const char *one, const char *many);

// strftime() with %a as the weekday abbreviation of the chosen language
String format_time(const char *fmt, const tm &t);
