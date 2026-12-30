#include "ui.h"
#include <memory>
#include "hw/clock.h"
#include "hw/power.h"
#include "net/ble.h"
#include "net/web.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "session.h"
#include "debug.h"

static std::vector<std::unique_ptr<Screen>> stack;
static std::vector<std::unique_ptr<Screen>> trash;
static bool dirty = true;
static bool clean = false;

void Screen::on_back()
{
    ui_pop();
}

// ============================================================
// Stack
// ============================================================

void ui_push(Screen *screen)
{
    stack.emplace_back(screen);
    ui_dirty();
}

void ui_pop()
{
    if (stack.size() <= 1) return;
    trash.push_back(std::move(stack.back()));
    stack.pop_back();
    ui_dirty();
}

void ui_replace(Screen *screen)
{
    if (!stack.empty()) {
        trash.push_back(std::move(stack.back()));
        stack.pop_back();
    }
    ui_push(screen);
}

void ui_pop_to_root()
{
    while (stack.size() > 1) ui_pop();
}

Screen *ui_top()     { return stack.empty() ? nullptr : stack.back().get(); }
bool ui_is_root()    { return stack.size() <= 1; }
void ui_collect_garbage() { trash.clear(); }

void ui_dirty(bool clean_refresh)
{
    dirty = true;
    clean |= clean_refresh;
}

// ============================================================
// Frame
// ============================================================

#if SCREEN_H >= 400
// ── 3.97" status bar ────────────────────────────────────────

static void draw_battery(int x, int y, int percent, bool charging)
{
    GFXcanvas1 &g = gfx();
#ifdef LIGHT_UI
    // Thin rounded outline with a slim level bar
    g.drawRoundRect(x, y + 1, 30, 14, 4, INK);
    g.fillRoundRect(x + 31, y + 5, 2, 6, 1, INK);
    if (percent > 0) g.fillRoundRect(x + 3, y + 4, max(2, 24 * percent / 100), 8, 2, INK);
    if (charging) {
        g.fillTriangle(x + 17, y + 2, x + 10, y + 9, x + 15, y + 9, PAPER);
        g.fillTriangle(x + 13, y + 14, x + 20, y + 7, x + 15, y + 7, PAPER);
    }
    return;
#endif
    g.drawRect(x, y, 30, 16, INK);
    g.fillRect(x + 30, y + 4, 3, 8, INK);
    if (percent > 0) g.fillRect(x + 2, y + 2, 26 * percent / 100, 12, INK);
    if (charging) {
        g.fillTriangle(x + 17, y + 1, x + 10, y + 9, x + 15, y + 9, PAPER);
        g.fillTriangle(x + 13, y + 15, x + 20, y + 7, x + 15, y + 7, PAPER);
    }
}

static void draw_status_bar()
{
#ifdef LIGHT_UI
    draw_text(MARGIN, 30, clock_format("%H:%M").c_str(), FONT_MEDIUM);
#else
    draw_text(MARGIN, 30, clock_format("%H:%M").c_str(), FONT_BOLD);
#endif

    String center = session_active() ? String("REC") : ble_status_short();
    if (center.isEmpty()) center = worker_status_short();
    if (!center.isEmpty()) draw_text_centered(29, center.c_str(), FONT_SMALL);

    PowerStatus p = power_status();
    int x = SCREEN_W - MARGIN - 33;
    if (p.battery_percent >= 0) {
        draw_battery(x, 12, p.battery_percent, p.charging);
        String pct = String(p.battery_percent) + "%";
        x -= text_width(pct.c_str(), FONT_SMALL) + 8;
        draw_text(x, 29, pct.c_str(), FONT_SMALL);
    } else {
        x += 33 - text_width("USB", FONT_SMALL);
        draw_text(x, 29, "USB", FONT_SMALL);
    }
    const char *net = web_active() ? "Web" : wifi_connected() ? "Wi-Fi" : ble_connected() ? "BT" : nullptr;
    if (net) {
        x -= text_width(net, FONT_SMALL) + 14;
        draw_text(x, 29, net, FONT_SMALL);
    }
#ifndef LIGHT_UI
    gfx().fillRect(0, STATUS_H, SCREEN_W, 2, INK);
#endif
}

#else
// ── 1.54" status bar ────────────────────────────────────────

