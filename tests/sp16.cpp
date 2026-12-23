// The SP-16 edition through its CLAP entry, driven as an SP-16 host drives it (no link to the plug-in's code): the
// remote-controls pages, the page's touch edits and their gestures, the selector, the timer, state, and the canvas
// (writes inside it only, dirty rectangles that cover every changed pixel, a partial render equal to a whole one).
// Captures of the page go to OUT_FOLDER as PNGs.
//   page-test PLUGIN.clap OUT_FOLDER
// The page's layout is part of what is tested: the six cards (the encoders' 1-3 over 4-6) at x 336 + 150 k, y 44 + 84 row
// (144 x 78), the globe at 0, 41 (328 x 244), PLAY at 242, 6 (80 x 30), the tabs across 336-779 at y 4-35.
#include "png.h"

#include <clap/clap.h>
#include <sixteen/screen.h>
#include <sixteen/screen-v1.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
int checks = 0, failures = 0;
#define CHECK(c) do { ++checks; if (! (c)) { ++failures; std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

const clap_plugin_factory* factory = nullptr;
std::string outFolder;
constexpr int W = 780, H = 285;

// --- The host -----------------------------------------------------------------------------------------------------
struct HostLog
{
    int redraws = 0, marks = 0, flushes = 0, processes = 0, timersLive = 0, suggestions = 0, rescans = 0;
    clap_id suggested = CLAP_INVALID_ID;
    uint32_t period = 0;
    bool offerTimer = true, offerScreen = true;
} hostLog;

const clap_host_remote_controls hostRemote { [] (const clap_host*) {}, [] (const clap_host*, clap_id page) { hostLog.suggested = page, ++hostLog.suggestions; } };
const clap_host_params hostParams { [] (const clap_host*, clap_param_rescan_flags) { ++hostLog.rescans; }, [] (const clap_host*, clap_id, clap_param_clear_flags) {},
                                    [] (const clap_host*) { ++hostLog.flushes; } };
const clap_host_state hostState { [] (const clap_host*) { ++hostLog.marks; } };
const sixteen_host_screen_t hostScreen { sizeof (sixteen_host_screen_t), SIXTEEN_SCREEN_VERSION, [] (const void*) { ++hostLog.redraws; } };
const clap_host_timer_support hostTimer {
    [] (const clap_host*, uint32_t period, clap_id* id) { hostLog.period = period, *id = 7, ++hostLog.timersLive; return true; },
    [] (const clap_host*, clap_id id) { CHECK (id == 7); --hostLog.timersLive; return true; } };

const void* hostExtension (const clap_host*, const char* id)
{
    if (! std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS)) return &hostRemote;
    if (! std::strcmp (id, CLAP_EXT_PARAMS)) return &hostParams;
    if (! std::strcmp (id, CLAP_EXT_STATE)) return &hostState;
    if (! std::strcmp (id, SIXTEEN_EXT_SCREEN_HOST)) return hostLog.offerScreen ? &hostScreen : nullptr;
    if (! std::strcmp (id, CLAP_EXT_TIMER_SUPPORT)) return hostLog.offerTimer ? &hostTimer : nullptr;
    return nullptr;
}
const clap_host host { CLAP_VERSION, nullptr, "MoonBass SP-16 test host", "tests", "", "1", hostExtension,
                       [] (const clap_host*) {}, [] (const clap_host*) { ++hostLog.processes; }, [] (const clap_host*) {} };

// What the plug-in tells the host: gestures and values, in order.
struct Told
{
    uint16_t type;
    clap_id id;
    double value;
};
struct Output
{
    std::vector<Told> list;
    int room = -1; // events it takes before refusing (-1: any number)
    clap_output_events events { this, [] (const clap_output_events* o, const clap_event_header* e) {
        auto& self = *static_cast<Output*> (o->ctx);
        if (self.room == 0) return false;
        if (self.room > 0) --self.room;
        CHECK (e->space_id == CLAP_CORE_EVENT_SPACE_ID);
        if (e->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* v = reinterpret_cast<const clap_event_param_value*> (e);
            self.list.push_back ({ e->type, v->param_id, v->value });
        }
        else if (e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || e->type == CLAP_EVENT_PARAM_GESTURE_END)
        {
            CHECK (e->time == 0);
            self.list.push_back ({ e->type, reinterpret_cast<const clap_event_param_gesture*> (e)->param_id, 0.0 });
        }
        return true;
    } };
};

struct Inputs
{
    std::vector<const clap_event_header*> list;
    clap_input_events events { this, [] (const clap_input_events* e) { return (uint32_t) static_cast<const Inputs*> (e->ctx)->list.size(); },
                               [] (const clap_input_events* e, uint32_t i) { return static_cast<const Inputs*> (e->ctx)->list[i]; } };
};

// The gestures in `told` pair up: no value of a parameter outside its gesture, no gesture inside another of the same
// parameter, every begin ended.
bool balanced (const std::vector<Told>& told, bool valuesInside = true)
{
    std::set<clap_id> open;
    for (const auto& t : told)
    {
        if (t.type == CLAP_EVENT_PARAM_GESTURE_BEGIN && ! open.insert (t.id).second) return false;
        if (t.type == CLAP_EVENT_PARAM_GESTURE_END && open.erase (t.id) != 1) return false;
        if (t.type == CLAP_EVENT_PARAM_VALUE && valuesInside && ! open.count (t.id)) return false;
    }
    return open.empty();
}

// A canvas with guards: a row before and after, and the rest of each row up to the stride.
struct Surface
{
    static constexpr uint32_t guard = 0x5a5a5a5a;
    int w, h, stride;
    std::vector<uint32_t> memory;
    Surface (int width = W, int height = H) : w (width), h (height), stride (width + 9), memory ((size_t) (height + 2) * (size_t) (width + 9), guard) {}
    uint32_t* pixels() { return memory.data() + stride; }
    uint32_t at (int x, int y) const { return memory[(size_t) (y + 1) * stride + x]; }
    bool guardsIntact() const
    {
        for (int x = 0; x < stride; ++x)
            if (memory[x] != guard || memory[(size_t) (h + 1) * stride + x] != guard) return false;
        for (int y = 0; y < h; ++y)
            for (int x = w; x < stride; ++x)
                if (at (x, y) != guard) return false;
        return true;
    }
    std::vector<uint32_t> canvas() const
    {
        std::vector<uint32_t> c;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) c.push_back (at (x, y));
        return c;
    }
};

struct Instance
{
    const clap_plugin* p = nullptr;
    const clap_plugin_params* params = nullptr;
    const clap_plugin_state* state = nullptr;
    const sixteen_plugin_screen_t* screen = nullptr;
    const sixteen_plugin_screen_v1_t* v1 = nullptr;
    const clap_plugin_remote_controls* remote = nullptr;
    const clap_plugin_timer_support* timer = nullptr;
    const clap_plugin_preset_load* presets = nullptr;
    Output out;
    bool active = false, opened = false, useV1 = false;
    float peak = 0.0f;
    uint32_t now = 1000;

