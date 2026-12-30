#pragma once

#include <Arduino.h>
#include <functional>
#include <vector>
#include "hw/buttons.h"
#include "hw/touch.h"
#include "ui/display.h"
#include "i18n.h"

// Screen stack with a shared status bar and hint line. The top screen gets
// the button events that app.cpp does not handle globally.

#if SCREEN_H >= 400
// 3.97" (480 × 800 portrait)
#define MARGIN          20
#define STATUS_H        44
#define TITLE_Y         95
#define CONTENT_TOP     120
#define HINT_Y          (SCREEN_H - 18)
#define CONTENT_BOTTOM  (HINT_Y - 34)
#define CONTENT_GAP     14   // below the title, before a section header
#else
// 1.54" (200 × 200)
#define MARGIN          8
#define STATUS_H        20
#define TITLE_Y         42
#define CONTENT_TOP     60
#define HINT_Y          (SCREEN_H - 6)
#define CONTENT_BOTTOM  (HINT_Y - 18)
#define CONTENT_GAP     4
#endif

class Screen {
public:
    virtual ~Screen() = default;
    virtual void draw() = 0;
    virtual void on_button(const ButtonEvent &ev) = 0;
    virtual void on_back();
    // A touch gesture; return false to get the default: swipes scroll like the up/down
    // buttons, a swipe right or a tap on the back arrow goes back.
    virtual bool on_touch(const TouchEvent &) { return false; }
    virtual void tick() {}
    virtual bool auto_clean() { return true; }
    // False for screens that stay on the e-paper while the device sleeps:
    // a frozen clock and battery level would only be misleading there.
    virtual bool status_bar() { return true; }
#ifdef HAS_ROCKER
    virtual const char *hint() { return "Press: open · Hold press: back"; }
#elif defined(HAS_TOUCH)
    virtual const char *hint() { return "Tap to open · Swipe right: back"; }
#else
    virtual const char *hint() { return "PWR: open · Hold BOOT: back"; }
#endif
};

void ui_push(Screen *screen);
void ui_pop();
void ui_replace(Screen *screen);
void ui_pop_to_root();
Screen *ui_top();
bool ui_is_root();

void ui_dirty(bool clean = false);
void ui_render(bool force = false);
void ui_collect_garbage();

// ---- Widgets ----

struct Rect {
    int x, y, w, h;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

// A touch button: rounded, filled (primary) or outlined, with a centered label.
void draw_button(const Rect &r, const String &label, bool filled = false, Font font = FONT_BOLD);

// The back arrow left of the title on screens that can go back (touch boards).
bool back_zone(int x, int y);

// Bytes in the UTF-8 character that starts with `lead`
inline int utf8_char_length(char lead)
{
    uint8_t c = lead;
    return c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
}

void draw_title(const String &title, const String &subtitle = String());
String fit_text(const String &text, Font font, int width);   // shortened with "..." to fit
int draw_paragraph(int x, int y, int width, const String &text, Font font, int max_y);

class ListView {
public:
    struct Item {
        String title;
        String subtitle;
    };
    std::vector<Item> items;
    int selected = 0;
#ifdef HAS_TOUCH
    // Touch boards show the selection only while choosing with the buttons, so a
    // tapped item doesn't stay black after coming back to the list.
    bool highlight = false;
#else
    bool highlight = true;
#endif
    int top = CONTENT_TOP;
    int bottom = CONTENT_BOTTOM;
    String empty_text = "Nothing here yet.";

    void draw();
    bool is_highlighted(int i) const { return highlight && i == selected; }
    bool on_button(const ButtonEvent &ev);
    // The item at a screen position, or -1.
    int hit(int x, int y) const;
    // Touch: a tap selects the item and returns it; a swipe pages. -1 when no item was
    // tapped (`handled` tells whether the gesture was used).
    int on_touch(const TouchEvent &ev, bool &handled);
    int rows_per_page() const;
};

// Pages of text. Sections start with a header (a spaced-out label above a hairline, with
// room above it); a field is a small label with its value below.
// ---- Markdown lines (summaries) ----

// What is drawn before the first line of a list item
enum ListMarker : uint8_t { MARK_NONE, MARK_DOT, MARK_RING, MARK_BOX, MARK_BOX_DONE, MARK_TEXT };

// One Markdown source line, ready to wrap and draw. Offsets are from the left margin;
// the text and its wrapped lines start at text_x, so a list item has a hanging indent.
struct MdLine {
    String text;           // without the marker, ** and _..._
    Font font;
    ListMarker marker = MARK_NONE;
    String marker_text;    // MARK_TEXT: "1." etc.
    int marker_x = 0;
    int text_x = 0;
    bool heading = false;
    bool blank = false;
};

// Reads Markdown line by line and keeps track of nested lists: an item indented more
// than the one above is one level deeper, its marker below the text of its parent.
class MdLines {
public:
    MdLines(Font body, int width) : body(body), width(width) {}
    MdLine next(const String &raw);
private:
    struct Level { int col; int text_x; };
    std::vector<Level> levels;
    Font body;
    int width;
};

// Draws a list marker with its left edge at x on the text baseline
void draw_list_marker(int x, int baseline, Font font, ListMarker marker, const char *text = "");

class TextView {
public:
    int top = CONTENT_TOP;
    int bottom = CONTENT_BOTTOM;

    void clear();
    void add(const String &text, Font font = FONT_BODY);
    void add_markdown(const String &md);
    void add_header(const String &label, const String &right = String());
    void add_field(const String &label, const String &value);
    void add_space(int px);
    void reserve(size_t bytes) { text.reserve(bytes); }   // before adding long texts
    void draw();
    bool on_button(const ButtonEvent &ev);
    int page() const { return current; }
    int pages();
    void set_page(int p);

private:
    enum Kind : uint8_t { LINE, HEADER, SPACE };
    struct Entry {
        uint32_t start;   // into text (LINE: the line; HEADER: label, tab, right note)
        uint8_t kind;
        uint8_t font;
        uint8_t space;    // SPACE: its height
        uint8_t marker;   // LINE: a ListMarker before it (MARK_TEXT: text up to a tab)
        uint8_t marker_x; // LINE: offsets from the margin (list items)
        uint8_t text_x;
    };
    String text;
    std::vector<Entry> entries;
    std::vector<uint32_t> page_starts;
    bool paginated = false;
    int current = 0;
    void paginate();
    int height(const Entry &e) const;
    void push(Kind kind, const String &line, Font font = FONT_BODY, int space = 0,
              ListMarker marker = MARK_NONE, int marker_x = 0, int text_x = 0);
};

// A section header across the content width at y (its top); returns its height.
int draw_section_header(int y, const String &label, const String &right = String());
int section_header_height();
