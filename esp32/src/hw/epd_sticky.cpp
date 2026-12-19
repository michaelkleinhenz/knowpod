#ifdef BOARD_STICKY_397

#include "epd.h"
#include <SPI.h>
#include "board.h"

// The reTerminal Sticky ships with one of two controllers for the same 800x480 glass: an
// SSD1677 or an SSD2677. Which one is read from the chip at start (command 0x70 returns 0x07
// on the SSD2677). Command sequences follow Seeed's ESP-IDF driver
// (OSHW-reTerminal-Sticky, examples/esp-idf/components/seeed_epaper).
//
// The panel shares its SPI bus with the SD card: every transfer takes the bus (SPI
// transaction) before it selects the panel, so an SD access from another task never runs
// while the panel listens.
//
// Orientation: Seeed's firmware shows its upright landscape picture by turning it 180° and
// mirroring it left to right, which together flip it top to bottom. The framebuffer here is
// that upright landscape picture, so its rows are sent bottom row first. The UI draws on it
// in portrait with the top on the landscape picture's left (the way Seeed's touch code
// holds the device).

#define SSD2677_CHIP_ID   0x07
#define SPI_HZ            10000000
#define ROW_BYTES         (EPD_WIDTH / 8)

static const SPISettings spi_settings(SPI_HZ, MSBFIRST, SPI_MODE0);
static bool ssd2677 = false;
static bool ssd2677_powered = false;  // high voltage left on after a refresh
static bool awake = false;            // the controller is initialized (not in deep sleep)
static int active_mode = -1;          // the refresh mode the controller is set up for
static bool after_standby = false;    // SSD1677: analog and clock were switched off
static uint8_t *on_screen = nullptr;  // what the panel shows: the base of a partial refresh
static uint8_t *row_buf = nullptr;    // one row, converted for sending
static int ambient_c = 25;            // for the SSD2677's temperature-dependent waveforms

// ============================================================
// Bus
// ============================================================

static void begin_transfer(bool data)
{
    SPI.beginTransaction(spi_settings);
    digitalWrite(PIN_EPD_DC, data ? HIGH : LOW);
    digitalWrite(PIN_EPD_CS, LOW);
}

static void end_transfer()
{
    digitalWrite(PIN_EPD_CS, HIGH);
    SPI.endTransaction();
}

static void command(uint8_t cmd)
{
    begin_transfer(false);
    SPI.write(cmd);
    end_transfer();
}

static void data(const uint8_t *buf, size_t len)
{
    begin_transfer(true);
    SPI.writeBytes(buf, len);
    end_transfer();
}

static void data(uint8_t b) { data(&b, 1); }

static void reg(uint8_t cmd, uint8_t value)
{
    command(cmd);
    data(value);
}

static bool timed_out = false;  // the controller stopped answering: set it up anew

static void wait_ready(uint32_t timeout_ms)
{
    // BUSY is high while the SSD1677 works, low while the SSD2677 works
    int busy = ssd2677 ? LOW : HIGH;
    delay(2);
    uint32_t start = millis();
    while (digitalRead(PIN_EPD_BUSY) == busy) {
        if (millis() - start > timeout_ms) {
            Serial.println("EPD: busy timeout");
            timed_out = true;
            return;
        }
        delay(5);
    }
}

static void reset()
{
    digitalWrite(PIN_EPD_RST, LOW);
    delay(ssd2677 ? 20 : 10);
    digitalWrite(PIN_EPD_RST, HIGH);
    delay(10);
}

