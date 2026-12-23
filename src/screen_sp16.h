// The SP-16 edition's page (org.sixteen.screen/2, and /1 for older hosts): a 780 x 285 canvas, drawn on the host's
// main thread. Built only with MOONBASS_SP16; the MPC build never includes it.
//
//   +----------------------------+  +------+------+------------+-------+-------+--------+--------+
//   | MOONBASS            [PLAY] |  | KICK | TONE | METAL+KEYS | LFO 1 | LFO 2 | CV 1-2 | CV 3-4 | ENV |  the remote pages
//   +----------------------------+  +--------------+--------------+--------------+
//   |                            |  | TUNE         | PITCH        | DECAY        |  the page's six encoders,
//   |  the globe: the MPC page's |  | +2.00 oct    | 50.0 Hz      | 373 ms       |  one card each: drag to set,
//   |  moon and shockwave, each  |  +--------------+--------------+--------------+  tap a choice to step it
//   |  pixel drawn 2 x 2. Tap it |  | HARMONICS    | PULSE        | NOISE        |
//   |  (or PLAY, or push the     |  +--------------+--------------+--------------+
//   |  selector) to hear the kick|  | PITCH  0-100 ms     | AMP  0-400 ms       |  the patch's envelopes
//   +----------------------------+  +---------------------+---------------------+
//
// Every panel is painted whole when what it shows changed and reported as one rectangle, so a partial render lands on
// the same pixels as a whole one. The globe is drawn at the MPC page's own size and compared with what is on screen:
// only the box around its changed pixels is written (doubled) and reported. Poses come from the hits' ages alone
// (hdui::Shockwave), so a frame at a given time is the same whatever the frame rate.
#pragma once

#include "screen.h"
#include "ui/sp16_font.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

namespace moonbass::sp16
{
using hdui::Ink;
constexpr int width = SIXTEEN_SCREEN_DEFAULT_WIDTH, height = SIXTEEN_SCREEN_DEFAULT_HEIGHT;

// The MPC page's inks, and three more for the cards.
namespace ink
{
constexpr Ink base = hdui::background, card = inks::panel, edge = 0xff3a2e4a, rule = 0xff69536e;
constexpr Ink orange = inks::orange, lilac = inks::lilac, paper = inks::paper, muted = inks::muted;
constexpr Ink grid = inks::grid, bar = 0xff49364f, label = 0xffd9cce5;
} // namespace ink

enum Size { small = 0, medium = 1, large = 2 }; // the baked Barlow sizes: 13, 16 and 22 pixels

struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;
    bool contains (int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    bool empty() const { return w <= 0 || h <= 0; }
    Rect clip (int cw, int ch) const
    {
        const int l = std::max (x, 0), t = std::max (y, 0), r = std::min (x + w, cw), b = std::min (y + h, ch);
        return { l, t, std::max (0, r - l), std::max (0, b - t) };
    }
};

// `b` over `a` by `weight` of 256.
inline Ink blendInk (Ink a, Ink b, unsigned weight)
{
    Ink out = 0xff000000u;
    for (int shift = 0; shift < 24; shift += 8)
    {
        const int x = (int) ((a >> shift) & 255u), y = (int) ((b >> shift) & 255u);
        out |= (Ink) ((x * 256 + (y - x) * (int) weight + 128) >> 8) << shift;
    }
    return out;
}

// Drawing into the host's surface, clipped to one panel's rectangle (itself inside the canvas): nothing a panel draws
// can land outside the rectangle it reports.
struct Canvas
{
    Ink* px;
    int stride;
    Rect clip;

