#include "screens.h"
#include "app.h"
#include "net/ble.h"
#include "net/live.h"
#include "net/web.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "session.h"
#include "store/config.h"
#include "store/recordings.h"
#include "store/sdcard.h"

#define UPLOAD_REFRESH_MS  5000   // e-ink refresh interval while an upload is running

Transfer current_transfer()
{
    Transfer t;
    // Wi-Fi and Bluetooth take turns, so at most one of them sends
    if (worker_progress() >= 0) {
        t.id = worker_current_id();
        t.status = worker_status();
        t.percent = worker_progress();
    } else if (ble_progress() >= 0) {
        t.id = ble_current_id();
        t.status = ble_status();
        t.percent = ble_progress();
        t.bluetooth = true;
    }
    return t;
}

static void draw_progress_bar(int x, int y, int w, int h, int percent)
{
    GFXcanvas1 &g = gfx();
    g.drawRect(x, y, w, h, INK);
    int fill = (w - 4) * constrain(percent, 0, 100) / 100;
    if (fill > 0) g.fillRect(x + 2, y + 2, fill, h - 4, INK);
}

// ============================================================
// Message
// ============================================================

class MessageScreen : public Screen {
public:
    MessageScreen(const String &title, const String &body_text, bool markdown, uint32_t home_after_ms)
        : title(title), home_after_ms(home_after_ms)
    {
        String body = T(body_text.c_str());
#ifdef HAS_ROCKER
        if (home_after_ms) home_hint = TF("Press: close · Home in %1 s", String(home_after_ms / 1000));
#elif defined(HAS_TOUCH)
        if (home_after_ms) home_hint = TF("Tap: close · Home in %1 s", String(home_after_ms / 1000));
#else
        if (home_after_ms) home_hint = TF("PWR: close · home in %1 s", String(home_after_ms / 1000));
#endif
        if (markdown) view.add_markdown(body);
        else {
            int pos = 0;
            while (pos <= (int)body.length()) {
                int nl = body.indexOf('\n', pos);
                view.add(body.substring(pos, nl < 0 ? body.length() : nl));
                pos = nl < 0 ? body.length() + 1 : nl + 1;
            }
        }
    }

    void draw() override
    {
        int pages = view.pages();
        draw_title(title, pages > 1 ? TF("Page %1 of %2", String(view.page() + 1), String(pages)) : String());
        view.draw();
        if (!shown_at) shown_at = millis();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (view.on_button(ev)) {
            ui_dirty();
            shown_at = millis();  // reading: restart the timer
        } else if (ev.id == BTN_OK && ev.action == BTN_CLICK) {
            ui_pop();
        }
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP) {
            ui_pop();
            return true;
        }
        return false;  // swipes page like the buttons
    }

    void tick() override
    {
        if (home_after_ms && shown_at && millis() - shown_at >= home_after_ms) {
            home_after_ms = 0;
            ui_pop_to_root();
        }
    }

    const char *hint() override
    {
        if (home_after_ms) return home_hint.c_str();
#ifdef HAS_ROCKER
        return view.pages() > 1 ? "Rocker: scroll · Press: close" : "Press: close";
#elif defined(HAS_TOUCH)
        return view.pages() > 1 ? "Swipe up: next page · Tap: close" : "Tap to close";
#else
        return view.pages() > 1 ? "BOOT: scroll · PWR: close" : "PWR: close";
#endif
    }

private:
    String title;
    TextView view;
    uint32_t home_after_ms;
    uint32_t shown_at = 0;
    String home_hint;
};

Screen *make_message(const String &title, const String &body, bool markdown, uint32_t home_after_ms)
{
    return new MessageScreen(title, body, markdown, home_after_ms);
}

void show_progress(const String &title, const String &body)
{
    ui_push(make_message(title, body));
    ui_render(true);
    ui_pop();
}

// ============================================================
// Menu
// ============================================================

class MenuScreen : public Screen {
public:
    MenuScreen(const String &title, const std::vector<String> &options, int selected,
               std::function<void(int)> on_select)
        : title(title), on_select(on_select)
    {
        for (const String &o : options) list.items.push_back({T(o.c_str()), ""});
        list.selected = constrain(selected, 0, (int)options.size() - 1);
        list.highlight = true;  // marks the current choice
    }

