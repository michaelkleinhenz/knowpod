#include "config.h"
#include <esp_random.h>
#include <algorithm>
#include "i18n.h"

#define CONFIG_PATH      "/config.json"
#define LEGACY_WIFI_PATH "/wifi.txt"

static const char DEFAULT_CONFIG[] = R"json({
  "wifi": [],
  "timezone": "CET-1CEST,M3.5.0,M10.5.0/3",
  "sound_cues": true,
  "sleep_minutes": 5,
  "power_off_hours": 12,
  "backend": {
    "url": "https://www.knowpod.de/api/v1",
    "token": ""
  },
  "bluetooth": true,
  "web_enabled": true,
  "web_password": "",
  "live": true,
  "flip_screen": false,
  "lock_while_recording": true,
  "language": "en"
})json";

static fs::FS *config_fs = nullptr;
static JsonDocument doc;
static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();

namespace {  // file-local: each file's Lock guards its own mutex
struct Lock {
    Lock()  { xSemaphoreTakeRecursive(mutex, portMAX_DELAY); }
    ~Lock() { xSemaphoreGiveRecursive(mutex); }
};
}

static bool save_locked()
{
    if (!config_fs) return false;
    File f = config_fs->open(CONFIG_PATH, FILE_WRITE);
    if (!f) {
        Serial.println("Failed to write " CONFIG_PATH);
        return false;
    }
    serializeJsonPretty(doc, f);
    f.close();
    return true;
}

static void import_legacy_wifi(fs::FS &fs)
{
    File f = fs.open(LEGACY_WIFI_PATH, FILE_READ);
    if (!f) return;
    String ssid = f.readStringUntil('\n');
    String pass = f.readStringUntil('\n');
    f.close();
    ssid.trim();
    pass.trim();
    if (ssid.isEmpty()) return;

    JsonObject net = doc["wifi"].add<JsonObject>();
    net["ssid"] = ssid;
    net["password"] = pass;
    Serial.println("Imported Wi-Fi settings from " LEGACY_WIFI_PATH);
}

bool config_load(fs::FS &fs)
{
    Lock lock;
    config_fs = &fs;

    File f = fs.open(CONFIG_PATH, FILE_READ);
    if (f) {
        DeserializationError err = deserializeJson(doc, f);
        f.close();
        if (err) {
            Serial.printf(CONFIG_PATH " is invalid JSON (%s); using defaults\n", err.c_str());
            deserializeJson(doc, DEFAULT_CONFIG);
        }
    } else {
        deserializeJson(doc, DEFAULT_CONFIG);
        import_legacy_wifi(fs);
        if (save_locked())
            Serial.println("Created default " CONFIG_PATH);
    }

    i18n_set_language(language_from_code(config_language()));

    if (config_backend_token().isEmpty())
        Serial.println("No backend token: add it to \"backend\": \"token\" in " CONFIG_PATH);
    if (doc["wifi"].size() == 0)
        Serial.println("No Wi-Fi configured: add it to \"wifi\" in " CONFIG_PATH);
    return true;
}

String config_json()
{
    Lock lock;
    String s;
    serializeJsonPretty(doc, s);
    return s;
}

bool config_replace(const String &json, String &error)
{
    JsonDocument parsed;
    DeserializationError err = deserializeJson(parsed, json);
    if (err) {
        error = String("Invalid JSON: ") + err.c_str();
        return false;
    }
    if (!parsed.is<JsonObject>()) {
        error = "config.json must be a JSON object";
        return false;
    }
    Lock lock;
    doc = parsed;
    i18n_set_language(language_from_code(config_language()));
    return save_locked();
}

std::vector<WifiNetwork> config_wifi()
{
    Lock lock;
    std::vector<WifiNetwork> nets;
    for (JsonObjectConst net : doc["wifi"].as<JsonArrayConst>())
        nets.push_back({net["ssid"] | "", net["password"] | "", net["hidden"] | false});
    return nets;
}

