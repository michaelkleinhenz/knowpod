// Screens that need a touch screen: on-screen keyboard, Wi-Fi picker, KnowPod sign-in.

#include "screens.h"

#ifdef HAS_TOUCH

#include <ArduinoJson.h>
#include <WiFi.h>
#include "hw/clock.h"
#include "net/http.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "store/config.h"

// ============================================================
// Keyboard
// ============================================================

#define KB_UNIT    47                         // key pitch: 10 keys across
#define KB_X0      ((SCREEN_W - 10 * KB_UNIT) / 2)
#define KB_ROW_H   70
#define KB_TOP     (SCREEN_H - 5 * KB_ROW_H - 8)
#define FIELD_Y    (CONTENT_TOP + 10)
#define FIELD_H    68

class KeyboardScreen : public Screen {
public:
    KeyboardScreen(const String &title, const String &initial, bool password,
                   std::function<void(const String &)> on_done)
        : title(title), text(initial), password(password), on_done(on_done) {}

    void draw() override
    {
        GFXcanvas1 &g = gfx();
        draw_title(title);

        // Text field with the cursor at the end; long text shows its end
        Rect f = field();
        g.drawRoundRect(f.x, f.y, f.w, f.h, 12, INK);
        g.drawRoundRect(f.x + 1, f.y + 1, f.w - 2, f.h - 2, 11, INK);
        int text_w = f.w - 24 - (password ? toggle().w + 8 : 0);
        int base = f.y + (f.h + font_ascent(FONT_BODY)) / 2 - 2;
        int x;
        if (password && !reveal) {
            // A dot per character (the last ones, if they don't all fit)
            int n = min<int>(text.length(), (text_w - 6) / 18);
            for (int i = 0; i < n; i++) g.fillCircle(f.x + 20 + i * 18, f.y + f.h / 2, 6, INK);
            x = f.x + 12 + n * 18;
        } else {
            String shown = text;
            while (shown.length() && text_width(shown.c_str(), FONT_BODY) > text_w - 6) shown.remove(0, 1);
            x = draw_text(f.x + 12, base, shown.c_str(), FONT_BODY);
        }
        g.fillRect(x + 2, f.y + 14, 3, f.h - 28, INK);
        if (password) draw_button(toggle(), reveal ? "Hide" : "Show", false, FONT_SMALL);
        if (!note.isEmpty()) draw_text(MARGIN, f.y + f.h + 26, note.c_str(), FONT_SMALL);

        // Keys
        for (const Key &k : layout()) {
            Rect r = key_rect(k);
            bool filled = k.code == DONE || (k.code == SHIFT && (shift || caps));
            if (k.code == DONE || k.code == SHIFT || k.code == BACKSPACE || k.code == MODE) {
                if (filled) g.fillRoundRect(r.x, r.y, r.w, r.h, 10, INK);
                else {
                    g.drawRoundRect(r.x, r.y, r.w, r.h, 10, INK);
                    g.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, 9, INK);
                }
            } else {
                g.drawRoundRect(r.x, r.y, r.w, r.h, 10, INK);
                g.fillRect(r.x + 6, r.y + r.h - 2, r.w - 12, 2, INK);  // keycap edge
            }
            uint16_t c = filled ? PAPER : INK;
            String label = key_label(k);
            Font font = label.length() > 1 ? FONT_SMALL : FONT_BOLD;
            if (k.code == SHIFT) draw_shift_icon(r, c);
            else if (k.code == BACKSPACE) draw_backspace_icon(r, c);
            else draw_text(r.x + (r.w - text_width(label.c_str(), font)) / 2,
                           r.y + (r.h + font_ascent(font)) / 2 - 1, label.c_str(), font, c);
        }
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (ev.id == BTN_OK && ev.action == BTN_CLICK) done();
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_SWIPE_RIGHT && ev.y < KB_TOP) return false;  // back
        if (ev.gesture != TOUCH_TAP && ev.gesture != TOUCH_LONG) return true;
        if (password && toggle().contains(ev.x, ev.y)) {
            reveal = !reveal;
            ui_dirty();
            return true;
        }
        for (const Key &k : layout()) {
            if (!key_rect(k).contains(ev.x, ev.y)) continue;
            press(k, ev.gesture == TOUCH_LONG);
            ui_dirty();
            break;
        }
        return true;
    }

    // Many partial refreshes in a row: clean up now and then
    bool auto_clean() override { return true; }
    const char *hint() override { return ""; }