    bool inside (int x, int y) const { return x >= clip.x && y >= clip.y && x < clip.x + clip.w && y < clip.y + clip.h; }
    void put (int x, int y, Ink c) const
    {
        if (inside (x, y)) px[y * stride + x] = c;
    }
    void blend (int x, int y, Ink c, unsigned weight) const
    {
        if (inside (x, y))
        {
            Ink& d = px[y * stride + x];
            d = weight >= 256 ? c : blendInk (d, c, weight);
        }
    }
    void box (int x, int y, int w, int h, Ink c) const
    {
        const int l = std::max (x, clip.x), r = std::min (x + w, clip.x + clip.w);
        const int t = std::max (y, clip.y), b = std::min (y + h, clip.y + clip.h);
        for (int row = t; row < b; ++row)
            for (int col = l; col < r; ++col)
                px[row * stride + col] = c;
    }
    // A box with antialiased round corners.
    void rounded (int x, int y, int w, int h, int radius, Ink c) const
    {
        const int r = std::min ({ radius, w / 2, h / 2 });
        box (x, y + r, w, h - 2 * r, c);
        for (int j = 0; j < r; ++j)
        {
            const float dy = (float) (r - j) - 0.5f;
            const float edge = (float) r - std::sqrt ((float) (r * r) - dy * dy);
            const int inset = (int) std::ceil (edge);
            const auto coverage = (unsigned) (((float) inset - edge) * 256.0f);
            for (const int row : { y + j, y + h - 1 - j })
            {
                box (x + inset, row, w - 2 * inset, 1, c);
                blend (x + inset - 1, row, c, coverage);
                blend (x + w - inset, row, c, coverage);
            }
        }
    }
    // A round-ended stroke, antialiased.
    void line (float ax, float ay, float bx, float by, float thick, Ink c) const
    {
        const float dx = bx - ax, dy = by - ay, length2 = dx * dx + dy * dy;
        const float outer = (thick + 1.0f) * 0.5f, inner = std::max (0.0f, outer - 1.0f);
        const int left = (int) std::floor (std::min (ax, bx) - outer), right = (int) std::ceil (std::max (ax, bx) + outer);
        const int top = (int) std::floor (std::min (ay, by) - outer), bottom = (int) std::ceil (std::max (ay, by) + outer);
        for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x)
            {
                const float t = length2 > 0.0f ? std::clamp (((float) x - ax) * dx / length2 + ((float) y - ay) * dy / length2, 0.0f, 1.0f) : 0.0f;
                const float ex = (float) x - (ax + t * dx), ey = (float) y - (ay + t * dy), d2 = ex * ex + ey * ey;
                if (d2 < outer * outer)
                    blend (x, y, c, d2 <= inner * inner ? 256u : (unsigned) ((outer - std::sqrt (d2)) * 256.0f));
            }
    }

    static const font::Glyph& glyph (char ch, Size size)
    {
        const unsigned code = (unsigned char) ch;
        return font::glyphs[size][(code >= 32 && code < 127 ? code : '?') - 32];
    }
    static int measure (const char* s, Size size)
    {
        int w = 0;
        while (*s) w += glyph (*s++, size).advance;
        return w;
    }
    // Text with its cap height's top at y.
    int text (int x, int y, const char* s, Ink c, Size size) const
    {
        for (; *s; ++s)
        {
            const auto& g = glyph (*s, size);
            const uint8_t* mask = font::masks + g.offset;
            for (int j = 0; j < g.h; ++j)
                for (int i = 0; i < g.w; ++i)
                {
                    const int k = j * g.w + i;
                    const unsigned a = (k & 1) ? mask[k / 2] & 15u : mask[k / 2] >> 4;
                    if (a) blend (x + g.x + i, y + g.y + j, c, a == 15 ? 256u : a * 17u);
                }
            x += g.advance;
        }
        return x;
    }
    void right (int end, int y, const char* s, Ink c, Size size) const { text (end - measure (s, size), y, s, c, size); }
    void center (int x, int y, int w, const char* s, Ink c, Size size) const { text (x + (w - measure (s, size)) / 2, y, s, c, size); }

    // The MPC page's art (4-bit palette indices, two pixels a byte, `stride` pixels a row) at its own size.
    void sprite (const uint8_t* data, int stride, int srcX, int w, int h, int x, int y) const
    {
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i)
            {
                const int sx = srcX + i;
                const int colour = (data[j * (stride / 2) + sx / 2] >> ((sx & 1) ? 0 : 4)) & 15;
                if (colour) put (x + i, y + j, art::palette[colour]);
            }
    }
};

// The moon at destW x destH into a raster the globe's size, from its runs (the MPC page's Screen::moon, which is
// private to that page: the same pixels for the same arguments).
inline void moonInto (const hdui::Raster& r, int x, int y, int destW, int destH, const Ink* palette)
{
    constexpr int w = MoonRuns::w, h = MoonRuns::h, widest = 256;
    const int firstI = std::max (0, -x), endI = std::min (destW, r.w - x);
    if (firstI >= endI || destW > widest || destW <= 0) return;
    uint8_t source[widest];
    for (int i = firstI, column = firstI * w / destW, rest = firstI * w % destW; i < endI; ++i)
    {
        source[i] = (uint8_t) column;
        for (rest += w; rest >= destW; rest -= destW) ++column;
    }
    for (int j = std::max (0, -y); j < destH && y + j < r.h; ++j)
    {
        const int sy = j * h / destH;
        const uint8_t* row = moonPixels.at[sy];
        Ink* out = r.px + (y + j) * r.w + x;
        for (int k = 0; k < moonRuns.count[sy]; ++k)
        {
            const int a = std::max (firstI, (moonRuns.from[sy][k] * destW + w - 1) / w);
            const int b = std::min (endI - 1, ((moonRuns.to[sy][k] + 1) * destW + w - 1) / w - 1);
            for (int i = a; i <= b; ++i) out[i] = palette[row[destW == w ? i : source[i]]];
        }
    }
}

