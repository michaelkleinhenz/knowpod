#include "screens.h"
#include <ArduinoJson.h>
#include "audio/audio.h"
#include "net/ble.h"
#include "net/live.h"
#include "proc/worker.h"
#include "store/config.h"
#include "store/recordings.h"

#if SCREEN_H < 400
#define COMPACT_DATES true   // no year: dates fit the 200 px screen
#else
#define COMPACT_DATES false
#endif

// ============================================================
// Deleting
// ============================================================

// Why the recording can't be deleted right now, "" when it can.
static String delete_blocker(const String &id)
{
    RecordingInfo info;
    if (recording_info(id, info) && info.state == "recording") return T("This recording is still running.");
    if (worker_current_id() == id) return T("This recording is being uploaded. Try again in a moment.");
    if (ble_current_id() == id) return T("The knowpod app is reading this recording. Try again in a moment.");
    if (live_recording_id() == id) return T("The live transcript is still being finished. Try again in a moment.");
    return String();
}

// Asks, then deletes the recording; `after` runs once it is gone.
static void confirm_delete(const RecordingInfo &info, std::function<void()> after = nullptr)
{
    String id = info.id;
    String body = recording_display_title(info, COMPACT_DATES) + "\n\n";
    body += T(info.upload == "done" ? "Delete this recording from the device? The uploaded copy stays in knowpod."
                                    : "Delete this recording? It has not been uploaded yet and will be lost.");
    ui_push(make_confirm("Delete recording?", body, [=] {
        String blocker = delete_blocker(id);
        if (!blocker.isEmpty()) {
            ui_push(make_message("Busy", blocker));
            return;
        }
        recording_delete(id);
        if (after) after();
        ui_dirty();
    }));
}

// Deletes every recording that is safely in knowpod, after asking.
static void confirm_delete_uploaded()
{
    int count = 0;
    for (const RecordingInfo &r : recordings_list())
        if (r.upload == "done") count++;
    if (!count) {
        ui_push(make_message("Nothing to delete", "No recording on the device has been uploaded yet."));
        return;
    }
    String body = TN(count, "Delete %1 recording from the device?", "Delete %1 recordings from the device?") + " " +
                  T("The uploaded copies stay in knowpod. Recordings that are not uploaded yet are kept.");
    ui_push(make_confirm("Delete uploaded?", body, [] {
        show_progress(T("Deleting"), T("Deleting uploaded recordings..."));
        int deleted = 0, skipped = 0;
        for (const RecordingInfo &r : recordings_list()) {
            if (r.upload != "done") continue;
            if (delete_blocker(r.id).isEmpty() && recording_delete(r.id)) deleted++;
            else skipped++;
        }
        String body = TN(deleted, "Deleted %1 recording.", "Deleted %1 recordings.");
        if (skipped) body += "\n\n" + TF("%1 could not be deleted right now.", String(skipped));
        ui_push(make_message("Deleted", body));
    }));
}

// ============================================================
// List
// ============================================================

class RecordingsScreen : public Screen {
public:
#ifdef HAS_ROCKER
    RecordingsScreen() { list.empty_text = "No recordings yet. Hold BOOT to record."; }
#elif defined(HAS_3KEYS)
    RecordingsScreen() { list.empty_text = "No recordings yet. Tap Record on the home screen."; }
#else
    RecordingsScreen() { list.empty_text = "No recordings yet. Choose Record on the home screen."; }
#endif

    void draw() override
    {
        reload_if_changed();
        draw_title("Recordings");
        list.draw();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (list.on_button(ev)) {
            ui_dirty();
        } else if (ev.id == BTN_OK && ev.action == BTN_CLICK && !ids.empty()) {
            ui_push(make_detail(ids[list.selected]));
        }
    }

    bool on_touch(const TouchEvent &ev) override
    {
        bool handled;
        int i = list.on_touch(ev, handled);
        if (i >= 0 && i < (int)ids.size()) {
            if (ev.gesture == TOUCH_LONG) open_actions(ids[i]);
            else ui_push(make_detail(ids[i]));
        } else if (handled) {
            ui_dirty();
        }
        return handled;
    }

#ifdef HAS_TOUCH
    const char *hint() override { return "Tap: open · Hold: delete · Swipe right: back"; }
#endif

