#include "live.h"

const char *live_state_label(LiveState state)
{
    switch (state) {
    case LIVE_CONNECTING:  return "Connecting";
    case LIVE_ON:          return "Live";
    case LIVE_OFFLINE:     return "Offline";
    case LIVE_UNAVAILABLE: return "No live text";
    case LIVE_FINISHING:   return "Finishing";
    default:               return "Off";
    }
}

#ifdef HAS_LIVE

#include <ArduinoJson.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <atomic>
#include <memory>
#include "audio/audio.h"
#include "net/wifi.h"
#include "proc/worker.h"
#include "store/config.h"
#include "store/recordings.h"
#include "i18n.h"

#define LIVE_STACK          12288
#define RING_SECONDS        64                      // audio kept while the connection is down
#define RING_SAMPLES        (SAMPLE_RATE * RING_SECONDS)
#define CHUNK_SAMPLES       (SAMPLE_RATE / 5)       // 200 ms per message
#define CONNECT_TIMEOUT_MS  10000
#define FRAME_TIMEOUT_MS    5000
#define MAX_MESSAGE         (32 * 1024)
#define RETRY_MIN_MS        5000
#define RETRY_MAX_MS        60000
#define FINISH_TIMEOUT_MS   90000                   // final commit and summary
#define FINISH_ATTEMPTS     3                       // reconnects after the stop
#define TAIL_CHARS          3000                    // transcript kept for the screen

// ============================================================
// Audio ring buffer (PSRAM), filled by the capture task
// ============================================================

static int16_t *ring = nullptr;
static size_t ring_head = 0, ring_tail = 0, ring_count = 0;
static portMUX_TYPE ring_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool capturing = false;
static volatile bool dropped = false;   // audio was lost: the live result is incomplete

static void tap(const int16_t *pcm, size_t n)
{
    if (!capturing) return;
    portENTER_CRITICAL(&ring_lock);
    if (ring_count + n > RING_SAMPLES) {
        dropped = true;  // the connection was down too long; keep what is queued
    } else {
        for (size_t i = 0; i < n; i++) {
            ring[ring_head] = pcm[i];
            ring_head = (ring_head + 1) % RING_SAMPLES;
        }
        ring_count += n;
    }
    portEXIT_CRITICAL(&ring_lock);
}

static size_t ring_available()
{
    portENTER_CRITICAL(&ring_lock);
    size_t n = ring_count;
    portEXIT_CRITICAL(&ring_lock);
    return n;
}

// Copies up to `max` samples without removing them (ring_drop() does once they are sent).
static size_t ring_peek(int16_t *out, size_t max)
{
    portENTER_CRITICAL(&ring_lock);
    size_t n = min(max, ring_count);
    size_t first = min(n, RING_SAMPLES - ring_tail);
    portEXIT_CRITICAL(&ring_lock);
    // Only this task moves the tail, so the samples stay put while copied
    memcpy(out, ring + ring_tail, first * sizeof(int16_t));
    memcpy(out + first, ring, (n - first) * sizeof(int16_t));
    return n;
}

static void ring_drop(size_t n)
{
    portENTER_CRITICAL(&ring_lock);
    n = min(n, ring_count);
    ring_tail = (ring_tail + n) % RING_SAMPLES;
    ring_count -= n;
    portEXIT_CRITICAL(&ring_lock);
}

static void ring_clear()
{
    portENTER_CRITICAL(&ring_lock);
    ring_head = ring_tail = ring_count = 0;
    portEXIT_CRITICAL(&ring_lock);
}

// ============================================================
// Shared state
// ============================================================

static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
static LiveView view;
static String rec_id;
static std::atomic<uint32_t> generation{0};
static volatile bool running = false;        // the task exists
static volatile bool stop_requested = false;
static volatile bool abort_requested = false;

namespace {
struct Lock {
    Lock()  { xSemaphoreTake(mutex, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex); }
};
}

static void set_state(LiveState s, const String &error = String())
{
    Lock lock;
    if (view.state == s && error == view.error) return;
    view.state = s;
    if (!error.isEmpty() || s == LIVE_ON) view.error = error;
    generation++;
    Serial.printf("[live] %s%s%s\n", live_state_label(s), error.isEmpty() ? "" : ": ", error.c_str());
}

// ============================================================
// WebSocket client (RFC 6455; client frames are masked)
// ============================================================

