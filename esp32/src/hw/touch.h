#pragma once

#include <Arduino.h>
#include "board.h"

// Capacitive touch screen (GT911 on the reTerminal Sticky). A task reads it every 20 ms and
// turns touches into gestures, in screen coordinates (portrait, the way the picture is
// drawn).

enum TouchGesture : uint8_t {
    TOUCH_TAP,
    TOUCH_LONG,         // held in place for TOUCH_LONG_MS (sent on release)
    TOUCH_SWIPE_UP,     // finger moved up: show what comes next
    TOUCH_SWIPE_DOWN,
    TOUCH_SWIPE_LEFT,
    TOUCH_SWIPE_RIGHT,  // finger moved right: back
};

struct TouchEvent {
    TouchGesture gesture;
    int16_t x, y;       // where the touch started
};

#define TOUCH_LONG_MS   700
#define TOUCH_SWIPE_PX  60

#ifdef HAS_TOUCH
bool touch_begin();
bool touch_get(TouchEvent &ev);
// The picture is drawn upside down (display_set_flipped()); touches follow.
void touch_set_flipped(bool flipped);
void touch_sleep();   // before deep sleep
#else
inline bool touch_begin() { return false; }
inline bool touch_get(TouchEvent &) { return false; }
inline void touch_set_flipped(bool) {}
inline void touch_sleep() {}
#endif

const char *touch_gesture_name(TouchGesture g);