    void tick() override
    {
        if (recordings_generation() != generation && millis() - last_refresh > 10000) {
            last_refresh = millis();
            ui_dirty();
        }
    }

private:
    ListView list;
    std::vector<String> ids;
    uint32_t generation = 0;
    uint32_t last_refresh = 0;

    void open_actions(const String &id)
    {
        RecordingInfo info;
        if (!recording_info(id, info)) return;
        std::vector<String> options = {"Delete", "Delete all uploaded", "Open"};
        ui_push(make_menu(recording_display_title(info, COMPACT_DATES), options, 0, [=](int choice) {
            if (choice == 0) confirm_delete(info);
            else if (choice == 1) confirm_delete_uploaded();
            else ui_push(make_detail(info.id));
        }));
    }

    void reload_if_changed()
    {
        if (generation == recordings_generation()) return;
        generation = recordings_generation();
        String selected_id = ids.empty() ? String() : ids[list.selected];
        list.items.clear();
        ids.clear();
        for (const RecordingInfo &r : recordings_list()) {
            // The title is the date unless the recording has its own title
            String sub = r.title.isEmpty() ? String() : recording_display_date(r.created_unix, COMPACT_DATES) + " · ";
            sub += format_duration(r.duration_s) + " · " + recording_state_label(r);   // translated there
            list.items.push_back({recording_display_title(r, COMPACT_DATES), sub});
            if (r.id == selected_id) list.selected = ids.size();
            ids.push_back(r.id);
        }
        list.selected = constrain(list.selected, 0, max(0, (int)ids.size() - 1));
    }
};

Screen *make_recordings()
{
    return new RecordingsScreen();
}

// ============================================================
// Transcript and summary
// ============================================================

#define NOTE_TEXT_MAX      (256 * 1024)   // more than hours of speech
#define PARAGRAPH_CHARS    600            // the live transcript has no breaks: one after a
                                          // sentence once a paragraph is this long

// The whole file, or its first `max` bytes (`truncated` then tells).
static String read_text_file(const String &path, size_t max, bool &truncated)
{
    truncated = false;
    File f = recordings_fs().open(path, FILE_READ);
    if (!f) return String();
    size_t size = f.size();
    truncated = size > max;
    size = min(size, max);
    String text;
    if (!text.reserve(size)) {
        f.close();
        truncated = true;
        return String();
    }
    char buf[512];
    while (text.length() < size) {
        int n = f.read((uint8_t *)buf, min(sizeof(buf), size - text.length()));
        if (n <= 0) break;
        text.concat(buf, n);
    }
    f.close();
    return text;
}

static bool recording_has_file(const String &id, const char *name)
{
    return recordings_fs().exists(recording_path(id, name));
}

// A transcript line as the note keeps it: "[1:05] Speaker 2: text", the time and the
// speaker each optional.
struct TranscriptLine {
    String time;      // "1:05", or empty
    String speaker;   // "Speaker 2", "Anna", or empty
    String text;
};

static TranscriptLine parse_transcript_line(const String &line)
{
    TranscriptLine out;
    int pos = 0;
    int len = line.length();
    while (pos < len && line[pos] == ' ') pos++;
    if (pos < len && line[pos] == '[') {
        int close = line.indexOf(']', pos);
        bool time = close > pos + 1 && close - pos <= 10;
        for (int i = pos + 1; time && i < close; i++)
            if (!isdigit((unsigned char)line[i]) && line[i] != ':') time = false;
        if (time) {
            out.time = line.substring(pos + 1, close);
            pos = close + 1;
            while (pos < len && line[pos] == ' ') pos++;
        }
    }
    // A label of up to 40 characters before ": " (as the server reads speakers)
    int colon = line.indexOf(':', pos);
    if (colon > pos && colon + 1 < len && line[colon + 1] == ' ') {
        String label = line.substring(pos, colon);
        bool ok = label.length() <= 60;   // bytes; names may have accents
        for (size_t i = 0; ok && i < label.length(); i++)
            if (label[i] == '[' || label[i] == ']' || label[i] == '\n') ok = false;
        label.trim();
        if (ok && !label.isEmpty()) {
            out.speaker = label;
            pos = colon + 2;
        }
    }
    out.text = line.substring(pos);
    out.text.trim();
    return out;
}

