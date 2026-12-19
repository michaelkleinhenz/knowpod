#pragma once

#include <Arduino.h>
#include <functional>

// Firmware updates over the air from the project's GitHub releases: every release carries
// firmware.json (version, and each board's app image with size and SHA-256) beside the
// images (.github/workflows/desktop.yml). The device reads
// github.com/<FW_REPO>/releases/latest/download/firmware.json, and when its version is newer,
// downloads knowpod-<version>-<label>-ota.bin from that release into the inactive app
// partition while checking its SHA-256, and boots it. The old firmware stays in the other
// partition; the bootloader returns to it if the new one isn't a valid image.
//
// The device checks by itself about once a day, whenever Wi-Fi is up anyway (after
// uploads); installing is always the user's choice (Settings → Firmware update).

// The firmware this device runs: the VERSION file and the PlatformIO environment it was
// built from.
const char *ota_version();
const char *ota_board();
// "knowpod firmware <version> (<board>)", for the boot log
const char *ota_tag();

struct FirmwareOffer {
    bool   ok = false;       // GitHub answered
    bool   available = false;  // the latest release has firmware for this board
    bool   newer = false;    // ... and it is newer than the running one
    String version;
    size_t size = 0;
    String sha256;
    String url;              // the image in the release
    String error;            // why the check failed (ok == false)
};

// Asks GitHub (blocking; connects Wi-Fi).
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
