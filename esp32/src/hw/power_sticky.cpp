#ifdef BOARD_STICKY_397

#include "power.h"
#include <Wire.h>
#include <driver/rtc_io.h>
#include "board.h"

// reTerminal Sticky: a latch keeps the board powered while the firmware holds it; the
// BQ27220 fuel gauge reports the battery and the BQ25616 charges it from USB.
//
// "Off" is deep sleep with the latch still held: releasing the latch really cuts the
// battery, and then no button can switch the board on again (only USB and reset). In deep
// sleep it draws a few microamps; any button wakes it.

#define BQ_REG_VOLTAGE   0x08   // mV
#define BQ_REG_CURRENT   0x0C   // mA, signed: positive while charging
#define BQ_REG_SOC       0x2C   // %

static bool gauge_ok = false;

static bool gauge_read(uint8_t reg, uint16_t &value)
{
    Wire.beginTransmission(BQ27220_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0 || Wire.requestFrom((uint8_t)BQ27220_ADDR, (uint8_t)2) != 2) return false;
    value = Wire.read() | (Wire.read() << 8);
    return true;
}

bool power_begin()
{
    // Hold the latch first, or the board switches off when the button is released
    gpio_hold_dis((gpio_num_t)PIN_POWER_HOLD);
    gpio_hold_dis((gpio_num_t)PIN_POWER_LOCK);
    gpio_deep_sleep_hold_dis();
    pinMode(PIN_POWER_HOLD, OUTPUT);
    pinMode(PIN_POWER_LOCK, OUTPUT);
    digitalWrite(PIN_POWER_HOLD, HIGH);
    digitalWrite(PIN_POWER_LOCK, LOW);
    delayMicroseconds(10);
    digitalWrite(PIN_POWER_LOCK, HIGH);

    pinMode(PIN_CHG_EN, OUTPUT);
    digitalWrite(PIN_CHG_EN, LOW);  // charging allowed
    pinMode(PIN_CHG_STATE, INPUT_PULLUP);
    pinMode(PIN_VBUS_DET, INPUT);

    uint16_t v;
    gauge_ok = gauge_read(BQ_REG_VOLTAGE, v);
    PowerStatus s = power_status();
    Serial.printf("Battery: %s %d%% (%u mV)%s%s\n", gauge_ok ? "" : "(no fuel gauge)", s.battery_percent,
                  s.battery_mv, s.charging ? ", charging" : "", s.usb_connected ? ", USB" : "");
    return gauge_ok;
}

PowerStatus power_status()
{
    PowerStatus s = {-1, 0, false, false};
    s.usb_connected = digitalRead(PIN_VBUS_DET) == HIGH;
    uint16_t soc, mv, current;
    if (gauge_ok && gauge_read(BQ_REG_SOC, soc) && gauge_read(BQ_REG_VOLTAGE, mv) && mv > 2500) {
        s.battery_percent = min<int>(soc, 100);
        s.battery_mv = mv;
        s.charging = s.usb_connected && (digitalRead(PIN_CHG_STATE) == LOW ||
                                         (gauge_read(BQ_REG_CURRENT, current) && (int16_t)current > 10));
    }
    return s;
}

void power_off()
{
    Serial.println("Power off (deep sleep until a button is pressed)");
    Serial.flush();
    // Wait for the buttons to be released, so the press doesn't wake the board at once
    uint32_t start = millis();
    while ((digitalRead(PIN_KEY_OK) == LOW || digitalRead(PIN_KEY_UP) == LOW || digitalRead(PIN_KEY_DOWN) == LOW) &&
           millis() - start < 5000)
        delay(10);
    delay(100);

    digitalWrite(PIN_TP_EN, LOW);
    digitalWrite(PIN_SD_EN, LOW);
    digitalWrite(PIN_MIC_EN, LOW);
    digitalWrite(PIN_EPD_EN, LOW);
    digitalWrite(PIN_POWER_HOLD, HIGH);
    digitalWrite(PIN_POWER_LOCK, HIGH);
    gpio_hold_en((gpio_num_t)PIN_POWER_HOLD);
    gpio_hold_en((gpio_num_t)PIN_POWER_LOCK);
    gpio_deep_sleep_hold_en();

    const gpio_num_t keys[] = {(gpio_num_t)PIN_KEY_OK, (gpio_num_t)PIN_KEY_UP, (gpio_num_t)PIN_KEY_DOWN};
    uint64_t mask = 0;
    for (gpio_num_t k : keys) {
        rtc_gpio_pullup_en(k);
        rtc_gpio_pulldown_dis(k);
        mask |= 1ULL << k;
    }
    esp_sleep_enable_ext1_wakeup(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_deep_sleep_start();
}

// Keeps the latch held through deep sleep (sleep, not off).
void power_hold_in_sleep()
{
    digitalWrite(PIN_POWER_HOLD, HIGH);
    digitalWrite(PIN_POWER_LOCK, HIGH);
    gpio_hold_en((gpio_num_t)PIN_POWER_HOLD);
    gpio_hold_en((gpio_num_t)PIN_POWER_LOCK);
    gpio_deep_sleep_hold_en();
}

#endif  // BOARD_STICKY_397