// The remote-controls pages: the encoders' six slots each (slots 7 and 8 empty), the tabs on the page. Every parameter
// but Play is on one; Play (a momentary trigger, SPEC 6.6) is the selector's push, the PLAY button and the moon.
struct RemotePage
{
    const char* name; // the host's page name
    const char* tab;  // the page's tab
    uint32_t ids[6];
};
constexpr uint32_t none = CLAP_INVALID_ID;
inline constexpr RemotePage remotePages[] = {
    { "Kick", "KICK", { ParamId::tune, ParamId::pitch, ParamId::decay, ParamId::harmonics, ParamId::pulse, ParamId::noise } },
    { "Tone", "TONE", { ParamId::attack, ParamId::eq, ParamId::volume, ParamId::gateTime, ParamId::compression, none } },
    { "Metal + Keys", "METAL+KEYS", { ParamId::metalNoise1, ParamId::metalNoise2, ParamId::noise2Mask, ParamId::splitMode, ParamId::pitchMode, ParamId::dynamics } },
    { "LFO 1", "LFO 1", { ParamId::lfo1Wave, ParamId::lfo1Speed, ParamId::lfo1Int, ParamId::lfo1Dest, ParamId::lfo1Mode, ParamId::lfo1Clock } },
    { "LFO 2", "LFO 2", { ParamId::lfo2Wave, ParamId::lfo2Speed, ParamId::lfo2Int, ParamId::lfo2Dest, ParamId::lfo2Mode, ParamId::lfo2Clock } },
    { "CV 1-2", "CV 1-2", { ParamId::cv1Dest, ParamId::cv1Amt, ParamId::cv1In, ParamId::cv2Dest, ParamId::cv2Amt, ParamId::cv2In } },
    { "CV 3-4", "CV 3-4", { ParamId::cv3Dest, ParamId::cv3Amt, ParamId::cv3In, ParamId::cv4Dest, ParamId::cv4Amt, ParamId::cv4In } },
    { "Envelope", "ENV", { ParamId::sweep, ParamId::pitchHold, ParamId::ampHold, none, none, none } },
};
constexpr uint32_t remotePageCount = sizeof (remotePages) / sizeof (remotePages[0]);

class Page
{
public:
    // The panels, in canvas pixels.
    static constexpr Rect header { 0, 0, 328, 41 }, play { 242, 6, 80, 30 }, globe { 0, 41, 328, 244 };
    static constexpr Rect tabBar { 336, 4, 444, 32 }, pitchGraph { 336, 212, 219, 73 }, ampGraph { 561, 212, 219, 73 };
    static Rect cardRect (int k) { return { 336 + (k % 3) * 150, 44 + (k / 3) * 84, 144, 78 }; }
    static constexpr int globeW = 164, globeH = 122; // the globe as the MPC page draws it; shown 2 x 2
    static constexpr int dragSlop = 12; // pixels a finger moves before a touch on a card becomes a drag
    static constexpr int tapSlop = 25;  // the same on a choice, which a tap steps: the panel drifts that far under a tap

    // What a touch, the selector or a close asks of the plug-in. Rows are parameter rows (params.h).
    struct Input
    {
        int begin = -1;               // a drag on this row starts: its gesture begins
        int row = -1;                 // this row takes `value` (inside the drag's gesture, or an edit of its own)
        float value = 0.0f;
        int end = -1;                 // the drag on this row is over: its gesture ends
        bool press = false;           // play the kick
        bool pageChosen = false;      // a tab tapped (the shown one too) or turned to: the encoders are asked to follow
    };

    Page()
    {
        int total = 0;
        for (uint32_t i = 0; i < remotePageCount; ++i) total += Canvas::measure (remotePages[i].tab, medium);
        const int gap = 4, spare = tabBar.w - total - gap * ((int) remotePageCount - 1);
        for (int i = 0, x = tabBar.x; i < (int) remotePageCount; ++i)
        {
            const int w = Canvas::measure (remotePages[i].tab, medium) + spare / (int) remotePageCount + (i < spare % (int) remotePageCount ? 1 : 0);
            tabs[i] = { x, tabBar.y, w, tabBar.h };
            x += w + gap;
        }
    }