    explicit Instance (bool activate = true)
    {
        p = factory->create_plugin (factory, &host, "com.hdslave.moonbass");
        CHECK (p != nullptr && p->init (p));
        params = static_cast<const clap_plugin_params*> (p->get_extension (p, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state*> (p->get_extension (p, CLAP_EXT_STATE));
        screen = static_cast<const sixteen_plugin_screen_t*> (p->get_extension (p, SIXTEEN_EXT_SCREEN));
        v1 = static_cast<const sixteen_plugin_screen_v1_t*> (p->get_extension (p, SIXTEEN_EXT_SCREEN_V1));
        remote = static_cast<const clap_plugin_remote_controls*> (p->get_extension (p, CLAP_EXT_REMOTE_CONTROLS));
        timer = static_cast<const clap_plugin_timer_support*> (p->get_extension (p, CLAP_EXT_TIMER_SUPPORT));
        presets = static_cast<const clap_plugin_preset_load*> (p->get_extension (p, CLAP_EXT_PRESET_LOAD));
        CHECK (params && state && screen && v1 && remote && timer && presets);
        CHECK (screen && screen->struct_size == sizeof (sixteen_plugin_screen_t) && screen->version == SIXTEEN_SCREEN_VERSION);
        if (activate)
        {
            CHECK (p->activate (p, 44100.0, 1, 64) && p->start_processing (p));
            active = true;
        }
    }
    ~Instance()
    {
        if (opened) screen->on_close (p);
        if (active) p->stop_processing (p), p->deactivate (p);
        p->destroy (p);
    }
    void open (uint16_t w = W, uint16_t h = H)
    {
        screen->on_open (p, w, h);
        opened = true;
    }
    void close()
    {
        screen->on_close (p);
        opened = false;
    }
    double get (clap_id id)
    {
        double v = 0.0;
        CHECK (params->get_value (p, id, &v));
        return v;
    }
    std::map<clap_id, double> all()
    {
        std::map<clap_id, double> m;
        for (uint32_t i = 0; i < params->count (p); ++i)
        {
            clap_param_info info {};
            params->get_info (p, i, &info);
            m[info.id] = get (info.id);
        }
        return m;
    }
    // One block of 64 frames: `keys` played at frame 0, `values` set there. What the plug-in tells lands in `out`.
    void block (std::vector<int> keys = {}, std::vector<std::pair<clap_id, double>> values = {})
    {
        std::vector<clap_event_note> notes;
        std::vector<clap_event_param_value> sets;
        notes.reserve (keys.size()), sets.reserve (values.size());
        Inputs in;
        for (auto [id, v] : values)
        {
            clap_event_param_value e {};
            e.header = { sizeof (e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            e.param_id = id, e.note_id = e.port_index = e.channel = e.key = -1, e.value = v;
            sets.push_back (e);
            in.list.push_back (&sets.back().header);
        }
        for (int key : keys)
        {
            clap_event_note n {};
            n.header = { sizeof (n), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0 };
            n.note_id = -1, n.port_index = 0, n.channel = 0, n.key = (int16_t) key, n.velocity = 1.0;
            notes.push_back (n);
            in.list.push_back (&notes.back().header);
        }
        float left[64] {}, right[64] {};
        float* channels[2] = { left, right };
        clap_audio_buffer buffer {};
        buffer.data32 = channels, buffer.channel_count = 2;
        clap_process run {};
        run.steady_time = -1, run.frames_count = 64, run.audio_outputs = &buffer, run.audio_outputs_count = 1;
        run.in_events = &in.events, run.out_events = &out.events;
        CHECK (p->process (p, &run) == CLAP_PROCESS_CONTINUE);
        peak = 0.0f;
        for (int i = 0; i < 64; ++i) peak = std::max (peak, std::fabs (left[i]));
    }
    float loudest (int blocks)
    {
        float most = 0.0f;
        for (int i = 0; i < blocks; ++i) block(), most = std::max (most, peak);
        return most;
    }
    void flush (std::vector<std::pair<clap_id, double>> values = {})
    {
        std::vector<clap_event_param_value> sets;
        sets.reserve (values.size());
        Inputs in;
        for (auto [id, v] : values)
        {
            clap_event_param_value e {};
            e.header = { sizeof (e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            e.param_id = id, e.note_id = e.port_index = e.channel = e.key = -1, e.value = v;
            sets.push_back (e);
            in.list.push_back (&sets.back().header);
        }
        params->flush (p, &in.events, &out.events);
    }
    // What the plug-in has told since the last call, taken by a block (active) or a flush.
    std::vector<Told> drain()
    {
        if (active) block();
        else flush();
        auto told = out.list;
        out.list.clear();
        return told;
    }
    bool touch (int phase, int x, int y) { return useV1 ? v1->touch (p, phase, x, y) : screen->touch (p, phase, x, y); }
    void tap (int x, int y)
    {
        touch (SIXTEEN_TOUCH_DOWN, x, y);
        touch (SIXTEEN_TOUCH_UP, x, y);
    }
    std::vector<clap_id> page (uint32_t index)
    {
        clap_remote_controls_page_t pg {};
        CHECK (remote->get (p, index, &pg));
        return std::vector<clap_id> (pg.param_ids, pg.param_ids + 6);
    }
    // To page `index`, by the selector.
    void toPage (int index)
    {
        screen->selector_turn (p, -20);
        if (index > 0) screen->selector_turn (p, index);
    }
    uint32_t render (Surface& s, bool force, std::vector<sixteen_screen_rect_t>* rects = nullptr, uint32_t maxDirty = SIXTEEN_SCREEN_MAX_DIRTY)
    {
        sixteen_screen_surface_t surface { sizeof (surface), SIXTEEN_SCREEN_VERSION, s.pixels(), (uint16_t) s.w, (uint16_t) s.h, (uint16_t) s.stride, 0, now };
        sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY] {};
        const uint32_t n = screen->render (p, &surface, force, dirty, maxDirty);
        CHECK (n <= maxDirty);
        if (rects) rects->assign (dirty, dirty + std::min (n, maxDirty));
        return n;
    }
};

clap_param_info infoOf (const Instance& a, clap_id id)
{
    clap_param_info info {};
    for (uint32_t i = 0; i < a.params->count (a.p); ++i)
        if (a.params->get_info (a.p, i, &info) && info.id == id) return info;
    CHECK (false);
    return info;
}
int cardX (int k) { return 336 + 150 * (k % 3) + 72; }
int cardY (int k) { return 44 + 84 * (k / 3) + 39; }

// A drag on card k: down at its centre, `steps` moves of `delta` pixels (up, or right when `across`), up. Returns
// whether the page took the touch (an empty card does not).
bool drag (Instance& a, int k, int delta, int steps = 6, bool across = false, bool lift = true)
{
    const int x = cardX (k), y = cardY (k);
    const bool used = a.touch (SIXTEEN_TOUCH_DOWN, x, y);
    int ex = x, ey = y;
    for (int i = 1; i <= steps; ++i)
    {
        ex = across ? x + delta * i / steps : x, ey = across ? y : y - delta * i / steps;
        CHECK (a.touch (SIXTEEN_TOUCH_MOVE, ex, ey) == used);
    }
    if (lift) CHECK (a.touch (SIXTEEN_TOUCH_UP, ex, ey) == used);
    return used;
}

// Every changed pixel lies in a reported rectangle, and every rectangle inside the canvas.
bool covered (const std::vector<uint32_t>& before, const Surface& s, const std::vector<sixteen_screen_rect_t>& rects)
{
    for (const auto& r : rects)
        if (r.x < 0 || r.y < 0 || r.x + r.width > s.w || r.y + r.height > s.h) return false;
    for (int y = 0; y < s.h; ++y)
        for (int x = 0; x < s.w; ++x)
        {
            if (before[(size_t) y * s.w + x] == s.at (x, y)) continue;
            bool in = false;
            for (const auto& r : rects) in |= x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height;
            if (! in) return false;
        }
    return true;
}

// A render after a change: covered by its rectangles, inside the canvas, and the same as a whole render at that time
// (made on another canvas: the host keeps `s`). Returns how many rectangles it reported.
uint32_t renderChecked (Instance& a, Surface& s, const char* what, uint32_t maxDirty = SIXTEEN_SCREEN_MAX_DIRTY)
{
    const auto before = s.canvas();
    std::vector<sixteen_screen_rect_t> rects;
    const uint32_t n = a.render (s, false, &rects, maxDirty);
    const bool ok = covered (before, s, rects) && s.guardsIntact();
    Surface whole;
    a.render (whole, true);
    const bool same = whole.canvas() == s.canvas();
    if (! ok || ! same) std::printf ("  (%s: covered %d, same as whole %d)\n", what, (int) ok, (int) same);
    CHECK (ok);
    CHECK (same);
    return n;
}

// A capture of the page as it is, on the host's canvas (a whole render, as after a host's own redraw).
void capture (Instance& a, Surface& s, const char* name)
{
    a.render (s, true);
    const std::string path = outFolder + "/" + name + ".png";
    CHECK (writePng (path.c_str(), s.pixels(), s.w, s.h, s.stride));
}

// --- Tests ----------------------------------------------------------------------------------------------------------

// Eight pages, six slots each (7 and 8 empty): every id a parameter, none twice, every parameter but Play somewhere.
void testRemotePages()
{
    Instance a (false);
    CHECK (a.remote->count (a.p) == 8);
    std::set<clap_id> pageIds, everywhere;
    for (uint32_t i = 0; i < a.remote->count (a.p); ++i)
    {
        clap_remote_controls_page_t pg {};
        CHECK (a.remote->get (a.p, i, &pg));
        CHECK (pageIds.insert (pg.page_id).second);
        CHECK (pg.page_name[0] != 0);
        std::set<clap_id> here;
        for (int k = 0; k < CLAP_REMOTE_CONTROLS_COUNT; ++k)
        {
            const clap_id id = pg.param_ids[k];
            if (k >= 6) { CHECK (id == CLAP_INVALID_ID); continue; }
            if (id == CLAP_INVALID_ID) continue;
            double v;
            CHECK (a.params->get_value (a.p, id, &v));
            CHECK (here.insert (id).second);
            CHECK (everywhere.insert (id).second);
        }
    }
    clap_remote_controls_page_t pg {};
    CHECK (! a.remote->get (a.p, 8, &pg));
    for (uint32_t i = 0; i < a.params->count (a.p); ++i)
    {
        clap_param_info info {};
        a.params->get_info (a.p, i, &info);
        CHECK ((std::strcmp (info.name, "Play") == 0) != (everywhere.count (info.id) == 1));
    }
    // Version 1's knob bank is the page shown.
    uint32_t ids[6];
    char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE];
    a.v1->on_open (a.p);
    CHECK (a.v1->knobs (a.p, ids, tab) && std::strcmp (tab, "Kick") == 0 && std::equal (ids, ids + 6, a.page (0).begin()));
    CHECK (a.v1->selector_turn (a.p, 2));
    CHECK (a.v1->knobs (a.p, ids, tab) && std::equal (ids, ids + 6, a.page (2).begin()));
    a.v1->on_close (a.p);
}

// A drag on every card of every page changes that parameter alone, in one gesture (begin, values, end), and marks the
// host's state once, at its end. An empty card does nothing.
void testDragEveryControl()
{
    Instance a;
    a.open();
    Surface s;
    a.render (s, true);
    for (int n = 0; n < 8; ++n)
    {
        hostLog.suggested = CLAP_INVALID_ID;
        a.toPage (n);
        CHECK (n == 0 || hostLog.suggested == (clap_id) n);
        const auto ids = a.page ((uint32_t) n);
        for (int k = 0; k < 6; ++k)
        {
            const auto before = a.all();
            const int marks = hostLog.marks;
            if (ids[k] == CLAP_INVALID_ID)
            {
                CHECK (! drag (a, k, 60));
                CHECK (a.drain().empty() && a.all() == before && hostLog.marks == marks);
                continue;
            }
            const auto info = infoOf (a, ids[k]);
            const double v0 = before.at (ids[k]);
            const int dir = v0 > 0.5 * (info.min_value + info.max_value) ? -1 : 1;
            CHECK (drag (a, k, 60 * dir, 6, k % 2 == 1)); // across on odd cards, up on even ones
            const auto told = a.drain();
            CHECK (told.size() >= 3 && told.front().type == CLAP_EVENT_PARAM_GESTURE_BEGIN && told.back().type == CLAP_EVENT_PARAM_GESTURE_END);
            bool onlyThis = true;
            for (const auto& t : told) onlyThis &= t.id == ids[k];
            CHECK (onlyThis && balanced (told));
            const auto after = a.all();
            for (const auto& [id, v] : after)
                if (id != ids[k]) CHECK (v == before.at (id));
            const double v1 = after.at (ids[k]);
            CHECK (dir > 0 ? v1 > v0 : v1 < v0);
            CHECK (told.size() >= 2 && told[told.size() - 2].type == CLAP_EVENT_PARAM_VALUE && told[told.size() - 2].value == v1);
            CHECK (hostLog.marks == marks + 1);
            renderChecked (a, s, "drag");
        }
    }
}

// A drag that comes back over where it went down gives the value it started from, on a continuous card and a stepped
// one, and the value moves the way the finger does on both sides of the start.
void testDragBackToStart()
{
    Instance a;
    a.open();
    struct Case { int page, card; };
    for (const Case c : { Case { 0, 0 }, Case { 3, 0 } }) // Tune (continuous), LFO 1 Wave (a choice of 16)
    {
        a.toPage (c.page);
        const clap_id id = a.page ((uint32_t) c.page)[c.card];
        const double v0 = a.get (id);
        const int x = cardX (c.card), y = cardY (c.card);
        CHECK (a.touch (SIXTEEN_TOUCH_DOWN, x, y));
        std::vector<Told> told;
        const auto at = [&] (int up) {
            CHECK (a.touch (SIXTEEN_TOUCH_MOVE, x, y - up));
            for (const auto& t : a.drain()) told.push_back (t);
            return a.get (id);
        };
        CHECK (at (40) > v0);
        for (const int up : { 12, 6, 1, 0, -1, -6, -12 }) // both within the slop, 12 pixels or a choice's 25
            CHECK (at (up) == v0);
        CHECK (at (-40) < v0);
        CHECK (at (0) == v0);
        CHECK (a.touch (SIXTEEN_TOUCH_UP, x, y));
        for (const auto& t : a.drain()) told.push_back (t);
        CHECK (balanced (told) && a.get (id) == v0);
    }
}

// During a drag nothing is marked and the card is lit; a tap on a choice steps it in a gesture of its own; a tap on
// another card changes nothing.
void testTapsAndMarks()
{
    Instance a;
    a.open();
    Surface s;
    a.render (s, true);
    const int marks = hostLog.marks;
    drag (a, 1, 50, 5, false, false); // Pitch, held
    auto told = a.drain();
    CHECK (! told.empty() && told.front().type == CLAP_EVENT_PARAM_GESTURE_BEGIN && told.back().type == CLAP_EVENT_PARAM_VALUE);
    CHECK (hostLog.marks == marks);
    renderChecked (a, s, "held drag");
    CHECK (a.touch (SIXTEEN_TOUCH_UP, cardX (1), cardY (1) - 50));
    told = a.drain();
    CHECK (told.size() == 1 && told[0].type == CLAP_EVENT_PARAM_GESTURE_END);
    CHECK (hostLog.marks == marks + 1);
    renderChecked (a, s, "drag over");

    a.toPage (3); // LFO 1: Wave (a choice of 16), Speed (continuous)
    const clap_id wave = a.page (3)[0], speed = a.page (3)[1];
    const double w0 = a.get (wave), s0 = a.get (speed);
    a.tap (cardX (0), cardY (0));
    told = a.drain();
    CHECK (told.size() == 3 && told[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN && told[1].type == CLAP_EVENT_PARAM_VALUE && told[2].type == CLAP_EVENT_PARAM_GESTURE_END);
    CHECK (a.get (wave) == w0 + 1 && told.size() == 3 && told[1].value == w0 + 1);
    CHECK (hostLog.marks == marks + 2);
    a.tap (cardX (1), cardY (1));
    CHECK (a.drain().empty() && a.get (speed) == s0 && hostLog.marks == marks + 2);
    // The last choice steps round to the first: Key Range on the third page, which starts on All Keys (the first) in
    // this edition, set to C1-F3 (the last).
    a.toPage (2);
    const clap_id range = a.page (2)[3];
    CHECK (a.get (range) == infoOf (a, range).min_value && infoOf (a, range).default_value == infoOf (a, range).min_value);
    if (a.active) a.block ({}, { { range, infoOf (a, range).max_value } });
    else a.flush ({ { range, infoOf (a, range).max_value } });
    a.drain();
    CHECK (a.get (range) == infoOf (a, range).max_value);
    a.tap (cardX (3), cardY (3));
    const auto wrapped = a.drain();
    CHECK (a.get (range) == infoOf (a, range).min_value && balanced (wrapped));
    renderChecked (a, s, "taps");
}

// The panel drifts under a still finger. A tap on a choice that drifts up to 25 pixels, either way, still steps it; past
// that it is a drag, which starts without a jump. On a single value the same drift is a drag from 12 pixels on.
void testTapDrift()
{
    Instance a;
    a.open();
    a.toPage (3); // LFO 1: Wave (a choice of 16), Speed (continuous)
    const clap_id wave = a.page (3)[0], speed = a.page (3)[1];
    const auto drift = [&] (int card, int dx, int dy) {
        const int x = cardX (card), y = cardY (card);
        CHECK (a.touch (SIXTEEN_TOUCH_DOWN, x, y));
        CHECK (a.touch (SIXTEEN_TOUCH_MOVE, x + dx / 2, y + dy / 2));
        CHECK (a.touch (SIXTEEN_TOUCH_MOVE, x + dx, y + dy));
        CHECK (a.touch (SIXTEEN_TOUCH_UP, x + dx, y + dy));
        return a.drain();
    };
    struct { int dx, dy; } drifts[] = { { 13, 0 }, { 0, -20 }, { -25, 25 }, { 25, -25 } };
    for (const auto d : drifts)
    {
        const double before = a.get (wave);
        const auto told = drift (0, d.dx, d.dy);
        CHECK (a.get (wave) == before + 1 && told.size() == 3 && balanced (told));
    }
    const double held = a.get (wave);
    CHECK (drift (0, 0, -26).size() == 2 && a.get (wave) == held); // a drag, not yet a step long
    CHECK (balanced (drift (0, 0, -37)) && a.get (wave) == held + 1);
    const double s0 = a.get (speed);
    CHECK (drift (1, 0, -12).empty() && a.get (speed) == s0);
    CHECK (! drift (1, 0, -20).empty() && a.get (speed) > s0);
}

// A tap on a tab asks the host for its encoder page every time, the tab already shown included (the encoders may be on
// another page); version 1 has no such call.
void testTabsAsk()
{
    Instance a;
    hostLog.suggested = CLAP_INVALID_ID;
    a.open();
    CHECK (hostLog.suggested == 0);
    std::set<clap_id> seen;
    for (int x = 340; x < 780; x += 20)
        for (int again = 0; again < 2; ++again)
        {
            const int before = hostLog.suggestions;
            hostLog.suggested = CLAP_INVALID_ID;
            if (! a.touch (SIXTEEN_TOUCH_DOWN, x, 20)) continue; // between two tabs
            a.touch (SIXTEEN_TOUCH_UP, x, 20);
            CHECK (hostLog.suggestions == before + 1 && hostLog.suggested < a.remote->count (a.p));
            seen.insert (hostLog.suggested);
        }
    CHECK (seen.size() == a.remote->count (a.p));
    const int before = hostLog.suggestions;
    a.close();
    a.v1->on_open (a.p);
    CHECK (a.v1->touch (a.p, SIXTEEN_TOUCH_V1_DOWN, 400, 20) && a.v1->touch (a.p, SIXTEEN_TOUCH_V1_UP, 400, 20));
    CHECK (hostLog.suggestions == before);
    a.v1->on_close (a.p);
}

// The moon, PLAY and the selector's push each play the kick at the next block, and tell the host nothing. A tap on
// a tab or a card plays nothing. The selector's turns change the page until the first or last.
void testPlays()
{
    Instance a;
    a.open();
    // Quiet: 200 blocks in a row below -120 dB (a hit's tail can take seconds).
    auto quiet = [&a]
    {
        int still = 0;
        for (int i = 0; i < 40000 && still < 200; ++i) a.block(), still = a.peak < 1e-6f ? still + 1 : 0;
        return still >= 200;
    };
    CHECK (quiet());
    a.tap (400, 20);
    a.tap (cardX (0), cardY (0));
    CHECK (a.loudest (8) < 1e-6f);
    struct { int x, y; } spots[] = { { 164, 160 }, { 280, 20 }, { 2, 283 } };
    for (auto spot : spots)
    {
        a.tap (spot.x, spot.y);
        CHECK (a.loudest (8) > 0.05f && a.out.list.empty());
        CHECK (quiet());
    }
    CHECK (a.screen->selector_push (a.p));
    CHECK (a.loudest (8) > 0.05f && a.out.list.empty());
    CHECK (a.screen->selector_turn (a.p, 1));
    CHECK (a.screen->selector_turn (a.p, -5));
    CHECK (! a.screen->selector_turn (a.p, -1)); // already the first page
    CHECK (a.screen->selector_turn (a.p, 100));
    CHECK (! a.screen->selector_turn (a.p, 1)); // the last
}

// A page closed mid-drag ends the drag's gesture and marks the state; touches after it are ignored. The same for
// version 1. A load mid-drag ends it too, and the drag's later moves change nothing.
void testCloseAndLoadMidDrag()
{
    for (bool version1 : { false, true })
    {
        Instance a;
        a.useV1 = version1;
        if (version1) a.v1->on_open (a.p);
        else a.open();
        const int marks = hostLog.marks;
        CHECK (drag (a, 2, 60, 4, false, false));
        auto told = a.drain();
        CHECK (! told.empty() && told.front().type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
        if (version1) a.v1->on_close (a.p);
        else a.close();
        auto rest = a.drain();
        told.insert (told.end(), rest.begin(), rest.end());
        CHECK (balanced (told) && ! rest.empty() && rest.back().type == CLAP_EVENT_PARAM_GESTURE_END);
        CHECK (hostLog.marks == marks + 1);
        CHECK (! a.touch (SIXTEEN_TOUCH_MOVE, cardX (2), 0) && a.drain().empty());
    }
    Instance a, reference (false);
    a.open();
    CHECK (reference.presets->from_location (reference.p, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "gut-punch"));
    const clap_id decay = a.page (0)[2];
    drag (a, 2, 40, 4, false, false);
    auto told = a.drain();
    CHECK (a.presets->from_location (a.p, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "gut-punch"));
    CHECK (a.get (decay) == reference.get (decay));
    a.touch (SIXTEEN_TOUCH_MOVE, cardX (2), cardY (2) - 120);
    a.touch (SIXTEEN_TOUCH_UP, cardX (2), cardY (2) - 120);
    auto rest = a.drain();
    told.insert (told.end(), rest.begin(), rest.end());
    CHECK (balanced (told) && a.get (decay) == reference.get (decay));
    for (const auto& t : rest) CHECK (t.type != CLAP_EVENT_PARAM_VALUE);
}

// A drag far longer than the plug-in's queue, with no block to take it: every begin still has its end, and the last
// value told is the parameter's. A host that takes two events a block gets the rest in order, and is asked for blocks.
void testLongDragAndRefusals()
{
    Instance a;
    a.open();
    const clap_id pitch = a.page (0)[1];
    const int x = cardX (1), y = cardY (1);
    a.touch (SIXTEEN_TOUCH_DOWN, x, y);
    for (int i = 0; i < 700; ++i) a.touch (SIXTEEN_TOUCH_MOVE, x, y - 20 - (i % 100));
    a.touch (SIXTEEN_TOUCH_UP, x, y - 70);
    a.tap (cardX (0), cardY (0)); // Tune is continuous: nothing
    auto told = a.drain();
    CHECK (balanced (told) && told.size() <= 256 && told.back().type == CLAP_EVENT_PARAM_GESTURE_END);
    CHECK (told.size() >= 2 && told[told.size() - 2].value == a.get (pitch));

    drag (a, 1, -50);
    drag (a, 2, 50);
    a.out.room = 2;
    const int asked = hostLog.processes;
    std::vector<Told> all;
    for (int i = 0; i < 40; ++i)
    {
        a.block();
        a.out.room = 2;
    }
    all = a.out.list;
    CHECK (balanced (all) && all.size() >= 6 && hostLog.processes > asked);
    CHECK (all[0].type == CLAP_EVENT_PARAM_GESTURE_BEGIN && all[0].id == pitch);
}

// The state after page edits loads into another instance as the same values, and that instance's page draws the same.
void testState()
{
    Instance a;
    a.open();
    a.toPage (5);
    drag (a, 1, 40); // CV 1 Amt
    drag (a, 0, 30); // CV 1 Dest
    a.toPage (0);
    drag (a, 3, -40); // Harmonics
    a.drain();
    struct Buffer
    {
        std::vector<uint8_t> bytes;
        size_t at = 0;
    } buffer;
    clap_ostream os { &buffer, [] (const clap_ostream* s, const void* data, uint64_t n) {
        auto& b = *static_cast<Buffer*> (s->ctx);
        b.bytes.insert (b.bytes.end(), (const uint8_t*) data, (const uint8_t*) data + n);
        return (int64_t) n;
    } };
    CHECK (a.state->save (a.p, &os));
    Instance b;
    clap_istream is { &buffer, [] (const clap_istream* s, void* data, uint64_t n) {
        auto& b = *static_cast<Buffer*> (s->ctx);
        const size_t k = std::min<size_t> (n, b.bytes.size() - b.at);
        std::memcpy (data, b.bytes.data() + b.at, k);
        b.at += k;
        return (int64_t) k;
    } };
    CHECK (b.state->load (b.p, &is));
    CHECK (a.all() == b.all());
    b.open();
    Surface sa, sb;
    a.render (sa, true);
    b.render (sb, true);
    CHECK (sa.canvas() == sb.canvas());
}

// The canvas: a whole render covers it and nothing else; nothing changed, nothing painted; every later render's
// rectangles cover what it changed, and a partial render equals a whole one: values, a hit's whole life, a page, a
// drag, the host's own automation. A smaller canvas, and version 1's fixed one, stay inside too.
void testRender()
{
    Instance a;
    uint16_t pw = 0, ph = 0;
    CHECK (a.screen->preferred_size (a.p, &pw, &ph) && pw == W && ph == H);
    a.open();
    Surface s;
    {
        sixteen_screen_surface_t surface { sizeof (surface), SIXTEEN_SCREEN_VERSION, s.pixels(), W, H, (uint16_t) s.stride, 0, a.now };
        CHECK (a.screen->render (a.p, &surface, true, nullptr, 4) == 0 && s.canvas() == std::vector<uint32_t> ((size_t) W * H, Surface::guard));
    }
    std::vector<sixteen_screen_rect_t> rects;
    CHECK (a.render (s, true, &rects) == 1 && rects[0].x == 0 && rects[0].y == 0 && rects[0].width == W && rects[0].height == H);
    bool opaque = true;
    for (uint32_t v : s.canvas()) opaque &= (v >> 24) == 255;
    CHECK (opaque && s.guardsIntact());
    CHECK (a.render (s, false) == 0);
    capture (a, s, "page-kick");

    const clap_id pitch = a.page (0)[1], decay = a.page (0)[2];
    a.flush ({ { pitch, 0.8 } });
    a.drain();
    renderChecked (a, s, "pitch");
    a.block ({}, { { decay, 0.2 } }); // the host's automation, on the audio thread
    renderChecked (a, s, "automation");
    // A hit's life: every 16 ms until it rests, then nothing. A second render at the same time paints nothing.
    a.block ({ 36 });
    int frames = 0;
    for (; frames < 80; ++frames)
    {
        a.now += 16;
        if (renderChecked (a, s, "hit") == 0) break;
        CHECK (a.render (s, false) == 0);
    }
    CHECK (frames > 10 && frames < 80);
    a.now += 100;
    CHECK (a.render (s, false) == 0);
    // A capture in the middle of a hit.
    a.block ({ 36 });
    for (int i = 0; i < 6; ++i) a.now += 16, a.render (s, false);
    capture (a, s, "page-hit");
    // Two hits close together, and a value on the right-hand cards, painted for a host that takes one rectangle: the
    // one around them all covers what changed and stays inside the canvas.
    a.block ({ 36 });
    a.now += 40;
    a.block ({ 36, 37 });
    for (int i = 0; i < 30; ++i)
    {
        a.now += 23;
        if (i == 3) a.block ({}, { { decay, 0.7 } });
        CHECK (renderChecked (a, s, "one rectangle", 1) <= 1);
    }
    for (int n : { 1, 2, 3, 4, 5, 6 })
    {
        a.toPage (n);
        renderChecked (a, s, "page");
    }
    a.now += 2000; // the hits are over
    a.render (s, false);
    capture (a, s, "page-cv34");
    a.toPage (7);
    renderChecked (a, s, "envelope page");
    const auto env = a.page (7);
    a.block ({}, { { env[0], 97 }, { env[1], 20 }, { env[2], 580 } });
    CHECK (renderChecked (a, s, "long envelope") > 0);
    capture (a, s, "page-envelope");
    a.block ({}, { { env[0], 20 }, { env[1], 0 }, { env[2], 0 } });
    renderChecked (a, s, "legacy envelope");
    a.toPage (1);
    capture (a, s, "page-tone");
    a.toPage (2);
    capture (a, s, "page-metal-keys");
    a.toPage (3);
    capture (a, s, "page-lfo1");
    a.toPage (0);
    CHECK (drag (a, 1, 30, 3, false, false));
    renderChecked (a, s, "lit card");
    capture (a, s, "page-drag");
    a.touch (SIXTEEN_TOUCH_UP, cardX (1), cardY (1) - 30);
    renderChecked (a, s, "card unlit");
    CHECK (s.guardsIntact());
    a.close();

    // A canvas the host made smaller.
    a.open (400, 200);
    Surface small (400, 200);
    CHECK (a.render (small, true, &rects) == 1 && rects[0].width == 400 && rects[0].height == 200 && small.guardsIntact());
    a.block ({ 36 });
    for (int i = 0; i < 20; ++i)
    {
        a.now += 16;
        const auto before = small.canvas();
        a.render (small, false, &rects);
        CHECK (covered (before, small, rects) && small.guardsIntact());
    }
    a.close();

    // Version 1: the fixed canvas, true when anything changed.
    a.v1->on_open (a.p);
    Surface old;
    sixteen_screen_surface_v1_t v { old.pixels(), W, H, (uint16_t) old.stride, a.now };
    CHECK (a.v1->render (a.p, &v, true) && old.guardsIntact());
    CHECK (! a.v1->render (a.p, &v, false));
    a.v1->on_close (a.p);
}

// The timer: registered while the page is open, asking for frames only while something moves; the audio side asks
// once for a hit and for values the host changed, never for an idle block. With no timer, each moving frame asks
// for the next.
void testRedraws()
{
    {
        Instance a;
        a.open();
        CHECK (hostLog.timersLive == 1 && hostLog.period > 0 && hostLog.period <= 50);
        Surface s;
        a.render (s, true);
        int asked = hostLog.redraws;
        for (int i = 0; i < 50; ++i) a.block();
        a.timer->on_timer (a.p, 7);
        CHECK (hostLog.redraws == asked);
        a.block ({ 36 });
        CHECK (hostLog.redraws == asked + 1);
        a.block ({ 36 }); // asked already, not rendered yet: merged
        CHECK (hostLog.redraws == asked + 1);
        a.render (s, false);
        a.timer->on_timer (a.p, 7);
        CHECK (hostLog.redraws == asked + 2);
        for (int i = 0; i < 100; ++i)
        {
            a.now += 16;
            a.render (s, false);
            a.timer->on_timer (a.p, 7);
        }
        asked = hostLog.redraws;
        a.render (s, false);
        a.timer->on_timer (a.p, 7);
        CHECK (hostLog.redraws == asked);
        a.block ({}, { { a.page (0)[0], 0.9 } });
        CHECK (hostLog.redraws == asked + 1);
        a.close();
        CHECK (hostLog.timersLive == 0);
    }
    hostLog.offerTimer = false;
    {
        Instance a;
        a.open();
        Surface s;
        a.render (s, true);
        a.block ({ 36 });
        const int asked = hostLog.redraws;
        a.now += 16;
        a.render (s, false);
        CHECK (hostLog.redraws == asked + 1);
        for (int i = 0; i < 100; ++i) a.now += 16, a.render (s, false);
        const int rested = hostLog.redraws;
        a.render (s, false);
        CHECK (hostLog.redraws == rested);
    }
    hostLog.offerTimer = true;
}

// 1. Audio thread owns active SP-16 edits; heldValue is not overwritten by host automation; choice tap uses live value;
// dragging back to start before a block still queues startValue.
void testHostScreenSyncAndHeldValue()
{
    // Active edit does not mutate p.values[] before process() drains queue16.
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1];
        const double p0 = a.get (pitch);
        CHECK (drag (a, 1, 40, 3, false, false));
        CHECK (a.get (pitch) == p0);
        const auto told = a.drain();
        CHECK (! told.empty() && a.get (pitch) > p0);
        a.touch (SIXTEEN_TOUCH_UP, cardX (1), cardY (1) - 40);
        a.drain();
    }
    // Drag away and back to start without a block in between still ends at startValue.
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1];
        const double p0 = a.get (pitch);
        const int x = cardX (1), y = cardY (1);
        CHECK (a.touch (SIXTEEN_TOUCH_DOWN, x, y));
        CHECK (a.touch (SIXTEEN_TOUCH_MOVE, x, y - 50));
        CHECK (a.touch (SIXTEEN_TOUCH_MOVE, x, y));
        CHECK (a.touch (SIXTEEN_TOUCH_UP, x, y));
        const auto told = a.drain();
        CHECK (balanced (told) && a.get (pitch) == p0);
    }
    // Queue full (valueHeld) + host automation on the same parameter: endGesture16 sends heldValue, not host's value.
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1];
        const int x = cardX (1), y = cardY (1);
        a.touch (SIXTEEN_TOUCH_DOWN, x, y);
        for (int i = 0; i < 400; ++i) a.touch (SIXTEEN_TOUCH_MOVE, x, y - 20 - (i % 80));
        a.out.room = 0;
        a.block ({}, { { pitch, (double) 0.05f } });
        CHECK (a.get (pitch) == (double) 0.05f);
        a.touch (SIXTEEN_TOUCH_UP, x, y - 60);
        a.out.room = -1;
        const auto told = a.drain();
        CHECK (balanced (told) && told.size() >= 3 && told.back().type == CLAP_EVENT_PARAM_GESTURE_END);
        const double sentBeforeEnd = told[told.size() - 2].value;
        CHECK (told[told.size() - 2].type == CLAP_EVENT_PARAM_VALUE);
        CHECK (sentBeforeEnd > 0.56 && a.get (pitch) == sentBeforeEnd);
    }
    // Choice tap reads live values[touchRow], not stale startValue.
    {
        Instance a;
        a.open();
        a.toPage (3);
        const clap_id wave = a.page (3)[0];
        const int x = cardX (0), y = cardY (0);
        CHECK (a.touch (SIXTEEN_TOUCH_DOWN, x, y));
        a.block ({}, { { wave, 5.0 } });
        CHECK (a.get (wave) == 5.0);
        CHECK (a.touch (SIXTEEN_TOUCH_UP, x, y));
        const auto told = a.drain();
        CHECK (balanced (told) && a.get (wave) == 6.0);
    }
}

