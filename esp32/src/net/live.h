#pragma once

#include <Arduino.h>
#include "board.h"

// Live transcription while recording: the recorded audio is streamed to the knowpod backend
// (GET /live, a WebSocket; see docs/device-protocol.md), which transcribes it as it comes and
// keeps a running summary. Both are shown on the recording screen. The recording itself is
// still written to the SD card and uploaded as before; when the whole recording made it to
// the backend live, the note takes the live transcript and summary instead of transcribing
// the upload again (meta.json "live": "complete").
//
// Without Wi-Fi (or a backend that doesn't offer live transcription) the recording simply
// goes on offline. Audio is buffered in PSRAM (about a minute) to ride out short drops.
// Needs PSRAM, so the 1.54" board goes without.

#ifdef BOARD_HAS_PSRAM
#define HAS_LIVE 1
#endif

enum LiveState : uint8_t {
    LIVE_OFF,          // not recording, or turned off in the settings
    LIVE_CONNECTING,
    LIVE_ON,           // streaming
    LIVE_OFFLINE,      // no Wi-Fi or backend unreachable: recording offline, retrying
    LIVE_UNAVAILABLE,  // the backend has no live transcription (or rejected the device)
    LIVE_FINISHING,    // recording stopped: sending the rest, waiting for the final summary
};

struct LiveView {
    LiveState state = LIVE_OFF;
    String transcript;     // the newest part of the finished phrases
    String partial;        // the phrase being spoken right now (still changing)
    String summary_title;
    String summary;        // Markdown
    bool   summaries = false;  // the backend makes summaries
    String error;          // the last problem, for the status line
};

#ifdef HAS_LIVE
// The recording started (call after recorder_start()); does nothing if live transcription
// is off, or no backend or Wi-Fi is configured.
void live_start(const String &recording_id);
// Live transcription is turned on and has a backend and Wi-Fi networks to use.
bool live_wanted();
// The recording stopped (call after recorder_stop()): the rest is sent in the background.
void live_stop();
bool live_busy();                  // streaming or finishing: keep Wi-Fi and the CPU up
String live_recording_id();        // the recording being streamed or finished, "" when none
LiveView live_view();
uint32_t live_generation();        // changes whenever live_view() does
#else
inline void live_start(const String &) {}
inline bool live_wanted() { return false; }
inline void live_stop() {}
inline bool live_busy() { return false; }
inline String live_recording_id() { return String(); }
inline LiveView live_view() { return LiveView(); }
inline uint32_t live_generation() { return 0; }
#endif

const char *live_state_label(LiveState state);   // "Live", "Offline", ...
