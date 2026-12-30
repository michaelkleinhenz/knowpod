#include "screens.h"
#include "store/sdcard.h"
#include "audio/audio.h"
#include "hw/clock.h"
#include "hw/power.h"
#include "net/ble.h"
#include "net/live.h"
#include "net/ota.h"
#include "net/web.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "store/config.h"

static const int SLEEP_CHOICES[] = {0, 1, 2, 5, 10, 30};

static String sleep_name(int minutes)
{
    return minutes <= 0 ? String(T("Never")) : String(minutes) + " min";
}

static String device_info()
{
    String s;
    PowerStatus p = power_status();
    s += T("Battery: ");
    if (p.battery_percent < 0) s += T("none (USB power)");
    else s += String(p.battery_percent) + " %, " + String(p.battery_mv / 1000.0f, 2) + " V" +
              (p.charging ? T(", charging") : p.usb_connected ? ", USB" : "");
    s += String("\n") + T("Time: ") + (clock_valid() ? clock_format("%a %d.%m.%Y %H:%M") : String(T("not set")));
    s += "\nWi-Fi: " + (wifi_connected() ? wifi_ssid() + " (" + wifi_ip() + ")" : String(T("off")));
    float total = SDCARD.totalBytes() / 1e9f;
    float free_gb = (SDCARD.totalBytes() - SDCARD.usedBytes()) / 1e9f;
    s += "\n" + TF("SD card: %1 GB free of %2 GB", String(free_gb, 1), String(total, 1));
    s += "\nBackend: " + (config_backend_enabled() ? config_backend_url() : String(T("off (not signed in)")));
    s += "\nBluetooth: " + ble_status() + ", " + TF("%1 paired apps", String(max(ble_paired_count(), 0)));
    int uploads = worker_pending_uploads();
    if (uploads) s += String("\n") + T("Waiting for upload: ") + String(uploads);
    s += "\nFirmware: " + String(ota_version()) + " (" + ota_board() + ")";
    s += "\n" + TF("Free memory: %1 KB RAM", String(ESP.getFreeHeap() / 1024));
#ifdef BOARD_HAS_PSRAM
    s += ", " + String(ESP.getFreePsram() / 1024) + " KB PSRAM";
#endif
    return s;
}

static String web_access_info()
{
    return TF("Browser: %1 (or http://knowpod.local/)\nUser: knowpod\nPassword: %2\n\n"
              "On USB power the device stays awake; on battery it sleeps after the idle time and "
              "the server is unreachable until you wake it.", web_url(), config_web_password());
}

// ============================================================
// Firmware update
// ============================================================

#define OTA_MIN_BATTERY  20   // percent, unless on USB power

static String megabytes(size_t bytes)
{
    return String(bytes / 1048576.0f, 1) + " MB";
}

static void install_firmware(const FirmwareOffer &offer)
{
    PowerStatus p = power_status();
    if (p.battery_percent >= 0 && p.battery_percent < OTA_MIN_BATTERY && !p.usb_connected) {
        ui_push(make_message("Battery low", TF("Charge the battery to at least %1 % or connect USB power, then update.",
                                               String(OTA_MIN_BATTERY))));
        return;
    }
    String title = TF("Updating to %1", offer.version);
    worker_set_paused(true);  // no uploads beside the download
#ifndef BOARD_HAS_PSRAM
    web_stop();               // the heap has room for one TLS connection and little else
#endif
    show_progress(title, T("Downloading the firmware ...\nKeep the device on."));
    int shown = 0;
    String error;
    bool ok = ota_install(offer, [&](int percent) {
        if (percent < shown + 10 && percent < 100) return;
        shown = percent;
        show_progress(title, TF("Downloading the firmware ... %1 %\nKeep the device on.", String(percent)));
    }, error);
    if (ok) {
        show_progress(TF("Firmware %1 installed", offer.version), T("Restarting ..."));
        // An upload step may still be finishing; it resumes after the restart anyway
        for (int i = 0; i < 100 && worker_busy(); i++) delay(100);
        wifi_off(true);
        delay(500);
        ESP.restart();
    }
    worker_set_paused(false);
    ui_push(make_message("Update failed", error + "\n\n" + TF("The device keeps running firmware %1.", ota_version())));
}