    void draw() override
    {
        draw_title(title);
        list.draw();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) {
            ui_dirty();
        } else if (ev.id == BTN_OK && ev.action == BTN_CLICK && !list.items.empty()) {
            choose(list.selected);
        }
    }

    bool on_touch(const TouchEvent &ev) override
    {
        bool handled;
        int i = list.on_touch(ev, handled);
        if (i >= 0) choose(i);
        else if (handled) ui_dirty();
        return handled;
    }

#ifdef HAS_ROCKER
    const char *hint() override { return "Press: choose · Hold press: back"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Tap to choose · Swipe right: back"; }
#else
    const char *hint() override { return "BOOT: next · PWR: pick"; }
#endif

private:
    String title;
    ListView list;
    std::function<void(int)> on_select;

    void choose(int i)
    {
        auto cb = on_select;
        ui_pop();  // deferred delete: `this` stays valid until the next loop
        cb(i);
    }
};

Screen *make_menu(const String &title, const std::vector<String> &options, int selected,
                  std::function<void(int)> on_select)
{
    return new MenuScreen(title, options, selected, on_select);
}

// ============================================================
// Confirm
// ============================================================

class ConfirmScreen : public Screen {
public:
    ConfirmScreen(const String &title, const String &body, std::function<void()> on_confirm)
        : title(title), body(T(body.c_str())), on_confirm(on_confirm) {}

    void draw() override
    {
        draw_title(title);
        draw_paragraph(MARGIN, CONTENT_TOP + 10, SCREEN_W - 2 * MARGIN, body, FONT_BODY, CONTENT_BOTTOM);
#ifdef HAS_TOUCH
        draw_button(cancel_rect(), T("Cancel"));
        draw_button(yes_rect(), T("Yes"), true);
#endif
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (ev.id == BTN_OK && ev.action == BTN_CLICK) confirm();
    }

#ifdef HAS_TOUCH
    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture != TOUCH_TAP) return false;
        if (yes_rect().contains(ev.x, ev.y)) confirm();
        else if (cancel_rect().contains(ev.x, ev.y)) ui_pop();
        return true;
    }
#endif

#ifdef HAS_ROCKER
    const char *hint() override { return "Press: confirm · BOOT: cancel"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Tap Yes to confirm · Swipe right: cancel"; }
#else
    const char *hint() override { return "PWR: yes · Hold BOOT: no"; }
#endif

private:
    String title, body;
    std::function<void()> on_confirm;

    void confirm()
    {
        auto cb = on_confirm;
        ui_pop();
        cb();
    }

    static Rect cancel_rect() { return {MARGIN, CONTENT_BOTTOM - 80, (SCREEN_W - 3 * MARGIN) / 2, 72}; }
    static Rect yes_rect()
    {
        int w = (SCREEN_W - 3 * MARGIN) / 2;
        return {SCREEN_W - MARGIN - w, CONTENT_BOTTOM - 80, w, 72};
    }
};

Screen *make_confirm(const String &title, const String &body, std::function<void()> on_confirm)
{
    return new ConfirmScreen(title, body, on_confirm);
}

// ============================================================
// Home
// ============================================================

class HomeScreen : public Screen {
public:
    HomeScreen()
    {
        for (const char *item : {"Record", "Recordings", "Settings"}) list.items.push_back({T(item), ""});
#if SCREEN_H >= 400
        list.top = 150;
        list.bottom = 150 + 3 * 66;
#else
        list.top = CONTENT_TOP;
        list.bottom = CONTENT_TOP + 3 * 26;
#endif
    }