private:
    enum Code : char { SHIFT = 1, BACKSPACE = 2, MODE = 3, DONE = 4, SPACE = ' ' };
    struct Key {
        char code;      // the character, or a Code
        uint8_t row;
        uint8_t col2;   // left edge in half units
        uint8_t w2;     // width in half units
    };

    String title, text, note;
    bool password;
    bool reveal = false;
    bool shift = false, caps = false, symbols = false;
    std::function<void(const String &)> on_done;

    static Rect field() { return {MARGIN, FIELD_Y, SCREEN_W - 2 * MARGIN, FIELD_H}; }
    static Rect toggle()
    {
        Rect f = field();
        return {f.x + f.w - 88, f.y + 12, 78, f.h - 24};
    }

    std::vector<Key> layout() const
    {
        static const char *letters[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
        static const char *signs[]   = {"!@#$%^&*()", "-_=+[]{}\\|", ";:'\"<>/?~", ".,`#%&*"};
        const char **rows = symbols ? signs : letters;
        std::vector<Key> keys;
        for (int r = 0; r < 4; r++) {
            int n = strlen(rows[r]);
            int start2 = (20 - 2 * n) / 2;  // centered; row 3 has Shift and Del beside it
            for (int i = 0; i < n; i++) keys.push_back({rows[r][i], (uint8_t)r, (uint8_t)(start2 + 2 * i), 2});
        }
        int n3 = strlen(rows[3]);
        int left3 = (20 - 2 * n3) / 2;
        keys.push_back({SHIFT, 3, 0, (uint8_t)left3});
        keys.push_back({BACKSPACE, 3, (uint8_t)(20 - left3), (uint8_t)left3});
        keys.push_back({MODE, 4, 0, 3});
        keys.push_back({'@', 4, 3, 2});
        keys.push_back({SPACE, 4, 5, 8});
        keys.push_back({'.', 4, 13, 2});
        keys.push_back({DONE, 4, 15, 5});
        return keys;
    }

    static Rect key_rect(const Key &k)
    {
        int x = KB_X0 + k.col2 * KB_UNIT / 2;
        int w = k.w2 * KB_UNIT / 2;
        return {x + 2, KB_TOP + k.row * KB_ROW_H + 3, w - 4, KB_ROW_H - 8};
    }

    String key_label(const Key &k) const
    {
        switch (k.code) {
        case SHIFT:     return "Shift";
        case BACKSPACE: return "Del";
        case MODE:      return symbols ? "abc" : "?#+";
        case DONE:      return "OK";
        case SPACE:     return "space";
        default: {
            char c = k.code;
            if (!symbols && (shift || caps) && c >= 'a' && c <= 'z') c -= 32;
            return String(c);
        }
        }
    }

    static void draw_shift_icon(const Rect &r, uint16_t c)
    {
        GFXcanvas1 &g = gfx();
        int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        g.fillTriangle(cx, cy - 14, cx - 13, cy + 1, cx + 13, cy + 1, c);
        g.fillRect(cx - 6, cy, 13, 12, c);
    }

    static void draw_backspace_icon(const Rect &r, uint16_t c)
    {
        GFXcanvas1 &g = gfx();
        int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        g.fillTriangle(cx - 20, cy, cx - 9, cy - 11, cx - 9, cy + 11, c);
        g.fillRect(cx - 9, cy - 11, 26, 23, c);
        uint16_t bg = c == INK ? PAPER : INK;
        for (int t = -1; t <= 1; t++) {
            g.drawLine(cx - 2 + t, cy - 6, cx + 10 + t, cy + 6, bg);
            g.drawLine(cx - 2 + t, cy + 6, cx + 10 + t, cy - 6, bg);
        }
    }

    void press(const Key &k, bool long_press)
    {
        note = "";
        switch (k.code) {
        case SHIFT:
            if (long_press) { caps = !caps; shift = false; }
            else if (caps) caps = false;
            else shift = !shift;
            break;
        case BACKSPACE:
            if (long_press) text = "";
            else if (text.length()) text.remove(text.length() - 1);
            break;
        case MODE:
            symbols = !symbols;
            break;
        case DONE:
            done();
            break;
        default:
            if (text.length() >= 128) { note = "That's the longest it can be."; break; }
            text += k.code == SPACE ? String(' ') : key_label(k);
            shift = false;
        }
    }

    void done()
    {
        auto cb = on_done;
        String result = text;
        ui_pop();
        cb(result);
    }
};

