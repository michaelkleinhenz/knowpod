#include "app.h"
#include <driver/rtc_io.h>
#include "audio/audio.h"
#include "board.h"
#include "debug.h"
#include "hw/buttons.h"
#include "hw/clock.h"
#include "hw/epd.h"
#include "hw/power.h"
#include "hw/touch.h"
#include "net/ble.h"
#include "net/live.h"
#include "net/web.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "session.h"
#include "store/config.h"
#include "store/recordings.h"
#include "ui/screens.h"
#include "i18n.h"

// 3.97" buttons (HAS_ROCKER):
//   rocker up/down  scroll             rocker press  open/choose
//   hold rocker     back               BOOT click    back (stop while recording)
//   hold BOOT       start recording                  PWR click   sleep
//   rocker press while recording: highlight
//   hold PWR        power off
//
// reTerminal Sticky (touch screen, HAS_3KEYS):
//   tap             open/choose        swipe up/down, Up/Down keys   scroll
//   swipe right, ‹  back               AI click      sleep (stop while recording)
//   Record tile     start recording    hold AI 2 s   power off
//   asleep: the AI button wakes the device
//   while recording: Up/Down switch transcript/summary, tap the buttons to highlight/stop
//   while recording, locked (Settings → Lock while recording, on by default): touches and
//     Up/Down do nothing, a single AI click doesn't stop and holding AI doesn't power off;
//     double-click AI to unlock (or lock again). It locks again after LOCK_IDLE_MS without input.
//
// 1.54" buttons:
//   BOOT click      next / stop recording
//   BOOT hold       back (sleep on home screen)
//   PWR click       select / highlight while recording
//   PWR hold 2s     power off

#define SAVED_HOME_MS  10000   // "Saved" message returns to the home screen
#define CPU_IDLE_MHZ   80      // the lowest clock Wi-Fi and Bluetooth can start at
#define CPU_IDLE_MS    10000   // full speed for this long after a button press

static bool sd_ok, codec_ok;
static int last_minute = -1;
static uint32_t last_activity = 0;
static uint32_t cpu_full_mhz = 0;  // the clock the chip boots with

#ifdef HAS_3KEYS
#define DOUBLE_CLICK_MS  500     // the second AI click of a double-click comes within this
#define LOCK_IDLE_MS     15000   // unlocked while recording: locks again after this without input
static bool locked = false;
static uint32_t ai_click_ms = 0;  // a first AI click waiting for a second one (0: none)
static uint32_t last_input = 0;   // last button or touch while recording

bool input_locked() { return locked && session_active(); }

static void set_locked(bool on)
{
    last_input = millis();
    if (locked == on) return;
    locked = on;
    Serial.println(on ? "Input locked" : "Input unlocked");
    ui_dirty();
}
#else
bool input_locked() { return false; }
#endif

// ============================================================
// Recording
// ============================================================

void start_recording_from_ui()
{
    String error;
    if (!sd_ok) error = T("No SD card.");
    else if (!codec_ok) error = T("Microphone not available.");
    else if (recorder_active()) error = T("The microphone is busy.");
    if (error.isEmpty() && session_start(error)) {
#ifdef HAS_3KEYS
        ai_click_ms = 0;
        set_locked(config_lock_while_recording());
#endif
        ui_push(make_recording());
        return;
    }
    ui_push(make_message("Cannot record", error));
}

static void stop_recording(const String &reason = String())
{
    SessionInfo info;
    session_stop(info);

    String body;
    if (!reason.isEmpty()) body += reason + "\n\n";
    body += T("Duration: ") + format_duration(info.seconds) + "\n";
    body += T("Highlights: ") + String(info.highlights) + "\n\n";
    // Without Wi-Fi, a paired knowpod app takes the recording over Bluetooth and uploads it
    bool via_app = config_bluetooth_enabled() && ble_paired_count() > 0;
#ifdef HAS_TOUCH
    const char *setup = "Set up Wi-Fi and sign in (Settings) to upload it to KnowPod.";
#else
    const char *setup = "Add Wi-Fi and the backend token to config.json to upload it to knowpod.";
#endif
    LiveView live = live_view();
    if (!config_backend_enabled() || (config_wifi().empty() && !via_app))
        body += T(setup);
    else if (live_busy() && !live.transcript.isEmpty())
        body += T("The live transcript and summary become the note's; the audio is uploaded "
                  "to KnowPod too.");
    else
        body += T("It is uploaded to knowpod when Wi-Fi is available (or through the paired app); "
                  "the transcript and summary appear there.");

    ui_replace(make_message(reason.isEmpty() ? "Saved" : "Recording stopped", body, false, SAVED_HOME_MS));
    ui_dirty(true);  // the recording screen changed many times
}

