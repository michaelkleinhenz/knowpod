#include "ota.h"
#include <ArduinoJson.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <time.h>
#include "net/http.h"
#include "net/wifi.h"
#include "hw/clock.h"
#include "store/config.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0-dev"
#endif
#ifndef FW_BOARD
#define FW_BOARD "unknown"
#endif

#define CHECK_TIMEOUT_MS     20000
#define DOWNLOAD_IDLE_MS     30000      // the download may stall this long
#define CHECK_EVERY_S        (24 * 3600)
#define RETRY_FAILED_S       3600       // after a failed background check

// The backend reads the board and version of an uploaded image from this marker
// (backend/internal/service/firmware.go), so admins needn't type them.
extern "C" __attribute__((used)) const char knowpod_firmware_tag[] =
    "KNOWPOD-FIRMWARE board=" FW_BOARD " version=" FW_VERSION ";";

// Kept through deep sleep, so the device doesn't ask at every wake-up
RTC_DATA_ATTR static time_t last_check = 0;     // wall-clock time of the last check
RTC_DATA_ATTR static char available[24] = "";   // newer version found then

static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();

const char *ota_version() { return FW_VERSION; }
const char *ota_board()   { return FW_BOARD; }
const char *ota_tag()     { return knowpod_firmware_tag; }

String ota_update_available()
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    String v = available;
    xSemaphoreGive(mutex);
    return v;
}

static HttpHeaders auth_headers()
{
    return {{"Authorization", "Bearer " + config_backend_token()}};
}

FirmwareOffer ota_check()
{
    FirmwareOffer o;
    if (!config_backend_enabled()) {
        o.error = "Sign in to your KnowPod account first.";
        return o;
    }
    if (!wifi_connect()) {
        o.error = config_wifi().empty() ? "Set up Wi-Fi first." : "No Wi-Fi network in range.";
        return o;
    }
    String url = config_backend_url() + "/firmware?board=" + FW_BOARD + "&version=" + FW_VERSION;
    HttpResponse r = http_request(url, "GET", auth_headers(), "", 0, nullptr, CHECK_TIMEOUT_MS);
    if (r.status == 404) {
        o.ok = true;  // nothing uploaded for this board (or an older server without updates)
    } else if (r.status == 200) {
        JsonDocument doc;
        if (deserializeJson(doc, r.body)) {
            o.error = "Unexpected answer from the server.";
            return o;
        }
        o.ok = true;
        o.available = true;
        o.version = doc["version"] | "";
        o.size = doc["size"] | 0;
        o.sha256 = doc["sha256"] | "";
        o.newer = (doc["newer"] | false) && o.size > 0 && o.sha256.length() == 64;
    } else if (r.status == 401) {
        o.error = "The server no longer accepts this device. Sign in again.";
    } else if (r.status < 0) {
        o.error = r.body;
    } else {
        o.error = "Server error (HTTP " + String(r.status) + ").";
    }

    if (o.ok) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        strlcpy(available, o.newer ? o.version.c_str() : "", sizeof(available));
        if (clock_valid()) last_check = time(nullptr);
        xSemaphoreGive(mutex);
        Serial.printf("[ota] running %s %s; server has %s%s\n", FW_BOARD, FW_VERSION,
                      o.available ? o.version.c_str() : "nothing", o.newer ? " (newer)" : "");
    }
    return o;
}

void ota_check_if_due()
{
    if (!config_backend_enabled() || !wifi_connected() || !clock_valid()) return;
    time_t now = time(nullptr);
    static time_t failed_at = 0;  // since boot or wake-up
    if (last_check && now - last_check < CHECK_EVERY_S && now >= last_check) return;
    if (failed_at && now - failed_at < RETRY_FAILED_S) return;
    FirmwareOffer o = ota_check();
    failed_at = o.ok ? 0 : now;
    if (!o.ok) Serial.printf("[ota] background check failed: %s\n", o.error.c_str());
}

static String hex(const uint8_t *b, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    String s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        s += digits[b[i] >> 4];
        s += digits[b[i] & 15];
    }
    return s;
}

bool ota_install(const FirmwareOffer &offer, const std::function<void(int)> &progress, String &error)
{
    if (!offer.newer) {
        error = "No newer firmware.";
        return false;
    }
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    if (!target || offer.size > target->size) {
        error = "The firmware doesn't fit this device's app partition.";
        return false;
    }
    if (!wifi_connect()) {
        error = "No Wi-Fi network in range.";
        return false;
    }
    if (!Update.begin(offer.size, U_FLASH)) {
        error = String("Cannot start the update: ") + Update.errorString();
        return false;
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    size_t written = 0;
    int shown = -1;
    String write_error;
    auto sink = [&](const uint8_t *data, size_t len) {
        if (written + len > offer.size) {
            write_error = "The download is larger than announced.";
            return false;
        }
        if (Update.write(const_cast<uint8_t *>(data), len) != len) {
            write_error = String("Writing to flash failed: ") + Update.errorString();
            return false;
        }
        mbedtls_sha256_update(&sha, data, len);
        written += len;
        int percent = written * 100 / offer.size;
        if (percent != shown) {
            shown = percent;
            if (progress) progress(percent);
        }
        return true;
    };

    wifi_full_power(true);
    String url = config_backend_url() + "/firmware/download?board=" + FW_BOARD;
    HttpResponse r = http_request(url, "GET", auth_headers(), "", 0, nullptr, DOWNLOAD_IDLE_MS, sink);
    wifi_full_power(false);

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);

    if (r.status != 200) {
        error = r.status < 0 ? r.body : "Download failed (HTTP " + String(r.status) + ").";
    } else if (!write_error.isEmpty()) {
        error = write_error;
    } else if (!r.complete || written != offer.size) {
        error = "The download broke off at " + String(written * 100 / offer.size) + " %. Try again.";
    } else if (hex(digest, sizeof(digest)) != offer.sha256) {
        error = "The download is damaged (checksum mismatch). Try again.";
    }
    if (!error.isEmpty()) {
        Update.abort();
        Serial.printf("[ota] install failed: %s\n", error.c_str());
        return false;
    }
    // Checks the image and makes its partition the one to boot
    if (!Update.end(false)) {
        error = String("The firmware was rejected: ") + Update.errorString();
        Serial.printf("[ota] %s\n", error.c_str());
        return false;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    available[0] = 0;
    xSemaphoreGive(mutex);
    Serial.printf("[ota] firmware %s installed in %s; restart to run it\n", offer.version.c_str(), target->label);
    return true;
}