// 2. Overflow edits wait until queue16 finishes draining, including on the same parameter.
void testOverflowOrdering()
{
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1];
        const int x = cardX (1), y = cardY (1);
        a.touch (SIXTEEN_TOUCH_DOWN, x, y);
        for (int i = 0; i < 400; ++i) a.touch (SIXTEEN_TOUCH_MOVE, x, y - 20 - (i % 80));
        a.touch (SIXTEEN_TOUCH_UP, x, y - 60);
        a.toPage (2);
        const clap_id range = a.page (2)[3];
        a.tap (cardX (3), cardY (3)); // overflows queue16 (now full at 256)
        std::vector<Told> all;
        for (int b = 0; b < 40; ++b)
        {
            a.out.room = 8;
            a.block();
        }
        all = a.out.list;
        CHECK (balanced (all, false));
        int pitchEnd = -1, rangeVal = -1;
        for (int i = 0; i < (int) all.size(); ++i)
        {
            if (all[i].id == pitch && all[i].type == CLAP_EVENT_PARAM_GESTURE_END) pitchEnd = i;
            if (all[i].id == range && all[i].type == CLAP_EVENT_PARAM_VALUE) rangeVal = i;
        }
        CHECK (pitchEnd >= 0 && rangeVal > pitchEnd);
    }
    // Same-parameter overflow: older queue16 values drain before the newer overflow value.
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1];
        const int x = cardX (1), y = cardY (1);
        a.touch (SIXTEEN_TOUCH_DOWN, x, y);
        for (int i = 0; i < 400; ++i) a.touch (SIXTEEN_TOUCH_MOVE, x, y - 20 - (i % 80));
        a.touch (SIXTEEN_TOUCH_UP, x, y - 60);
        // Queue is full (256); start another drag on Pitch -> gestureSent == false, so its move overflows.
        a.touch (SIXTEEN_TOUCH_DOWN, x, y);
        a.touch (SIXTEEN_TOUCH_MOVE, x, y + 60);
        a.touch (SIXTEEN_TOUCH_UP, x, y + 60);
        for (int b = 0; b < 40; ++b)
        {
            a.out.room = 8;
            a.block();
        }
        const auto& all = a.out.list;
        CHECK (! all.empty() && all.back().id == pitch && all.back().type == CLAP_EVENT_PARAM_VALUE);
        CHECK (all.back().value < 0.5 && a.get (pitch) == all.back().value);
    }
}