// Reads the chip ID before the SPI peripheral takes the pins: the panel answers on its
// data line (3-wire SPI), which is bit-banged here.
static uint8_t read_chip_id()
{
    pinMode(PIN_EPD_SCK, OUTPUT);
    pinMode(PIN_EPD_MOSI, OUTPUT);
    digitalWrite(PIN_EPD_SCK, LOW);

    digitalWrite(PIN_EPD_RST, LOW);
    delay(20);
    digitalWrite(PIN_EPD_RST, HIGH);
    delay(10);
    uint32_t start = millis();
    while (digitalRead(PIN_EPD_BUSY) == LOW && millis() - start < 200) delay(2);

    digitalWrite(PIN_EPD_DC, LOW);
    digitalWrite(PIN_EPD_CS, LOW);
    for (int i = 7; i >= 0; i--) {
        digitalWrite(PIN_EPD_MOSI, (0x70 >> i) & 1);
        delayMicroseconds(1);
        digitalWrite(PIN_EPD_SCK, HIGH);
        delayMicroseconds(1);
        digitalWrite(PIN_EPD_SCK, LOW);
    }
    digitalWrite(PIN_EPD_CS, HIGH);

    pinMode(PIN_EPD_MOSI, INPUT);
    digitalWrite(PIN_EPD_DC, HIGH);
    digitalWrite(PIN_EPD_CS, LOW);
    uint8_t id = 0;
    for (int i = 0; i < 8; i++) {
        digitalWrite(PIN_EPD_SCK, HIGH);
        delayMicroseconds(1);
        id = (id << 1) | (digitalRead(PIN_EPD_MOSI) & 1);
        digitalWrite(PIN_EPD_SCK, LOW);
        delayMicroseconds(1);
    }
    digitalWrite(PIN_EPD_CS, HIGH);
    pinMode(PIN_EPD_MOSI, OUTPUT);
    return id;
}

// ============================================================
// SSD1677
// ============================================================

static void ssd1677_init(EpdRefresh mode)
{
    reset();
    wait_ready(8000);
    if (mode == EPD_REFRESH_FULL) {
        command(0x12);  // software reset
        wait_ready(8000);
    }
    reg(0x18, 0x80);    // internal temperature sensor
    reg(0x3C, mode == EPD_REFRESH_PARTIAL ? 0x80 : 0x01);  // border waveform
    static const uint8_t softstart[] = {0xAE, 0xC7, 0xC3, 0xC0, 0x80};
    command(0x0C);
    data(softstart, sizeof(softstart));
    const uint8_t output[] = {(EPD_HEIGHT - 1) & 0xFF, (EPD_HEIGHT - 1) >> 8, 0x02};
    command(0x01);      // driver output control
    data(output, sizeof(output));
    reg(0x11, 0x03);    // data entry: X and Y increment
    const uint8_t ram_x[] = {0, 0, (EPD_WIDTH - 1) & 0xFF, (EPD_WIDTH - 1) >> 8};
    const uint8_t ram_y[] = {0, 0, (EPD_HEIGHT - 1) & 0xFF, (EPD_HEIGHT - 1) >> 8};
    const uint8_t zero[] = {0, 0};
    command(0x44);
    data(ram_x, sizeof(ram_x));
    command(0x45);
    data(ram_y, sizeof(ram_y));
    command(0x4E);
    data(zero, sizeof(zero));
    command(0x4F);
    data(zero, sizeof(zero));
    wait_ready(8000);
}

// Writes a picture into one of the controller's RAMs (0x24 new, 0x26 old), bottom row first.
static void ssd1677_write(uint8_t ram, const uint8_t *fb)
{
    begin_transfer(false);
    SPI.write(ram);
    digitalWrite(PIN_EPD_DC, HIGH);
    for (int y = EPD_HEIGHT - 1; y >= 0; y--) SPI.writeBytes(fb + y * ROW_BYTES, ROW_BYTES);
    end_transfer();
}