    void draw() override
    {
#if SCREEN_H >= 400
        draw_logo(SCREEN_W / 2, TITLE_Y - 5);
#else
        draw_logo(SCREEN_W / 2, TITLE_Y - 4, 20);
#endif
        list.draw();

#if SCREEN_H >= 400
        int y = list.bottom + 30;
        std::vector<RecordingInfo> recs = recordings_list();
        String info = TN(recs.size(), "%1 recording", "%1 recordings");
        int uploads = worker_pending_uploads();
        if (uploads) info += " · " + TF("%1 to upload", String(uploads));
        y = draw_paragraph(MARGIN, y, SCREEN_W - 2 * MARGIN, info, FONT_BODY, CONTENT_BOTTOM);

        Transfer transfer = current_transfer();
        String status = transfer.percent >= 0 ? transfer.status : worker_status();
        if (!status.isEmpty())
            y = draw_paragraph(MARGIN, y + 6, SCREEN_W - 2 * MARGIN, status, FONT_SMALL, CONTENT_BOTTOM);
        if (transfer.percent >= 0) draw_progress_bar(MARGIN, y + 8, SCREEN_W - 2 * MARGIN, 14, transfer.percent);

        int ny = CONTENT_BOTTOM - 2 * line_height(FONT_SMALL) - 8;
        gfx().fillRect(MARGIN, ny - 10, SCREEN_W - 2 * MARGIN, 1, INK);
        int lh = line_height(FONT_SMALL);
        int asc = font_ascent(FONT_SMALL);
        if (web_active()) {
            int x = draw_text(MARGIN, ny + asc, "IP  ", FONT_BOLD);
            draw_text(x, ny + asc, wifi_ip().c_str(), FONT_SMALL);
            x = draw_text(MARGIN, ny + lh + asc, "Web  ", FONT_BOLD);
            draw_text(x, ny + lh + asc, web_url().c_str(), FONT_SMALL);
        } else {
            String net = wifi_connected() ? "IP " + wifi_ip() : String(T("Wi-Fi off"));
            draw_text(MARGIN, ny + asc, net.c_str(), FONT_SMALL);
            draw_paragraph(MARGIN, ny + lh, SCREEN_W - 2 * MARGIN,
                           T(config_wifi().empty() ? "Add Wi-Fi in /config.json to upload recordings."
                                                   : "Web access: Settings"), FONT_SMALL, CONTENT_BOTTOM);
        }
#else
        std::vector<RecordingInfo> recs = recordings_list();
        String info = TN(recs.size(), "%1 recording", "%1 recordings");
        int uploads = worker_pending_uploads();
        if (uploads) info += " · " + TF("%1 to upload", String(uploads));
        Transfer transfer = current_transfer();
        int percent = transfer.percent;
        if (percent >= 0) {
            info = TF(transfer.bluetooth ? "BT sending %1%" : "Uploading %1%", String(percent));
            if (uploads > 1) info += " · " + TF("%1 more", String(uploads - 1));
            draw_progress_bar(MARGIN, CONTENT_BOTTOM - 26, SCREEN_W - 2 * MARGIN, 8, percent);
        }
        draw_text_centered(CONTENT_BOTTOM - 4, info.c_str(), FONT_SMALL);
#endif
        seen_generation = worker_generation();
        seen_web = web_active();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) {
            ui_dirty();
            return;
        }
        if (ev.id != BTN_OK || ev.action != BTN_CLICK) return;
        switch (list.selected) {
        case 0: start_recording_from_ui(); break;
        case 1: ui_push(make_recordings()); break;
        case 2: ui_push(make_settings()); break;
        }
    }

    void tick() override
    {
        // Show upload progress, but don't refresh the e-ink too often
        uint32_t interval = current_transfer().percent >= 0 ? UPLOAD_REFRESH_MS : 15000;
        if (web_active() != seen_web) ui_dirty();  // URLs appear/disappear
        else if (worker_generation() != seen_generation && millis() - last_refresh > interval) {
            last_refresh = millis();
            ui_dirty();
        }
    }

    void on_back() override {}
#ifdef HAS_ROCKER
    const char *hint() override { return "Hold BOOT to record"; }
#else
    const char *hint() override { return "PWR: select · Hold BOOT: sleep"; }
#endif

private:
    ListView list;
    uint32_t seen_generation = 0;
    uint32_t last_refresh = 0;
    bool seen_web = false;
};

#ifdef HAS_TOUCH
// ── Touch home screen: a big Record tile and two smaller ones ──

// Thin line icons
static void draw_list_icon(int cx, int cy, uint16_t c)
{
    GFXcanvas1 &g = gfx();
    for (int i = -1; i <= 1; i++) {
        g.drawCircle(cx - 20, cy + i * 14, 3, c);
        g.drawFastHLine(cx - 10, cy + i * 14, 32, c);
        g.drawFastHLine(cx - 10, cy + i * 14 + 1, 32, c);
    }
}