    // --- Lifecycle, pages ---------------------------------------------------------------------------------------
    // Opened: the next render paints everything; hits from before are counted, not shown. False when the page's
    // buffers could not be had (the page then draws nothing).
    bool open()
    {
        if (! globeNow)
        {
            globeNow.reset (new (std::nothrow) Ink[globeW * globeH]);
            globeShown.reset (new (std::nothrow) Ink[globeW * globeH]);
            if (! globeNow || ! globeShown) { globeNow.reset(); globeShown.reset(); return false; }
        }
        isOpen = true, synced = false, painted = false;
        return true;
    }
    // Closed (or a load took over): a drag in progress ends.
    Input close()
    {
        Input in;
        if (dragging) in.end = touchRow;
        touching = Touching::nothing, dragging = false, touchRow = -1;
        isOpen = false;
        return in;
    }
    Input cancelDrag()
    {
        Input in;
        if (dragging) in.end = touchRow;
        if (touching == Touching::card) touching = Touching::nothing;
        dragging = false, touchRow = -1;
        return in;
    }
    bool opened() const { return isOpen; }
    uint32_t pageId() const { return (uint32_t) tab; }
    int dragRow() const { return dragging ? touchRow : -1; }
    // Something is moving: the next frames differ (a hit's flash, squash or shockwave), or a hit waits to be shown.
    bool animating (uint32_t hits) const { return isOpen && (moving || (synced && hits != seenHits)); }

    void knobs (uint32_t ids[6], char* tabName, size_t size) const
    {
        for (int k = 0; k < 6; ++k) ids[k] = remotePages[tab].ids[k];
        std::snprintf (tabName, size, "%s", remotePages[tab].name);
    }
    static bool remotePage (uint32_t index, clap_remote_controls_page_t* out)
    {
        if (index >= remotePageCount || out == nullptr) return false;
        *out = {};
        std::snprintf (out->section_name, sizeof (out->section_name), "MoonBass");
        out->page_id = index;
        std::snprintf (out->page_name, sizeof (out->page_name), "%s", remotePages[index].name);
        for (int k = 0; k < CLAP_REMOTE_CONTROLS_COUNT; ++k) out->param_ids[k] = k < 6 ? remotePages[index].ids[k] : CLAP_INVALID_ID;
        out->is_for_preset = false;
        return true;
    }

    // --- Input ----------------------------------------------------------------------------------------------------
    // The selector: turned, the tab before or after (the encoders follow); pushed, the kick.
    Input turn (int delta)
    {
        Input in;
        const int next = std::clamp (tab + std::clamp (delta, -(int) remotePageCount, (int) remotePageCount), 0, (int) remotePageCount - 1);
        in.pageChosen = next != tab;
        tab = next;
        return in;
    }
    Input push()
    {
        Input in;
        in.press = true;
        return in;
    }

    // A touch (phase 0 down, 1 move, 2 up). `values` are the parameters by row, as the plug-in holds them.
    // Returns whether the touch was used.
    bool touch (int phase, int x, int y, const std::atomic<float>* values, Input& in)
    {
        if (phase == SIXTEEN_TOUCH_DOWN)
        {
            if (dragging) in.end = touchRow; // a down with no up before it: the old drag is over
            touching = Touching::nothing, dragging = false, touchRow = -1;
            for (int i = 0; i < (int) remotePageCount; ++i)
                if (tabs[i].contains (x, y))
                {
                    in.pageChosen = true; // whatever page the encoders were on
                    tab = i;
                    touching = Touching::other;
                    return true;
                }
            if (play.contains (x, y) || globe.contains (x, y))
            {
                in.press = true; // at once, where the finger lands: a drum answers the touch, not its lift
                touching = Touching::other;
                return true;
            }
            for (int k = 0; k < 6; ++k)
            {
                const int row = paramIndex (remotePages[tab].ids[k]);
                if (row >= 0 && cardRect (k).contains (x, y))
                {
                    touching = Touching::card, touchRow = row, downX = x, downY = y, axis = 0;
                    startValue = dragValue = values[row].load (std::memory_order_relaxed);
                    return true;
                }
            }
            return false;
        }
        if (touching == Touching::nothing) return false;
        if (touching == Touching::other)
        {
            if (phase == SIXTEEN_TOUCH_UP) touching = Touching::nothing;
            return true;
        }
        // A card: the first movement past the slop picks the axis (right or up raises the value); the drag keeps
        // its parameter until the finger lifts, wherever it goes.
        const Param& p = paramTable[touchRow];
        const int dx = x - downX, dy = downY - y, slop = p.kind == Kind::choice ? tapSlop : dragSlop;
        if (axis == 0 && std::max (std::abs (dx), std::abs (dy)) > slop)
        {
            axis = std::abs (dx) > std::abs (dy) ? 1 : 2;
            dragging = true;
            in.begin = touchRow;
        }
        if (dragging)
        {
            const int along = axis == 1 ? dx : dy;
            // Past the slop only, so the drag starts without a jump, and a finger back within the slop of where it
            // went down gives the value the drag started from.
            const int travel = along > slop ? along - slop : along < -slop ? along + slop : 0;
            const float v = dragged (p, startValue, travel);
            if (v != dragValue) dragValue = v, in.row = touchRow, in.value = v;
        }
        if (phase == SIXTEEN_TOUCH_UP)
        {
            if (dragging)
                in.end = touchRow;
            else if (p.kind == Kind::choice)
            {
                // A tap on a choice: the next one, round to the first after the last.
                const float cur = values[touchRow].load (std::memory_order_relaxed);
                const float v = cur + 1.0f > p.max ? p.min : cur + 1.0f;
                in.row = touchRow, in.value = clampParam (p, v);
            }
            touching = Touching::nothing, dragging = false, touchRow = -1;
        }
        return true;
    }

