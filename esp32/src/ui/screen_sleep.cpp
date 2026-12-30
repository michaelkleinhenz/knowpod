#include "screens.h"
#include "hw/clock.h"
#include "hw/power.h"
#include "proc/worker.h"

// ============================================================
// Sleep: the picture that stays on the e-paper while the device sleeps
// ============================================================
//
// 3.97": the knowpod badge sends halftone sound ripples across the whole screen, with a
// waveform along the bottom. The waveform and the ripples' phase come from the time the
// device fell asleep, so every sleep leaves a slightly different picture.

#if SCREEN_H >= 400

namespace {

// Small deterministic generator, so a picture depends only on its seed
struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed * 2654435761u + 0x9E3779B9u) {}
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    float unit() { return (next() & 0xFFFFFF) / float(0x1000000); }  // 0 .. 1
};

const int BADGE_X = SCREEN_W / 2;
const int BADGE_Y = 330;
const int BADGE_R = 92;
const int SKY_BOTTOM = 470;

// The badge: a white disc with the sound wave in black, in a dark moat with a thin ring
void draw_badge(GFXcanvas1 &g)
{
    g.fillCircle(BADGE_X, BADGE_Y, BADGE_R + 30, INK);
    g.drawCircle(BADGE_X, BADGE_Y, BADGE_R + 15, PAPER);
    g.drawCircle(BADGE_X, BADGE_Y, BADGE_R + 16, PAPER);
    g.fillCircle(BADGE_X, BADGE_Y, BADGE_R, PAPER);

    static const float heights[] = {0.30f, 0.62f, 1.0f, 0.62f, 0.30f};
    const int bar_w = 15, bar_gap = 11, max_h = 104;
    int x = BADGE_X - (5 * bar_w + 4 * bar_gap) / 2;
    for (float h : heights) {
        int bh = int(h * max_h);
        g.fillRoundRect(x, BADGE_Y - bh / 2, bar_w, bh, bar_w / 2, INK);
        x += bar_w + bar_gap;
    }
}

// The night sky behind the badge: black down to a gently rolling lower edge
void draw_sky(GFXcanvas1 &g, int bottom, float phase)
{
    for (int x = 0; x < SCREEN_W; x++) {
        float t = float(x) / SCREEN_W;
        int edge = bottom + int(10 * sinf(t * 2 * PI * 1.5f + phase) + 5 * sinf(t * 2 * PI * 3.7f + 2 * phase));
        g.drawFastVLine(x, 0, edge, INK);
    }
}

// Stars where the ripples have faded out, and a crescent moon top left
void draw_stars(GFXcanvas1 &g, int bottom, Rng &rng)
{
    for (int i = 0; i < 140; i++) {
        int x = rng.next() % SCREEN_W, y = rng.next() % (bottom - 30);
        float dx = x - BADGE_X, dy = y - BADGE_Y;
        if (dx * dx + dy * dy < 250 * 250) continue;
        uint32_t kind = rng.next() % 10;
        if (kind < 6) {
            g.drawPixel(x, y, PAPER);
        } else if (kind < 9) {
            g.fillRect(x, y, 2, 2, PAPER);
        } else {  // a twinkle
            g.drawFastHLine(x - 4, y, 9, PAPER);
            g.drawFastVLine(x, y - 4, 9, PAPER);
            g.fillRect(x - 1, y - 1, 3, 3, PAPER);
        }
    }
    const int mx = 62, my = 64, mr = 24;
    g.fillCircle(mx, my, mr + 10, INK);
    g.fillCircle(mx, my, mr, PAPER);
    g.fillCircle(mx + 11, my - 7, mr - 2, INK);
}

// Concentric ripples drawn as a halftone: rings of dots that swell at the wave crests,
// wobble a little around the circle and fade out towards the screen's edges
void draw_ripples(GFXcanvas1 &g, float phase, int bottom)
{
    const float spacing = 13;           // between two rings of dots
    const float wave = 3.6f;            // rings per ripple
    const float inner = BADGE_R + 32;   // the moat around the badge
    const float outer = 400;            // the ripples are gone by here
    int ring = 0;
    for (float d = inner; d < outer; d += spacing, ring++) {
        float fade = 1.0f - (d - inner) / (outer - inner);
        float crest = 0.5f + 0.5f * cosf(ring / wave * 2 * PI - phase);
        int n = int(2 * PI * d / 11);
        for (int i = 0; i < n; i++) {
            float a = 2 * PI * i / n + ring * 0.21f;
            float wobble = 0.8f + 0.2f * sinf(3 * a + phase + d / 60);
            float r = 6.2f * fade * (0.18f + 0.82f * crest * crest) * wobble;
            int x = BADGE_X + int(d * cosf(a)), y = BADGE_Y + int(d * sinf(a));
            if (y > bottom - 40) r *= max(0.0f, (bottom - y) / 40.0f);   // fade into the text below
            if (r < 0.7f || x < -4 || x > SCREEN_W + 4 || y < -4) continue;
            if (r < 1.3f) g.drawPixel(x, y, PAPER);
            else g.fillCircle(x, y, int(r + 0.5f) - 1, PAPER);
        }
    }
}

