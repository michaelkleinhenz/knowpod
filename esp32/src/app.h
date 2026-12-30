#pragma once

// E-ink user interface: global buttons, recording control, sleep.
void app_begin(bool sd_ok, bool codec_ok);
void app_loop();

// Counts as user activity (like a button press): keeps the device awake and
// the CPU at its full clock, e.g. for a command on the serial console.
void app_activity();

// Starts a recording and shows the recording screen (or an error).
void start_recording_from_ui();
void stop_recording_from_ui();

// Sticky: while recording, the screen and keys can be locked so the device can be handled
// casually. Double-clicking the AI button unlocks (and locks again); it locks by itself
// after a while without input. Always false on the other boards and when not recording.
bool input_locked();