// A page edit still to be told and the host's own value for it: the host's is the newer, so its value is what plays and
// the page's is neither told nor applied, whether the call sends the queue, is refused, or takes no output (a block, a
// flush); the gestures still go, in pairs.
void testHostValueOverQueued()
{
    for (int how = 0; how < 4; ++how)
    {
        Instance a;
        a.open();
        const clap_id pitch = a.page (0)[1], decay = a.page (0)[2];
        CHECK (drag (a, 1, 40));
        CHECK (drag (a, 2, 40)); // another control, which the host leaves alone
        const double decay0 = a.get (decay);
        a.out.room = how == 1 ? 0 : how == 3 ? 1 : -1;
        const std::vector<std::pair<clap_id, double>> hosts { { pitch, (double) 0.05f } };
        if (how == 2) a.flush (hosts);
        else a.block ({}, hosts);
        a.out.room = -1;
        auto told = a.out.list;
        a.out.list.clear();
        for (const auto& t : a.drain()) told.push_back (t);
        CHECK (balanced (told) && a.get (decay) > decay0);
        CHECK (std::none_of (told.begin(), told.end(), [&] (const Told& t) { return t.type == CLAP_EVENT_PARAM_VALUE && t.id == pitch; }));
        CHECK (a.get (pitch) == (double) 0.05f);
    }
    // one that waited beside the full queue
    Instance a;
    a.open();
    const clap_id pitch = a.page (0)[1], decay = a.page (0)[2];
    const int x = cardX (1), y = cardY (1);
    a.touch (SIXTEEN_TOUCH_DOWN, x, y);
    for (int i = 0; i < 400; ++i) a.touch (SIXTEEN_TOUCH_MOVE, x, y - 20 - (i % 80));
    a.touch (SIXTEEN_TOUCH_UP, x, y - 60);
    CHECK (drag (a, 2, 40));
    a.block ({}, { { decay, (double) 0.05f } });
    const auto told = a.out.list;
    CHECK (std::none_of (told.begin(), told.end(), [&] (const Told& t) { return t.type == CLAP_EVENT_PARAM_VALUE && t.id == decay; }));
    CHECK (std::any_of (told.begin(), told.end(), [&] (const Told& t) { return t.type == CLAP_EVENT_PARAM_VALUE && t.id == pitch; }));
    a.block();
    CHECK (a.get (decay) == (double) 0.05f);
}

