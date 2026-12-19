#pragma once

#include <Arduino.h>

// Battery and power: the TG28 power management IC (AXP2101 compatible) on the Waveshare
// 3.97", the battery voltage on the 1.54", the power latch and BQ27220 fuel gauge on the
// reTerminal Sticky.

struct PowerStatus {
    int      battery_percent;  // -1 if no battery
    uint16_t battery_mv;
    bool     charging;
    bool     usb_connected;
};

bool power_begin();
PowerStatus power_status();

// Cuts power (only effective on battery; USB keeps the board running).
void power_off();

#ifdef BOARD_STICKY_397
// Keeps the power latch held through deep sleep; call right before esp_deep_sleep_start().
void power_hold_in_sleep();
#endif