// Whether the transcript names speakers at the start of its lines.
static bool transcript_has_speakers(const String &text)
{
    int start = 0;
    for (int n = 0; n < 20 && start < (int)text.length(); n++) {
        int nl = text.indexOf('\n', start);
        if (nl < 0) nl = text.length();
        TranscriptLine l = parse_transcript_line(text.substring(start, nl));
        if (!l.speaker.isEmpty() && !l.time.isEmpty()) return true;
        start = nl + 1;
    }
    return false;
}

// Adds the transcript: with speakers, each turn under its speaker's name and start time (as
// in the app); otherwise in paragraphs of readable length.
static void add_transcript(TextView &view, const String &text)
{
    view.reserve(text.length() + text.length() / 16);   // line breaks and paragraph gaps
    int start = 0;
    int len = text.length();
    if (transcript_has_speakers(text)) {
        String speaker;
        bool first = true;
        while (start < len) {
            int nl = text.indexOf('\n', start);
            if (nl < 0) nl = len;
            TranscriptLine l = parse_transcript_line(text.substring(start, nl));
            start = nl + 1;
            if (l.text.isEmpty()) continue;
            if (first || l.speaker != speaker) {
                if (!first) view.add_space(14);
                String head = l.speaker.isEmpty() ? String("?") : l.speaker;
                if (!l.time.isEmpty()) head += "  " + l.time;
                view.add(head, FONT_BOLD);
                speaker = l.speaker;
                first = false;
            } else {
                view.add_space(4);
            }
            view.add(l.text);
        }
        return;
    }
    while (start < len) {
        int end = len;
        int nl = text.indexOf('\n', start);
        if (nl >= 0) end = nl;
        // A sentence end after PARAGRAPH_CHARS, before the next line break
        for (int i = start + PARAGRAPH_CHARS; i + 1 < end; i++) {
            char c = text[i];
            if ((c == '.' || c == '?' || c == '!') && text[i + 1] == ' ') {
                end = i + 1;
                break;
            }
        }
        String para = text.substring(start, end);
        para.trim();
        if (!para.isEmpty()) {
            view.add(para);
            view.add_space(12);
        }
        start = end + 1;
    }
}

// The start of a transcript for a preview: "Speaker 1: Hello. Speaker 2: Hi ..." without
// the time stamps.
static String transcript_preview(const String &text, size_t max)
{
    String out;
    String speaker;
    int start = 0;
    while (start < (int)text.length() && out.length() < max + 64) {
        int nl = text.indexOf('\n', start);
        if (nl < 0) nl = text.length();
        TranscriptLine l = parse_transcript_line(text.substring(start, nl));
        start = nl + 1;
        if (l.text.isEmpty()) continue;
        if (!out.isEmpty()) out += l.speaker != speaker ? "\n" : " ";
        if (!l.speaker.isEmpty() && l.speaker != speaker) out += l.speaker + ": ";
        speaker = l.speaker;
        out += l.text;
    }
    if (out.length() > max) {
        int cut = out.lastIndexOf(' ', max);
        out.remove(cut > 0 ? cut : max);
        out += "...";
    }
    return out;
}

// The full transcript or summary of a recording, page by page.
class NoteTextScreen : public Screen {
public:
    NoteTextScreen(const String &id, bool transcript) : id(id), transcript(transcript)
    {
        load();
        // Show the note's current text (speakers named in knowpod, ...) once it arrives
        text_generation = worker_text_generation();
        worker_fetch_text(id);
    }

    void tick() override
    {
        if (text_generation != worker_text_generation()) {
            text_generation = worker_text_generation();
            int page = view.page();
            load();
            view.set_page(min(page, view.pages() - 1));
            ui_dirty();
        }
    }

    void load()
    {
        view.clear();
        RecordingInfo info;
        if (recording_info(id, info)) name = recording_display_title(info, COMPACT_DATES);
        bool truncated = false;
        String text = read_text_file(recording_path(id, transcript ? "transcript.txt" : "summary.md"),
                                     NOTE_TEXT_MAX, truncated);
        if (text.isEmpty() && !truncated) view.add(T(transcript ? "No transcript on the device." : "No summary on the device."));
        else if (transcript) add_transcript(view, text);
        else view.add_markdown(text);
        if (truncated) {
            view.add_space(12);
            view.add(T("The text is too long for the device; the full version is in knowpod."), FONT_SMALL);
        }
    }