// A mirrored waveform across the screen, louder in the middle like a spoken phrase
void draw_waveform(GFXcanvas1 &g, int cy, int max_h, Rng &rng)
{
    const int bar_w = 4, gap = 3;
    int n = (SCREEN_W - 2 * MARGIN + gap) / (bar_w + gap);
    int x = (SCREEN_W - (n * (bar_w + gap) - gap)) / 2;
    float f1 = 0.18f + 0.1f * rng.unit(), f2 = 0.45f + 0.2f * rng.unit(), p = rng.unit() * 6.28f;
    float level = 0;
    for (int i = 0; i < n; i++) {
        float t = float(i) / (n - 1);
        float envelope = sinf(t * PI);
        envelope = 0.12f + 0.88f * envelope * envelope;
        float voice = 0.55f + 0.25f * sinf(i * f1 + p) + 0.2f * sinf(i * f2 + 2 * p);
        level = 0.6f * level + 0.4f * (voice * (0.55f + 0.45f * rng.unit()));
        int h = max(bar_w, int(level * envelope * max_h * 1.6f));
        h = min(h, max_h);
        g.fillRoundRect(x, cy - h / 2, bar_w, h, bar_w / 2, INK);
        x += bar_w + gap;
    }
}

// Battery outline with its charge, 30 × 14
void draw_battery(GFXcanvas1 &g, int x, int y, int percent)
{
    g.drawRoundRect(x, y, 28, 14, 3, INK);
    g.fillRect(x + 28, y + 4, 3, 6, INK);
    int w = constrain(percent, 0, 100) * 22 / 100;
    if (w > 0) g.fillRect(x + 3, y + 3, w, 8, INK);
}

}  // namespace

class SleepScreen : public Screen {
public:
    void draw() override
    {
        GFXcanvas1 &g = gfx();
        time_t now = time(nullptr);
        Rng rng(uint32_t(now / 60));

        float phase = rng.unit() * 2 * PI;
        draw_sky(g, SKY_BOTTOM, phase);
        draw_ripples(g, phase, SKY_BOTTOM - 12);
        draw_stars(g, SKY_BOTTOM, rng);
        draw_badge(g);
        draw_zzz(g);

        // Wordmark and state
        int y = SKY_BOTTOM + 70;
        draw_text_centered(y, "knowpod", FONT_TITLE);
        y += 44;
        String state = T("Sleeping");
        if (clock_valid()) {
            tm t;
            localtime_r(&now, &t);
            state = TF("Sleeping since %1", format_time("%a %H:%M", t));
        }
        draw_text_centered(y, state.c_str(), FONT_BODY);

        draw_waveform(g, 672, 64, rng);

        // Battery and uploads, on one line
        String info;
        PowerStatus ps = power_status();
        int pending = worker_pending_uploads();
        if (pending) info = TN(pending, "%1 recording waiting for upload", "%1 recordings waiting for upload");
        int line_y = 740;
        if (ps.battery_percent >= 0) {
            String pct = String(ps.battery_percent) + "%";
            int w = 31 + 8 + text_width(pct.c_str(), FONT_SMALL);
            int sep = info.isEmpty() ? 0 : 26 + text_width(info.c_str(), FONT_SMALL);
            int x = (SCREEN_W - w - sep) / 2;
            draw_battery(g, x, line_y - 13, ps.battery_percent);
            x = draw_text(x + 39, line_y, pct.c_str(), FONT_SMALL);
            if (sep) {
                g.fillCircle(x + 13, line_y - 6, 2, INK);
                draw_text(x + 26, line_y, info.c_str(), FONT_SMALL);
            }
        } else if (!info.isEmpty()) {
            draw_text_centered(line_y, info.c_str(), FONT_SMALL);
        }
    }

    void on_button(const ButtonEvent &) override {}
    bool status_bar() override { return false; }
#ifdef HAS_ROCKER
    const char *hint() override { return "Press PWR or rocker to wake"; }
#elif defined(HAS_3KEYS)
    const char *hint() override { return "Press the AI button to wake"; }
#else
    const char *hint() override { return "Press PWR to wake"; }
#endif

private:
    // Three growing Z drifting up from the badge, each on a white patch
    void draw_zzz(GFXcanvas1 &g)
    {
        struct Z { int x, y; Font font; };
        static const Z zs[] = {
            {BADGE_X + 96, BADGE_Y - 92, FONT_BODY},
            {BADGE_X + 124, BADGE_Y - 136, FONT_MEDIUM},
            {BADGE_X + 160, BADGE_Y - 190, FONT_TITLE},
        };
        for (const Z &z : zs) {
            int w = text_width("Z", z.font), a = font_ascent(z.font);
            g.fillRoundRect(z.x - 8, z.y - a - 8, w + 16, a + 16, 8, INK);
            draw_text(z.x, z.y, "Z", z.font, PAPER);
        }
    }
};

#else  // 1.54": too small for the show

class SleepScreen : public Screen {
public:
    void draw() override
    {
        draw_logo(SCREEN_W / 2, SCREEN_H / 2 - 20, 22);
        draw_text_centered(SCREEN_H / 2 + 14, T("Sleeping"), FONT_SMALL);
    }
    void on_button(const ButtonEvent &) override {}
    bool status_bar() override { return false; }
    const char *hint() override { return "Press PWR to wake"; }
};

#endif

Screen *make_sleep()
{
    return new SleepScreen();
}