static void base64(const uint8_t *in, size_t len, String &out)
{
    static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = in[i] << 16 | (i + 1 < len ? in[i + 1] << 8 : 0) | (i + 2 < len ? in[i + 2] : 0);
        out += abc[v >> 18 & 63];
        out += abc[v >> 12 & 63];
        out += i + 1 < len ? abc[v >> 6 & 63] : '=';
        out += i + 2 < len ? abc[v & 63] : '=';
    }
}

class WebSocket {
public:
    // Returns the HTTP status of the handshake: 101 on success, -1 if the server can't
    // be reached.
    int connect(const String &url, const String &token, String &error)
    {
        close();
        int scheme_end = url.indexOf("://");
        if (scheme_end < 0) { error = T("Invalid backend URL"); return -1; }
        bool https = url.startsWith("https");
        int host_start = scheme_end + 3;
        int path_start = url.indexOf('/', host_start);
        String authority = url.substring(host_start, path_start < 0 ? url.length() : path_start);
        String path = path_start < 0 ? String("/") : url.substring(path_start);
        String host = authority;
        uint16_t port = https ? 443 : 80;
        int colon = authority.lastIndexOf(':');
        if (colon > 0) {
            host = authority.substring(0, colon);
            port = authority.substring(colon + 1).toInt();
        }

        if (https) {
            auto secure = new NetworkClientSecure();
            secure->useBuiltinCACertBundle();
            client.reset(secure);
        } else {
            client.reset(new NetworkClient());
        }
        client->setTimeout(CONNECT_TIMEOUT_MS / 1000);
        if (!client->connect(host.c_str(), port, CONNECT_TIMEOUT_MS)) {
            error = TF("Cannot reach %1", host);
            client.reset();
            return -1;
        }

        uint8_t nonce[16];
        esp_fill_random(nonce, sizeof(nonce));
        String key;
        base64(nonce, sizeof(nonce), key);
        String req = "GET " + path + " HTTP/1.1\r\nHost: " + host;
        if (port != (https ? 443 : 80)) req += ":" + String(port);
        req += "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
               "Sec-WebSocket-Key: " + key + "\r\nAuthorization: Bearer " + token + "\r\n\r\n";
        if (!write_all((const uint8_t *)req.c_str(), req.length())) {
            error = T("Connection lost");
            close();
            return -1;
        }

        uint32_t deadline = millis() + CONNECT_TIMEOUT_MS;
        String line;
        if (!read_line(line, deadline)) {
            error = T("No answer from the backend");
            close();
            return -1;
        }
        int status = line.length() > 12 ? line.substring(9, 12).toInt() : 0;
        while (read_line(line, deadline) && line.length() > 0) {}  // headers
        if (status != 101) {
            error = "Backend HTTP " + String(status);
            close();
        }
        return status;
    }

    bool connected() { return client && client->connected(); }

    void close()
    {
        if (!client) return;
        if (client->connected()) send_frame(0x8, nullptr, 0);
        client->stop();
        client.reset();
    }

    bool send_binary(const void *data, size_t len) { return send_frame(0x2, (const uint8_t *)data, len); }
    bool send_text(const String &s) { return send_frame(0x1, (const uint8_t *)s.c_str(), s.length()); }