static void draw_battery(int x, int y, int percent, bool charging)
{
    GFXcanvas1 &g = gfx();
    g.drawRect(x, y, 17, 9, INK);
    g.fillRect(x + 17, y + 2, 2, 5, INK);
    if (percent > 0) g.fillRect(x + 2, y + 2, 13 * percent / 100, 5, INK);
}

static void draw_status_bar()
{
    const int base = STATUS_H - 6;  // text baseline
    int left = draw_text(MARGIN, base, clock_format("%H:%M").c_str(), FONT_BOLD);

    // Right: battery percentage and icon, or USB
    PowerStatus p = power_status();
    int x = SCREEN_W - MARGIN;
    if (p.battery_percent >= 0) {
        x -= 19;
        draw_battery(x, base - 8, p.battery_percent, p.charging);
        String pct = String(p.battery_percent) + "%";
        x -= text_width(pct.c_str(), FONT_SMALL) + 4;
        draw_text(x, base, pct.c_str(), FONT_SMALL);
    } else {
        x -= text_width("USB", FONT_SMALL);
        draw_text(x, base, "USB", FONT_SMALL);
    }

    if (session_active()) {
        int w = 11 + text_width("REC", FONT_BOLD);
        int rx = (SCREEN_W - w) / 2;
        gfx().fillCircle(rx + 3, base - 4, 3, INK);
        draw_text(rx + 11, base, "REC", FONT_BOLD);
    } else if (const char *net = web_active() ? "Web" : wifi_connected() ? "Wi-Fi" : ble_connected() ? "BT" : nullptr) {
        int nx = x - 10 - text_width(net, FONT_SMALL);
        if (nx > left + 8) draw_text(nx, base, net, FONT_SMALL);
    }

    gfx().fillRect(0, STATUS_H, SCREEN_W, 1, INK);
}

#endif

void ui_render(bool force)
{
    if (!dirty && !force) return;
    Screen *top = ui_top();
    display_clear();
    if (!top || top->status_bar()) {
        debug_stage = "render: status bar";
        draw_status_bar();
    }
    if (top) {
        debug_stage = "render: screen";
        top->draw();
        const char *hint = T(top->hint());
        if (hint && *hint) {
#if defined(LIGHT_UI)
            // no rule: the hint floats at the bottom
#elif SCREEN_H >= 400
            gfx().fillRect(0, HINT_Y - 28, SCREEN_W, 1, INK);
#else
            gfx().fillRect(0, HINT_Y - 13, SCREEN_W, 1, INK);
#endif
            draw_text_centered(HINT_Y, hint, FONT_SMALL);
        }
    }
    debug_stage = "render: display_update";
    display_update(clean, top ? top->auto_clean() : true);
    dirty = clean = false;
}

// ============================================================
// Widgets
// ============================================================

String fit_text(const String &text, Font font, int width)
{
    if (text_width(text.c_str(), font) <= width) return text;
    String t = text;
    while (t.length() > 1 && text_width((t + "...").c_str(), font) > width) {
        int cut = t.length() - 1;
        while (cut > 0 && (t[cut] & 0xC0) == 0x80) cut--;  // keep UTF-8 sequences whole
        t.remove(cut);
    }
    t.trim();
    return t + "...";
}

void draw_button(const Rect &r, const String &label, bool filled, Font font)
{
    GFXcanvas1 &g = gfx();
#ifdef LIGHT_UI
    // Pill: filled for the main action, a hairline outline otherwise
    int radius = r.h / 2;
    if (font == FONT_BOLD) font = FONT_MEDIUM;
    if (filled) g.fillRoundRect(r.x, r.y, r.w, r.h, radius, INK);
    else g.drawRoundRect(r.x, r.y, r.w, r.h, radius, INK);
#else
    int radius = min(14, r.h / 2);
    if (filled) g.fillRoundRect(r.x, r.y, r.w, r.h, radius, INK);
    else {
        g.drawRoundRect(r.x, r.y, r.w, r.h, radius, INK);
        g.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, radius - 1, INK);
    }
#endif
    String t = fit_text(T(label.c_str()), font, r.w - 16);
    draw_text(r.x + (r.w - text_width(t.c_str(), font)) / 2, r.y + (r.h + font_ascent(font)) / 2 - 1, t.c_str(), font,
              filled ? PAPER : INK);
}

