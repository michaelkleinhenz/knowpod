#include "screens.h"
#include "app.h"
#include "audio/audio.h"
#include "net/live.h"
#include "proc/worker.h"
#include "session.h"
#include "store/config.h"
#include "store/recordings.h"

// ============================================================
// Recording in progress (buttons are handled globally in app.cpp)
// ============================================================

#if SCREEN_H >= 400
#define LIVE_REFRESH_MS   1000     // at most one e-ink update a second
#define CLEAN_EVERY_MS    600000   // a clean refresh now and then against ghosting
#define FOCUS_MS          5000     // how long an earlier change of the summary stays in view
#define FLASH_MS          1500     // how long a tapped Highlight button stays inverted
#define STRIP_TOP         (STATUS_H + 2)
#define STRIP_H           (HAS_BUTTONS_ROW ? 136 : 76)
#ifdef HAS_TOUCH
#define HAS_BUTTONS_ROW   1
#else
#define HAS_BUTTONS_ROW   0
#endif

// Which live sections are shown; Up/Down (or a swipe) cycle through them, and scroll
// the summary when it is shown alone
enum LiveLayout { SHOW_BOTH, SHOW_SUMMARY, SHOW_TRANSCRIPT };

// One rendered line of the summary
struct SummaryRow {
    String text;
    Font font;
    int indent;     // pixels from the margin
    bool bullet;    // a dot before the line
    int h;          // height in pixels
    bool operator==(const SummaryRow &o) const
    {
        return font == o.font && indent == o.indent && bullet == o.bullet && text == o.text;
    }
};
#endif

class RecordingScreen : public Screen {
public:
#if SCREEN_H >= 400
    RecordingScreen() : live(live_wanted()) {}
#endif

    void draw() override
    {
        SessionInfo info = session_info();
        GFXcanvas1 &g = gfx();

#if SCREEN_H >= 400
        if (live) {
            draw_live(info);
            return;
        }
        int cx = MARGIN + 14, cy = TITLE_Y - 11;
        if (pulse) g.fillCircle(cx, cy, 13, INK);
        else for (int r = 10; r <= 13; r++) g.drawCircle(cx, cy, r, INK);
        pulse = !pulse;
        draw_text(MARGIN + 40, TITLE_Y, T("Recording"), FONT_TITLE);
        if (input_locked()) draw_padlock(SCREEN_W - MARGIN - 24, TITLE_Y - 11, 24);

        draw_text_centered(250, format_duration(info.seconds).c_str(), FONT_DIGITS);
        if (!info.started.isEmpty())
            draw_text_centered(300, TF("since %1", info.started).c_str(), FONT_BODY);

        int y = 400;
        String hl = TN(info.highlights, "%1 highlight", "%1 highlights");
        if (info.last_highlight >= 0) hl += TF(", last at %1", format_duration(info.last_highlight));
        draw_text(MARGIN, y, hl.c_str(), FONT_BODY);

        y += line_height(FONT_BODY) + 8;
        String space = TF("SD card: %1 left", format_capacity(info.bytes_left));
        draw_text(MARGIN, y, space.c_str(), FONT_BODY);

        if (info.dropped_seconds > 0) {
            y += line_height(FONT_BODY) + 8;
            char dropped[64];
            snprintf(dropped, sizeof(dropped), T("Warning: %.1f s lost (slow SD card)"), info.dropped_seconds);
            draw_text(MARGIN, y, dropped, FONT_BOLD);
        }
#else
        int cx = MARGIN + 6, cy = TITLE_Y - 5;
        if (pulse) g.fillCircle(cx, cy, 6, INK);
        else for (int r = 4; r <= 6; r++) g.drawCircle(cx, cy, r, INK);
        pulse = !pulse;
        draw_text(MARGIN + 18, TITLE_Y, T("Recording"), FONT_TITLE);

        int y = CONTENT_TOP + 38;
        draw_text_centered(y, format_duration(info.seconds).c_str(), FONT_DIGITS);
        if (!info.started.isEmpty())
            draw_text_centered(y + 18, TF("since %1", info.started).c_str(), FONT_SMALL);

        y = CONTENT_BOTTOM - 22;
        String hl = TN(info.highlights, "%1 highlight", "%1 highlights");
        if (info.last_highlight >= 0) hl += TF(", last %1", format_duration(info.last_highlight));
        draw_text_centered(y, hl.c_str(), FONT_BODY);

        if (info.dropped_seconds > 0) {
            char dropped[48];
            snprintf(dropped, sizeof(dropped), T("%.1f s lost (slow SD card)"), info.dropped_seconds);
            draw_text_centered(y + 17, dropped, FONT_BOLD);
        } else {
            char space[32];
            snprintf(space, sizeof(space), T("SD card: %.0f h left"), info.hours_left);
            draw_text_centered(y + 17, space, FONT_SMALL);
        }
#endif
        shown_s = (uint32_t)info.seconds;
    }