    // A whole text message if one has arrived (handles ping and close frames on the way).
    // Returns false when nothing complete is there; `closed` tells whether the connection ended.
    bool poll(String &message, bool &closed)
    {
        closed = false;
        while (connected() && client->available() >= 2) {
            uint8_t h[2];
            uint32_t deadline = millis() + FRAME_TIMEOUT_MS;
            if (!read_exact(h, 2, deadline)) { closed = true; return false; }
            bool fin = h[0] & 0x80;
            uint8_t opcode = h[0] & 0x0F;
            uint64_t len = h[1] & 0x7F;
            if (len == 126) {
                uint8_t b[2];
                if (!read_exact(b, 2, deadline)) { closed = true; return false; }
                len = b[0] << 8 | b[1];
            } else if (len == 127) {
                uint8_t b[8];
                if (!read_exact(b, 8, deadline)) { closed = true; return false; }
                len = 0;
                for (uint8_t x : b) len = len << 8 | x;
            }
            uint8_t mask[4] = {0, 0, 0, 0};
            bool masked = h[1] & 0x80;
            if (masked && !read_exact(mask, 4, deadline)) { closed = true; return false; }

            // Read the payload, keeping at most MAX_MESSAGE bytes of it
            String payload;
            uint8_t buf[256];
            uint64_t left = len, pos = 0;
            while (left > 0) {
                size_t n = min<uint64_t>(left, sizeof(buf));
                if (!read_exact(buf, n, deadline)) { closed = true; return false; }
                if (masked) for (size_t i = 0; i < n; i++) buf[i] ^= mask[(pos + i) & 3];
                if (pending.length() + payload.length() < MAX_MESSAGE) payload.concat((const char *)buf, n);
                left -= n;
                pos += n;
            }

            switch (opcode) {
            case 0x8:  // close
                closed = true;
                client->stop();
                return false;
            case 0x9:  // ping
                send_frame(0xA, (const uint8_t *)payload.c_str(), payload.length());
                continue;
            case 0xA:  // pong
                continue;
            case 0x0:  // continuation
            case 0x1:  // text
            case 0x2:  // binary (not used by the backend)
                pending += payload;
                if (!fin) continue;
                message = pending;
                pending = "";
                if (opcode == 0x2) continue;
                return true;
            default:
                continue;
            }
        }
        if (client && !client->connected() && !client->available()) closed = true;
        return false;
    }

private:
    std::unique_ptr<NetworkClient> client;
    String pending;
    uint8_t frame[14 + CHUNK_SAMPLES * 2];

    bool write_all(const uint8_t *data, size_t len)
    {
        size_t done = 0;
        uint32_t deadline = millis() + FRAME_TIMEOUT_MS;
        while (done < len) {
            if (!client || !client->connected() || (int32_t)(millis() - deadline) > 0) return false;
            size_t n = client->write(data + done, len - done);
            if (n == 0) { delay(5); continue; }
            done += n;
        }
        return true;
    }

    bool send_frame(uint8_t opcode, const uint8_t *data, size_t len)
    {
        if (!client || len > sizeof(frame) - 14) return false;
        size_t h = 0;
        frame[h++] = 0x80 | opcode;
        if (len < 126) {
            frame[h++] = 0x80 | len;
        } else {
            frame[h++] = 0x80 | 126;
            frame[h++] = len >> 8;
            frame[h++] = len & 0xFF;
        }
        uint8_t mask[4];
        esp_fill_random(mask, sizeof(mask));
        memcpy(frame + h, mask, 4);
        h += 4;
        for (size_t i = 0; i < len; i++) frame[h + i] = data[i] ^ mask[i & 3];
        return write_all(frame, h + len);
    }

    bool read_exact(uint8_t *out, size_t len, uint32_t deadline)
    {
        size_t got = 0;
        while (got < len) {
            if (!client) return false;
            if (!client->available()) {
                if (!client->connected() || (int32_t)(millis() - deadline) > 0) return false;
                delay(5);
                continue;
            }
            int n = client->read(out + got, len - got);
            if (n > 0) got += n;
        }
        return true;
    }

    bool read_line(String &line, uint32_t deadline)
    {
        line = "";
        for (;;) {
            uint8_t c;
            if (!read_exact(&c, 1, deadline)) return false;
            if (c == '\n') { line.trim(); return true; }
            line += (char)c;
        }
    }
};

// ============================================================
// Session task
// ============================================================

static String full_transcript;   // everything committed, saved to transcript.txt
// The transcript as the note keeps it ("[0:05] Speaker 1: ..." lines), from the server's
// "lines" events; once there are some, they replace the committed phrases
static std::vector<String> note_lines;
static bool have_lines = false;

// The newest end of the note's lines for the screen: a line per speaker turn with the
// speaker's name, without time stamps.
static String screen_tail()
{
    String out;
    String speaker;
    size_t first = note_lines.size();
    size_t chars = 0;
    while (first > 0 && chars < TAIL_CHARS) chars += note_lines[--first].length();
    for (size_t i = first; i < note_lines.size(); i++) {
        String line = note_lines[i];
        if (line.startsWith("[")) {
            int close = line.indexOf("] ");
            if (close > 0 && close < 12) line.remove(0, close + 2);
        }
        String who;
        int colon = line.indexOf(": ");
        if (colon > 0 && colon <= 60 && line.indexOf('[') < 0) {
            who = line.substring(0, colon);
            line.remove(0, colon + 2);
        }
        if (!out.isEmpty()) out += who != speaker ? "\n" : " ";
        if (!who.isEmpty() && who != speaker) out += who + ": ";
        speaker = who;
        out += line;
    }
    return out;
}