    // The value a drag `travel` pixels long (past the slop) gives, from `start`: a continuous parameter's range over 160
    // pixels; a stepped one a step each 12 pixels, or (more than 16 steps) its range over 160 pixels, whole steps.
    static float dragged (const Param& p, float start, int travel)
    {
        const float range = p.max - p.min;
        float v;
        if (p.kind == Kind::continuous)
            v = start + (float) travel * range / 160.0f;
        else if (range <= 16.0f)
            v = start + (float) (travel / 12);
        else
            v = start + std::trunc ((float) travel * range / 160.0f);
        return clampParam (p, v);
    }

    // --- Render ---------------------------------------------------------------------------------------------------
    // Paints what changed (everything when `force`) into a `w` x `h` canvas, and lists the rectangles painted in
    // `dirty` (at most `maxDirty`: more, and one rectangle around them all). Returns how many. `level` is the newest
    // hit's strength (1 a full hit, up to 2 with Accent; 0 one that makes no sound, which draws nothing).
    uint32_t render (Ink* px, int w, int h, int stride, uint32_t nowMs, bool force, const std::atomic<float>* values,
                     uint32_t hits, float level, sixteen_screen_rect_t* dirty, uint32_t maxDirty)
    {
        if (! isOpen || ! globeNow || px == nullptr || dirty == nullptr || maxDirty == 0 || w <= 0 || h <= 0 || stride < w)
            return 0;
        // The host's clock, extended past its 32 bits' wrap; a clock that goes back holds still.
        if (! clockSet) clockSet = true, lastNow = nowMs;
        const int32_t step = (int32_t) (nowMs - lastNow);
        clock += (uint64_t) std::max (step, 0);
        lastNow = nowMs;
        const uint64_t now = clock;

        force |= ! painted || w != canvasW || h != canvasH;
        canvasW = w, canvasH = h;
        bool graphsChanged = false;
        bool cardChanged[6] = {};
        for (uint32_t row = 0; row < paramCount; ++row)
        {
            const float v = values[row].load (std::memory_order_relaxed);
            const uint32_t id = paramTable[row].id;
            if (shown[id] == v) continue;
            shown[id] = v;
            const bool cv = id >= ParamId::cv1Dest && id <= ParamId::cv4In;
            graphsChanged |= cv || id == ParamId::sweep || id == ParamId::pitchHold || id == ParamId::ampHold || id == ParamId::pitch || id == ParamId::tune || id == ParamId::gateTime || id == ParamId::decay || id == ParamId::compression;
            for (int k = 0; k < 6; ++k) cardChanged[k] |= remotePages[tab].ids[k] == id;
        }

        // A hit while the page was away (or before its first render) is counted, not shown.
        if (! synced)
            seenHits = hits, synced = true;
        else if (seenHits != hits)
        {
            seenHits = hits;
            level = level >= 0.0f ? std::min (level, 2.0f) : (level < 0.0f ? 0.0f : 1.0f); // not a number: a full hit
            if (level > 0.0f)
            {
                hitAt = now;
                kick = std::clamp ((int) std::lround (6.0f * level), 2, 7);
                soft = level < 0.45f;
                shock.strike (now, level, shockMs(), hits);
            }
        }
        const uint64_t age = now - hitAt;
        const bool struck = kick > 0 && now >= hitAt;
        const int pulse = struck && age < 30u * (uint64_t) kick ? kick - (int) (age / 30) : 0;
        const Ink* palette = struck && age < 50 && ! soft ? hot.data() : (struck && age < 110 ? warm.data() : art::palette);
        const bool lit = struck && age < 110;
        const bool live = pulse != 0 || palette != art::palette || shock.live (now);

        sixteen_screen_rect_t list[16];
        uint32_t count = 0;
        auto add = [&] (Rect r) {
            r = r.clip (w, h);
            if (r.empty()) return;
            if (count < 16) list[count++] = { (int16_t) r.x, (int16_t) r.y, (uint16_t) r.w, (uint16_t) r.h };
        };
        auto canvas = [&] (Rect r) { return Canvas { px, stride, r.clip (w, h) }; };

        if (force)
        {
            canvas ({ 0, 0, w, h }).box (0, 0, w, h, ink::base);
            add ({ 0, 0, w, h });
        }
        if (force || lit != shownLit)
        {
            drawHeader (canvas (header), lit);
            if (! force) add (header);
        }
        if (force || tab != shownTab)
        {
            drawTabs (canvas (tabBar));
            if (! force) add (tabBar);
        }
        const int drag = dragRow();
        for (int k = 0; k < 6; ++k)
        {
            const int row = paramIndex (remotePages[tab].ids[k]);
            const bool highlight = row >= 0 && row == drag;
            if (force || tab != shownTab || cardChanged[k] || highlight != shownHighlight[k])
            {
                drawCard (canvas (cardRect (k)), k, row);
                if (! force) add (cardRect (k));
            }
            shownHighlight[k] = highlight;
        }
        if (force || graphsChanged)
        {
            drawEnvelope (canvas (pitchGraph), pitchGraph, true);
            drawEnvelope (canvas (ampGraph), ampGraph, false);
            if (! force) add (pitchGraph), add (ampGraph);
        }
        // The globe: every frame while it moves, and once more as it comes to rest.
        if (force || live || moving)
        {
            const hdui::Raster r { globeNow.get(), globeW, globeH };
            drawGlobe (r, now, pulse, palette);
            int x0 = globeW, y0 = globeH, x1 = -1, y1 = -1;
            if (force)
                x0 = 0, y0 = 0, x1 = globeW - 1, y1 = globeH - 1;
            else
                for (int y = 0; y < globeH; ++y)
                {
                    const Ink* a = globeNow.get() + y * globeW;
                    const Ink* b = globeShown.get() + y * globeW;
                    int l = 0, rgt = globeW - 1;
                    while (l < globeW && a[l] == b[l]) ++l;
                    if (l == globeW) continue;
                    while (a[rgt] == b[rgt]) --rgt;
                    x0 = std::min (x0, l), x1 = std::max (x1, rgt), y0 = std::min (y0, y), y1 = std::max (y1, y);
                }
            if (x1 >= 0)
            {
                const Rect changed { globe.x + 2 * x0, globe.y + 2 * y0, 2 * (x1 - x0 + 1), 2 * (y1 - y0 + 1) };
                const Canvas c = canvas (changed);
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                    {
                        const Ink v = globeNow[y * globeW + x];
                        globeShown[y * globeW + x] = v;
                        c.put (globe.x + 2 * x, globe.y + 2 * y, v), c.put (globe.x + 2 * x + 1, globe.y + 2 * y, v);
                        c.put (globe.x + 2 * x, globe.y + 2 * y + 1, v), c.put (globe.x + 2 * x + 1, globe.y + 2 * y + 1, v);
                    }
                if (! force) add (changed);
            }
        }
        moving = live;
        shownLit = lit, shownTab = tab, painted = true;

        if (count <= maxDirty)
        {
            std::copy (list, list + count, dirty);
            return count;
        }
        int l = w, t = h, r = 0, b = 0; // more than the host takes: one rectangle around them all
        for (uint32_t i = 0; i < count; ++i)
            l = std::min (l, (int) list[i].x), t = std::min (t, (int) list[i].y),
            r = std::max (r, list[i].x + list[i].width), b = std::max (b, list[i].y + list[i].height);
        dirty[0] = { (int16_t) l, (int16_t) t, (uint16_t) (r - l), (uint16_t) (b - t) };
        return 1;
    }

private:
    enum class Touching { nothing, card, other };
    Rect tabs[remotePageCount];
    int tab = 0, shownTab = -1;
    bool isOpen = false, synced = false, painted = false, moving = false, shownLit = false;
    bool shownHighlight[6] {};
    int canvasW = 0, canvasH = 0;
    float shown[ParamId::count] {};
    // The touch.
    Touching touching = Touching::nothing;
    bool dragging = false;
    int touchRow = -1, downX = 0, downY = 0, axis = 0;
    float startValue = 0.0f, dragValue = 0.0f;
    // The hit display.
    bool clockSet = false;
    uint32_t lastNow = 0, seenHits = 0;
    uint64_t clock = 0, hitAt = 0;
    int kick = 0;
    bool soft = false;
    hdui::Shockwave shock { inks::shockInks };
    static constexpr std::array<Ink, 16> hot = inks::flash (2), warm = inks::flash (1);
    std::unique_ptr<Ink[]> globeNow, globeShown; // 78 KB each, had at the first open