void stop_recording_from_ui()
{
    if (session_active()) stop_recording();
}

// ============================================================
// Power
// ============================================================

static void power_off_now()
{
    if (session_active()) stop_recording();
    display_clear();
#if SCREEN_H >= 400
    draw_logo(SCREEN_W / 2, SCREEN_H / 2 - 50, 72);
    draw_text_centered(SCREEN_H / 2 + 20, T("Powered off"), FONT_BODY);
    draw_text_centered(SCREEN_H / 2 + 60, T(POWER_ON_HINT), FONT_SMALL);
#else
    draw_logo(SCREEN_W / 2, SCREEN_H / 2 - 20, 28);
    draw_text_centered(SCREEN_H / 2 + 14, T("Powered off"), FONT_BODY);
    draw_text_centered(SCREEN_H / 2 + 30, T(POWER_ON_HINT), FONT_SMALL);
#endif
    display_update(true);
    web_stop();
    power_off();
    ui_dirty(true);
}

// Deep sleep keeps the e-ink image; a button or timer wake the board, which
// then boots again. A timer switches the device off after a long sleep.
static void enter_deep_sleep()
{
    Serial.println("Going to deep sleep");
    ui_push(make_sleep());
    ui_render(true);
    wifi_off(true);

#ifdef HAS_ROCKER
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);

    static const gpio_num_t WAKE_PINS[] = {
        (gpio_num_t)PIN_KEY_UP, (gpio_num_t)PIN_KEY_OK, (gpio_num_t)PIN_KEY_DOWN};
    uint64_t mask = 0;
    for (gpio_num_t pin : WAKE_PINS) {
        rtc_gpio_pullup_en(pin);
        rtc_gpio_pulldown_dis(pin);
        mask |= 1ULL << pin;
    }
    esp_sleep_enable_ext1_wakeup(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    rtc_gpio_pulldown_en((gpio_num_t)PIN_KEY_PWR);
    rtc_gpio_pullup_dis((gpio_num_t)PIN_KEY_PWR);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_KEY_PWR, 1);
#elif defined(HAS_3KEYS)
    // Only the AI button wakes the Sticky, so the side keys can't wake it by accident.
    // The press that sent us to sleep must be over, or it wakes the board at once.
    while (digitalRead(PIN_KEY_OK) == LOW) delay(10);
    rtc_gpio_pullup_en((gpio_num_t)PIN_KEY_OK);
    rtc_gpio_pulldown_dis((gpio_num_t)PIN_KEY_OK);
    esp_sleep_enable_ext1_wakeup(1ULL << PIN_KEY_OK, ESP_EXT1_WAKEUP_ANY_LOW);
#else
    // 1.54": only PWR is on an LP GPIO that can wake the C6 (active low)
    while (digitalRead(PIN_KEY_PWR) == LOW) delay(10);  // the press that sent us to sleep
    rtc_gpio_pullup_en((gpio_num_t)PIN_KEY_PWR);
    rtc_gpio_pulldown_dis((gpio_num_t)PIN_KEY_PWR);
    esp_sleep_enable_ext1_wakeup(1ULL << PIN_KEY_PWR, ESP_EXT1_WAKEUP_ANY_LOW);
#endif

    int hours = config_power_off_hours();
    if (hours > 0) esp_sleep_enable_timer_wakeup((uint64_t)hours * 3600ULL * 1000000ULL);
    // The board stays powered in deep sleep: nothing else may keep drawing current
    audio_sleep();
    epd_power_off();
    touch_sleep();
#ifdef BOARD_STICKY_397
    power_hold_in_sleep();
#endif
    Serial.flush();
    esp_deep_sleep_start();
}