    void draw() override
    {
        String sub = name;
        if (view.pages() > 1) {
            if (!sub.isEmpty()) sub += " · ";
            sub += TF("page %1/%2", String(view.page() + 1), String(view.pages()));
        }
        draw_title(transcript ? "Transcript" : "Summary", sub);
        view.draw();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (view.on_button(ev)) ui_dirty();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) ui_pop();
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP) {
            ui_pop();
            return true;
        }
        if (ev.gesture == TOUCH_LONG && view.pages() > 1) {
            // Long texts: jump to either end
            std::vector<String> options = {"First page", "Last page"};
            ui_push(make_menu(transcript ? "Transcript" : "Summary", options, view.page() == 0 ? 1 : 0,
                              [this](int choice) {
                                  view.set_page(choice == 0 ? 0 : view.pages() - 1);
                                  ui_dirty();
                              }));
            return true;
        }
        return false;   // swipes page like the buttons
    }

#ifdef HAS_ROCKER
    const char *hint() override { return "Rocker: scroll · Press: close"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Swipe up/down: scroll · Hold: jump · Tap: close"; }
#else
    const char *hint() override { return "BOOT: scroll · PWR: close"; }
#endif

private:
    String id;
    bool transcript;
    String name;
    TextView view;
    uint32_t text_generation = 0;
};

// ============================================================
// Detail
// ============================================================

#define TRANSCRIPT_PREVIEW 400   // characters of the transcript on the detail screen

// How to open the whole transcript
static String read_hint()
{
#ifdef HAS_ROCKER
    return T("Press and choose Transcript to read all of it.");
#elif defined(HAS_TOUCH)
    return T("Tap and choose Transcript to read all of it.");
#else
    return T("Press PWR and choose Transcript to read all of it.");
#endif
}

class DetailScreen : public Screen {
public:
    // Some room between the title and the first section
    explicit DetailScreen(const String &id) : id(id) { view.top = CONTENT_TOP + CONTENT_GAP; }

    void draw() override
    {
        if (reload || generation != recordings_generation()) load();
        String sub = recording_state_label(info);
        if (view.pages() > 1) sub += " · " + TF("page %1/%2", String(view.page() + 1), String(view.pages()));
        draw_title(recording_display_title(info, COMPACT_DATES), sub);
        view.draw();
    }

    void on_button(const ButtonEvent &ev) override
    {
        if (view.on_button(ev)) ui_dirty();
        else if (ev.id == BTN_OK && ev.action == BTN_CLICK) open_actions();
    }

    bool on_touch(const TouchEvent &ev) override
    {
        if (ev.gesture == TOUCH_TAP || ev.gesture == TOUCH_LONG) {
            open_actions();
            return true;
        }
        return false;
    }

    void tick() override
    {
        // The note's text arrived from knowpod
        if (text_generation != worker_text_generation()) {
            text_generation = worker_text_generation();
            reload = true;
            ui_dirty();
            return;
        }
        // Follow the upload of this recording
        Transfer transfer = current_transfer();
        if (transfer.id == id && transfer.percent >= 0) {
            if (transfer.percent != shown_progress && millis() - last_refresh > 5000) {
                last_refresh = millis();
                reload = true;  // the upload line
                ui_dirty();
            }
        } else if (generation != recordings_generation() && millis() - last_refresh > 10000) {
            RecordingInfo now;
            if (recording_info(id, now) && (now.upload != info.upload || now.upload_percent != info.upload_percent)) {
                last_refresh = millis();
                ui_dirty();
            } else {
                generation = recordings_generation();
            }
        }
    }

#ifdef HAS_ROCKER
    const char *hint() override { return "Rocker: scroll · Press: menu · BOOT: back"; }
#elif defined(HAS_TOUCH)
    const char *hint() override { return "Swipe up/down: scroll · Tap: menu"; }
#else
    const char *hint() override { return "BOOT: scroll · PWR: menu"; }
#endif

private:
    String id;
    RecordingInfo info;
    TextView view;
    uint32_t generation = 0;
    uint32_t last_refresh = 0;
    int shown_progress = -1;
    bool reload = false;
    bool has_summary = false;
    bool has_transcript = false;
    bool fetch_requested = false;
    uint32_t text_generation = 0;