    float withCv (uint32_t id, int dest) const { return std::clamp (shown[id] + cvSum (shown, dest), 0.0f, 1.0f); }
    // How long a hit's shock rings (the MPC page's): longer for a longer Decay, within 240-560 ms.
    float shockMs() const
    {
        const float decayMs = 1000.0f * decaySeconds (withCv (ParamId::decay, CvDest::decay));
        return std::clamp (200.0f + 0.3f * decayMs, 240.0f, 560.0f);
    }

    void drawGlobe (const hdui::Raster& r, uint64_t now, int pulse, const Ink* palette) const
    {
        std::fill (r.px, r.px + r.w * r.h, hdui::background);
        shock.under (r, now);
        for (int y = 5; y < 115; ++y)
            for (int x = 6; x < 159; x += 15) r.px[y * r.w + x] = inks::globeGrid;
        for (int y = 7; y < 115; y += 15) r.box (5, y, 154, 1, inks::globeGrid);
        shock.behind (r, now);
        moonInto (r, 5 - pulse, 2 + pulse, 156 + 2 * pulse, 118 - 2 * pulse, palette); // a struck shell widens and flattens
        shock.front (r, now);
    }

    static void drawHeader (const Canvas& c, bool lit)
    {
        c.box (header.x, header.y, header.w, header.h, ink::base);
        c.sprite (art::logo, 232, 0, 232, 40, 0, 0);
        c.rounded (play.x, play.y, play.w, play.h, 6, lit ? ink::orange : ink::card);
        const Ink fg = lit ? ink::base : ink::paper;
        const int tx = play.x + 16, ty = play.y + 9;
        for (int j = 0; j < 12; ++j) // a play mark: a triangle 12 pixels tall
            c.box (tx, ty + j, (j < 6 ? j : 11 - j) + 1, 1, fg);
        c.text (play.x + 32, play.y + 9, "PLAY", fg, medium);
    }