    void on_button(const ButtonEvent &ev) override
    {
#if SCREEN_H >= 400
        if (!live) return;
        if (ev.action != BTN_CLICK && ev.action != BTN_REPEAT) return;
        if (ev.id != BTN_UP && ev.id != BTN_DOWN) return;
        // The full-screen summary scrolls; past its top or end the view switches
        if (layout == SHOW_SUMMARY && scroll_summary(ev.id == BTN_DOWN)) { ui_dirty(); return; }
        if (ev.action == BTN_REPEAT) return;   // holding a key scrolls, but doesn't flip views
        if (ev.id == BTN_UP)   set_layout((LiveLayout)((layout + 2) % 3));
        if (ev.id == BTN_DOWN) set_layout((LiveLayout)((layout + 1) % 3));
        ui_dirty();
#endif
    }
    void on_back() override {}

#ifdef HAS_TOUCH
    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP) {
            if (stop_rect().contains(ev.x, ev.y)) { stop_recording_from_ui(); return true; }
            if (highlight_rect().contains(ev.x, ev.y)) {
                session_highlight();
                // Flash the button: drawn inverted for a moment, so the tap is seen
                flash_until = millis() + FLASH_MS;
                if (!flash_until) flash_until = 1;
                ui_dirty();
                return true;
            }
            if (live && ev.y > STRIP_TOP + STRIP_H) {
                // Tap a section to show only it; tap again for both
                if (layout != SHOW_BOTH) set_layout(SHOW_BOTH);
                else set_layout(ev.y < split_y() ? SHOW_TRANSCRIPT : SHOW_SUMMARY);
                ui_dirty();
            }
        } else if (live && ev.gesture == TOUCH_SWIPE_UP) {
            on_button({BTN_DOWN, BTN_CLICK});
        } else if (live && ev.gesture == TOUCH_SWIPE_DOWN) {
            on_button({BTN_UP, BTN_CLICK});
        }
        return true;
    }
#endif

    // Redraw whenever the shown time changes, i.e. every second, or new live text came
    void tick() override
    {
#if SCREEN_H >= 400
        if (live) {
            uint32_t now = millis();
            if (now - last_draw < LIVE_REFRESH_MS) return;
            bool focus_over = focus_until && (int32_t)(now - focus_until) >= 0;
            bool flash_over = flash_until && (int32_t)(now - flash_until) >= 0;
            if (flash_over) flash_until = 0;
            if ((uint32_t)recorder_seconds() != shown_s || live_generation() != shown_generation || focus_over ||
                flash_over) {
                bool clean = now - last_clean > CLEAN_EVERY_MS;
                if (clean) last_clean = now;
                ui_dirty(clean);
            }
            return;
        }
#endif
        if ((uint32_t)recorder_seconds() != shown_s) ui_dirty();
    }

    // No periodic cleanup flashes while recording; a clean refresh follows when it stops
    bool auto_clean() override { return false; }
#ifdef HAS_ROCKER
    const char *hint() override { return live ? "BOOT: stop · Press: highlight · Rocker: view" : "BOOT: stop · Rocker press: highlight"; }
#elif defined(HAS_3KEYS)
    const char *hint() override
    {
        if (input_locked()) return "Locked · Double-click AI to unlock";
        if (config_lock_while_recording()) {
            if (!live) return "AI button: stop · Double-click: lock";
            return layout == SHOW_SUMMARY ? "Up/Down: scroll · AI: stop · 2× AI: lock"
                                          : "Up/Down: view · AI: stop · 2× AI: lock";
        }
        if (!live) return "AI button: stop";
        return layout == SHOW_SUMMARY ? "Up/Down: scroll · AI button: stop" : "Up/Down: switch view · AI button: stop";
    }
#else
    const char *hint() override { return "BOOT: stop · PWR: highlight"; }