#ifdef HAS_TOUCH
#define BACK_W  44
bool back_zone(int x, int y)
{
    return !ui_is_root() && x < BACK_W + MARGIN && y > STATUS_H && y < CONTENT_TOP;
}

// A thin chevron left of the title
static void draw_back_arrow(int cy)
{
    GFXcanvas1 &g = gfx();
    int cx = MARGIN + 12;
    for (int t = 0; t <= 1; t++) {
        g.drawLine(cx + 8 + t, cy - 14, cx - 4 + t, cy, INK);
        g.drawLine(cx - 4 + t, cy, cx + 8 + t, cy + 14, INK);
    }
}
#else
bool back_zone(int, int) { return false; }
#endif

void draw_title(const String &title, const String &subtitle)
{
#if SCREEN_H >= 400
    int x = MARGIN;
#ifdef HAS_TOUCH
    if (!ui_is_root()) {
        draw_back_arrow(TITLE_Y - 9 - (subtitle.isEmpty() ? 0 : 12));
        x += BACK_W;
    }
#endif
    String t = fit_text(T(title.c_str()), FONT_TITLE, SCREEN_W - MARGIN - x);
    draw_text(x, TITLE_Y - (subtitle.isEmpty() ? 0 : 12), t.c_str(), FONT_TITLE);
    if (!subtitle.isEmpty())
        draw_text(x, TITLE_Y + 16, fit_text(T(subtitle.c_str()), FONT_SMALL, SCREEN_W - MARGIN - x).c_str(), FONT_SMALL);
#else
    String t = fit_text(T(title.c_str()), FONT_TITLE, SCREEN_W - 2 * MARGIN);
    draw_text(MARGIN, TITLE_Y - (subtitle.isEmpty() ? 0 : 4), t.c_str(), FONT_TITLE);
    if (!subtitle.isEmpty())
        draw_text(MARGIN, TITLE_Y + 10, fit_text(T(subtitle.c_str()), FONT_SMALL, SCREEN_W - 2 * MARGIN).c_str(), FONT_SMALL);
#endif
}

int draw_paragraph(int x, int y, int width, const String &text, Font font, int max_y)
{
    int lh = line_height(font);
    for (const String &line : wrap_text(text, font, width)) {
        if (y + lh > max_y) break;
        draw_text(x, y + font_ascent(font), line.c_str(), font);
        y += lh;
    }
    return y;
}

// ---- ListView ----