    void drawTabs (const Canvas& c) const
    {
        c.box (tabBar.x, tabBar.y, tabBar.w, tabBar.h, ink::base);
        for (int i = 0; i < (int) remotePageCount; ++i)
        {
            const Rect& t = tabs[i];
            const bool on = i == tab;
            c.rounded (t.x, t.y, t.w, t.h, 6, on ? ink::lilac : ink::card);
            c.center (t.x, t.y + 9, t.w, remotePages[i].tab, on ? ink::base : ink::muted, medium);
        }
    }

    static void upper (const char* s, char (&out)[32])
    {
        int n = 0;
        while (*s && n < 31) out[n++] = (char) std::toupper ((unsigned char) *s++);
        out[n] = 0;
    }

    // A value as the MPC page shows it: a number in the art's digits, its unit after it; any other text in Barlow.
    static void readout (const Canvas& c, int x, int y, int room, const char* text)
    {
        const char* glyphs = "+-.0123456789";
        const size_t n = std::strspn (text, glyphs);
        if (n == 0 || (text[n] && text[n] != ' '))
        {
            Size size = large;
            while (size > small && Canvas::measure (text, size) > room) size = (Size) (size - 1);
            c.text (x, y + (size == large ? 4 : 7), text, ink::paper, size);
            return;
        }
        for (size_t i = 0; i < n; ++i)
        {
            const int index = (int) (std::strchr (glyphs, text[i]) - glyphs);
            c.sprite (art::digits, 208, 16 * index, 16, 24, x, y);
            x += text[i] == '.' ? 6 : (text[i] == '-' ? 8 : 12);
        }
        if (text[n]) c.text (x + 4, y + 11, text + n + 1, ink::muted, small);
    }