Screen *make_keyboard(const String &title, const String &initial, bool password,
                      std::function<void(const String &)> on_done)
{
    return new KeyboardScreen(title, initial, password, on_done);
}

// ============================================================
// Wi-Fi
// ============================================================

static String signal_label(int rssi)
{
    return rssi >= -60 ? "strong" : rssi >= -72 ? "good" : rssi >= -82 ? "weak" : "very weak";
}

// Signal bars at the right of a list row
static void draw_bars(int x, int y, int rssi, uint16_t c)
{
    GFXcanvas1 &g = gfx();
    int level = rssi >= -60 ? 4 : rssi >= -70 ? 3 : rssi >= -80 ? 2 : 1;
    for (int i = 0; i < 4; i++) {
        int h = 6 + i * 6;
        if (i < level) g.fillRect(x + i * 8, y - h, 6, h, c);
        else g.drawRect(x + i * 8, y - h, 6, h, c);
    }
}

static void connect_and_report(const String &ssid, const String &password, bool hidden)
{
    show_progress("Wi-Fi", "Connecting to " + ssid + " ...");
    String error;
    if (wifi_try(ssid, password, error)) {
        config_add_wifi({ssid, password, hidden});
        for (int i = 0; i < 30 && !clock_valid(); i++) {
            clock_poll();
            delay(100);
        }
        worker_kick();  // waiting recordings upload now
        String body = "Connected to " + ssid + " and saved.\n\n";
        body += clock_valid() ? "Time: " + clock_format("%d.%m.%Y %H:%M") + "\n\n" : String();
        body += "Recordings upload whenever this network is in range. Without Wi-Fi the device "
                "records as usual and uploads later.";
        ui_push(make_message("Connected", body, false, 8000));
    } else {
        ui_push(make_confirm("Not connected", error + "\n\nSave the network anyway? The device will try it "
                             "whenever it needs Wi-Fi.", [=] {
            config_add_wifi({ssid, password, hidden});
            ui_dirty();
        }));
    }
}

static void ask_password(const String &ssid, bool hidden, const String &initial = String())
{
    ui_push(make_keyboard("Password: " + ssid, initial, true, [=](const String &pw) {
        connect_and_report(ssid, pw, hidden);
    }));
}

class WifiScreen : public Screen {
public:
    WifiScreen() { list.empty_text = "Scanning ..."; }