// Seeed's lifecycle: the controller is set up once per refresh mode (a reset when the mode
// changes) and stays awake in between; after each refresh it goes to standby (analog supply
// and clock off) and is resumed (0xC0) before the next one. A busy timeout sets it up anew.
static void ssd1677_show(const uint8_t *fb, EpdRefresh mode)
{
    if (!awake || active_mode != mode || timed_out) {
        timed_out = false;
        ssd1677_init(mode);
        active_mode = mode;
        after_standby = false;
    } else if (after_standby) {
        // Resume from standby first (clock and analog supply on), as Seeed's driver does;
        // updating straight from standby leaves the controller busy forever
        reg(0x22, 0xC0);
        command(0x20);
        wait_ready(2000);
    }
    if (mode == EPD_REFRESH_PARTIAL) {
        ssd1677_write(0x26, on_screen);
        ssd1677_write(0x24, fb);
        const uint8_t ctrl[] = {0x00, 0x00};
        command(0x21);
        data(ctrl, sizeof(ctrl));
        reg(0x22, after_standby ? 0xFF : 0xFC);
    } else {
        ssd1677_write(0x26, fb);
        ssd1677_write(0x24, fb);
        reg(0x22, 0xF4);
    }
    command(0x20);
    wait_ready(8000);
    // Standby until the next refresh
    reg(0x22, 0x03);
    command(0x20);
    wait_ready(8000);
    after_standby = true;
}

// ============================================================
// SSD2677
// ============================================================

static void ssd2677_init()
{
    reset();
    wait_ready(30000);
    static const uint8_t psr[] = {0x2F, 0x0E};
    static const uint8_t booster[] = {0x0F, 0x8B, 0x93, 0xC1};
    static const uint8_t timing[] = {0x76, 0x76, 0x76, 0x5A, 0x9D, 0x8A, 0x76, 0x62};
    static const uint8_t resolution[] = {0x03, 0x20, 0x02, 0xA8};
    static const uint8_t gsst[] = {0x00, 0x00, 0x00, 0x00};
    command(0x00);
    data(psr, sizeof(psr));
    wait_ready(30000);
    command(0x06);
    data(booster, sizeof(booster));
    reg(0xE7, 0xC1);
    reg(0x30, 0x08);
    reg(0x50, 0x77);
    command(0x62);
    data(timing, sizeof(timing));
    command(0x61);
    data(resolution, sizeof(resolution));
    reg(0xE0, 0x10);
    command(0x65);
    data(gsst, sizeof(gsst));
    reg(0xE9, 0x01);
    wait_ready(30000);
    ssd2677_powered = false;
}

static uint8_t ssd2677_waveform(EpdRefresh mode)
{
    int t = ambient_c;
    if (mode == EPD_REFRESH_PARTIAL) return t <= 10 ? 0x08 : t <= 20 ? 0x0F : t <= 30 ? 0x19 : 0x23;
    return t <= 10 ? 0xE8 : t <= 20 ? 0xEB : t <= 30 ? 0xEE : 0xF1;
}

// The SSD2677 takes two bits per pixel: old and new value (partial refresh), or the new
// value twice (full refresh).
static void ssd2677_pack(uint8_t old_bits, uint8_t new_bits, uint8_t *out)
{
    out[0] = out[1] = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t pair = (((old_bits >> (7 - i)) & 1) << 1) | ((new_bits >> (7 - i)) & 1);
        if (i < 4) out[0] |= pair << (6 - i * 2);
        else       out[1] |= pair << (14 - i * 2);
    }
}

static void ssd2677_show(const uint8_t *fb, EpdRefresh mode)
{
    if (!awake || active_mode != mode || timed_out) {
        timed_out = false;
        ssd2677_init();  // as Seeed's driver does whenever the refresh mode changes
        active_mode = mode;
    }
    reg(0xE0, 0x12);
    reg(0xE6, ssd2677_waveform(mode));
    command(0xA5);
    wait_ready(30000);
    delay(10);

    const uint8_t *old = mode == EPD_REFRESH_PARTIAL ? on_screen : fb;
    begin_transfer(false);
    SPI.write(0x10);
    digitalWrite(PIN_EPD_DC, HIGH);
    // The panel mirrors the picture left to right on this controller; Seeed's driver mirrors
    // it back in software. Mirrored and turned 180°, the rows go out bottom first unmirrored.
    for (int y = EPD_HEIGHT - 1; y >= 0; y--) {
        const uint8_t *n = fb + y * ROW_BYTES, *o = old + y * ROW_BYTES;
        for (int x = 0; x < ROW_BYTES; x++) ssd2677_pack(o[x], n[x], row_buf + 2 * x);
        SPI.writeBytes(row_buf, 2 * ROW_BYTES);
    }
    end_transfer();

    if (!ssd2677_powered) {
        command(0x04);  // power on
        wait_ready(30000);
        ssd2677_powered = true;
    }
    command(0x12);
    data(0x00);
    wait_ready(30000);
    // Standby: high voltage off until the next refresh
    command(0x02);
    data(0x00);
    wait_ready(30000);
    ssd2677_powered = false;
}

