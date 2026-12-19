#include "screens.h"
#include "app.h"
#include "audio/audio.h"
#include "net/live.h"
#include "proc/worker.h"
#include "session.h"
#include "store/recordings.h"

// ============================================================
// Recording in progress (buttons are handled globally in app.cpp)
// ============================================================

#if SCREEN_H >= 400
#define LIVE_REFRESH_MS   1000     // at most one e-ink update a second
#define CLEAN_EVERY_MS    600000   // a clean refresh now and then against ghosting
#define STRIP_TOP         (STATUS_H + 2)
#define STRIP_H           (HAS_BUTTONS_ROW ? 136 : 76)
#ifdef HAS_TOUCH
#define HAS_BUTTONS_ROW   1
#else
#define HAS_BUTTONS_ROW   0
#endif

// Which live sections are shown; Up/Down (or a swipe) cycle through them
enum LiveLayout { SHOW_BOTH, SHOW_SUMMARY, SHOW_TRANSCRIPT };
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
        draw_text(MARGIN + 40, TITLE_Y, "Recording", FONT_TITLE);

        draw_text_centered(250, format_duration(info.seconds).c_str(), FONT_DIGITS);
        if (!info.started.isEmpty())
            draw_text_centered(300, ("since " + info.started).c_str(), FONT_BODY);

        int y = 400;
        String hl = String(info.highlights) + (info.highlights == 1 ? " highlight" : " highlights");
        if (info.last_highlight >= 0) hl += ", last at " + format_duration(info.last_highlight);
        draw_text(MARGIN, y, hl.c_str(), FONT_BODY);

        y += line_height(FONT_BODY) + 8;
        char space[48];
        snprintf(space, sizeof(space), "SD card: %.0f h left", info.hours_left);
        draw_text(MARGIN, y, space, FONT_BODY);

        if (info.dropped_seconds > 0) {
            y += line_height(FONT_BODY) + 8;
            char dropped[64];
            snprintf(dropped, sizeof(dropped), "Warning: %.1f s lost (slow SD card)", info.dropped_seconds);
            draw_text(MARGIN, y, dropped, FONT_BOLD);
        }
#else
        int cx = MARGIN + 6, cy = TITLE_Y - 5;
        if (pulse) g.fillCircle(cx, cy, 6, INK);
        else for (int r = 4; r <= 6; r++) g.drawCircle(cx, cy, r, INK);
        pulse = !pulse;
        draw_text(MARGIN + 18, TITLE_Y, "Recording", FONT_TITLE);

        int y = CONTENT_TOP + 38;
        draw_text_centered(y, format_duration(info.seconds).c_str(), FONT_DIGITS);
        if (!info.started.isEmpty())
            draw_text_centered(y + 18, ("since " + info.started).c_str(), FONT_SMALL);

        y = CONTENT_BOTTOM - 22;
        String hl = String(info.highlights) + (info.highlights == 1 ? " highlight" : " highlights");
        if (info.last_highlight >= 0) hl += ", last " + format_duration(info.last_highlight);
        draw_text_centered(y, hl.c_str(), FONT_BODY);

        if (info.dropped_seconds > 0) {
            char dropped[48];
            snprintf(dropped, sizeof(dropped), "%.1f s lost (slow SD card)", info.dropped_seconds);
            draw_text_centered(y + 17, dropped, FONT_BOLD);
        } else {
            char space[32];
            snprintf(space, sizeof(space), "SD card: %.0f h left", info.hours_left);
            draw_text_centered(y + 17, space, FONT_SMALL);
        }
#endif
        shown_s = (uint32_t)info.seconds;
    }

    void on_button(const ButtonEvent &ev) override
    {
#if SCREEN_H >= 400
        if (!live) return;
        if (ev.id == BTN_UP)   { layout = (LiveLayout)((layout + 2) % 3); ui_dirty(); }
        if (ev.id == BTN_DOWN) { layout = (LiveLayout)((layout + 1) % 3); ui_dirty(); }
#endif
    }
    void on_back() override {}