// Three sliders with knobs
static void draw_sliders_icon(int cx, int cy, uint16_t c, uint16_t bg)
{
    GFXcanvas1 &g = gfx();
    static const int knob[] = {-10, 8, -2};
    for (int i = -1; i <= 1; i++) {
        int y = cy + i * 14;
        g.drawFastHLine(cx - 22, y, 44, c);
        g.drawFastHLine(cx - 22, y + 1, 44, c);
        int kx = cx + knob[i + 1];
        g.fillCircle(kx, y, 6, bg);
        g.drawCircle(kx, y, 6, c);
        g.drawCircle(kx, y, 5, c);
    }
}

class TouchHomeScreen : public Screen {
public:
    void draw() override
    {
        GFXcanvas1 &g = gfx();
        draw_logo(SCREEN_W / 2, TITLE_Y - 5);

        // Record
        Rect r = tile(0);
        bool sel = highlight && selected == 0;
        uint16_t fg = sel ? PAPER : INK, bg = sel ? INK : PAPER;
        frame(r, sel);
        int cx = r.x + 86, cy = r.y + r.h / 2;
        g.drawCircle(cx, cy, 44, fg);
        g.drawCircle(cx, cy, 43, fg);
        g.fillCircle(cx, cy, 24, fg);
        draw_text(r.x + 160, cy - 4, T("Record"), FONT_TITLE, fg);
        draw_text(r.x + 162, cy + 28, T(live_wanted() ? "with live transcript" : "transcribed after upload"),
                  FONT_SMALL, fg);
        // What still fits on the SD card
        String cap = sdcard_mounted() ? TF("%1 left", format_capacity(sdcard_free_bytes())) : String(T("No SD card"));
        draw_text(r.x + 162, cy + 54, cap.c_str(), FONT_SMALL, fg);

        // Recordings
        std::vector<RecordingInfo> recs = recordings_list();
        r = tile(1);
        sel = highlight && selected == 1;
        fg = sel ? PAPER : INK;
        frame(r, sel);
        draw_list_icon(r.x + r.w / 2, r.y + 50, fg);
        const char *label = T("Recordings");
        draw_text(r.x + (r.w - text_width(label, FONT_MEDIUM)) / 2, r.y + 110, label, FONT_MEDIUM, fg);
        String sub = TF("%1 saved", String(recs.size()));
        draw_text(r.x + (r.w - text_width(sub.c_str(), FONT_SMALL)) / 2, r.y + 134, sub.c_str(), FONT_SMALL, fg);

        // Settings
        r = tile(2);
        sel = highlight && selected == 2;
        fg = sel ? PAPER : INK;
        bg = sel ? INK : PAPER;
        frame(r, sel);
        draw_sliders_icon(r.x + r.w / 2, r.y + 50, fg, bg);
        label = T("Settings");
        draw_text(r.x + (r.w - text_width(label, FONT_MEDIUM)) / 2, r.y + 110, label, FONT_MEDIUM, fg);
        String acct = T(config_backend_enabled() ? "Signed in" : "Not signed in");
        draw_text(r.x + (r.w - text_width(acct.c_str(), FONT_SMALL)) / 2, r.y + 134, acct.c_str(), FONT_SMALL, fg);

        // Uploads and network
        int y = tile(1).y + tile(1).h + 26;
        int uploads = worker_pending_uploads();
        Transfer transfer = current_transfer();
        String status = transfer.percent >= 0 ? transfer.status : worker_status();
        if (status.isEmpty() && uploads) status = TN(uploads, "%1 recording waiting for upload", "%1 recordings waiting for upload");
        if (!status.isEmpty())
            y = draw_paragraph(MARGIN, y, SCREEN_W - 2 * MARGIN, status, FONT_SMALL, CONTENT_BOTTOM - 40);
        if (transfer.percent >= 0) draw_progress_bar(MARGIN, y + 6, SCREEN_W - 2 * MARGIN, 14, transfer.percent);

        int ny = CONTENT_BOTTOM - line_height(FONT_SMALL);
        String net;
        if (config_wifi().empty()) net = T("No Wi-Fi yet: Settings > Wi-Fi");
        else if (!config_backend_enabled()) net = T("Sign in: Settings > KnowPod account");
        else if (web_active()) net = "Web " + web_url();
        else net = wifi_connected() ? "Wi-Fi " + wifi_ssid() : String(T("Wi-Fi off until needed"));
        draw_text_centered(ny + font_ascent(FONT_SMALL), fit_text(net, FONT_SMALL, SCREEN_W - 2 * MARGIN).c_str(),
                           FONT_SMALL);

        seen_generation = worker_generation();
        seen_web = web_active();
    }