static bool may_sleep()
{
    int minutes = config_sleep_minutes();
    if (minutes <= 0 || millis() - last_activity < (uint32_t)minutes * 60000) return false;
    // With web access on USB power, stay awake so the web page stays reachable
    if (web_active() && power_status().usb_connected) return false;
    // An app reading recordings over Bluetooth, or one being paired, needs the device awake;
    // so does one that may still come for the recordings offered without Wi-Fi
    if (ble_connected() || ble_pairing() || ble_offering()) return false;
    return !session_active() && !recorder_active() && !worker_busy() && !live_busy();
}

// Most of the time the device only shows a screen and waits for a button: the
// CPU then runs at a lower clock. Anything that needs the speed (recording,
// MP3 encoding, Wi-Fi, an app connected over Bluetooth, the web server, a user paging
// through screens) runs at the full clock.
static void update_cpu_clock()
{
    bool busy = session_active() || recorder_active() || worker_busy() || wifi_on() || ble_connected() || live_busy() ||
                web_active() || millis() - last_activity < CPU_IDLE_MS;
    uint32_t mhz = busy ? cpu_full_mhz : min<uint32_t>(CPU_IDLE_MHZ, cpu_full_mhz);
    if (getCpuFrequencyMhz() != mhz) setCpuFrequencyMhz(mhz);
}

void app_activity()
{
    last_activity = millis();
    update_cpu_clock();
}

// ============================================================
// Events
// ============================================================

static void handle_event(const ButtonEvent &ev)
{
    Serial.printf("Button %s %s\n", button_name(ev.id),
                  ev.action == BTN_CLICK ? "click" : ev.action == BTN_LONG ? "long"
                  : ev.action == BTN_VLONG ? "vlong" : "repeat");
    last_activity = millis();

#ifdef HAS_ROCKER
    // ── 3.97" (5 buttons) ───────────────────────────────────────
    if (ev.id == BTN_PWR) {
        if (ev.action == BTN_LONG) power_off_now();
        else if (!session_active() && !recorder_active()) enter_deep_sleep();
        return;
    }

    if (session_active()) {
        if (ev.id == BTN_BOOT && ev.action == BTN_CLICK) stop_recording();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) { session_highlight(); ui_dirty(); }
        else if (ev.id == BTN_UP || ev.id == BTN_DOWN) { if (Screen *top = ui_top()) top->on_button(ev); }  // live view
        return;
    }

    if (ev.id == BTN_BOOT && ev.action == BTN_LONG) {
        if (!recorder_active()) start_recording_from_ui();
        return;
    }

    Screen *top = ui_top();
    if (!top) return;
    bool back = (ev.id == BTN_BOOT && ev.action == BTN_CLICK) || (ev.id == BTN_OK && ev.action == BTN_LONG);
    if (back) top->on_back();
    else top->on_button(ev);

#elif defined(HAS_3KEYS)
    // ── reTerminal Sticky (AI + Up/Down; the touch screen does the rest) ──
    // The AI button sleeps (and wakes) the device; recordings start from the Record tile.
    if (ev.id == BTN_OK && ev.action == BTN_VLONG) {
        if (!input_locked()) power_off_now();
        return;
    }

    if (session_active()) {
        if (ev.id == BTN_OK && ev.action == BTN_CLICK) {
            if (!config_lock_while_recording()) {
                stop_recording();
                return;
            }
            // A double-click locks or unlocks; a single click (see poll_lock()) stops when unlocked
            uint32_t now = millis();
            if (ai_click_ms && now - ai_click_ms < DOUBLE_CLICK_MS) {
                ai_click_ms = 0;
                set_locked(!locked);
            } else {
                ai_click_ms = now ? now : 1;
            }
            return;
        }
        if (input_locked() || ev.id == BTN_OK) return;
        last_input = millis();
        if (Screen *top = ui_top()) top->on_button(ev);  // Up/Down: transcript or summary
        return;
    }

    if (ev.id == BTN_OK) {  // click, or released before the power-off hold
        if (!recorder_active()) enter_deep_sleep();
        return;
    }

    if (Screen *top = ui_top()) top->on_button(ev);

