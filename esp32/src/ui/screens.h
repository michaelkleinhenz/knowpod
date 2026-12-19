#pragma once

#include <Arduino.h>
#include <functional>
#include <vector>
#include "ui/ui.h"

Screen *make_home();
Screen *make_recordings();
Screen *make_detail(const String &id);
Screen *make_settings();
Screen *make_recording();                       // recording in progress
Screen *make_sleep();                           // shown during deep sleep
#ifdef HAS_TOUCH
Screen *make_wifi();                            // pick a network, enter its password
Screen *make_account();                         // KnowPod server and sign-in
// On-screen keyboard; `on_done` gets the text after the keyboard closed itself.
Screen *make_keyboard(const String &title, const String &initial, bool password,
                      std::function<void(const String &)> on_done);
#endif

// With `home_after_ms`, the message returns to the home screen by itself.
Screen *make_message(const String &title, const String &body, bool markdown = false,
                     uint32_t home_after_ms = 0);

// A list of options; `on_select` runs after the menu closed itself.
Screen *make_menu(const String &title, const std::vector<String> &options, int selected,
                  std::function<void(int)> on_select);

// Press confirms, back cancels; `on_confirm` runs after the screen closed.
Screen *make_confirm(const String &title, const String &body, std::function<void()> on_confirm);

// The recording being uploaded over Wi-Fi or read by the app over Bluetooth right now.
struct Transfer {
    String id;           // "" when nothing is sent
    String status;       // "Uploading <title> (40%)", "Sending <title> (40%)"
    int percent = -1;    // -1 when nothing is sent
    bool bluetooth = false;
};
Transfer current_transfer();

// Shows a message immediately, before a blocking operation.
void show_progress(const String &title, const String &body);