#ifdef HAS_TOUCH
    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP) {
            if (stop_rect().contains(ev.x, ev.y)) { stop_recording_from_ui(); return true; }
            if (highlight_rect().contains(ev.x, ev.y)) { session_highlight(); ui_dirty(); return true; }
            if (live && ev.y > STRIP_TOP + STRIP_H) {
                // Tap a section to show only it; tap again for both
                if (layout != SHOW_BOTH) layout = SHOW_BOTH;
                else layout = ev.y < split_y() ? SHOW_TRANSCRIPT : SHOW_SUMMARY;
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
            if ((uint32_t)recorder_seconds() != shown_s || live_generation() != shown_generation) {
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
    const char *hint() override { return live ? "Up/Down: switch view · AI button: stop" : "AI button: stop"; }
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
    String last_summary;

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
    if (v.summary != last_summary) {
        last_summary = v.summary;
        summary_at_s = shown_s;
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

    // Right: live state and highlights, two short lines
    String state = live_state_label(v.state);
    if (v.state == LIVE_OFFLINE) state += ", saving to SD";
    String hl = String(info.highlights) + (info.highlights == 1 ? " highlight" : " highlights");
    if (info.dropped_seconds > 0) hl = String(info.dropped_seconds, 1) + " s lost (SD)";
    int rx = SCREEN_W - MARGIN;
    draw_text(rx - text_width(state.c_str(), FONT_MEDIUM), y + 26, state.c_str(), FONT_MEDIUM);
    draw_text(rx - text_width(hl.c_str(), FONT_SMALL), y + 52, hl.c_str(), FONT_SMALL);
    if (v.state == LIVE_ON) {
        // A small "on air" mark beside the state
        int mx = rx - text_width(state.c_str(), FONT_MEDIUM) - 22;
        g.drawCircle(mx + 6, y + 19, 6, INK);
        g.fillCircle(mx + 6, y + 19, 3, INK);
    }

#if HAS_BUTTONS_ROW
    draw_button(highlight_rect(), "Highlight");
    draw_button(stop_rect(), "Stop", true);
    // A square stop symbol on the button, left of its label
    Rect s = stop_rect();
    int lw = text_width("Stop", FONT_MEDIUM);
    int sx = s.x + (s.w - lw) / 2 - 28;
    g.fillRect(sx, s.y + s.h / 2 - 8, 16, 16, PAPER);
#endif
#ifndef LIGHT_UI
    g.fillRect(0, STRIP_TOP + STRIP_H, SCREEN_W, 2, INK);
#endif
}

// A label tab on the left, a note on the right, and a hairline
void RecordingScreen::draw_section_header(int y, const char *label, const String &right)
{
    GFXcanvas1 &g = gfx();
#ifdef LIGHT_UI
    // Spaced-out small caps label, a note on the right, a hairline below
    int x = MARGIN;
    for (const char *p = label; *p; p++) {
        char ch[2] = {*p, 0};
        x = draw_text(x, y + 18, ch, FONT_SMALL) + 3;
    }
    if (!right.isEmpty()) {
        String r = fit_text(right, FONT_SMALL, SCREEN_W - MARGIN - x - 16);
        draw_text(SCREEN_W - MARGIN - text_width(r.c_str(), FONT_SMALL), y + 18, r.c_str(), FONT_SMALL);
    }
    g.drawFastHLine(MARGIN, y + 27, SCREEN_W - 2 * MARGIN, INK);
    return;
#endif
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
    draw_section_header(top, "TRANSCRIPT", layout == SHOW_BOTH ? String() : String("Up/Down: switch view"));
    int y0 = top + 36;
    int width = SCREEN_W - 2 * MARGIN;
    int lh = line_height(FONT_BODY);
    int max_lines = max(1, (bottom - y0) / lh);

    if (v.transcript.isEmpty() && v.partial.isEmpty()) {
        String msg;
        switch (v.state) {
        case LIVE_CONNECTING:  msg = "Connecting to KnowPod ..."; break;
        case LIVE_ON:          msg = "Listening. The text appears here as you speak."; break;
        case LIVE_OFFLINE:     msg = "No connection right now. The recording goes on and is transcribed after "
                                     "upload, as usual."; break;
        case LIVE_UNAVAILABLE: msg = "This KnowPod server has no live transcription (" + v.error +
                                     "). The recording is transcribed after upload."; break;
        default:               msg = "Live transcription is off."; break;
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

// The running summary from the top; Markdown headings bold, bullets as dots
void RecordingScreen::draw_summary(int top, int bottom, const LiveView &v)
{
    String age;
    if (!v.summary.isEmpty()) {
        uint32_t ago = shown_s - summary_at_s;
        age = ago < 10 ? String("just updated") : "updated " + format_duration(ago) + " ago";
    } else if (!v.summaries && v.state == LIVE_ON) {
        age = "not offered by the server";
    }
    draw_section_header(top, "SUMMARY", age);
    int y = top + 36;
    int width = SCREEN_W - 2 * MARGIN;

    if (v.summary.isEmpty()) {
        String msg = v.state == LIVE_ON || v.state == LIVE_FINISHING
                         ? "A summary appears after the first minute or so and is updated as the recording goes on."
                         : "The summary is made from the live transcript.";
        draw_paragraph(MARGIN, y, width, msg, FONT_BODY, bottom);
        return;
    }
    if (!v.summary_title.isEmpty())
        y = draw_paragraph(MARGIN, y, width, v.summary_title, FONT_MEDIUM, bottom) + 4;

    int pos = 0;
    const String &md = v.summary;
    while (pos <= (int)md.length() && y < bottom) {
        int nl = md.indexOf('\n', pos);
        String line = md.substring(pos, nl < 0 ? md.length() : nl);
        pos = nl < 0 ? md.length() + 1 : nl + 1;
        line.trim();
        line.replace("**", "");
        if (line.isEmpty()) { y += 6; continue; }
        Font font = FONT_SMALL;
        int indent = 0;
        if (line.startsWith("#")) {
            while (line.startsWith("#")) line.remove(0, 1);
            line.trim();
            font = FONT_BOLD;
        } else if (line.startsWith("- [ ] ")) {
            line = "[ ] " + line.substring(6);
        } else if (line.startsWith("- ") || line.startsWith("* ")) {
            line = line.substring(2);
            gfx().fillCircle(MARGIN + 5, y + font_ascent(FONT_SMALL) / 2 + 2, 3, INK);
            indent = 18;
        }
        int lh = line_height(font);
        for (const String &l : wrap_text(line, font, width - indent)) {
            if (y + lh > bottom) {
                draw_text(SCREEN_W - MARGIN - text_width("...", FONT_BOLD), bottom - 2, "...", FONT_BOLD);
                return;
            }
            draw_text(MARGIN + indent, y + font_ascent(font), l.c_str(), font);
            y += lh;
        }
    }
}

#endif

Screen *make_recording()
{
    return new RecordingScreen();
}