    void draw() override
    {
        if (!scanned) {
            // Draw "Scanning" first, then scan (it takes a few seconds)
            draw_title("Wi-Fi", "Looking for networks ...");
            list.draw();
            scan_pending = true;
            return;
        }
        build();
        draw_title("Wi-Fi", wifi_connected() ? "Connected to " + wifi_ssid() : String("Tap a network to connect"));
        list.draw();

        // Signal bars on the visible network rows
        int rows = list.rows_per_page();
        int first = (list.selected / rows) * rows;
        for (int i = first; i < (int)kinds.size() && i < first + rows; i++) {
            if (kinds[i].type != Row::NETWORK || kinds[i].rssi == 0) continue;
            int y = list.top + (i - first) * 84;
            draw_bars(SCREEN_W - MARGIN - 34, y + 54, kinds[i].rssi, i == list.selected ? PAPER : INK);
        }
    }

    void tick() override
    {
        if (!scan_pending) return;
        scan_pending = false;
        found = wifi_scan();
        scanned = true;
        ui_dirty();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) ui_dirty();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) open(list.selected);
    }

    bool on_touch(const TouchEvent &ev) override
    {
        bool handled;
        int i = list.on_touch(ev, handled);
        if (i >= 0) open(i);
        else if (handled) ui_dirty();
        return handled;
    }

    const char *hint() override { return "Tap a network · Swipe right: back"; }

private:
    struct Row {
        enum Type { NETWORK, SAVED_AWAY, RESCAN, HIDDEN } type;
        String ssid;
        int rssi;
        bool secured;
        bool saved;
    };
    ListView list;
    std::vector<WifiScanResult> found;
    std::vector<Row> kinds;
    bool scanned = false, scan_pending = false;

    void build()
    {
        std::vector<WifiNetwork> saved = config_wifi();
        auto is_saved = [&](const String &ssid) {
            for (const WifiNetwork &n : saved) if (n.ssid == ssid) return true;
            return false;
        };
        int sel = list.selected;
        kinds.clear();
        list.items.clear();
        String connected = wifi_ssid();
        for (const WifiScanResult &r : found) {
            bool s = is_saved(r.ssid);
            String sub = r.ssid == connected ? "Connected" : s ? "Saved" : r.secured ? "Password" : "Open";
            sub += " · " + signal_label(r.rssi) + " signal";
            kinds.push_back({Row::NETWORK, r.ssid, r.rssi, r.secured, s});
            list.items.push_back({fit_text(r.ssid, FONT_BOLD, SCREEN_W - 2 * MARGIN - 60), sub});
        }
        for (const WifiNetwork &n : saved) {
            bool in_range = false;
            for (const WifiScanResult &r : found) in_range |= r.ssid == n.ssid;
            if (in_range) continue;
            kinds.push_back({Row::SAVED_AWAY, n.ssid, 0, true, true});
            list.items.push_back({n.ssid, n.hidden ? "Saved, hidden network" : "Saved, not in range"});
        }
        kinds.push_back({Row::RESCAN, "", 0, false, false});
        list.items.push_back({"Scan again", String(found.size()) + " networks found"});
        kinds.push_back({Row::HIDDEN, "", 0, false, false});
        list.items.push_back({"Other network ...", "Enter the name of a hidden network"});
        list.selected = constrain(sel, 0, (int)kinds.size() - 1);
    }

    void open(int i)
    {
        if (i < 0 || i >= (int)kinds.size()) return;
        Row row = kinds[i];
        switch (row.type) {
        case Row::RESCAN:
            scanned = false;
            list.items.clear();
            ui_dirty();
            return;
        case Row::HIDDEN:
            ui_push(make_keyboard("Network name", "", false, [](const String &ssid) {
                if (!ssid.isEmpty()) ask_password(ssid, true);
            }));
            return;
        case Row::NETWORK:
            if (!row.saved) {
                if (row.secured) ask_password(row.ssid, false);
                else connect_and_report(row.ssid, "", false);
                return;
            }
            // fall through: a saved network
        case Row::SAVED_AWAY: {
            String ssid = row.ssid;
            bool in_range = row.type == Row::NETWORK;
            std::vector<String> options;
            if (in_range) options.push_back(ssid == wifi_ssid() ? "Reconnect" : "Connect");
            options.push_back("Change password");
            options.push_back("Forget");
            ui_push(make_menu(ssid, options, 0, [=](int c) {
                String opt = options[c];
                String pw;
                bool hidden = false;
                for (const WifiNetwork &n : config_wifi()) {
                    if (n.ssid == ssid) { pw = n.password; hidden = n.hidden; }
                }
                if (opt == "Connect" || opt == "Reconnect") connect_and_report(ssid, pw, hidden);
                else if (opt == "Change password") ask_password(ssid, hidden, pw);
                else ui_push(make_confirm("Forget " + ssid + "?", "The device stops using this network.", [=] {
                    config_remove_wifi(ssid);
                    if (wifi_ssid() == ssid) wifi_off(true);
                }));
            }));
            return;
        }
        }
    }
};