static void check_firmware()
{
    show_progress(T("Firmware update"), T("Checking for new firmware ..."));
    FirmwareOffer offer = ota_check();
    String running = TF("This device runs firmware %1.", ota_version());
    if (!offer.ok) {
        ui_push(make_message("Firmware update", T("Could not check for new firmware: ") + offer.error));
    } else if (!offer.newer) {
        ui_push(make_message("Up to date", running + (offer.available ? String(" ") + T("It is the newest.")
                                     : String("\n\n") + T("The latest release has no firmware for this device."))));
    } else {
        ui_push(make_confirm(TF("Install %1?", offer.version),
                             running + " " +
                                 TF("Version %1 is available (%2). The device downloads it and restarts, which "
                                    "takes a minute or two. Recordings stay on the SD card.",
                                    offer.version, megabytes(offer.size)),
                             [offer] { install_firmware(offer); }));
    }
}

// Pairing mode for the knowpod app: shows the device name to pick in the app
// and the passkey to enter there. The passkey only exists once the app asks
// for it; a new one is made for every attempt.
class BlePairingScreen : public Screen {
public:
    BlePairingScreen()
    {
        ble_start_pairing();  // Wi-Fi waits meanwhile; it can't run beside Bluetooth
        web_stop();
        wifi_off(true);
    }
    ~BlePairingScreen() override { ble_stop_pairing(); }

    void draw() override
    {
        seen = state();
        draw_title("Pair with app");

        int x = MARGIN;
        int y = CONTENT_TOP + font_ascent(FONT_SMALL);
        draw_text(x, y, T("Device"), FONT_SMALL);
        y += line_height(FONT_BOLD);
        draw_text(x, y, ble_name().c_str(), FONT_BOLD);

        y += line_height(FONT_SMALL) + 8;
        draw_text(x, y, T("Code"), FONT_SMALL);
        String key = ble_passkey();
        if (ble_paired_now()) {
            y += line_height(FONT_BOLD);
            draw_text(x, y, T("Paired."), FONT_BOLD);
        } else if (!key.isEmpty()) {
            y += font_ascent(FONT_DIGITS) + 6;
            draw_text(x, y, key.c_str(), FONT_DIGITS);
        } else {
            y += line_height(FONT_BODY);
            draw_text(x, y, T(ble_pairing() ? "Waiting for the app..." : "Pairing has ended."), FONT_BODY);
        }
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (ev.id == BTN_OK && ev.action == BTN_CLICK) ui_pop();
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture != TOUCH_TAP) return false;
        ui_pop();
        return true;
    }

    void tick() override
    {
        if (state() != seen) ui_dirty();
    }

#ifdef HAS_ROCKER
    const char *hint() override { return "Press: close"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Tap to close"; }
#else
    const char *hint() override { return "PWR: close"; }
#endif

private:
    String seen;

    // What the screen shows; it is redrawn only when this changes
    static String state()
    {
        return ble_passkey() + (ble_pairing() ? "p" : "") + (ble_paired_now() ? "d" : "");
    }
};

static Screen *make_ble_pairing()
{
    return new BlePairingScreen();
}

class SettingsScreen : public Screen {
public:
    void draw() override
    {
        build();
        draw_title("Settings");
        list.draw();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) ui_dirty();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) run(list.selected);
    }

    bool on_touch(const TouchEvent &ev) override
    {
        bool handled;
        int i = list.on_touch(ev, handled);
        if (i >= 0) run(i);
        else if (handled) ui_dirty();
        return handled;
    }