#else
    // ── 1.54" (BOOT + PWR) ─────────────────────────────────────
    // BOOT: click = next/stop, hold = back; PWR: click = select/highlight, hold 2 s = power off

    if (ev.id == BTN_PWR && ev.action == BTN_VLONG) {
        power_off_now();
        return;
    }

    if (session_active()) {
        if (ev.id == BTN_BOOT && ev.action == BTN_CLICK) stop_recording();
        else if (ev.id == BTN_PWR && ev.action == BTN_CLICK) { session_highlight(); ui_dirty(); }
        return;
    }

    if (ev.id == BTN_BOOT && ev.action == BTN_LONG) {
        if (ui_is_root()) enter_deep_sleep();
        else if (Screen *top = ui_top()) top->on_back();
        return;
    }

    Screen *top = ui_top();
    if (!top) return;

    if (ev.id == BTN_BOOT && ev.action == BTN_CLICK) {
        top->on_button({BTN_DOWN, BTN_CLICK});
    } else if (ev.id == BTN_PWR) {  // click, or released before the power-off hold
        top->on_button({BTN_OK, BTN_CLICK});
    }
#endif
}

static void handle_touch(const TouchEvent &ev)
{
    Serial.printf("Touch %s at %d,%d\n", touch_gesture_name(ev.gesture), ev.x, ev.y);
    last_activity = millis();
    Screen *top = ui_top();
    if (!top) return;
    if (session_active()) {
        if (input_locked()) return;
#ifdef HAS_3KEYS
        last_input = millis();
#endif
        top->on_touch(ev);  // the recording screen's buttons; no going back while recording
        return;
    }
    if (ev.gesture == TOUCH_TAP && back_zone(ev.x, ev.y)) {
        top->on_back();
        return;
    }
    if (top->on_touch(ev)) return;
    switch (ev.gesture) {
    case TOUCH_SWIPE_RIGHT:
        if (!ui_is_root()) top->on_back();
        break;
    case TOUCH_SWIPE_UP:
        top->on_button({BTN_DOWN, BTN_CLICK});
        break;
    case TOUCH_SWIPE_DOWN:
        top->on_button({BTN_UP, BTN_CLICK});
        break;
    default:
        break;
    }
}

#ifdef HAS_3KEYS
// A single AI click is known only once no second one followed; the lock comes back
// by itself after a while without input
static void poll_lock()
{
    if (!session_active()) {
        locked = false;
        ai_click_ms = 0;
        return;
    }
    uint32_t now = millis();
    if (ai_click_ms && now - ai_click_ms >= DOUBLE_CLICK_MS) {
        ai_click_ms = 0;
        if (!locked) {
            stop_recording();
            return;
        }
    }
    if (!locked && !ai_click_ms && now - last_input >= LOCK_IDLE_MS && config_lock_while_recording())
        set_locked(true);
}
#endif

// ============================================================
// Entry points
// ============================================================

void app_begin(bool sd, bool codec)
{
    sd_ok = sd;
    codec_ok = codec;
    last_activity = millis();
    cpu_full_mhz = getCpuFrequencyMhz();
    display_set_flipped(config_flip_screen());
    touch_set_flipped(config_flip_screen());
    display_begin();
    ui_push(make_home());
    ui_render(true);
}

void app_loop()
{
    debug_stage = "garbage";
    ui_collect_garbage();
    debug_stage = "clock_poll";
    clock_poll();

    if (session_active()) {
        debug_stage = "session_poll";
        String reason;
        if (!session_poll(reason)) stop_recording(reason);
    }

    debug_stage = "buttons";
    ButtonEvent ev;
    while (buttons_get(ev)) handle_event(ev);
    TouchEvent tev;
    while (touch_get(tev)) handle_touch(tev);
#ifdef HAS_3KEYS
    poll_lock();
#endif
    debug_stage = "cpu clock";
    update_cpu_clock();

    debug_stage = "web_poll";
    web_poll();
    debug_stage = "screen tick";
    if (Screen *top = ui_top()) top->tick();

    // Keep the clock in the status bar current
    int minute = clock_valid() ? clock_format("%M").toInt() : -1;
    if (minute != last_minute) {
        last_minute = minute;
        ui_dirty();
    }

    debug_stage = "may_sleep";
    if (may_sleep()) enter_deep_sleep();
    debug_stage = "render";
    ui_render();
}