void ListView::draw()
{
    GFXcanvas1 &g = gfx();
    if (items.empty()) {
        draw_paragraph(MARGIN, top + 20, SCREEN_W - 2 * MARGIN, T(empty_text.c_str()), FONT_BODY, bottom);
        return;
    }
    bool two_lines = false;
    for (const Item &it : items) two_lines |= !it.subtitle.isEmpty();

#if SCREEN_H >= 400
    int row_h = two_lines ? 84 : 66;
    int rows = max(1, (bottom - top) / row_h);
    int first = (selected / rows) * rows;
    int corner = 10;
    int pad_x = 8;
    int pad_y = 3;

    for (int i = first; i < (int)items.size() && i < first + rows; i++) {
        int y = top + (i - first) * row_h;
        bool sel = is_highlighted(i);
        uint16_t fg = sel ? PAPER : INK;
#ifdef LIGHT_UI
        // Open rows with hairline separators; the selected one is a soft filled card
        Font tf = FONT_MEDIUM;
        corner = 18;
        if (sel) g.fillRoundRect(MARGIN - pad_x, y + pad_y, SCREEN_W - 2 * MARGIN + 2 * pad_x,
                                 row_h - 2 * pad_y, corner, INK);
        else if (i + 1 < first + rows && i + 1 < (int)items.size() && !is_highlighted(i + 1))
            g.drawFastHLine(MARGIN + 6, y + row_h - 1, SCREEN_W - 2 * MARGIN - 12, INK);
#else
        Font tf = FONT_BOLD;
        if (sel) g.fillRoundRect(MARGIN - pad_x, y + pad_y, SCREEN_W - 2 * MARGIN + 2 * pad_x,
                                 row_h - 2 * pad_y, corner, INK);
        else     g.drawRoundRect(MARGIN - pad_x, y + pad_y, SCREEN_W - 2 * MARGIN + 2 * pad_x,
                                 row_h - 2 * pad_y, corner, INK);
#endif

        String title = fit_text(items[i].title, tf, SCREEN_W - 2 * MARGIN - 2 * pad_x);
        int ty = two_lines ? y + 12 + font_ascent(tf) : y + (row_h + font_ascent(tf)) / 2;
        draw_text(MARGIN + 6, ty, title.c_str(), tf, fg);
        if (two_lines)
            draw_text(MARGIN + 6, ty + line_height(FONT_SMALL) + 4,
                      fit_text(items[i].subtitle, FONT_SMALL, SCREEN_W - 2 * MARGIN - 12).c_str(), FONT_SMALL, fg);
    }

    int pages = (items.size() + rows - 1) / rows;
    if (pages > 1) {
        String p = String(first / rows + 1) + "/" + String(pages);
        draw_text(SCREEN_W - MARGIN - text_width(p.c_str(), FONT_SMALL), top + rows * row_h + 20, p.c_str(), FONT_SMALL);
    }
#else
    // Unframed rows; the selected one is inverted. A thin scrollbar on the
    // right shows the position when the list has more rows than fit.
    int row_h = two_lines ? 34 : 26;
    int rows = max(1, (bottom - top) / row_h);
    int first = (selected / rows) * rows;
    bool scroll = (int)items.size() > rows;
    int rx = MARGIN - 4;
    int rw = SCREEN_W - 2 * rx - (scroll ? 6 : 0);
    int tx = rx + 6, tw = rw - 12;

    for (int i = first; i < (int)items.size() && i < first + rows; i++) {
        int y = top + (i - first) * row_h;
        bool sel = i == selected;
        uint16_t fg = sel ? PAPER : INK;
        if (sel) g.fillRoundRect(rx, y + 1, rw, row_h - 2, 5, INK);

        String title = fit_text(items[i].title, FONT_BOLD, tw);
        if (!items[i].subtitle.isEmpty()) {
            int ty = y + 4 + font_ascent(FONT_BOLD);
            draw_text(tx, ty, title.c_str(), FONT_BOLD, fg);
            draw_text(tx, ty + 14, fit_text(items[i].subtitle, FONT_SMALL, tw).c_str(), FONT_SMALL, fg);
        } else {
            draw_text(tx, y + (row_h + font_ascent(FONT_BOLD)) / 2, title.c_str(), FONT_BOLD, fg);
        }
    }

    if (scroll) {
        int track_h = rows * row_h - 2;
        int x = SCREEN_W - rx - 2;
        g.drawFastVLine(x, top + 1, track_h, INK);
        int n = items.size();
        int thumb_h = max(8, track_h * rows / n);
        int thumb_y = top + 1 + (track_h - thumb_h) * first / max(1, n - rows);
        g.fillRect(x - 1, thumb_y, 3, thumb_h, INK);
    }
#endif
}

static int list_row_h(const std::vector<ListView::Item> &items)
{
    bool two_lines = false;
    for (const ListView::Item &it : items) two_lines |= !it.subtitle.isEmpty();
#if SCREEN_H >= 400
    return two_lines ? 84 : 66;
#else
    return two_lines ? 34 : 26;
#endif
}

int ListView::rows_per_page() const
{
    return max(1, (bottom - top) / list_row_h(items));
}

int ListView::hit(int x, int y) const
{
    if (items.empty() || y < top || x < MARGIN - 8 || x > SCREEN_W - MARGIN + 8) return -1;
    int row_h = list_row_h(items);
    int rows = rows_per_page();
    int first = (selected / rows) * rows;
    int i = first + (y - top) / row_h;
    if ((y - top) / row_h >= rows || i >= (int)items.size()) return -1;
    return i;
}

int ListView::on_touch(const TouchEvent &ev, bool &handled)
{
    handled = false;
    if (items.empty()) return -1;
    int n = items.size(), rows = rows_per_page();
    if (ev.gesture == TOUCH_SWIPE_UP || ev.gesture == TOUCH_SWIPE_DOWN) {
        int first = (selected / rows) * rows;
        first += ev.gesture == TOUCH_SWIPE_UP ? rows : -rows;
        if (first < 0 || first >= n) return -1;
        selected = first;
        handled = true;
        return -1;
    }
    if (ev.gesture != TOUCH_TAP && ev.gesture != TOUCH_LONG) return -1;
    int i = hit(ev.x, ev.y);
    if (i < 0) return -1;
    selected = i;
    highlight = false;
    handled = true;
    return i;
}