// 3. Touch edits do not trigger hostParams->rescan; preset loads do.
void testNoRescanOnTouch()
{
    Instance a;
    a.open();
    const int r0 = hostLog.rescans;
    CHECK (drag (a, 0, 50));
    a.toPage (3);
    a.tap (cardX (0), cardY (0));
    a.drain();
    CHECK (hostLog.rescans == r0);
    CHECK (a.presets->from_location (a.p, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "gut-punch"));
    CHECK (hostLog.rescans == r0 + 1);
}

// 4. TOUCH_DOWN on empty space cancelling a drag asks for a redraw so highlight clears; v1 open does not.
void testTouchDownCancelHighlight()
{
    Instance a;
    a.open();
    Surface s;
    a.render (s, true);
    CHECK (drag (a, 1, 30, 3, false, false));
    renderChecked (a, s, "active drag");
    const int redrawsBefore = hostLog.redraws;
    CHECK (! a.touch (SIXTEEN_TOUCH_DOWN, 770, 275)); // empty/graph area
    CHECK (hostLog.redraws == redrawsBefore + 1);
    const auto told = a.drain();
    CHECK (! told.empty() && told.back().type == CLAP_EVENT_PARAM_GESTURE_END);
    renderChecked (a, s, "drag cancelled by down");
    a.close();

    const int v1Redraws = hostLog.redraws;
    a.v1->on_open (a.p);
    CHECK (hostLog.redraws == v1Redraws);
    a.v1->on_close (a.p);
}

