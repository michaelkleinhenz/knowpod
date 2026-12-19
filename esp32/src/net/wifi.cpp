#include "wifi.h"
#include <WiFi.h>
#include <set>
#include <algorithm>
#include "hw/clock.h"
#include "net/ble.h"
#include "store/config.h"
#include "i18n.h"

static volatile bool held = false;
static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();

static bool try_network(const WifiNetwork &net, uint32_t timeout_ms)
{
    Serial.printf("Wi-Fi: trying \"%s\" ...\n", net.ssid.c_str());
    WiFi.begin(net.ssid.c_str(), net.password.c_str());
    uint32_t start = millis();
    while (millis() - start < timeout_ms) {
        wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) return true;
        if (st == WL_CONNECT_FAILED && millis() - start > 1000) break;  // e.g. wrong password
        delay(100);
    }
    WiFi.disconnect();
    Serial.printf("Wi-Fi: \"%s\" failed\n", net.ssid.c_str());
    return false;
}

// Wi-Fi and Bluetooth take turns: without PSRAM the heap has no room for both
// stacks, and running out of it in either one restarts the chip. Bluetooth stops
// before Wi-Fi starts and comes back once Wi-Fi is off again.
static void ble_out_of_the_way()
{
    ble_yield(true);
    uint32_t start = millis();
    while (ble_running() && millis() - start < 5000) delay(50);
}

// Tries the configured networks in their order and uses the first one that is
// in range and accepts the connection. Hidden networks are tried even when the
// scan doesn't list them. Without one, Wi-Fi is switched off again.
bool wifi_connect(uint32_t timeout_ms)
{
    if (WiFi.status() == WL_CONNECTED) return true;
    if (config_wifi().empty()) {
        Serial.println("No Wi-Fi networks configured");
        return false;
    }
    // An app copying recordings or being paired keeps Bluetooth; Wi-Fi waits
    if (ble_connected() || ble_pairing()) return false;
    ble_out_of_the_way();  // before the lock: stopping Bluetooth takes it too

    xSemaphoreTake(mutex, portMAX_DELAY);
    bool ok = WiFi.status() == WL_CONNECTED;
    std::vector<WifiNetwork> nets = config_wifi();
    if (!ok && nets.empty()) {
        Serial.println("No Wi-Fi networks configured");
    } else if (!ok) {
        WiFi.mode(WIFI_STA);
        WiFi.setSleep(true);  // modem sleep; uploads switch it off (wifi_full_power)

        std::set<String> visible;
        int found = WiFi.scanNetworks();
        for (int i = 0; i < found; i++) visible.insert(WiFi.SSID(i));
        WiFi.scanDelete();

        for (const WifiNetwork &net : nets) {
            if (net.ssid.isEmpty() || (!net.hidden && !visible.count(net.ssid))) continue;
            if ((ok = try_network(net, timeout_ms))) break;
        }
        if (ok) {
            Serial.printf("Wi-Fi connected to \"%s\", IP %s\n",
                          WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
            clock_start_ntp();
        } else {
            Serial.printf("Wi-Fi: no configured network available (%d networks in range)\n", found);
            WiFi.mode(WIFI_OFF);
        }
    }
    xSemaphoreGive(mutex);
    if (!ok) ble_yield(false);
    return ok;
}

std::vector<WifiScanResult> wifi_scan()
{
    std::vector<WifiScanResult> out;
    if (ble_connected() || ble_pairing()) return out;
    ble_out_of_the_way();
    xSemaphoreTake(mutex, portMAX_DELAY);
    bool was_off = WiFi.getMode() == WIFI_OFF;
    if (was_off) WiFi.mode(WIFI_STA);
    int found = WiFi.scanNetworks();
    for (int i = 0; i < found; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid.isEmpty()) continue;
        bool dup = false;
        for (WifiScanResult &r : out) {
            if (r.ssid != ssid) continue;
            r.rssi = max(r.rssi, (int)WiFi.RSSI(i));
            dup = true;
        }
        if (!dup) out.push_back({ssid, (int)WiFi.RSSI(i), WiFi.encryptionType(i) != WIFI_AUTH_OPEN});
    }
    WiFi.scanDelete();
    if (was_off && !held) WiFi.mode(WIFI_OFF);
    xSemaphoreGive(mutex);
    if (WiFi.getMode() == WIFI_OFF) ble_yield(false);
    std::sort(out.begin(), out.end(), [](const WifiScanResult &a, const WifiScanResult &b) { return a.rssi > b.rssi; });
    return out;
}

bool wifi_try(const String &ssid, const String &password, String &error)
{
    if (ble_connected() || ble_pairing()) {
        error = T("Bluetooth is busy (an app is connected).");
        return false;
    }
    ble_out_of_the_way();
    xSemaphoreTake(mutex, portMAX_DELAY);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(true);
    if (WiFi.status() == WL_CONNECTED) WiFi.disconnect();
    Serial.printf("Wi-Fi: trying \"%s\" ...\n", ssid.c_str());
    WiFi.begin(ssid.c_str(), password.c_str());
    uint32_t start = millis();
    wl_status_t st = WL_IDLE_STATUS;
    while (millis() - start < 15000) {
        st = WiFi.status();
        if (st == WL_CONNECTED || (st == WL_CONNECT_FAILED && millis() - start > 1000)) break;
        delay(100);
    }
    bool ok = st == WL_CONNECTED;
    if (ok) {
        Serial.printf("Wi-Fi connected to \"%s\", IP %s\n", ssid.c_str(), WiFi.localIP().toString().c_str());
        clock_start_ntp();
    } else {
        error = T(st == WL_CONNECT_FAILED ? "The network refused the connection. Is the password right?"
                : st == WL_NO_SSID_AVAIL  ? "The network is out of range."
                                          : "The network did not answer.");
        WiFi.disconnect();
        if (!held) WiFi.mode(WIFI_OFF);
    }
    xSemaphoreGive(mutex);
    if (!ok && WiFi.getMode() == WIFI_OFF) ble_yield(false);
    return ok;
}

bool wifi_connected()
{
    return WiFi.status() == WL_CONNECTED;
}

bool wifi_on()
{
    return WiFi.getMode() != WIFI_OFF;
}

String wifi_ssid()
{
    return wifi_connected() ? WiFi.SSID() : String();
}

String wifi_ip()
{
    return wifi_connected() ? WiFi.localIP().toString() : String();
}

void wifi_off(bool force)
{
    if (held && !force) return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (WiFi.getMode() != WIFI_OFF) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        Serial.println("Wi-Fi off");
    }
    xSemaphoreGive(mutex);
    ble_yield(false);
}

void wifi_radio_lock()   { xSemaphoreTake(mutex, portMAX_DELAY); }
void wifi_radio_unlock() { xSemaphoreGive(mutex); }

void wifi_full_power(bool on)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (WiFi.getMode() != WIFI_OFF) WiFi.setSleep(!on);
    xSemaphoreGive(mutex);
}

void wifi_hold(bool hold) { held = hold; }
bool wifi_held()          { return held; }