#endif

private:
    uint32_t shown_s = 0;
    bool pulse = true;
#if SCREEN_H >= 400
    bool live = false;
    LiveLayout layout = SHOW_BOTH;
    uint32_t shown_generation = 0;
    uint32_t last_draw = 0;
    uint32_t last_clean = 0;
    uint32_t summary_at_s = 0;      // recording time when the summary last changed
    String last_summary, last_title;
    std::vector<SummaryRow> rows;   // the summary as rendered lines
    std::vector<bool> changed;      // per row: changed in the last update
    int changed_first = -1;         // the first row the last update changed
    uint32_t flash_until = 0;       // while set, the Highlight button is drawn inverted (tapped)
    uint32_t focus_until = 0;       // while set, the last change is marked (and shown if earlier)
    bool jump_shown = false;        // the view shows an earlier change instead of the end
    bool jump_done = false;         // that was shown; now the end, with its changes marked
    bool end_changed = false;       // the last change also touched lines at the end
    int scroll_first = -1;          // full-screen summary scrolled by hand: its first row; -1 follows the end
    int shown_first = 0;            // the first summary row last drawn
    int shown_next = 0;             // the first summary row that didn't fit below it

    void set_layout(LiveLayout l) { layout = l; scroll_first = -1; }
    int summary_end_first(int avail) const;
    bool scroll_summary(bool down);

    void update_summary(const LiveView &v);

    static Rect highlight_rect()
    {
        int w = (SCREEN_W - 3 * MARGIN) / 2;
        return {MARGIN, STRIP_TOP + 72, w, 54};
    }
    static Rect stop_rect()
    {
        int w = (SCREEN_W - 3 * MARGIN) / 2;
        return {SCREEN_W - MARGIN - w, STRIP_TOP + 72, w, 54};
    }
    static int sections_top() { return STRIP_TOP + STRIP_H + 4; }
    static int sections_bottom() { return HINT_Y - 30; }
    int split_y() const { return sections_top() + (sections_bottom() - sections_top()) * 45 / 100; }

    void draw_live(const SessionInfo &info);
    void draw_lock_banner();
    void draw_padlock(int x, int cy, int w);
    void draw_strip(const SessionInfo &info, const LiveView &v);
    void draw_section_header(int y, const char *label, const String &right);
    void draw_transcript(int top, int bottom, const LiveView &v);
    void draw_summary(int top, int bottom, const LiveView &v);
#else
    static constexpr bool live = false;
#endif
};

#if SCREEN_H >= 400

void RecordingScreen::draw_live(const SessionInfo &info)
{
    LiveView v = live_view();
    shown_s = (uint32_t)info.seconds;
    shown_generation = live_generation();
    last_draw = millis();
    if (!last_clean) last_clean = last_draw;
    if (v.summary != last_summary || v.summary_title != last_title) {
        last_summary = v.summary;
        last_title = v.summary_title;
        summary_at_s = shown_s;
        update_summary(v);
    }
    if (focus_until && (int32_t)(millis() - focus_until) >= 0) {
        // After showing an earlier change, show the end, marked too if it changed
        focus_until = 0;
        if (jump_shown && end_changed && !jump_done) {
            jump_done = true;
            focus_until = millis() + FOCUS_MS;
            if (!focus_until) focus_until = 1;
        }
    }

    draw_strip(info, v);

    int top = sections_top(), bottom = sections_bottom();
    if (layout == SHOW_BOTH) {
        int split = split_y();
        draw_transcript(top, split, v);
        draw_summary(split + 8, bottom, v);
    } else if (layout == SHOW_TRANSCRIPT) {
        draw_transcript(top, bottom, v);
    } else {
        draw_summary(top, bottom, v);
    }
}