static void ssd2677_sleep()
{
    if (ssd2677_powered) {
        command(0x02);
        data(0x00);
        wait_ready(30000);
        ssd2677_powered = false;
    }
    command(0x07);
    data(0xA5);
}

// ============================================================
// Interface
// ============================================================

void epd_begin()
{
    pinMode(PIN_EPD_EN, OUTPUT);
    digitalWrite(PIN_EPD_EN, HIGH);
    pinMode(PIN_EPD_BUSY, INPUT);
    pinMode(PIN_EPD_RST, OUTPUT);
    pinMode(PIN_EPD_DC, OUTPUT);
    pinMode(PIN_EPD_CS, OUTPUT);
    digitalWrite(PIN_EPD_CS, HIGH);
    digitalWrite(PIN_EPD_RST, HIGH);
    pinMode(PIN_SD_CS, OUTPUT);  // keep the SD card off the shared bus
    digitalWrite(PIN_SD_CS, HIGH);
    delay(10);

    // The probe takes the clock and data pins from the SPI peripheral (the SD card may have
    // started it already); it gets them back afterwards
    uint8_t id = read_chip_id();
    ssd2677 = id == SSD2677_CHIP_ID;
    Serial.printf("EPD: chip ID 0x%02X, %s controller\n", id, ssd2677 ? "SSD2677" : "SSD1677");
    SPI.end();
    SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);
    on_screen = (uint8_t *)ps_malloc(EPD_FB_SIZE);
    row_buf = (uint8_t *)malloc(2 * ROW_BYTES);
    if (on_screen) memset(on_screen, 0xFF, EPD_FB_SIZE);
}

void epd_set_ambient(int celsius)
{
    ambient_c = celsius;
}

void epd_power_off()
{
    if (awake) {
        if (ssd2677) ssd2677_sleep();
        else reg(0x10, 0x03);  // SSD1677 deep sleep
        delay(100);
    }
    awake = false;
    active_mode = -1;
    digitalWrite(PIN_EPD_EN, LOW);
}

void epd_show(const uint8_t *fb, EpdRefresh mode)
{
    static bool has_base = false;
    // The fast-waveform trick of other SSD1677 panels leaves this one inverted and ghosted:
    // a clean refresh is the standard full one, as in Seeed's firmware
    if (mode == EPD_REFRESH_FAST) mode = EPD_REFRESH_FULL;
    if (!on_screen || !has_base) mode = EPD_REFRESH_FULL;
    if (digitalRead(PIN_EPD_EN) == LOW) {
        digitalWrite(PIN_EPD_EN, HIGH);
        delay(10);
    }

    uint32_t start = millis();
    if (ssd2677) ssd2677_show(fb, mode);
    else ssd1677_show(fb, mode);
    awake = true;  // the controller keeps its configuration between refreshes
    if (on_screen) memcpy(on_screen, fb, EPD_FB_SIZE);
    has_base = true;
    Serial.printf("EPD: %s refresh in %lu ms\n",
                  mode == EPD_REFRESH_PARTIAL ? "partial" : mode == EPD_REFRESH_FAST ? "fast" : "full",
                  (unsigned long)(millis() - start));
}

#endif  // BOARD_STICKY_397
