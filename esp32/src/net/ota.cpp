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
#include "i18n.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0-dev"
#endif
#ifndef FW_BOARD
#define FW_BOARD "unknown"
#endif
#ifndef FW_LABEL
#define FW_LABEL FW_BOARD
#endif
#ifndef FW_REPO
#define FW_REPO "michaelkleinhenz/knowpod"
#endif

#define MANIFEST_URL         "https://github.com/" FW_REPO "/releases/latest/download/firmware.json"
#define RELEASE_URL          "https://github.com/" FW_REPO "/releases/download/"
#define CHECK_TIMEOUT_MS     20000
#define DOWNLOAD_IDLE_MS     30000      // the download may stall this long
#define MAX_REDIRECTS        5          // github.com hands release files to its file servers
#define CHECK_EVERY_S        (24 * 3600)
#define RETRY_FAILED_S       3600       // after a failed background check

static const char tag[] = "knowpod firmware " FW_VERSION " (" FW_BOARD ")";

// Kept through deep sleep, so the device doesn't ask at every wake-up
RTC_DATA_ATTR static time_t last_check = 0;     // wall-clock time of the last check
RTC_DATA_ATTR static char available[24] = "";   // newer version found then

static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();

const char *ota_version() { return FW_VERSION; }
const char *ota_board()   { return FW_BOARD; }
const char *ota_tag()     { return tag; }

String ota_update_available()
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    String v = available;
    xSemaphoreGive(mutex);
    return v;
}

// ============================================================
// Versions
// ============================================================

// "1.2.3" or "1.2.3-dev": the numbers, and whether there is a suffix (older than without)
static bool parse_version(const String &v, long out[3], bool &suffix)
{
    const char *p = v.c_str();
    if (*p == 'v') p++;
    for (int i = 0; i < 3; i++) {
        if (!isdigit((unsigned char)*p)) return false;
        char *end;
        out[i] = strtol(p, &end, 10);
        p = end;
        if (i < 2 && *p++ != '.') return false;
    }
    suffix = *p == '-' || *p == '+';
    return *p == 0 || suffix;
}

// > 0 when `a` is newer than `b`; anything that isn't a version is older than all versions
static int compare_versions(const String &a, const String &b)
{
    long va[3], vb[3];
    bool sa, sb;
    bool oka = parse_version(a, va, sa), okb = parse_version(b, vb, sb);
    if (!oka || !okb) return (int)oka - (int)okb;
    for (int i = 0; i < 3; i++)
        if (va[i] != vb[i]) return va[i] > vb[i] ? 1 : -1;
    return (int)sb - (int)sa;
}

// ============================================================
// GitHub
// ============================================================

// GETs the URL, following redirects (github.com sends release files on to its file servers).
static HttpResponse get(String url, uint32_t timeout_ms, const BodySink &sink = nullptr)
{
    HttpHeaders headers = {{"User-Agent", "knowpod-recorder/" FW_VERSION}, {"Accept", "*/*"}};
    for (int i = 0;; i++) {
        HttpResponse r = http_request(url, "GET", headers, "", 0, nullptr, timeout_ms, sink);
        bool redirect = r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308;
        if (!redirect || r.location.isEmpty() || i == MAX_REDIRECTS) return r;
        if (r.location.startsWith("/")) {
            int host_end = url.indexOf('/', url.indexOf("://") + 3);
            url = (host_end < 0 ? url : url.substring(0, host_end)) + r.location;
        } else {
            url = r.location;
        }
    }
}