static void handle_message(const String &msg, bool &done, bool &failed)
{
    JsonDocument doc;
    if (deserializeJson(doc, msg)) return;
    String type = doc["type"] | "";
    String text = doc["text"] | "";
    Lock lock;
    if (type == "ready") {
        view.summaries = doc["summary"] | false;
    } else if (type == "partial") {
        view.partial = text;
    } else if (type == "lines") {
        size_t start = doc["start"] | 0;
        if (start > note_lines.size()) return;   // missed some; the next connection resends all
        note_lines.resize(start);
        for (JsonVariantConst l : doc["lines"].as<JsonArrayConst>()) note_lines.push_back(l.as<String>());
        have_lines = true;
        full_transcript = "";
        for (size_t i = 0; i < note_lines.size(); i++) {
            if (i) full_transcript += '\n';
            full_transcript += note_lines[i];
        }
        view.transcript = screen_tail();
    } else if (type == "committed") {
        text.trim();
        if (text.isEmpty()) return;
        if (have_lines) {
            // The lines with this phrase follow right after
            view.partial = "";
            generation++;
            return;
        }
        if (!full_transcript.isEmpty()) full_transcript += ' ';
        full_transcript += text;
        if (!view.transcript.isEmpty()) view.transcript += ' ';
        view.transcript += text;
        view.partial = "";
        if (view.transcript.length() > TAIL_CHARS) {
            int cut = view.transcript.indexOf(' ', view.transcript.length() - TAIL_CHARS);
            view.transcript.remove(0, cut < 0 ? view.transcript.length() - TAIL_CHARS : cut + 1);
        }
    } else if (type == "summary") {
        view.summary_title = doc["title"] | "";
        view.summary = doc["markdown"] | "";
    } else if (type == "error") {
        view.error = text;
        failed = true;
    } else if (type == "done") {
        done = true;
    } else {
        return;
    }
    generation++;
}

static void save_results(const String &id, bool complete)
{
    String transcript, title, summary;
    {
        Lock lock;
        transcript = full_transcript;
        title = view.summary_title;
        summary = view.summary;
    }
    fs::FS &fs = recordings_fs();
    if (!transcript.isEmpty()) {
        File f = fs.open(recording_path(id, "transcript.txt"), FILE_WRITE);
        if (f) { f.print(transcript); f.close(); }
    }
    if (!summary.isEmpty()) {
        File f = fs.open(recording_path(id, "summary.md"), FILE_WRITE);
        if (f) {
            if (!title.isEmpty()) f.print("# " + title + "\n\n");
            f.print(summary);
            f.close();
        }
    }
    JsonDocument meta;
    if (recording_load_meta(id, meta)) {
        meta["live"] = complete ? "complete" : transcript.isEmpty() ? "none" : "partial";
        if (!title.isEmpty()) meta["live_title"] = title;
        recording_save_meta(id, meta);
    }
    Serial.printf("[live] %s: %s, %u chars of transcript\n", id.c_str(), complete ? "complete" : "incomplete",
                  (unsigned)transcript.length());
}