// 5. Inactive touch applies to engine; pending mainChanged survives reset()/activate(); pressFrame clears on reset().
void testResetActivateAndInactiveApply()
{
    // Inactive apply16 updates engine before any flush or process.
    {
        Instance a (false), ref (false);
        a.open();
        CHECK (drag (a, 1, 80));
        const double targetPitch = a.get (a.page (0)[1]);
        CHECK (targetPitch > 0.8);
        CHECK (a.p->activate (a.p, 44100.0, 1, 64) && a.p->start_processing (a.p));
        a.active = true;
        CHECK (ref.p->activate (ref.p, 44100.0, 1, 64) && ref.p->start_processing (ref.p));
        ref.active = true;
        ref.block ({ 36 }, { { ref.page (0)[1], targetPitch } });
        a.out.room = 0; // send16 blocked, so only inactive apply16 could have updated engine
        a.block ({ 36 });
        CHECK (std::fabs (a.peak - ref.peak) < 1e-6f);
    }
    // Pending mainChanged synced before engine.reset() and engine.prepare(), and pressFrame cleared on reset().
    {
        Instance a, ref;
        const clap_id lfoMode = a.page (3)[4], lfoInt = a.page (3)[2], lfoWave = a.page (3)[0];
        // One Shot LFO1 on Saw Up (wave 0): reset() anchors it at phase 1.0 (+1.0) only if mode==2 is synced first.
        a.flush ({ { lfoWave, 0.0 }, { lfoInt, 1.0 }, { lfoMode, 2.0 } });
        a.p->reset (a.p);
        ref.block ({}, { { lfoWave, 0.0 }, { lfoInt, 1.0 }, { lfoMode, 2.0 } });
        ref.p->reset (ref.p);
        a.block ({ 36 });
        ref.block ({ 36 });
        CHECK (std::fabs (a.peak - ref.peak) < 1e-6f);

        // Repeat across deactivate/activate.
        a.flush ({ { lfoMode, 0.0 } }); // back to Free (phase 0.0 -> -1.0)
        a.p->stop_processing (a.p);
        a.p->deactivate (a.p);
        CHECK (a.p->activate (a.p, 44100.0, 1, 64) && a.p->start_processing (a.p));
        ref.block ({}, { { lfoMode, 0.0 } });
        ref.p->reset (ref.p);
        a.block ({ 36 });
        ref.block ({ 36 });
        CHECK (std::fabs (a.peak - ref.peak) < 1e-6f);

        // pressFrame cleared by reset().
        a.open();
        a.tap (280, 20); // PLAY stamps pressFrame
        a.p->reset (a.p);
        CHECK (a.loudest (8) == 0.0f);
    }
}