FirmwareOffer ota_check()
{
    FirmwareOffer o;
    if (!wifi_connect()) {
        o.error = T(config_wifi().empty() ? "Set up Wi-Fi first." : "No Wi-Fi network in range.");
        return o;
    }
    HttpResponse r = get(MANIFEST_URL, CHECK_TIMEOUT_MS);
    if (r.status == 404) {
        o.ok = true;  // the latest release has no firmware.json (made before updates existed)
    } else if (r.status == 200) {
        JsonDocument doc;
        if (deserializeJson(doc, r.body)) {
            o.error = T("The release's firmware.json can't be read.");
            return o;
        }
        o.ok = true;
        String version = doc["version"] | "";
        String release = doc["tag"] | "";
        JsonObject board = doc["boards"][FW_LABEL];
        String file = board["file"] | "";
        o.available = !board.isNull() && !version.isEmpty() && !file.isEmpty();
        if (o.available) {
            o.version = version;
            o.size = board["size"] | 0;
            o.sha256 = board["sha256"] | "";
            o.url = RELEASE_URL + (release.isEmpty() ? "desktop-v" + version : release) + "/" + file;
            o.newer = compare_versions(version, FW_VERSION) > 0 && o.size > 0 && o.sha256.length() == 64;
        }
    } else if (r.status < 0) {
        o.error = r.body;
    } else {
        o.error = TF("GitHub answered HTTP %1.", String(r.status));
    }

    if (o.ok) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        strlcpy(available, o.newer ? o.version.c_str() : "", sizeof(available));
        if (clock_valid()) last_check = time(nullptr);
        xSemaphoreGive(mutex);
        Serial.printf("[ota] running %s %s; latest release has %s%s\n", FW_BOARD, FW_VERSION,
                      o.available ? o.version.c_str() : "no firmware for it", o.newer ? " (newer)" : "");
    }
    return o;
}

void ota_check_if_due()
{
    if (!wifi_connected() || !clock_valid()) return;
    time_t now = time(nullptr);
    static time_t failed_at = 0;  // since boot or wake-up
    if (last_check && now - last_check < CHECK_EVERY_S && now >= last_check) return;
    if (failed_at && now - failed_at < RETRY_FAILED_S) return;
    FirmwareOffer o = ota_check();
    failed_at = o.ok ? 0 : now;
    if (!o.ok) Serial.printf("[ota] background check failed: %s\n", o.error.c_str());
}

// ============================================================
// Install
// ============================================================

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
    if (!offer.newer || offer.url.isEmpty()) {
        error = T("No newer firmware.");
        return false;
    }
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    if (!target || offer.size > target->size) {
        error = T("The firmware doesn't fit this device's app partition.");
        return false;
    }
    if (!wifi_connect()) {
        error = T("No Wi-Fi network in range.");
        return false;
    }
    if (!Update.begin(offer.size, U_FLASH)) {
        error = T("Cannot start the update: ") + String(Update.errorString());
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
            write_error = T("The download is larger than announced.");
            return false;
        }
        if (Update.write(const_cast<uint8_t *>(data), len) != len) {
            write_error = T("Writing to flash failed: ") + String(Update.errorString());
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
    HttpResponse r = get(offer.url, DOWNLOAD_IDLE_MS, sink);
    wifi_full_power(false);

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);

    if (r.status != 200) {
        error = r.status < 0 ? r.body : TF("Download failed (HTTP %1).", String(r.status));
    } else if (!write_error.isEmpty()) {
        error = write_error;
    } else if (!r.complete || written != offer.size) {
        error = TF("The download broke off at %1 %. Try again.", String(written * 100 / offer.size));
    } else if (hex(digest, sizeof(digest)) != offer.sha256) {
        error = T("The download is damaged (checksum mismatch). Try again.");
    }
    if (!error.isEmpty()) {
        Update.abort();
        Serial.printf("[ota] install failed: %s\n", error.c_str());
        return false;
    }
    // Checks the image and makes its partition the one to boot
    if (!Update.end(false)) {
        error = T("The firmware was rejected: ") + String(Update.errorString());
        Serial.printf("[ota] %s\n", error.c_str());
        return false;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    available[0] = 0;
    xSemaphoreGive(mutex);
    Serial.printf("[ota] firmware %s installed in %s; restart to run it\n", offer.version.c_str(), target->label);
    return true;
}
