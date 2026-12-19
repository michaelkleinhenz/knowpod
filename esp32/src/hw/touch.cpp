#include "touch.h"

const char *touch_gesture_name(TouchGesture g)
{
    switch (g) {
    case TOUCH_TAP:         return "tap";
    case TOUCH_LONG:        return "long";
    case TOUCH_SWIPE_UP:    return "swipe up";
    case TOUCH_SWIPE_DOWN:  return "swipe down";
    case TOUCH_SWIPE_LEFT:  return "swipe left";
    case TOUCH_SWIPE_RIGHT: return "swipe right";
    }
    return "?";
}

#ifdef HAS_TOUCH

#include <Wire.h>
#include "ui/display.h"

// GT911 (Goodix). The Sticky's chip ships without a configuration, so the host writes one:
// these 186 bytes (0x8047..0x80FE, checksum at 0x80FF, config_fresh at 0x8100) are from
// Seeed's factory firmware, as published in RyanMercerOS (github.com/ryancarlmercer/
// reTerminal-Sticky, public domain). They set a 480 x 800 (portrait) range.

static const uint8_t GT911_CONFIG[186] = {
    0x63, 0xE0, 0x01, 0x20, 0x03, 0x05, 0x35, 0x00, 0x01, 0x0A, 0x28, 0x0F, 0x50, 0x3C, 0x03, 0x05,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x17, 0x18, 0x1E, 0x14, 0x86, 0x27, 0x08, 0x33, 0x35,
    0x02, 0x08, 0x00, 0x00, 0x01, 0x02, 0x42, 0x1C, 0x00, 0x01, 0x00, 0x0F, 0x00, 0x2A, 0xFF, 0x7F,
    0x00, 0x46, 0x32, 0x28, 0x55, 0x94, 0xD5, 0x02, 0x07, 0x00, 0x00, 0x04, 0x90, 0x2B, 0x00, 0x80,
    0x32, 0x00, 0x71, 0x3A, 0x00, 0x65, 0x43, 0x00, 0x5B, 0x4F, 0x00, 0x5B, 0x00, 0x00, 0x00, 0x00,
    0xF0, 0x4A, 0x3A, 0xFF, 0xFF, 0x27, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x10, 0x0E, 0x0C, 0x0A, 0x08, 0x06, 0x04, 0x02, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x24, 0x22,
    0x21, 0x20, 0x1F, 0x1E, 0x1D, 0x0A, 0x08, 0x06, 0x04, 0x02, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0B, 0x01,
};

#define POLL_MS  20

static uint8_t addr = 0;
static uint16_t max_x = 480, max_y = 800;  // the range the chip reports
static volatile bool flipped = false;
static QueueHandle_t events;

static bool read_reg(uint16_t reg, uint8_t *buf, int n)
{
    Wire1.beginTransmission(addr);
    Wire1.write(reg >> 8);
    Wire1.write(reg & 0xFF);
    if (Wire1.endTransmission(false) != 0) return false;
    if (Wire1.requestFrom((int)addr, n) != n) return false;
    for (int i = 0; i < n; i++) buf[i] = Wire1.read();
    return true;
}

static bool write_reg(uint16_t reg, const uint8_t *buf, int n)
{
    Wire1.beginTransmission(addr);
    Wire1.write(reg >> 8);
    Wire1.write(reg & 0xFF);
    Wire1.write(buf, n);
    return Wire1.endTransmission() == 0;
}

static bool probe(uint8_t a)
{
    Wire1.beginTransmission(a);
    return Wire1.endTransmission() == 0;
}

// The INT level while RST is released selects the address (low: 0x5D, high: 0x14); the
// INT pulse afterwards starts the chip's firmware.
static void reset_chip(bool int_high)
{
    pinMode(PIN_TP_RST, OUTPUT);
    pinMode(PIN_TP_INT, OUTPUT);
    digitalWrite(PIN_TP_RST, LOW);
    digitalWrite(PIN_TP_INT, int_high ? HIGH : LOW);
    delay(20);
    digitalWrite(PIN_TP_RST, HIGH);
    delay(10);
    digitalWrite(PIN_TP_INT, LOW);
    delay(60);
    pinMode(PIN_TP_INT, INPUT);
    delay(50);
}