// 6 & 7. constant_mask cleared on process; NOTE_CHOKE respects channel and port_index (-1 wildcard).
void testConstantMaskAndChokePortChannel()
{
    Instance a;
    float left[64] {}, right[64] {};
    float* channels[2] = { left, right };
    clap_audio_buffer buffer {};
    buffer.data32 = channels, buffer.channel_count = 2, buffer.constant_mask = 0x3u;
    Inputs in;
    clap_process run {};
    run.steady_time = -1, run.frames_count = 64, run.audio_outputs = &buffer, run.audio_outputs_count = 1;
    run.in_events = &in.events, run.out_events = &a.out.events;
    CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_CONTINUE);
    CHECK (buffer.constant_mask == 0);

    auto sendNote = [&] (uint16_t type, int16_t port, int16_t chan, int16_t key, double vel) {
        clap_event_note n {};
        n.header = { sizeof (n), 0, CLAP_CORE_EVENT_SPACE_ID, type, 0 };
        n.note_id = -1, n.port_index = port, n.channel = chan, n.key = key, n.velocity = vel;
        Inputs ev;
        ev.list.push_back (&n.header);
        run.in_events = &ev.events;
        CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_CONTINUE);
        float p = 0.0f;
        for (int i = 0; i < 64; ++i) p = std::max (p, std::fabs (left[i]));
        return p;
    };
    CHECK (sendNote (CLAP_EVENT_NOTE_ON, 0, 0, 36, 1.0) > 0.05f);
    CHECK (sendNote (CLAP_EVENT_NOTE_CHOKE, 0, 1, 36, 0.0) > 0.05f); // wrong channel
    CHECK (sendNote (CLAP_EVENT_NOTE_CHOKE, 1, 0, 36, 0.0) > 0.05f); // wrong port
    CHECK (sendNote (CLAP_EVENT_NOTE_CHOKE, -1, -1, 36, 0.0) == 0.0f); // wildcard matches
}

