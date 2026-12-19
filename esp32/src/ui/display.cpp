#include "display.h"
#include <U8g2_for_Adafruit_GFX.h>
#include "hw/epd.h"

#define PARTIALS_BEFORE_CLEAN  12
#if SCREEN_H >= 400
#define LINE_SPACING  6
#else
#define LINE_SPACING  3
#endif

static GFXcanvas1 *canvas;
static U8G2_FOR_ADAFRUIT_GFX u8g2;
static bool has_base = false;
static int partials = 0;
static bool flipped = false;

static const uint8_t *font_data(Font font)
{
#if defined(BOARD_STICKY_397)
    // Light, modern look: Free Universal regular, bold only for emphasis
    switch (font) {
    case FONT_SMALL:  return u8g2_font_fur14_tf;
    case FONT_BODY:   return u8g2_font_fur17_tf;
    case FONT_BOLD:   return u8g2_font_fub17_tf;
    case FONT_MEDIUM: return u8g2_font_fur20_tf;
    case FONT_TITLE:  return u8g2_font_fur30_tf;
    case FONT_DIGITS: return u8g2_font_fur42_tn;
    }
    return u8g2_font_fur17_tf;
#elif defined(SCREEN_LARGE)
    switch (font) {
    case FONT_MEDIUM: return u8g2_font_luBS18_te;
    case FONT_SMALL:  return u8g2_font_luBS14_te;
    case FONT_BODY:   return u8g2_font_luRS18_te;
    case FONT_BOLD:   return u8g2_font_luBS18_te;
    case FONT_TITLE:  return u8g2_font_luBS24_te;
    case FONT_DIGITS: return u8g2_font_fub42_tn;
    }
    return u8g2_font_luRS18_te;
#elif defined(BOARD_EPAPER_154)
    switch (font) {
    case FONT_MEDIUM: return u8g2_font_luBS10_te;
    case FONT_SMALL:  return u8g2_font_luRS08_te;
    case FONT_BODY:   return u8g2_font_luRS10_te;
    case FONT_BOLD:   return u8g2_font_luBS10_te;
    case FONT_TITLE:  return u8g2_font_luBS12_te;
    case FONT_DIGITS: return u8g2_font_fub25_tn;
    }
    return u8g2_font_luRS10_te;
#endif
}

#if defined(BOARD_STICKY_397)
#define FONT_LAST_CHAR  0xFF    // Latin-1
#else
#define FONT_LAST_CHAR  0x17F   // Latin Extended-A
#endif

// Characters the fonts have no glyph for are drawn as nothing and take no room, so text
// in another script came out blank. Typographic punctuation (from transcripts and AI
// summaries) is replaced by its plain form, anything else by "?".
static const char *fallback(uint32_t cp)
{
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032: case 0x2039: case 0x203A:
        return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0x2033:
        return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212:
        return "-";
    case 0x2026: return "...";
    case 0x2022: case 0x2023: case 0x2043: case 0x22C5: return "\u00B7";
    case 0x20AC: return "EUR";
    case 0x2122: return "TM";
    case 0x2192: return "->";
    case 0x2190: return "<-";
    case 0x2002: case 0x2003: case 0x2009: case 0x200A: case 0x202F: return " ";
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xFE0F: return "";
    }
    return "?";
}

// `text` with the characters the font lacks replaced; `text` itself (no copy) when it
// has none, which is the usual case
static const char *printable(const char *text, String &buf)
{
    const uint8_t *p = (const uint8_t *)text;
    while (*p && *p <= 0xC0 + (FONT_LAST_CHAR >> 6)) p++;  // ASCII, or 2 bytes up to FONT_LAST_CHAR
    if (!*p) return text;
    buf = "";
    buf.reserve(strlen(text) + 8);
    for (p = (const uint8_t *)text; *p;) {
        uint8_t b = *p;
        int n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        uint32_t cp = n == 1 ? b : n == 2 ? b & 0x1F : n == 3 ? b & 0x0F : b & 0x07;
        int i = 1;
        for (; i < n && (p[i] & 0xC0) == 0x80; i++) cp = (cp << 6) | (p[i] & 0x3F);
        if (i < n || (b >= 0x80 && b < 0xC0)) {  // broken sequence
            buf += '?';
            p += max(1, i);
            continue;
        }
        if (cp <= FONT_LAST_CHAR) buf.concat((const char *)p, n);
        else buf += fallback(cp);
        p += n;
    }
    return buf.c_str();
}

void display_begin()
{
    if (canvas) return;
    epd_begin();
    canvas = new GFXcanvas1(EPD_WIDTH, EPD_HEIGHT);
#if defined(BOARD_EPAPER_397)
    canvas->setRotation(3);  // portrait, as in the factory firmware
#elif defined(BOARD_STICKY_397)
    canvas->setRotation(flipped ? 1 : 3);  // portrait, top at the landscape picture's left
#endif
    u8g2.begin(*canvas);
    u8g2.setFontMode(1);
    display_clear();
}