// Compact status: pulsing dot, elapsed time, highlights, live state (and touch buttons)
void RecordingScreen::draw_strip(const SessionInfo &info, const LiveView &v)
{
    GFXcanvas1 &g = gfx();
    int y = STRIP_TOP;
    int cx = MARGIN + 14, cy = y + 34;
    if (pulse) g.fillCircle(cx, cy, 13, INK);
    else for (int r = 10; r <= 13; r++) g.drawCircle(cx, cy, r, INK);
    pulse = !pulse;
    draw_text(MARGIN + 38, cy + 12, format_duration(info.seconds).c_str(), FONT_TITLE);

    int timer_end = text_width(format_duration(info.seconds).c_str(), FONT_TITLE) + MARGIN + 38;

    // Right: live state and highlights, two short lines, clear of the timer. The space
    // left on the SD card shortens to the recording time, or goes, when it doesn't fit.
    String state = T(live_state_label(v.state));
    if (v.state == LIVE_OFFLINE) state += T(", saving to SD");
    String hl = TN(info.highlights, "%1 highlight", "%1 highlights");
    if (info.dropped_seconds > 0) hl = TF("%1 s lost (SD)", String(info.dropped_seconds, 1));
    int rx = SCREEN_W - MARGIN;
    int room = rx - timer_end - 16;
    String full = hl + " · " + capacity_left(info.bytes_left);
    String brief = hl + " · " + capacity_left(info.bytes_left, true);
    if (text_width(full.c_str(), FONT_SMALL) <= room) hl = full;
    else if (text_width(brief.c_str(), FONT_SMALL) <= room) hl = brief;
    draw_text(rx - text_width(state.c_str(), FONT_MEDIUM), y + 26, state.c_str(), FONT_MEDIUM);
    draw_text(rx - text_width(hl.c_str(), FONT_SMALL), y + 52, hl.c_str(), FONT_SMALL);
    if (v.state == LIVE_ON) {
        // A small "on air" mark beside the state
        int mx = rx - text_width(state.c_str(), FONT_MEDIUM) - 22;
        g.drawCircle(mx + 6, y + 19, 6, INK);
        g.fillCircle(mx + 6, y + 19, 3, INK);
    }

#if HAS_BUTTONS_ROW
    if (input_locked()) {
        draw_lock_banner();
        return;
    }
    draw_button(highlight_rect(), "Highlight", flash_until != 0);
    draw_button(stop_rect(), "Stop", true);
    // A square stop symbol on the button, left of its label
    Rect s = stop_rect();
    int lw = text_width(T("Stop"), FONT_MEDIUM);
    int sx = s.x + (s.w - lw) / 2 - 28;
    g.fillRect(sx, s.y + s.h / 2 - 8, 16, 16, PAPER);
#endif
#ifndef LIGHT_UI
    g.fillRect(0, STRIP_TOP + STRIP_H, SCREEN_W, 2, INK);
#endif
}

#if HAS_BUTTONS_ROW
// In place of the buttons while locked: a padlock, "Locked" and how to unlock, in an outline
// the size of the buttons row
void RecordingScreen::draw_lock_banner()
{
    GFXcanvas1 &g = gfx();
    Rect r = {MARGIN, highlight_rect().y, SCREEN_W - 2 * MARGIN, highlight_rect().h};
    g.drawRoundRect(r.x, r.y, r.w, r.h, r.h / 2, INK);
    const char *title = T("Locked");
    const char *how = T("Double-click AI to unlock");
    int tw = text_width(title, FONT_MEDIUM);
    int hw = text_width(how, FONT_SMALL);
    int icon = 22, gap = 14, sep = 18;
    int total = icon + gap + tw + sep + hw;
    if (total > r.w - 32) {   // too long (a translation): just the padlock and how to unlock
        title = "";
        tw = sep = 0;
        total = icon + gap + hw;
    }
    int x = r.x + (r.w - total) / 2;
    int cy = r.y + r.h / 2;
    draw_padlock(x, cy, icon);
    x += icon + gap;
    draw_text(x, cy + font_ascent(FONT_MEDIUM) / 2 - 1, title, FONT_MEDIUM);
    x += tw + sep;
    draw_text(x, cy + font_ascent(FONT_SMALL) / 2 - 1, how, FONT_SMALL);
#ifndef LIGHT_UI
    g.fillRect(0, STRIP_TOP + STRIP_H, SCREEN_W, 2, INK);
#endif
}
#endif

// A closed padlock w pixels wide, centred vertically on cy
void RecordingScreen::draw_padlock(int x, int cy, int w)
{
    GFXcanvas1 &g = gfx();
    int body_h = w * 3 / 4;
    int body_y = cy - body_h / 2 + w / 5;
    int shackle_r = w * 3 / 10;
    int scx = x + w / 2;
    for (int t = 0; t < 3; t++) {
        g.drawCircleHelper(scx, body_y - shackle_r / 2, shackle_r - t, 1 | 2, INK);
        g.drawFastVLine(scx - shackle_r + t, body_y - shackle_r / 2, shackle_r / 2 + 1, INK);
        g.drawFastVLine(scx + shackle_r - t, body_y - shackle_r / 2, shackle_r / 2 + 1, INK);
    }
    g.fillRoundRect(x, body_y, w, body_h, 3, INK);
    g.fillCircle(scx, body_y + body_h / 2 - 1, 2, PAPER);
}