bool ListView::on_button(const ButtonEvent &ev)
{
    if (items.empty()) return false;
    int n = items.size();
    // The first button press only shows where the selection is
    if (!highlight && (ev.id == BTN_UP || ev.id == BTN_DOWN || (ev.id == BTN_OK && ev.action == BTN_CLICK))) {
        highlight = true;
        return true;
    }
    if (ev.id == BTN_UP)   { selected = (selected + n - 1) % n; return true; }
    if (ev.id == BTN_DOWN) { selected = (selected + 1) % n; return true; }
    return false;
}

// ---- Section header ----

#if SCREEN_H >= 400
#define SECTION_H        34   // label, hairline and the room below it
#define SECTION_GAP      26   // above a header that follows other text
#define FIELD_GAP        10   // below a field's value
#define HEADING_GAP      10   // above a heading in markdown
#define PARAGRAPH_GAP    10   // for a blank line in markdown
#else
#define SECTION_H        16
#define SECTION_GAP      8
#define FIELD_GAP        4
#define HEADING_GAP      4
#define PARAGRAPH_GAP    4
#endif

int section_header_height()
{
    return SECTION_H;
}

int draw_section_header(int y, const String &label, const String &right)
{
    GFXcanvas1 &g = gfx();
    // Capitals, ä -> Ä and the like included (ß stays)
    String upper = T(label.c_str());
    for (size_t i = 0; i < upper.length(); i++) {
        uint8_t c = upper[i];
        if (c < 0x80) upper.setCharAt(i, toupper(c));
        else if (c == 0xC3 && i + 1 < upper.length()) {
            uint8_t next = upper[i + 1];
            if (next >= 0xA0 && next <= 0xBE && next != 0xB7) upper.setCharAt(i + 1, next - 0x20);
            i++;
        }
    }
#if SCREEN_H >= 400
    // Spaced-out capitals (drawn twice, a pixel apart, to make them bolder), a note on
    // the right, a rule below
    int base = y + 18;
    int x = MARGIN;
    for (size_t i = 0; i < upper.length();) {
        String ch = upper.substring(i, i + utf8_char_length(upper[i]));
        draw_text(x + 1, base, ch.c_str(), FONT_SMALL);
        x = draw_text(x, base, ch.c_str(), FONT_SMALL) + 4;
        i += ch.length();
    }
    int line_y = y + 25;
#else
    int base = y + 9;
    int x = draw_text(MARGIN, base, upper.c_str(), FONT_SMALL);
    int line_y = y + 12;
#endif
    if (!right.isEmpty()) {
        String r = fit_text(T(right.c_str()), FONT_SMALL, SCREEN_W - MARGIN - x - 16);
        draw_text(SCREEN_W - MARGIN - text_width(r.c_str(), FONT_SMALL), base, r.c_str(), FONT_SMALL);
    }
    g.drawFastHLine(MARGIN, line_y, SCREEN_W - 2 * MARGIN, INK);
#if SCREEN_H >= 400
    g.drawFastHLine(MARGIN, line_y + 1, SCREEN_W - 2 * MARGIN, INK);
#endif
    return SECTION_H;
}

// ---- Markdown lines ----

// Nesting deeper than this is drawn at the deepest level, so the text keeps some width
#define MD_MAX_LEVELS  6

// The room for a list marker: about one and a half letters, so each level stands out
static int marker_width(Font font) { return max(12, font_ascent(font) * 3 / 2); }