String config_timezone()             { Lock l; return doc["timezone"] | "UTC0"; }
bool config_sound_cues()             { Lock l; return doc["sound_cues"] | true; }
int config_sleep_minutes()           { Lock l; return doc["sleep_minutes"] | 5; }
int config_power_off_hours()         { Lock l; return doc["power_off_hours"] | 12; }
bool config_web_enabled()            { Lock l; return doc["web_enabled"] | true; }
bool config_bluetooth_enabled()      { Lock l; return doc["bluetooth"] | true; }
String config_backend_token()        { Lock l; return doc["backend"]["token"] | ""; }
bool config_live_enabled()           { Lock l; return doc["live"] | true; }
bool config_flip_screen()            { Lock l; return doc["flip_screen"] | false; }
bool config_lock_while_recording()   { Lock l; return doc["lock_while_recording"] | true; }
String config_language()             { Lock l; return doc["language"] | "en"; }
bool config_backend_enabled()        { return !config_backend_url().isEmpty() && !config_backend_token().isEmpty(); }

String config_backend_url()
{
    Lock lock;
    String url = doc["backend"]["url"] | "https://www.knowpod.de/api/v1";
    url.trim();
    while (url.endsWith("/")) url.remove(url.length() - 1);
    return url;
}

String config_web_password()
{
    Lock lock;
    String pw = doc["web_password"] | "";
    if (pw.isEmpty()) {
        const char *alphabet = "abcdefghjkmnpqrstuvwxyz23456789";
        for (int i = 0; i < 10; i++) pw += alphabet[esp_random() % strlen(alphabet)];
        doc["web_password"] = pw;
        save_locked();
    }
    return pw;
}

void config_set_sound_cues(bool on)                 { Lock l; doc["sound_cues"] = on; save_locked(); }
void config_set_sleep_minutes(int minutes)           { Lock l; doc["sleep_minutes"] = minutes; save_locked(); }
void config_set_wifi(const std::vector<WifiNetwork> &networks)
{
    Lock lock;
    JsonArray list = doc["wifi"].to<JsonArray>();
    for (const WifiNetwork &n : networks) {
        JsonObject o = list.add<JsonObject>();
        o["ssid"] = n.ssid;
        o["password"] = n.password;
        if (n.hidden) o["hidden"] = true;
    }
    save_locked();
}

void config_set_web_enabled(bool on)                 { Lock l; doc["web_enabled"] = on; save_locked(); }
void config_set_bluetooth_enabled(bool on)           { Lock l; doc["bluetooth"] = on; save_locked(); }

void config_set_live_enabled(bool on)                { Lock l; doc["live"] = on; save_locked(); }
void config_set_flip_screen(bool on)                 { Lock l; doc["flip_screen"] = on; save_locked(); }
void config_set_lock_while_recording(bool on)        { Lock l; doc["lock_while_recording"] = on; save_locked(); }

void config_set_language(const String &code)
{
    Lock lock;
    doc["language"] = code;
    save_locked();
    i18n_set_language(language_from_code(code));
}

void config_add_wifi(const WifiNetwork &network)
{
    Lock lock;
    std::vector<WifiNetwork> nets = config_wifi();
    nets.erase(std::remove_if(nets.begin(), nets.end(),
                              [&](const WifiNetwork &n) { return n.ssid == network.ssid; }),
               nets.end());
    nets.insert(nets.begin(), network);
    config_set_wifi(nets);
}

void config_remove_wifi(const String &ssid)
{
    Lock lock;
    std::vector<WifiNetwork> nets = config_wifi();
    nets.erase(std::remove_if(nets.begin(), nets.end(), [&](const WifiNetwork &n) { return n.ssid == ssid; }),
               nets.end());
    config_set_wifi(nets);
}

String config_backend_account()      { Lock l; return doc["backend"]["account"] | ""; }

void config_set_backend(const String &url, const String &token, const String &account)
{
    Lock lock;
    JsonObject b = doc["backend"].is<JsonObject>() ? doc["backend"].as<JsonObject>() : doc["backend"].to<JsonObject>();
    b["url"] = url;
    b["token"] = token;
    if (account.isEmpty()) b.remove("account");
    else b["account"] = account;
    save_locked();
}