// A process call wired with nothing (no buffer struct, no channel pointers) is an error, never a crash.
void testNullOutputs()
{
    Instance a;
    Inputs in;
    clap_process run {};
    run.steady_time = -1, run.frames_count = 64, run.audio_outputs_count = 1;
    run.in_events = &in.events, run.out_events = &a.out.events;
    CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_ERROR); // audio_outputs null
    clap_audio_buffer buffer {};
    buffer.channel_count = 2; // data32 null
    run.audio_outputs = &buffer;
    CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_ERROR);
    float* channels[2] = { nullptr, nullptr };
    buffer.data32 = channels;
    CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_ERROR); // data32[0] null
    float left[64] {};
    channels[0] = left;
    CHECK (a.p->process (a.p, &run) == CLAP_PROCESS_CONTINUE);
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 3)
    {
        std::fprintf (stderr, "usage: page-test PLUGIN.clap OUT_FOLDER\n");
        return 2;
    }
    outFolder = argv[2];
    void* library = dlopen (argv[1], RTLD_NOW | RTLD_LOCAL);
    const auto* entry = library ? static_cast<const clap_plugin_entry*> (dlsym (library, "clap_entry")) : nullptr;
    if (entry == nullptr || ! entry->init (argv[1]))
    {
        std::printf ("FAIL cannot load %s\n", argv[1]);
        return 1;
    }
    factory = static_cast<const clap_plugin_factory*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    const auto* d = factory->get_plugin_descriptor (factory, 0);
    CHECK (d != nullptr && std::strstr (d->version, "-sp16.") != nullptr);
    testRemotePages();
    testDragEveryControl();
    testDragBackToStart();
    testTapsAndMarks();
    testTapDrift();
    testTabsAsk();
    testPlays();
    testCloseAndLoadMidDrag();
    testLongDragAndRefusals();
    testState();
    testRender();
    testRedraws();
    testHostScreenSyncAndHeldValue();
    testOverflowOrdering();
    testHostValueOverQueued();
    testNoRescanOnTouch();
    testTouchDownCancelHighlight();
    testResetActivateAndInactiveApply();
    testConstantMaskAndChokePortChannel();
    testNullOutputs();
    entry->deinit();
    std::printf ("%d SP-16 checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