MdLine MdLines::next(const String &raw)
{
    MdLine m;
    m.font = body;
    // Leading indent in columns (a tab goes to the next multiple of 4)
    int col = 0, i = 0;
    while (i < (int)raw.length() && (raw[i] == ' ' || raw[i] == '\t')) {
        col += raw[i] == '\t' ? 4 - col % 4 : 1;
        i++;
    }
    String line = raw.substring(i);
    line.trim();
    line.replace("**", "");
    if (line.isEmpty()) {   // a blank line doesn't end a list: items can have gaps
        m.blank = true;
        return m;
    }
    if (line.startsWith("#")) {
        while (line.startsWith("#")) line.remove(0, 1);
        line.trim();
        m.text = line;
        m.font = FONT_BOLD;
        m.heading = true;
        levels.clear();
        return m;
    }

    // A list marker: "- ", "* ", "+ ", "1. " or "1) ", then maybe a task box
    ListMarker marker = MARK_NONE;
    int skip = 0;
    char c = line[0];
    if ((c == '-' || c == '*' || c == '+') && line.length() > 1 && line[1] == ' ') {
        marker = MARK_DOT;
        skip = 2;
    } else {
        int d = 0;
        while (d < (int)line.length() && d < 3 && isdigit((unsigned char)line[d])) d++;
        if (d > 0 && d + 1 < (int)line.length() && (line[d] == '.' || line[d] == ')') && line[d + 1] == ' ') {
            marker = MARK_TEXT;
            m.marker_text = line.substring(0, d + 1);
            skip = d + 2;
        }
    }
    if (marker == MARK_DOT) {
        String rest = line.substring(skip);
        if (rest.startsWith("[ ] ")) { marker = MARK_BOX; skip += 4; }
        else if (rest.startsWith("[x] ") || rest.startsWith("[X] ")) { marker = MARK_BOX_DONE; skip += 4; }
    }

    if (marker != MARK_NONE) {
        line = line.substring(skip);
        line.trim();
        // Siblings and items further left close the deeper levels
        while (!levels.empty() && levels.back().col >= col) levels.pop_back();
        if ((int)levels.size() >= MD_MAX_LEVELS) levels.pop_back();
        int level = levels.size();
        m.marker_x = levels.empty() ? 0 : levels.back().text_x;
        int w = marker_width(body);
        if (marker == MARK_TEXT) w = max(w, text_width(m.marker_text.c_str(), body) + max(6, font_ascent(body) / 2));
        m.text_x = min(m.marker_x + w, width / 2);
        if (marker == MARK_DOT && level % 2) marker = MARK_RING;
        m.marker = marker;
        levels.push_back({col, m.text_x});
    } else if (col > 0 && !levels.empty()) {
        // An indented paragraph belongs to the item it is indented under
        while (levels.size() > 1 && levels.back().col >= col) levels.pop_back();
        m.text_x = levels.back().text_x;
    } else {
        levels.clear();
    }
    if (line.startsWith("_") && line.endsWith("_") && line.length() > 1) line = line.substring(1, line.length() - 1);
    m.text = line;
    return m;
}

void draw_list_marker(int x, int baseline, Font font, ListMarker marker, const char *text)
{
    GFXcanvas1 &g = gfx();
    int asc = font_ascent(font);
    int mid = baseline - asc * 2 / 5;
    int r = max(2, asc / 5);
    switch (marker) {
    case MARK_DOT:  g.fillCircle(x + r + 2, mid, r, INK); break;
    case MARK_RING: g.drawCircle(x + r + 2, mid, r, INK); break;
    case MARK_BOX:
    case MARK_BOX_DONE: {
        int s = max(7, asc * 3 / 4);
        g.drawRect(x + 1, baseline - s, s, s, INK);
        if (marker == MARK_BOX_DONE) {
            g.drawLine(x + 3, baseline - s / 2, x + s / 2, baseline - 3, INK);
            g.drawLine(x + s / 2, baseline - 3, x + s - 2, baseline - s + 2, INK);
        }
        break;
    }
    case MARK_TEXT: draw_text(x, baseline, text, font); break;
    default: break;
    }
}

// ---- TextView ----

void TextView::clear()
{
    text = "";
    entries.clear();
    paginated = false;
    current = 0;
}

void TextView::push(Kind kind, const String &line, Font font, int space, ListMarker marker, int marker_x,
                    int text_x)
{
    entries.push_back({(uint32_t)text.length(), (uint8_t)kind, (uint8_t)font, (uint8_t)constrain(space, 0, 255),
                       (uint8_t)marker, (uint8_t)constrain(marker_x, 0, 255), (uint8_t)constrain(text_x, 0, 255)});
    text += line;
    text += '\n';
    paginated = false;
}

void TextView::add(const String &para, Font font)
{
    for (const String &line : wrap_text(para, font, SCREEN_W - 2 * MARGIN)) push(LINE, line, font);
}

void TextView::add_header(const String &label, const String &right)
{
    if (!entries.empty()) add_space(SECTION_GAP);
    push(HEADER, label + '\t' + right);   // translated when drawn
}

