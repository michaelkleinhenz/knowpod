#pragma once

#include <Arduino.h>
#include <functional>

// Firmware updates over the air: an administrator uploads firmware in KnowPod's admin
// settings (Admin → Firmware), one image per board. The device asks the backend whether
// its board has a newer version (GET /firmware), downloads it (GET /firmware/download) into
// the inactive app partition while checking its SHA-256, and boots it. The old firmware
// stays in the other partition; the bootloader returns to it if the new one isn't a valid
// image.
//
// The device checks by itself about once a day, whenever Wi-Fi is up anyway (after
// uploads); installing is always the user's choice (Settings → Firmware update).

// The firmware this device runs: the VERSION file and the PlatformIO environment it was
// built from.
const char *ota_version();
const char *ota_board();
// "KNOWPOD-FIRMWARE board=<board> version=<version>;": the marker the backend reads from an
// uploaded image
const char *ota_tag();

struct FirmwareOffer {
    bool   ok = false;       // the backend answered
    bool   available = false;  // the backend has firmware for this board
    bool   newer = false;    // ... and it is newer than the running one
    String version;
    size_t size = 0;
    String sha256;
    String error;            // why the check failed (ok == false)
};

// Asks the backend (blocking; connects Wi-Fi). Needs the device to be signed in.
FirmwareOffer ota_check();

// The newer version the last check found ("" when none, or not checked since boot or
// sleep), for the settings screen.
String ota_update_available();

// Checks in the background when a day has passed since the last check (or it never ran);
// the worker calls this while Wi-Fi is connected.
void ota_check_if_due();

// Downloads and installs the offer (blocking). `progress` gets the percent done. On success
// the new firmware boots at the next restart; the caller restarts. False with `error` set
// otherwise; the running firmware stays as it is.
bool ota_install(const FirmwareOffer &offer, const std::function<void(int)> &progress, String &error);