Screen *make_wifi()
{
    return new WifiScreen();
}

// ============================================================
// KnowPod account: server and sign-in
// ============================================================

#define DEFAULT_SERVER  "https://www.knowpod.de"
#define API_TIMEOUT_MS  20000

// "knowpod.example.com" -> "https://knowpod.example.com/api/v1"
static String api_url(String server)
{
    server.trim();
    while (server.endsWith("/")) server.remove(server.length() - 1);
    if (server.indexOf("://") < 0) server = "https://" + server;
    int host = server.indexOf("://") + 3;
    if (server.indexOf('/', host) < 0) server += "/api/v1";
    return server;
}

// The API URL without "/api/v1", the way people type it
static String server_name(const String &api)
{
    return api.endsWith("/api/v1") ? api.substring(0, api.length() - 7) : api;
}

static String device_name()
{
    uint8_t mac[6];
    WiFi.macAddress(mac);
    char name[40];
    snprintf(name, sizeof(name), "reTerminal Sticky %02X%02X", mac[4], mac[5]);
    return name;
}

static String json_error(const HttpResponse &r)
{
    if (r.status < 0) return r.body;
    JsonDocument doc;
    deserializeJson(doc, r.body);
    String msg = doc["error"] | "";
    return "HTTP " + String(r.status) + (msg.isEmpty() ? String() : ": " + msg);
}

// Signs in as the user, registers this device, signs out again: the device keeps only its
// own token (revocable in KnowPod's device settings), never the password.
static bool sign_in(const String &api, const String &email, const String &password, String &error)
{
    if (!wifi_connect()) {
        error = config_wifi().empty() ? "Set up Wi-Fi first (Settings > Wi-Fi)." : "No Wi-Fi network in range.";
        return false;
    }
    JsonDocument req;
    req["email"] = email;
    req["password"] = password;
    String body;
    serializeJson(req, body);
    auto json_writer = [](const String &s) {
        return [s](Print &out) { return out.print(s) == s.length(); };
    };
    HttpResponse r = http_request(api + "/auth/login", "POST", {}, "application/json", body.length(),
                                  json_writer(body), API_TIMEOUT_MS);
    if (r.status == 401) { error = "Wrong email or password."; return false; }
    if (r.status == 429) { error = "Too many attempts. Wait a minute and try again."; return false; }
    if (r.status != 200 || r.cookies.isEmpty()) {
        error = "Sign-in failed (" + json_error(r) + "). Is the server address right?";
        return false;
    }
    HttpHeaders cookie = {{"Cookie", r.cookies}};

    JsonDocument dev;
    dev["name"] = device_name();
    body = "";
    serializeJson(dev, body);
    HttpResponse d = http_request(api + "/devices", "POST", cookie, "application/json", body.length(),
                                  json_writer(body), API_TIMEOUT_MS);
    http_request(api + "/auth/logout", "POST", cookie, "", 0, nullptr, API_TIMEOUT_MS);
    JsonDocument res;
    deserializeJson(res, d.body);
    String token = res["token"] | "";
    if ((d.status != 200 && d.status != 201) || token.isEmpty()) {
        error = "Could not register the device (" + json_error(d) + ").";
        return false;
    }
    config_set_backend(api, token, email);
    worker_kick();
    return true;
}