void TextView::add_field(const String &label, const String &value)
{
    add(T(label.c_str()), FONT_SMALL);
    add(value);
    add_space(FIELD_GAP);
}

void TextView::add_space(int px)
{
    // Spaces don't add up: the larger one wins
    if (!entries.empty() && entries.back().kind == SPACE) {
        entries.back().space = max<int>(entries.back().space, px);
        return;
    }
    push(SPACE, String(), FONT_BODY, px);
}

void TextView::add_markdown(const String &md)
{
    int width = SCREEN_W - 2 * MARGIN;
    MdLines parser(FONT_BODY, width);
    bool first = true;
    int pos = 0;
    while (pos <= (int)md.length()) {
        int nl = md.indexOf('\n', pos);
        MdLine m = parser.next(md.substring(pos, nl < 0 ? md.length() : nl));
        pos = nl < 0 ? md.length() + 1 : nl + 1;

        // A blank line is a small gap, not a whole empty line
        if (m.blank) {
            if (!first) add_space(PARAGRAPH_GAP);
            continue;
        }
        if (m.heading && !first) add_space(HEADING_GAP);
        bool first_line = true;
        for (const String &l : wrap_text(m.text, m.font, width - m.text_x)) {
            if (first_line && m.marker == MARK_TEXT)
                push(LINE, m.marker_text + '\t' + l, m.font, 0, m.marker, m.marker_x, m.text_x);
            else
                push(LINE, l, m.font, 0, first_line ? m.marker : MARK_NONE, m.marker_x, m.text_x);
            first_line = false;
        }
        first = false;
    }
    // No gap left over at the end
    while (!entries.empty() && entries.back().kind == SPACE) {
        text.remove(entries.back().start);
        entries.pop_back();
    }
}

int TextView::height(const Entry &e) const
{
    if (e.kind == SPACE) return e.space;
    if (e.kind == HEADER) return SECTION_H;
    return line_height((Font)e.font);
}

void TextView::paginate()
{
    page_starts.clear();
    page_starts.push_back(0);
    int y = top;
    for (size_t i = 0; i < entries.size(); i++) {
        const Entry &e = entries[i];
        int h = height(e);
        // A header or heading needs at least one line of its section below it on the same page
        if (e.kind == HEADER || (e.kind == LINE && e.font == FONT_BOLD)) h += line_height(FONT_BODY);
        if (y + h > bottom && y > top) {
            // A page never starts with a gap
            while (i < entries.size() && entries[i].kind == SPACE) i++;
            if (i >= entries.size()) break;
            page_starts.push_back(i);
            y = top;
        }
        y += height(entries[i]);
    }
    paginated = true;
    current = constrain(current, 0, (int)page_starts.size() - 1);
}

int TextView::pages()
{
    if (!paginated) paginate();
    return page_starts.size();
}

void TextView::set_page(int p)
{
    current = constrain(p, 0, pages() - 1);
}

void TextView::draw()
{
    if (!paginated) paginate();
    size_t first = page_starts[current];
    size_t last = current + 1 < (int)page_starts.size() ? page_starts[current + 1] : entries.size();
    int y = top;
    for (size_t i = first; i < last; i++) {
        const Entry &e = entries[i];
        if (e.kind == LINE) {
            Font font = (Font)e.font;
            int end = text.indexOf('\n', e.start);
            int base = y + font_ascent(font);
            int start = e.start;
            if (e.marker == MARK_TEXT) {
                int tab = text.indexOf('\t', start);
                draw_list_marker(MARGIN + e.marker_x, base, font, MARK_TEXT, text.substring(start, tab).c_str());
                start = tab + 1;
            } else if (e.marker != MARK_NONE) {
                draw_list_marker(MARGIN + e.marker_x, base, font, (ListMarker)e.marker);
            }
            draw_text(MARGIN + e.text_x, base, text.substring(start, end).c_str(), font);
        } else if (e.kind == HEADER) {
            int end = text.indexOf('\n', e.start);
            int tab = text.indexOf('\t', e.start);
            draw_section_header(y, text.substring(e.start, tab), text.substring(tab + 1, end));
        }
        y += height(e);
    }
}

bool TextView::on_button(const ButtonEvent &ev)
{
    int n = pages();
    if (ev.id == BTN_UP && current > 0)       { current--; return true; }
    if (ev.id == BTN_DOWN && current + 1 < n) { current++; return true; }
    return false;
}