    void on_button(const ButtonEvent &ev) override
    {
        // The first press only shows the selection, so the buttons always start from Record
        if (ev.id == BTN_UP || ev.id == BTN_DOWN) {
            if (highlight) selected = (selected + (ev.id == BTN_UP ? 2 : 1)) % 3;
            else selected = 0;
            highlight = true;
            ui_dirty();
        }
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) open(selected);
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture != TOUCH_TAP && ev.gesture != TOUCH_LONG) return true;
        for (int i = 0; i < 3; i++) {
            if (tile(i).contains(ev.x, ev.y)) {
                selected = i;
                open(i);
                break;
            }
        }
        return true;
    }

    void tick() override
    {
        uint32_t interval = current_transfer().percent >= 0 ? UPLOAD_REFRESH_MS : 15000;
        if (web_active() != seen_web) ui_dirty();
        else if (worker_generation() != seen_generation && millis() - last_refresh > interval) {
            last_refresh = millis();
            ui_dirty();
        }
    }

    void on_back() override {}
    const char *hint() override { return "AI button: sleep"; }

private:
    int selected = 0;
    bool highlight = false;  // only while choosing with the buttons, not after returning
    uint32_t seen_generation = 0;
    uint32_t last_refresh = 0;
    bool seen_web = false;

    static Rect tile(int i)
    {
        if (i == 0) return {MARGIN, 140, SCREEN_W - 2 * MARGIN, 190};
        int w = (SCREEN_W - 3 * MARGIN) / 2;
        return {i == 1 ? MARGIN : SCREEN_W - MARGIN - w, 350, w, 160};
    }

    static void frame(const Rect &r, bool filled)
    {
        GFXcanvas1 &g = gfx();
        if (filled) g.fillRoundRect(r.x, r.y, r.w, r.h, 26, INK);
        else g.drawRoundRect(r.x, r.y, r.w, r.h, 26, INK);
    }

    void open(int i)
    {
        highlight = false;
        selected = 0;
        switch (i) {
        case 0: start_recording_from_ui(); break;
        case 1: ui_push(make_recordings()); break;
        case 2: ui_push(make_settings()); break;
        }
    }
};
#endif

Screen *make_home()
{
#ifdef HAS_TOUCH
    return new TouchHomeScreen();
#else
    return new HomeScreen();
#endif
}

// ============================================================
// Sleep
// ============================================================

class SleepScreen : public Screen {
public:
    void draw() override
    {
#if SCREEN_H >= 400
        draw_logo(SCREEN_W / 2, SCREEN_H / 2 - 50, 72);
        draw_text_centered(SCREEN_H / 2 + 20, T("Sleeping"), FONT_BODY);
        int pending = worker_pending_uploads();
        if (pending)
            draw_text_centered(SCREEN_H / 2 + 50,
                               TN(pending, "%1 recording waiting for upload", "%1 recordings waiting for upload").c_str(), FONT_SMALL);
#else
        draw_logo(SCREEN_W / 2, SCREEN_H / 2 - 20, 22);
        draw_text_centered(SCREEN_H / 2 + 14, T("Sleeping"), FONT_SMALL);
#endif
    }
    void on_button(const ButtonEvent &) override {}
    bool status_bar() override { return false; }
#ifdef HAS_ROCKER
    const char *hint() override { return "Press PWR or rocker to wake"; }
#elif defined(HAS_3KEYS)
    const char *hint() override { return "Press the AI button to wake"; }
#else
    const char *hint() override { return "Press PWR to wake"; }
#endif
};

Screen *make_sleep()
{
    return new SleepScreen();
}