// A label tab on the left, a note on the right, and a hairline
void RecordingScreen::draw_section_header(int y, const char *label, const String &right)
{
    GFXcanvas1 &g = gfx();
#ifdef LIGHT_UI
    // Spaced-out small caps label, a note on the right, a hairline below
    int x = MARGIN;
    label = T(label);
    for (const char *p = label; *p;) {
        int n = utf8_char_length(*p);
        String ch = String(p).substring(0, n);
        x = draw_text(x, y + 18, ch.c_str(), FONT_SMALL) + 3;
        p += ch.length();
    }
    if (!right.isEmpty()) {
        String r = fit_text(right, FONT_SMALL, SCREEN_W - MARGIN - x - 16);
        draw_text(SCREEN_W - MARGIN - text_width(r.c_str(), FONT_SMALL), y + 18, r.c_str(), FONT_SMALL);
    }
    g.drawFastHLine(MARGIN, y + 27, SCREEN_W - 2 * MARGIN, INK);
    return;
#endif
    label = T(label);
    int w = text_width(label, FONT_SMALL) + 20;
    g.fillRoundRect(MARGIN - 6, y, w, 26, 8, INK);
    draw_text(MARGIN + 4, y + 20, label, FONT_SMALL, PAPER);
    if (!right.isEmpty()) {
        String r = fit_text(right, FONT_SMALL, SCREEN_W - 2 * MARGIN - w - 10);
        draw_text(SCREEN_W - MARGIN - text_width(r.c_str(), FONT_SMALL), y + 20, r.c_str(), FONT_SMALL);
    }
    g.drawFastHLine(MARGIN - 6 + w, y + 25, SCREEN_W - 2 * MARGIN + 6 - w, INK);
}

// The newest lines of the transcript, bottom-aligned; the phrase being spoken right now
// is underlined with dots (it may still change)
void RecordingScreen::draw_transcript(int top, int bottom, const LiveView &v)
{
    GFXcanvas1 &g = gfx();
    draw_section_header(top, "TRANSCRIPT", layout == SHOW_BOTH ? String() : String(T("Up/Down: switch view")));
    int y0 = top + 36;
    int width = SCREEN_W - 2 * MARGIN;
    int lh = line_height(FONT_BODY);
    int max_lines = max(1, (bottom - y0) / lh);

    if (v.transcript.isEmpty() && v.partial.isEmpty()) {
        String msg;
        switch (v.state) {
        case LIVE_CONNECTING:  msg = T("Connecting to KnowPod ..."); break;
        case LIVE_ON:          msg = T("Listening. The text appears here as you speak."); break;
        case LIVE_OFFLINE:     msg = T("No connection right now. The recording goes on and is transcribed after "
                                       "upload, as usual."); break;
        case LIVE_UNAVAILABLE: msg = TF("This KnowPod server has no live transcription (%1). The recording is "
                                        "transcribed after upload.", v.error); break;
        default:               msg = T("Live transcription is off."); break;
        }
        draw_paragraph(MARGIN, y0, width, msg, FONT_BODY, bottom);
        return;
    }

    std::vector<String> lines = wrap_text(v.transcript, FONT_BODY, width);
    size_t committed = lines.size();
    if (!v.partial.isEmpty())
        for (const String &l : wrap_text(v.partial, FONT_BODY, width)) lines.push_back(l);
    size_t first = lines.size() > (size_t)max_lines ? lines.size() - max_lines : 0;
    int y = y0;
    for (size_t i = first; i < lines.size(); i++) {
        int base = y + font_ascent(FONT_BODY);
        int end = draw_text(MARGIN, base, lines[i].c_str(), FONT_BODY);
        if (i >= committed)
            for (int x = MARGIN; x < end; x += 4) g.drawPixel(x, base + 4, INK);
        y += lh;
    }
}