    void drawCard (const Canvas& c, int k, int row) const
    {
        const Rect r = cardRect (k);
        c.box (r.x, r.y, r.w, r.h, ink::base);
        if (row < 0) // an empty slot: the encoder does nothing on this page
        {
            c.rounded (r.x, r.y, r.w, r.h, 8, ink::edge);
            c.rounded (r.x + 1, r.y + 1, r.w - 2, r.h - 2, 7, ink::base);
            return;
        }
        const bool highlight = row == dragRow();
        c.rounded (r.x, r.y, r.w, r.h, 8, highlight ? ink::lilac : ink::edge);
        c.rounded (r.x + (highlight ? 2 : 1), r.y + (highlight ? 2 : 1), r.w - (highlight ? 4 : 2), r.h - (highlight ? 4 : 2), highlight ? 6 : 7, ink::card);
        const Param& p = paramTable[row];
        char key[3] = { 'K', (char) ('1' + k), 0 };
        c.text (r.x + 10, r.y + 9, key, ink::muted, small);
        const char* name = p.name;
        if (std::strncmp (p.module, "LFO", 3) == 0 && std::strncmp (name, p.module, std::strlen (p.module)) == 0)
            name += std::strlen (p.module) + 1; // the tab names the LFO
        if (p.id == ParamId::metalNoise1) name = "Metal 1";
        if (p.id == ParamId::metalNoise2) name = "Metal 2";
        if (p.id == ParamId::noise2Mask) name = "Mask 2";
        char label[32], text[32];
        upper (name, label);
        c.text (r.x + 30, r.y + 9, label, ink::paper, small);
        const float v = shown[p.id];
        formatParam (p, v, text, sizeof (text));
        readout (c, r.x + 10, r.y + 26, r.w - 20, text);
        const float span = p.max - p.min;
        const int barW = r.w - 20, at = span > 0.0f ? (int) std::lround ((v - p.min) / span * (float) (barW - 1)) : 0;
        c.box (r.x + 10, r.y + r.h - 13, barW, 3, ink::bar);
        c.box (r.x + 10, r.y + r.h - 13, std::clamp (at + 1, 1, barW), 3, k % 3 == 2 ? ink::lilac : ink::orange);
    }

    // The patch's envelopes at its base pitch (the MPC page's graphs): the pitch's excursion above the resting note
    // and the level with the gate, extra hold and Compression. Each graph scales with its envelope.
    void drawEnvelope (const Canvas& c, const Rect& area, bool pitch) const
    {
        const Ink colour = pitch ? ink::orange : ink::lilac;
        const float tune = withCv (ParamId::tune, CvDest::tune) * tuneOctavesMax;
        const float hz = pitchHz (withCv (ParamId::pitch, CvDest::pitch));
        const float decayMs = 1000.0f * decaySeconds (withCv (ParamId::decay, CvDest::decay));
        const float gate = gateMs (shown[ParamId::gateTime]) + shown[ParamId::ampHold];
        const float sweep = shown[ParamId::sweep], hold = shown[ParamId::pitchHold];
        const float cut = 0.9f * withCv (ParamId::compression, CvDest::compression);
        const int span = pitch ? (hold + 4 * sweep <= 100 ? 100 : (hold + 4 * sweep <= 250 ? 250 : 500))
                               : (decayMs + gate <= 400 ? 400 : (decayMs + gate <= 1000 ? 1000 : (decayMs + gate <= 2100 ? 2100 : 2700)));
        const float rangeHz = std::max (150.0f, hz * (std::exp2 (tune) - 1.0f));

        c.box (area.x, area.y, area.w, area.h, ink::base);
        c.rounded (area.x, area.y, area.w, area.h, 8, ink::card);
        c.text (area.x + 10, area.y + 8, pitch ? "PITCH" : "AMP", colour, small);
        char label[20];
        std::snprintf (label, sizeof (label), "0-%d ms", span);
        c.right (area.x + area.w - 10, area.y + 8, label, ink::label, small);
        const int x0 = area.x + 10, y0 = area.y + 27, gw = area.w - 20, gh = area.h - 35;
        for (int k = 0; k <= 4; ++k) c.box (x0 + gw * k / 4, y0, 1, gh + 1, ink::grid);
        for (int k = 0; k <= 2; ++k) c.box (x0, y0 + gh * k / 2, gw + 1, 1, ink::grid);
        float px = 0.0f, py = 0.0f;
        for (int i = 0; i <= gw; i += 2)
        {
            const float ms = (float) (i * span) / (float) gw;
            float level;
            if (pitch)
                level = hz * (std::exp2 (tune * std::exp (-std::max (ms - hold, 0.0f) / sweep)) - 1.0f) / rangeHz;
            else
                level = std::max (0.0f, (std::exp (-6.90775528f * std::max (ms - gate, 0.0f) / decayMs) - cut) / (1.0f - cut));
            const float x = (float) (x0 + i), y = (float) (y0 + gh) - 1.0f - std::clamp (level, 0.0f, 1.0f) * (float) (gh - 2);
            if (i) c.line (px, py, x, y, 1.6f, colour);
            else c.rounded (x0 - 2, (int) std::lround (y) - 2, 5, 5, 2, colour);
            px = x, py = y;
        }
    }
};
} // namespace moonbass::sp16