class AccountScreen : public Screen {
public:
    AccountScreen()
    {
        server = server_name(config_backend_url());
        if (server.isEmpty()) server = DEFAULT_SERVER;
        email = config_backend_account();
    }

    void draw() override
    {
        bool signed_in = config_backend_enabled();
        draw_title("KnowPod account", signed_in ? "Signed in" : "Sign in to upload recordings");
        list.items.clear();
        list.items.push_back({"Server", server});
        if (signed_in) {
            list.items.push_back({"Account", email.isEmpty() ? String("(signed in on another device)") : email});
            list.items.push_back({"Device", device_name()});
        } else {
            list.items.push_back({"Email", email.isEmpty() ? String("Tap to enter") : email});
            String masked;
            for (size_t i = 0; i < password.length(); i++) masked += '*';
            list.items.push_back({"Password", password.isEmpty() ? String("Tap to enter") : masked});
        }
        list.bottom = button().y - 10;
        list.selected = constrain(list.selected, 0, (int)list.items.size() - 1);
        list.draw();
        draw_button(button(), signed_in ? "Sign out" : "Sign in", !signed_in, FONT_TITLE);
        if (signed_in)
            draw_paragraph(MARGIN, button().y + button().h + 14, SCREEN_W - 2 * MARGIN,
                           "Recordings upload to this account. Changing the server signs the device out.",
                           FONT_SMALL, CONTENT_BOTTOM);
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) ui_dirty();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) edit(list.selected);
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP && button().contains(ev.x, ev.y)) {
            act();
            return true;
        }
        bool handled;
        int i = list.on_touch(ev, handled);
        if (i >= 0) edit(i);
        else if (handled) ui_dirty();
        return handled;
    }

    const char *hint() override { return "Tap a field to change it"; }

private:
    ListView list;
    String server, email, password;

    static Rect button() { return {MARGIN, CONTENT_TOP + 3 * 84 + 30, SCREEN_W - 2 * MARGIN, 76}; }

    void edit(int i)
    {
        bool signed_in = config_backend_enabled();
        if (i == 0) {
            ui_push(make_keyboard("Server", server, false, [this](const String &s) {
                if (s.isEmpty()) return;
                String api = api_url(s);
                server = server_name(api);
                if (api != config_backend_url()) config_set_backend(api, "");  // other server: sign in there
                ui_dirty();
            }));
        } else if (signed_in) {
            return;
        } else if (i == 1) {
            ui_push(make_keyboard("Email", email, false, [this](const String &s) {
                email = s;
                email.trim();
                ui_dirty();
            }));
        } else if (i == 2) {
            ui_push(make_keyboard("Password", password, true, [this](const String &s) {
                password = s;
                ui_dirty();
                if (!email.isEmpty() && !password.isEmpty()) act();  // straight on to signing in
            }));
        }
    }

    void act()
    {
        if (config_backend_enabled()) {
            ui_push(make_confirm("Sign out?",
                                 "Recordings stay on the device and upload once you sign in again. The device "
                                 "stays listed in KnowPod's device settings, where you can remove it.",
                                 [] { config_set_backend(config_backend_url(), ""); }));
            return;
        }
        if (email.isEmpty()) { edit(1); return; }
        if (password.isEmpty()) { edit(2); return; }
        show_progress("Signing in", "Connecting to " + server + " ...");
        String error;
        if (sign_in(api_url(server), email, password, error)) {
            password = "";
            ui_push(make_message("Signed in", "This device now uploads its recordings to " + email +
                                 "'s KnowPod. Recordings made offline upload as soon as Wi-Fi is available.",
                                 false, 8000));
        } else {
            ui_push(make_message("Not signed in", error));
        }
    }
};

Screen *make_account()
{
    return new AccountScreen();
}

#endif  // HAS_TOUCH