static void live_task(void *)
{
    String id;
    { Lock lock; id = rec_id; }
    String url = config_backend_url() + "/live?recordingId=" + id;
    String token = config_backend_token();

    std::unique_ptr<WebSocket> ws(new WebSocket());
    static int16_t chunk[CHUNK_SAMPLES];
    bool complete = true;        // everything recorded so far reached the backend
    bool unavailable = false;
    bool stop_sent = false, done = false;
    bool ever_connected = false;
    uint32_t retry_ms = RETRY_MIN_MS, next_try = 0, stop_deadline = 0;
    int finish_attempts = 0;

    set_state(LIVE_CONNECTING);
    while (!abort_requested && !done) {
        // ── Connection ──
        if (!ws->connected()) {
            if (stop_sent) {
                complete = false;  // the backend may not have saved the end
                stop_sent = false;
            }
            if (stop_requested && (unavailable || !ever_connected || ++finish_attempts > FINISH_ATTEMPTS)) break;
            if (unavailable) {
                ring_clear();
                delay(200);
                continue;
            }
            if ((int32_t)(millis() - next_try) < 0) {
                delay(100);
                continue;
            }
            String error;
            int status = -1;
            if (!wifi_connect(8000)) error = T(config_wifi().empty() ? "No Wi-Fi set up" : "No Wi-Fi");
            else status = ws->connect(url, token, error);
            if (status == 101) {
                ever_connected = true;
                retry_ms = RETRY_MIN_MS;
                set_state(stop_requested ? LIVE_FINISHING : LIVE_ON);
            } else if (status == 503 || status == 404 || status == 401 || status == 403) {
                unavailable = true;
                complete = false;
                set_state(LIVE_UNAVAILABLE, T(status == 401 ? "Device not signed in" : "Not offered by the server"));
            } else {
                next_try = millis() + retry_ms;
                retry_ms = min<uint32_t>(retry_ms * 2, RETRY_MAX_MS);
                set_state(LIVE_OFFLINE, error);
            }
            continue;
        }

        bool idle = true;

        // ── Audio ──
        size_t avail = ring_available();
        if (avail >= CHUNK_SAMPLES || (stop_requested && avail > 0)) {
            size_t n = ring_peek(chunk, CHUNK_SAMPLES);
            if (ws->send_binary(chunk, n * sizeof(int16_t))) {
                ring_drop(n);
            } else {
                complete = false;  // the message may or may not have arrived
                ring_drop(n);
                ws->close();
                continue;
            }
            idle = false;
        } else if (stop_requested && !stop_sent) {
            stop_sent = ws->send_text("{\"type\":\"stop\"}");
            stop_deadline = millis() + FINISH_TIMEOUT_MS;
            set_state(LIVE_FINISHING);
        }

        // ── Events ──
        String msg;
        bool closed = false;
        while (ws->poll(msg, closed)) {
            bool failed = false;
            handle_message(msg, done, failed);
            if (failed) set_state(LIVE_OFFLINE, T("Server error"));
            idle = false;
        }
        if (closed) {
            ws->close();
            if (!done) {
                next_try = millis() + RETRY_MIN_MS;
                set_state(LIVE_OFFLINE, T("Connection lost"));
            }
            continue;
        }
        if (stop_sent && (int32_t)(millis() - stop_deadline) > 0) {
            complete = false;
            break;
        }
        if (idle) delay(20);
    }

    ws->close();
    ws.reset();
    capturing = false;
    complete = complete && done && !dropped && !abort_requested;
    save_results(id, complete);

    {
        Lock lock;
        view.state = LIVE_OFF;
        rec_id = "";
        generation++;
    }
    wifi_hold(false);
    worker_kick();
    running = false;
    vTaskDelete(nullptr);
}

// ============================================================
// Public API
// ============================================================

bool live_wanted()
{
    return config_live_enabled() && config_backend_enabled() && !config_wifi().empty();
}

void live_start(const String &recording_id)
{
    if (!live_wanted()) return;

    // The previous recording is still finishing: give up on it (it uploads normally)
    if (running) {
        abort_requested = true;
        for (int i = 0; i < 300 && running; i++) delay(10);
        if (running) return;
    }
    if (!ring) {
        ring = (int16_t *)heap_caps_malloc(RING_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        if (!ring) {
            Serial.println("[live] no PSRAM for the audio buffer");
            return;
        }
    }

    {
        Lock lock;
        view = LiveView();
        rec_id = recording_id;
        full_transcript = "";
        note_lines.clear();
        have_lines = false;
        generation++;
    }
    ring_clear();
    dropped = false;
    stop_requested = false;
    abort_requested = false;
    audio_set_tap(tap);
    capturing = true;
    wifi_hold(true);
    running = true;
    if (xTaskCreatePinnedToCore(live_task, "live", LIVE_STACK, nullptr, 2, nullptr, 0) != pdPASS) {
        running = false;
        capturing = false;
        wifi_hold(false);
        Lock lock;
        rec_id = "";
    }
}

void live_stop()
{
    if (!running) return;
    capturing = false;  // the recorder flushed everything it captured
    stop_requested = true;
}

bool live_busy() { return running; }

String live_recording_id()
{
    Lock lock;
    return rec_id;
}

LiveView live_view()
{
    Lock lock;
    return view;
}

uint32_t live_generation() { return generation; }

#endif  // HAS_LIVE