// The summary as rendered lines: the title, Markdown headings bold, bullets with a dot
static std::vector<SummaryRow> summary_rows(const LiveView &v, int width)
{
    std::vector<SummaryRow> out;
    if (!v.summary_title.isEmpty()) {
        for (const String &l : wrap_text(v.summary_title, FONT_MEDIUM, width))
            out.push_back({l, FONT_MEDIUM, 0, false, line_height(FONT_MEDIUM)});
        out.push_back({String(), FONT_SMALL, 0, false, 4});
    }
    int pos = 0;
    const String &md = v.summary;
    while (pos <= (int)md.length()) {
        int nl = md.indexOf('\n', pos);
        String line = md.substring(pos, nl < 0 ? md.length() : nl);
        pos = nl < 0 ? md.length() + 1 : nl + 1;
        line.trim();
        line.replace("**", "");
        if (line.isEmpty()) {
            if (!out.empty() && out.back().text.length()) out.push_back({String(), FONT_SMALL, 0, false, 6});
            continue;
        }
        Font font = FONT_SMALL;
        int indent = 0;
        bool bullet = false;
        if (line.startsWith("#")) {
            while (line.startsWith("#")) line.remove(0, 1);
            line.trim();
            font = FONT_BOLD;
        } else if (line.startsWith("- [ ] ")) {
            line = "[ ] " + line.substring(6);
        } else if (line.startsWith("- ") || line.startsWith("* ")) {
            line = line.substring(2);
            bullet = true;
            indent = 18;
        }
        bool first = true;
        for (const String &l : wrap_text(line, font, width - indent)) {
            out.push_back({l, font, indent, bullet && first, line_height(font)});
            first = false;
        }
    }
    while (!out.empty() && out.back().text.isEmpty()) out.pop_back();
    return out;
}

// A new summary came: find the lines that changed (the ones not in a longest common
// subsequence with the old lines), so the view can follow them
void RecordingScreen::update_summary(const LiveView &v)
{
    std::vector<SummaryRow> next = summary_rows(v, SCREEN_W - 2 * MARGIN);
    size_t n = next.size(), o = rows.size();
    changed.assign(n, true);
    // Common lines at both ends need no table
    size_t head = 0;
    while (head < n && head < o && next[head] == rows[head]) changed[head++] = false;
    size_t tail = 0;
    while (tail < n - head && tail < o - head && next[n - 1 - tail] == rows[o - 1 - tail]) changed[n - 1 - ++tail + 1] = false;
    size_t a = n - head - tail, b = o - head - tail;   // the middle parts
    if (a && b && a * b <= 20000) {
        std::vector<uint16_t> t((a + 1) * (b + 1), 0);   // t[i][j]: LCS of next[i..], old[j..]
        auto at = [&](size_t i, size_t j) -> uint16_t & { return t[i * (b + 1) + j]; };
        for (size_t i = a; i-- > 0;)
            for (size_t j = b; j-- > 0;)
                at(i, j) = next[head + i] == rows[head + j] ? at(i + 1, j + 1) + 1 : max(at(i + 1, j), at(i, j + 1));
        for (size_t i = 0, j = 0; i < a && j < b;) {
            if (next[head + i] == rows[head + j]) { changed[head + i] = false; i++; j++; }
            else if (at(i + 1, j) >= at(i, j + 1)) i++;
            else j++;
        }
    }
    for (size_t i = 0; i < n; i++)
        if (next[i].text.isEmpty()) changed[i] = false;   // spacing isn't a change
    rows = std::move(next);

    changed_first = -1;
    for (size_t i = 0; i < n; i++) if (changed[i]) { changed_first = (int)i; break; }
    if (changed_first < 0 && n != o && n) changed_first = (int)min(head, n - 1);   // only lines removed
    jump_shown = jump_done = false;
    if (changed_first < 0) return;
    focus_until = millis() + FOCUS_MS;
    if (!focus_until) focus_until = 1;
}

// The first row of a view of the given height that ends with the last row
int RecordingScreen::summary_end_first(int avail) const
{
    int first = (int)rows.size();
    for (int h = 0; first > 0 && h + rows[first - 1].h <= avail; first--) h += rows[first - 1].h;
    return first;
}