#ifdef HAS_ROCKER
    const char *hint() override { return "Press: change · Hold press: back"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Tap to change · Swipe right: back"; }
#else
    const char *hint() override { return "PWR: change · Hold BOOT: back"; }
#endif

private:
    enum Item { DEVICE_INFO, WIFI, ACCOUNT, LIVE, BLUETOOTH, SOUNDS, LOCK, SLEEP, WEB, FLIP, LANGUAGE, FIRMWARE };
    ListView list;
    std::vector<Item> ids;

    void build()
    {
        int sel = list.selected;
        list.items.clear();
        ids.clear();
        auto add = [&](Item id, const String &title, const String &sub) {
            ids.push_back(id);
            list.items.push_back({T(title.c_str()), sub});
        };
        PowerStatus p = power_status();
        String brief = p.battery_percent >= 0 ? TF("Battery %1 %", String(p.battery_percent)) : String(T("USB power"));
        add(DEVICE_INFO, "Device info", brief);
#ifdef HAS_TOUCH
        add(WIFI, "Wi-Fi", wifi_connected() ? TF("Connected to %1", wifi_ssid())
                           : config_wifi().empty() ? String(T("Not set up: tap to pick a network"))
                                                   : TF("%1 saved, off until needed", String(config_wifi().size())));
        add(ACCOUNT, "KnowPod account", config_backend_enabled() ? TF("Signed in · %1", backend_host())
                                                                 : String(T("Not signed in")));
#else
        add(WIFI, "Wi-Fi & time sync", wifi_connected() ? TF("Connected to %1", wifi_ssid()) : String(T("Off")));
#endif
#ifdef HAS_LIVE
        add(LIVE, "Live transcription", T(config_live_enabled() ? "On: text and summary while recording" : "Off"));
#endif
        add(BLUETOOTH, "Bluetooth transfer", ble_status());
        add(SOUNDS, "Recording sounds", T(config_sound_cues() ? "On" : "Off"));
#ifdef HAS_3KEYS
        add(LOCK, "Lock while recording", T(config_lock_while_recording() ? "On: double-click AI to unlock" : "Off"));
#endif
        add(SLEEP, "Sleep after", sleep_name(config_sleep_minutes()));
        add(WEB, "Web access", web_active() ? web_url()
                               : String(T(config_web_enabled() ? "On (waiting for Wi-Fi)" : "Off")));
#ifdef HAS_TOUCH
        add(FLIP, "Screen orientation", T(config_flip_screen() ? "Upside down" : "Normal"));
#endif
        add(LANGUAGE, "Language", language_name(i18n_language()));
        String update = ota_update_available();
        add(FIRMWARE, "Firmware update", update.isEmpty() ? TF("Version %1", ota_version())
                                                          : TF("Update to %1 available", update));
        list.selected = constrain(sel, 0, (int)ids.size() - 1);
    }

    static String backend_host()
    {
        String url = config_backend_url();
        int start = url.indexOf("://");
        url = url.substring(start < 0 ? 0 : start + 3);
        int slash = url.indexOf('/');
        return slash < 0 ? url : url.substring(0, slash);
    }

    void run(int index)
    {
        if (ids.empty()) build();
        if (index < 0 || index >= (int)ids.size()) return;
        switch (ids[index]) {
        case DEVICE_INFO:
            ui_push(make_message("Device info", device_info()));
            break;

        case WIFI: {
#ifdef HAS_TOUCH
            ui_push(make_wifi());
#else
            show_progress("Wi-Fi", T("Connecting ..."));
            String result;
            if (!wifi_connect()) {
                result = T(config_wifi().empty() ? "No Wi-Fi configured. Add networks to \"wifi\" in /config.json."
                                                 : "Connection failed.");
            } else {
                for (int i = 0; i < 50 && !clock_valid(); i++) {
                    clock_poll();
                    delay(100);
                }
                clock_poll();
                result = TF("Connected to %1.", wifi_ssid()) + "\n" +
                         (clock_valid() ? T("Time: ") + clock_format("%d.%m.%Y %H:%M") : String(T("Time not synced yet.")));
            }
            std::vector<WifiNetwork> nets = config_wifi();
            if (!nets.empty()) {
                result += String("\n\n") + T("Networks, tried in this order:");
                for (size_t i = 0; i < nets.size(); i++)
                    result += "\n" + String(i + 1) + ". " + nets[i].ssid +
                              (nets[i].ssid == wifi_ssid() ? T(" (connected)") : "");
                result += String("\n\n") + T("Edit them on the web page under Wi-Fi.");
            }
            ui_push(make_message("Wi-Fi", result));
#endif
            break;
        }

        case ACCOUNT:
#ifdef HAS_TOUCH
            ui_push(make_account());
#endif
            break;

        case LIVE:
            config_set_live_enabled(!config_live_enabled());
            ui_dirty();
            break;

        case BLUETOOTH: {
            std::vector<String> options = {"Pair with app", config_bluetooth_enabled() ? "Turn off" : "Turn on"};
            if (ble_paired_count() > 0) options.push_back("Forget paired apps");
            ui_push(make_menu("Bluetooth transfer", options, 0, [](int c) {
                if (c == 0) {
                    if (!config_bluetooth_enabled()) config_set_bluetooth_enabled(true);
                    ui_push(make_ble_pairing());
                } else if (c == 1) {
                    config_set_bluetooth_enabled(!config_bluetooth_enabled());
                    worker_kick();
                } else {
                    ui_push(make_confirm("Forget paired apps",
                                         "Apps can only take recordings over Bluetooth again after pairing anew.",
                                         [] { ble_forget_all(); }));
                }
            }));
            break;
        }

        case SOUNDS:
            config_set_sound_cues(!config_sound_cues());
            if (config_sound_cues()) play_cue(CUE_START);  // let the user hear it
            ui_dirty();
            break;

        case LOCK:
            config_set_lock_while_recording(!config_lock_while_recording());
            ui_dirty();
            break;

        case SLEEP: {
            std::vector<String> names;
            int sel = 0;
            for (int m : SLEEP_CHOICES) {
                if (m == config_sleep_minutes()) sel = names.size();
                names.push_back(sleep_name(m));
            }
            ui_push(make_menu("Sleep after", names, sel, [](int s) {
                config_set_sleep_minutes(SLEEP_CHOICES[s]);
            }));
            break;
        }

        case WEB:
            if (config_web_enabled()) {
                ui_push(make_menu("Web access", {"Show connection details", "Turn off"}, 0, [](int c) {
                    if (c == 0) {
                        ui_push(make_message("Web access",
                                             web_active() ? web_access_info()
                                                          : String("Not running yet; it starts when Wi-Fi is available.")));
                    } else {
                        config_set_web_enabled(false);
                        web_stop();
                    }
                }));
            } else {
                config_set_web_enabled(true);
                show_progress(T("Web access"), T("Connecting ..."));
                String error;
                if (web_start(error))
                    ui_push(make_message("Web access", web_access_info()));
                else
                    ui_push(make_message("Web access", error + "\n\n" + T("It starts automatically when Wi-Fi is available.")));
            }
            break;

        case FIRMWARE:
            check_firmware();
            break;

        case LANGUAGE: {
            std::vector<String> names;
            for (int l = 0; l < LANG_COUNT; l++) names.push_back(language_name((Language)l));
            ui_push(make_menu("Language", names, i18n_language(), [](int l) {
                config_set_language(language_code((Language)l));
                ui_dirty();
            }));
            break;
        }

        case FLIP: {
            bool flip = !config_flip_screen();
            config_set_flip_screen(flip);
            display_set_flipped(flip);
            touch_set_flipped(flip);
            ui_dirty(true);
            break;
        }
        }
    }
};

Screen *make_settings()
{
    return new SettingsScreen();
}