static bool ensure_config()
{
    uint8_t cur[5] = {0};
    read_reg(0x8047, cur, 5);
    if (cur[0] == 0 || !(cur[1] | cur[2]) || !(cur[3] | cur[4])) {
        for (int attempt = 0; attempt < 3; attempt++) {
            const uint8_t zero = 0;
            write_reg(0x814E, &zero, 1);
            bool ok = true;
            for (int off = 0; off < 185 && ok; off += 48)  // the Wire buffer holds 128 bytes
                ok = write_reg(0x8047 + off, GT911_CONFIG + off, min(48, 185 - off));
            if (ok) ok = write_reg(0x8100, GT911_CONFIG + 185, 1);
            bool accepted = false;
            for (int i = 0; ok && i < 25 && !accepted; i++) {
                delay(20);
                uint8_t fresh = 1;
                accepted = read_reg(0x8100, &fresh, 1) && fresh == 0;
            }
            if (accepted) break;
            delay(60);
        }
        read_reg(0x8047, cur, 5);
    }
    max_x = cur[1] | (cur[2] << 8);
    max_y = cur[3] | (cur[4] << 8);
    if (!max_x || !max_y) max_x = 480, max_y = 800;
    Serial.printf("Touch: GT911 at 0x%02X, range %u x %u\n", addr, max_x, max_y);
    return true;
}

// Reads the first touch point, in the chip's coordinates.
static bool read_point(int &x, int &y)
{
    uint8_t st;
    if (!read_reg(0x814E, &st, 1)) return false;
    bool got = false;
    if ((st & 0x80) && (st & 0x0F)) {
        uint8_t p[4];
        if (read_reg(0x8150, p, 4)) {
            x = p[0] | (p[1] << 8);
            y = p[2] | (p[3] << 8);
            got = true;
        }
    }
    if (st & 0x80) {
        const uint8_t zero = 0;
        write_reg(0x814E, &zero, 1);
    }
    return got;
}

// Chip coordinates (portrait axes) to screen coordinates. The panel is mounted turned 180°
// against the touch sensor (as measured in RyanMercerOS).
static void to_screen(int rx, int ry, int16_t &x, int16_t &y)
{
    int mx = max_x, my = max_y;
    if (mx > my) {  // a configuration with landscape axes
        std::swap(rx, ry);
        std::swap(mx, my);
    }
    int px = rx * SCREEN_W / mx, py = ry * SCREEN_H / my;
    // Upright (as in Seeed's touch code): x along the chip's x, y against its y
    if (!flipped) {
        x = px;
        y = SCREEN_H - 1 - py;
    } else {
        x = SCREEN_W - 1 - px;
        y = py;
    }
    x = constrain(x, 0, SCREEN_W - 1);
    y = constrain(y, 0, SCREEN_H - 1);
}

static void touch_task(void *)
{
    bool down = false;
    int16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t t0 = 0;
    int misses = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        int rx, ry;
        if (read_point(rx, ry)) {
            misses = 0;
            to_screen(rx, ry, x1, y1);
            if (!down) {
                down = true;
                x0 = x1;
                y0 = y1;
                t0 = millis();
            }
            continue;
        }
        // The chip reports a held finger only every few polls; a short gap is not a release
        if (!down || ++misses < 3) continue;
        down = false;
        int dx = x1 - x0, dy = y1 - y0;
        TouchEvent ev = {TOUCH_TAP, x0, y0};
        if (abs(dx) >= TOUCH_SWIPE_PX || abs(dy) >= TOUCH_SWIPE_PX) {
            // The dominant direction must clearly win (6:5), or it is no swipe
            if (abs(dy) * 5 > abs(dx) * 6) ev.gesture = dy < 0 ? TOUCH_SWIPE_UP : TOUCH_SWIPE_DOWN;
            else if (abs(dx) * 5 > abs(dy) * 6) ev.gesture = dx < 0 ? TOUCH_SWIPE_LEFT : TOUCH_SWIPE_RIGHT;
            else continue;
        } else if (millis() - t0 >= TOUCH_LONG_MS) {
            ev.gesture = TOUCH_LONG;
        }
        xQueueSend(events, &ev, 0);
    }
}

bool touch_begin()
{
    pinMode(PIN_TP_EN, OUTPUT);
    digitalWrite(PIN_TP_EN, HIGH);
    delay(20);
    reset_chip(true);
    Wire1.begin(PIN_TP_SDA, PIN_TP_SCL, 400000);
    if (probe(0x14)) addr = 0x14;
    else if (probe(0x5D)) addr = 0x5D;
    else {
        reset_chip(false);
        if (probe(0x5D)) addr = 0x5D;
    }
    if (!addr) {
        Serial.println("Touch: no GT911 found");
        return false;
    }
    ensure_config();
    events = xQueueCreate(8, sizeof(TouchEvent));
    xTaskCreatePinnedToCore(touch_task, "touch", 3072, nullptr, 3, nullptr, 0);
    return true;
}

bool touch_get(TouchEvent &ev)
{
    return events && xQueueReceive(events, &ev, 0) == pdTRUE;
}

void touch_set_flipped(bool f)
{
    flipped = f;
}

void touch_sleep()
{
    digitalWrite(PIN_TP_EN, LOW);
}

#endif  // HAS_TOUCH