// Scroll the full-screen summary by a page (keeping one line of overlap). Returns false
// when it is already at that edge, so the caller can switch views instead.
bool RecordingScreen::scroll_summary(bool down)
{
    int n = (int)rows.size();
    if (!n) return false;
    int avail = sections_bottom() - (sections_top() + 36);
    int end_first = summary_end_first(avail);
    int first = min(shown_first, end_first);
    if (down) {
        if (first >= end_first) return false;           // already showing the end
        int next = max(first + 1, shown_next - 1);
        while (next < end_first && rows[next].text.isEmpty()) next++;
        scroll_first = next >= end_first ? -1 : next;   // at the end it follows new text again
    } else {
        if (first <= 0) return false;
        int prev = first + 1 < n ? first + 1 : first;   // the top row stays in view, at the bottom
        for (int h = 0; prev > 0 && h + rows[prev - 1].h <= avail; prev--) h += rows[prev - 1].h;
        if (prev >= first) prev = first - 1;
        while (prev > 0 && rows[prev].text.isEmpty()) prev--;
        scroll_first = max(0, prev);
    }
    shown_first = scroll_first < 0 ? end_first : scroll_first;
    return true;
}

// The running summary. Like the transcript it shows its newest end, so it can be watched
// while it is written; when an update changed something further up, the view jumps there
// for a few seconds. Changed lines are marked with a bar in the margin meanwhile.
void RecordingScreen::draw_summary(int top, int bottom, const LiveView &v)
{
    GFXcanvas1 &g = gfx();
    int y0 = top + 36;
    int width = SCREEN_W - 2 * MARGIN;
    int n = (int)rows.size();
    int avail = bottom - y0;

    int end_first = summary_end_first(avail);
    bool focused = focus_until && changed_first >= 0;
    int first = end_first;
    bool jumped = false;
    end_changed = false;
    for (int i = end_first; i < n && i < (int)changed.size(); i++) end_changed |= changed[i];
    if (focused && !jump_done && changed_first < end_first) {
        // The change is above the end: show it, with a line of context before it
        first = max(0, changed_first - 1);
        while (first > 0 && rows[first].text.isEmpty()) first--;
        first = min(first, end_first);
        jumped = first < end_first;
    }
    bool held = layout == SHOW_SUMMARY && scroll_first >= 0;
    if (held) {
        // Scrolled by hand: stay there, new text doesn't move the view (changes are still marked)
        scroll_first = min(scroll_first, end_first);
        first = scroll_first;
        jumped = false;
        if (first >= end_first) { scroll_first = -1; held = false; }
    }
    jump_shown = jumped;

    String note;
    if (!v.summary.isEmpty()) {
        uint32_t ago = shown_s - summary_at_s;
        if (jumped) note = T("revised further up");
        else note = ago < 10 ? String(T("just updated")) : TF("updated %1 ago", format_duration(ago));
        if (held) note = TF("scrolled up, %1", note);
    } else if (!v.summaries && v.state == LIVE_ON) {
        note = T("not offered by the server");
    }
    draw_section_header(top, "SUMMARY", note);

    if (v.summary.isEmpty()) {
        String msg = T(v.state == LIVE_ON || v.state == LIVE_FINISHING
                         ? "A summary appears after the first minute or so and is updated as the recording goes on."
                         : "The summary is made from the live transcript.");
        draw_paragraph(MARGIN, y0, width, msg, FONT_BODY, bottom);
        return;
    }

    // Dots in the margin when there is more above or below the view
    if (first > 0)
        for (int x = SCREEN_W - MARGIN - 30; x < SCREEN_W - MARGIN; x += 6) g.fillCircle(x, y0 - 3, 1, INK);
    int y = y0;
    int i = first;
    for (; i < n && y + rows[i].h <= bottom; i++) {
        const SummaryRow &r = rows[i];
        if (focused && i < (int)changed.size() && changed[i])
            g.fillRect(MARGIN / 2 - 2, y + 2, 4, r.h - 2, INK);
        if (r.bullet) g.fillCircle(MARGIN + 5, y + font_ascent(FONT_SMALL) / 2 + 2, 3, INK);
        if (r.text.length()) draw_text(MARGIN + r.indent, y + font_ascent(r.font), r.text.c_str(), r.font);
        y += r.h;
    }
    shown_first = first;
    shown_next = i;
    if (i < n)
        for (int x = SCREEN_W - MARGIN - 30; x < SCREEN_W - MARGIN; x += 6) g.fillCircle(x, bottom - 2, 1, INK);
}

#endif

Screen *make_recording()
{
    return new RecordingScreen();
}