void display_set_flipped(bool f)
{
    flipped = f;
#if defined(BOARD_STICKY_397)
    if (canvas) canvas->setRotation(flipped ? 1 : 3);
#endif
}

bool display_flipped()
{
    return flipped;
}

GFXcanvas1 &gfx()
{
    return *canvas;
}

void display_clear()
{
    canvas->fillScreen(PAPER);
}

int draw_text(int x, int y, const char *text, Font font, uint16_t color)
{
    u8g2.setFont(font_data(font));
    u8g2.setFontMode(1);  // transparent; setFont() silently turns this off
    u8g2.setForegroundColor(color);
    u8g2.setBackgroundColor(color == INK ? PAPER : INK);
    String buf;
    return x + u8g2.drawUTF8(x, y, printable(text, buf));
}

void draw_text_centered(int y, const char *text, Font font, uint16_t color)
{
    draw_text((SCREEN_W - text_width(text, font)) / 2, y, text, font, color);
}

int text_width(const char *text, Font font)
{
    u8g2.setFont(font_data(font));
    String buf;
    return u8g2.getUTF8Width(printable(text, buf));
}

int font_ascent(Font font)
{
    u8g2.setFont(font_data(font));
    return u8g2.getFontAscent();
}

int line_height(Font font)
{
    u8g2.setFont(font_data(font));
    return u8g2.getFontAscent() - u8g2.getFontDescent() + LINE_SPACING;
}

void draw_logo(int cx, int cy, int mark)
{
    GFXcanvas1 &g = *canvas;
    const char *word = "knowpod";
    int gap = mark / 4;
    int total = mark + gap + text_width(word, FONT_TITLE);
    int x = cx - total / 2;

    // Badge: black disc with a symmetric sound wave knocked out in white
    int r = mark / 2;
    g.fillCircle(x + r, cy, r, INK);
    static const float heights[] = {0.22f, 0.44f, 0.64f, 0.44f, 0.22f};
    int bar_w = max(3, mark / 11);
    int bar_gap = max(2, mark / 14);
    int bars_w = 5 * bar_w + 4 * bar_gap;
    int bx = x + r - bars_w / 2;
    for (float h : heights) {
        int bh = max(bar_w, (int)(h * mark));
        g.fillRoundRect(bx, cy - bh / 2, bar_w, bh, bar_w / 2, PAPER);
        bx += bar_w + bar_gap;
    }

    // Wordmark, vertically centered on the badge
    draw_text(x + mark + gap, cy + font_ascent(FONT_TITLE) / 2, word, FONT_TITLE);
}

// Appends `word` to `lines`, splitting it at UTF-8 character boundaries
// if it is wider than `width` on its own.
static void break_long_word(const String &word, Font font, int width, std::vector<String> &lines,
                            String &line)
{
    for (size_t i = 0; i < word.length();) {
        size_t len = 1;
        while (i + len < word.length() && (word[i + len] & 0xC0) == 0x80) len++;
        String ch = word.substring(i, i + len);
        if (!line.isEmpty() && text_width((line + ch).c_str(), font) > width) {
            lines.push_back(line);
            line = "";
        }
        line += ch;
        i += len;
    }
}

std::vector<String> wrap_text(const String &text, Font font, int width)
{
    std::vector<String> lines;
    int start = 0;
    while (start <= (int)text.length()) {
        int nl = text.indexOf('\n', start);
        String para = text.substring(start, nl < 0 ? text.length() : nl);
        start = nl < 0 ? text.length() + 1 : nl + 1;

        String line;
        int pos = 0;
        while (pos < (int)para.length()) {
            int sp = para.indexOf(' ', pos);
            String word = para.substring(pos, sp < 0 ? para.length() : sp);
            pos = sp < 0 ? para.length() : sp + 1;
            if (word.isEmpty()) continue;

            String candidate = line.isEmpty() ? word : line + " " + word;
            if (text_width(candidate.c_str(), font) <= width) {
                line = candidate;
                continue;
            }
            if (!line.isEmpty()) lines.push_back(line);
            line = "";
            if (text_width(word.c_str(), font) <= width)
                line = word;
            else
                break_long_word(word, font, width, lines, line);
        }
        lines.push_back(line);
    }
    return lines;
}

void display_update(bool clean, bool auto_clean)
{
    const uint8_t *fb = canvas->getBuffer();
    if (!has_base) {
        epd_show(fb, EPD_REFRESH_FULL);
        has_base = true;
        partials = 0;
    } else if (clean || (auto_clean && partials >= PARTIALS_BEFORE_CLEAN)) {
        epd_show(fb, EPD_REFRESH_FAST);
        partials = 0;
    } else {
        epd_show(fb, EPD_REFRESH_PARTIAL);
        partials++;
    }
}