    void load()
    {
        reload = false;
        generation = recordings_generation();
        int page = view.page();
        if (!recording_info(id, info)) {
            info.id = id;
            info.state = "missing";
        }

        JsonDocument meta;
        recording_load_meta(id, meta);
        view.clear();
        view.add_header("Recording");
        view.add_field("Recorded", recording_display_date(info.created_unix));
        view.add_field("Duration", format_duration(info.duration_s));
        if (!info.error.isEmpty()) view.add_field("Error", info.error);
        JsonArrayConst hl = meta["highlights"];
        if (hl.size()) {
            String times;
            for (size_t i = 0; i < hl.size(); i++) times += (i ? ", " : "") + format_duration(hl[i] | 0.0f);
            view.add_field("Highlights", times);
        }
        if ((meta["dropped_s"] | 0.0f) > 0)
            view.add_field("Lost audio", TF("%1 s (SD card too slow)", String(meta["dropped_s"] | 0.0f, 1)));
        if (meta["recovered"] | false) view.add(T("Recovered after a power loss."), FONT_SMALL);

        if (info.upload == "done" && !fetch_requested) {
            // Show the note's text as it is in knowpod now
            fetch_requested = true;
            text_generation = worker_text_generation();
            worker_fetch_text(id);
        }

        String live = meta["live"] | "";
        has_summary = recording_has_file(id, "summary.md");
        has_transcript = recording_has_file(id, "transcript.txt");
        if (has_summary || !live.isEmpty()) {
            view.add_header("Summary");
            if (live == "complete") view.add(T("Transcript complete: the note uses it, no new transcription."), FONT_SMALL);
            else if (live == "partial") view.add(T("Transcript incomplete: the upload is transcribed as usual."), FONT_SMALL);
            if (has_summary) {
                bool truncated;
                String md = read_text_file(recording_path(id, "summary.md"), NOTE_TEXT_MAX, truncated);
                if (!live.isEmpty()) view.add_space(12);
                view.add_markdown(md);
            }
        }
        if (has_transcript) {
            // A preview; the whole transcript has its own screen
            bool truncated;
            String text = transcript_preview(read_text_file(recording_path(id, "transcript.txt"), TRANSCRIPT_PREVIEW * 2, truncated),
                                             TRANSCRIPT_PREVIEW);
            view.add_header("Transcript");
            view.add(text);
            view.add_space(12);
            view.add(read_hint(), FONT_SMALL);
        }

        view.add_header("Upload");
        Transfer transfer = current_transfer();
        if (info.upload == "done") view.add(T("Uploaded. Transcript and summary are in knowpod."));
        else if (info.upload == "failed") {
            view.add(T("Failed: ") + info.upload_error);
            view.add_space(12);
            view.add(T("Use the menu to retry."));
        }
        else if (!config_backend_enabled()) view.add(T("Add the backend token to config.json to upload."));
        else if (transfer.percent >= 0 && transfer.id == id) {
            shown_progress = transfer.percent;
            view.add(transfer.status);
        }
        else if (worker_current_id() == id) view.add(worker_status());
        else if (info.upload == "uploading") view.add(TF("Uploading: %1%", String(info.upload_percent)));
        else view.add(T("Waiting for Wi-Fi or other recordings."));
        view.add_space(12);
        view.add_field("Folder", recording_dir(id));
        view.set_page(page);
    }

    void open_actions();
};

void DetailScreen::open_actions()
{
    // The device plays WAV only; MP3 recordings play in the browser (web page)
    std::vector<String> options;
    if (has_transcript) options.push_back("Transcript");
    if (has_summary) options.push_back("Summary");
    if (recording_audio_path(id).endsWith(".wav")) options.push_back("Play audio");
    if (info.upload == "failed") options.push_back("Retry upload");
    options.push_back("Delete");

    String rec_id = id;
    RecordingInfo rec_info = info;
    ui_push(make_menu("Recording", options, 0, [=](int choice) {
        String option = options[choice];
        if (option == "Transcript" || option == "Summary") {
            ui_push(new NoteTextScreen(rec_id, option == "Transcript"));
        } else if (option == "Play audio") {
            show_progress("Playing", "Press any button to stop.");
            play_wav(recordings_fs(), recording_audio_path(rec_id).c_str(), [] {
                ButtonEvent ev;
                return buttons_get(ev);
            });
            ui_dirty();
        } else if (option == "Retry upload") {
            worker_retry(rec_id);
            ui_push(make_message("Queued", "The upload will be retried."));
        } else if (option == "Delete") {
            confirm_delete(rec_info, [] { ui_pop(); });  // the detail screen
        }
    }));
}

Screen *make_detail(const String &id)
{
    return new DetailScreen(id);
}
