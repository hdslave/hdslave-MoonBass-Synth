// MoonBass: an analog-style kick drum synthesizer as a CLAP plug-in, made for the Akai MPC Sample.
// This file is the CLAP side: the factory, ports, parameters, state, presets, the MIDI controller map and the process
// call, which cuts the block at each event so every change lands on its frame. The sound is in engine.h.
#include "engine.h"
#include "params.h"
#include "presets.h"
#include "screen.h"

#include <clap/clap.h>

#ifdef MOONBASS_SP16
#include "screen_sp16.h"
#include <sixteen/screen-v1.h>
#include <cstddef>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

namespace moonbass
{
namespace
{
const char* const features[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_DRUM,
                                 CLAP_PLUGIN_FEATURE_STEREO, nullptr }; // one voice, a stereo port (the same both sides)

const clap_plugin_descriptor descriptor {
    CLAP_VERSION, "com.hdslave.moonbass", "hdslave MoonBass", "hdslave", "https://github.com/hdslave/hdslave-MoonBass-Synth", "", "", MOONBASS_VERSION,
    "An analog-style kick drum: a VCO with pitch envelope and harmonics, pulse and two metallic noise generators in "
    "the attack, two LFOs and four CV inputs, every parameter on its own page",
    features,
};

#ifndef MOONBASS_SP16
// The pads as Melodee reads them from a plug-in's library: with this, a plug-in track on MoonBass plays its pads as
// keys 36-51 (pads A01-A16) whatever the track's octave or key, names them on the Keys page, and - / + move the bank
// (B 52-67, C 68-83, D 84-99). Every key plays a kick (Engine::note). Kept in the binary by padsJson() below.
[[gnu::used]] const char padMapJson[] =
    "{\"pad_layout\":\"drums\",\"name\":\"hdslave MoonBass\",\"levels\":{"
    "\"p1\":{\"name\":\"Kick 1\",\"note\":36},\"p2\":{\"name\":\"Kick 2\",\"note\":37},"
    "\"p3\":{\"name\":\"Kick 3\",\"note\":38},\"p4\":{\"name\":\"Kick 4\",\"note\":39},"
    "\"p5\":{\"name\":\"Kick 5\",\"note\":40},\"p6\":{\"name\":\"Kick 6\",\"note\":41},"
    "\"p7\":{\"name\":\"Kick 7\",\"note\":42},\"p8\":{\"name\":\"Kick 8\",\"note\":43},"
    "\"p9\":{\"name\":\"Kick 9\",\"note\":44},\"p10\":{\"name\":\"Kick 10\",\"note\":45},"
    "\"p11\":{\"name\":\"Kick 11\",\"note\":46},\"p12\":{\"name\":\"Kick 12\",\"note\":47},"
    "\"p13\":{\"name\":\"Kick 13\",\"note\":48},\"p14\":{\"name\":\"Kick 14\",\"note\":49},"
    "\"p15\":{\"name\":\"Kick 15\",\"note\":50},\"p16\":{\"name\":\"Kick 16\",\"note\":51}}}";
const char* padsJson()
{
    const char* volatile json = padMapJson;
    return json;
}
#endif

struct Plugin
{
    clap_plugin clap {};
    const clap_host* host = nullptr;
    // Every parameter's value. The audio thread writes it from events; the main thread reads it, and writes it when
    // a state is loaded. The engine notices those at the next block.
    std::atomic<float> values[paramCount];
    std::atomic<bool> mainChanged { false }; // the main thread wrote values (a state, a preset, a flush): look at them
    float applied[paramCount] {};
    Engine engine;
#ifndef MOONBASS_SP16
    Screen screen; // Melodee's page and its host side: the SP-16 build has neither
    const melodee_screen_host_t* hostScreen = nullptr;
#endif
    const clap_host_params* hostParams = nullptr;
    std::atomic<uint64_t> outgoing { 0 }; // the rows the page edited, a bit a row: the host is still to be told
    // Press age is counted in audio frames, never wall time: framesDone is the frames processed so far (the
    // audio thread writes it, the screen thread reads it to stamp a press), so a host asleep between the
    // press and its next block ages the press not at all.
    std::atomic<int64_t> framesDone { 0 }, pressFrame { -1 };
    // A load (setAll) writes its values while this count is odd, and makes it even after them. A block takes the values
    // only from an even count that did not move while it read them: the whole load or none of it, whatever else set
    // mainChanged. `loadTaken` (the audio side's) is the count it last took: a newer one settles every glide.
    std::atomic<uint32_t> loadCount { 0 };
    uint32_t loadTaken = 0;
    double sampleRate = 48000.0;
    std::atomic<uint32_t> hits { 0 };
    std::atomic<float> hitStrength { 1.0f }; // the newest hit's strength (Engine::lastHitStrength), stored before `hits`
    bool valuesMoved = false; // coalesce host automation and MIDI into one repaint per block
    // Values the plug-in set itself (Play's release, a MIDI controller's) that the host refused, a bit a row: a
    // release told again first in the next block or flush, a value after the call's own events. Only process and
    // flush touch it (never a load).
    uint64_t refusedReports = 0;
    // Consecutive process/flush calls in which the host refused a kept report. After `reportPatience` of
    // them the plug-in stops asking, so a permanently refusing host cannot keep it awake forever; the kept
    // reports still ride the next host-initiated block or flush.
    int reportRefusals = 0;
    bool active = false;
#ifdef MOONBASS_SP16
    // The SP-16 page (screen_sp16.h) and what it uses of the host. All main thread, but the redraw flag (any thread)
    // and the edit queue (the main thread writes it; process, or a flush, reads it).
    sp16::Page page16;
    const sixteen_host_screen_t* hostScreen16 = nullptr;
    const clap_host_remote_controls* hostRemote = nullptr;
    const clap_host_timer_support* hostTimer = nullptr;
    const clap_host_state* hostState = nullptr;
    mutable std::atomic<bool> redraw16 { false };
    clap_id timer16 = CLAP_INVALID_ID;
    int gestureRow = -1;       // the row whose drag gesture is open
    bool gestureSent = false;  // its begin is queued (else the drag's values go as plain values)
    bool valueHeld = false;    // a value of it the queue had no room for: sent before its end
    float heldValue = 0.0f;    // that held value, so host automation cannot overwrite it
    bool unsaved16 = false;    // a page edit the host's state is still to be marked dirty for
    std::atomic<uint64_t> outgoing16 { 0 };
    std::atomic<float> outgoing16Val[paramCount] {};
    // The page's edits for the host, in order: gesture begins, values, ends. A value queued before the latest load
    // (its generation) is dropped when sent; the begins and ends around it still go, so each begin has its end.
    struct Edit16
    {
        uint16_t type;
        uint16_t generation;
        clap_id id;
        float value;
    };
    static constexpr uint32_t queue16Size = 256;
    Edit16 queue16[queue16Size] {};
    std::atomic<uint32_t> queue16Write { 0 }, queue16Read { 0 };
    std::atomic<uint16_t> generation16 { 0 };
#endif
};

Plugin& of (const clap_plugin* p) { return *static_cast<Plugin*> (p->plugin_data); }

#ifdef MOONBASS_SP16
// The SP-16 page's redraws, merged (SPEC 9.1): asked once, from any thread, until the next render clears the flag. The
// fences keep each side from missing the other's change on ARM.
void askRedraw16 (const Plugin& p)
{
    std::atomic_thread_fence (std::memory_order_seq_cst);
    if (p.hostScreen16 != nullptr && ! p.redraw16.exchange (true, std::memory_order_relaxed))
        p.hostScreen16->request_redraw (p.host);
}
void clearRedraw16 (const Plugin& p)
{
    p.redraw16.store (false, std::memory_order_relaxed);
    std::atomic_thread_fence (std::memory_order_seq_cst);
}
#endif

#ifdef MOONBASS_SP16
void requestPaint (const Plugin& p) { askRedraw16 (p); }
#else
void requestPaint (const Plugin& p, uint32_t flags = 0)
{
    if (p.hostScreen && p.hostScreen->redraw) p.hostScreen->redraw (p.host, flags);
}
#endif

// Parameters --------------------------------------------------------------------------------------------------

uint32_t paramsCount (const clap_plugin*) { return paramCount; }

bool paramsInfo (const clap_plugin*, uint32_t index, clap_param_info* info)
{
    if (index >= paramCount)
        return false;
    const auto& p = paramTable[index];
    *info = {};
    info->id = p.id;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE | (p.kind != Kind::continuous ? (uint32_t) CLAP_PARAM_IS_STEPPED : 0u)
                | (p.kind == Kind::choice || p.kind == Kind::button ? (uint32_t) CLAP_PARAM_IS_ENUM : 0u);
    std::snprintf (info->name, sizeof (info->name), "%s", p.name);
    std::snprintf (info->module, sizeof (info->module), "%s", p.module);
    info->min_value = p.min;
    info->max_value = p.max;
    info->default_value = p.def;
    return true;
}

bool paramsValue (const clap_plugin* plugin, clap_id id, double* value)
{
    const int index = paramIndex (id);
    if (index < 0 || value == nullptr)
        return false;
    *value = of (plugin).values[index].load (std::memory_order_relaxed);
    return true;
}

bool paramsToText (const clap_plugin*, clap_id id, double value, char* text, uint32_t size)
{
    const int index = paramIndex (id);
    if (index < 0 || text == nullptr || size == 0)
        return false;
    formatParam (paramTable[index], (float) value, text, size);
    return true;
}

bool paramsFromText (const clap_plugin*, clap_id id, const char* text, double* value)
{
    const int index = paramIndex (id);
    if (index < 0 || value == nullptr)
        return false;
    float v = 0.0f;
    if (! parseParam (paramTable[index], text, v))
        return false;
    *value = v;
    return true;
}

// A value the plug-in set itself (a button returning to 0, a MIDI controller, a page edit), told to the host as a
// recordable parameter event.
bool tellHost (const clap_output_events* out, uint32_t time, clap_id id, double value)
{
    if (out == nullptr)
        return false;
    clap_event_param_value back {};
    back.header = { sizeof (back), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
    back.param_id = id;
    back.note_id = back.port_index = back.channel = back.key = -1;
    back.value = value;
    return out->try_push (out, &back.header);
}

// A report the host refused waits for its next block or flush: ask for one, since a host may not run a sleeping
// instrument. Active, a block; not active, a flush. (hdslaveOS and Melodee take every event: this is for other hosts.)
// Bounded: after `reportPatience` consecutive refusals the asking stops (the reports still ride the next
// host-initiated call), mirroring Mystik's NOTE_END patience, so a refusing host cannot spin the wake loop.
constexpr int reportPatience = 64;
void askToReport (Plugin& p)
{
    if (p.reportRefusals >= reportPatience)
        return;
    ++p.reportRefusals;
    if (p.active)
    {
        if (p.host->request_process) p.host->request_process (p.host);
    }
    else if (p.hostParams && p.hostParams->request_flush)
        p.hostParams->request_flush (p.host);
}

// The rows of the momentary buttons (Play): a kept report of one is its release.
constexpr uint64_t buttonRows = []
{
    static_assert (paramCount <= 64);
    uint64_t rows = 0;
    for (uint32_t i = 0; i < paramCount; ++i)
        if (paramTable[i].kind == Kind::button) rows |= uint64_t (1) << i;
    return rows;
}();

// A value the plug-in set itself, told to the host at `time`. Refused (a full queue, or none), its row waits in
// `refusedReports`: a button's release for the start of the next call, a value for the end of this one.
void report (Plugin& p, const clap_output_events* out, uint32_t time, int row, double value)
{
    if (! tellHost (out, time, paramTable[row].id, value))
        p.refusedReports |= uint64_t (1) << row;
}

// The refused reports among `rows`, told again at `time`. A button's release (0, so a retry never presses again) goes
// first in a call, before the call's own events, so the host hears it before a press there, which gets its own
// release. A value goes after the call's own events (`time` a block's last frame, a flush's 0), the value as it is
// then, so a newer value the host sent in the call is the last it hears. Refused again, they wait.
[[gnu::cold, gnu::noinline]] void resendReports (Plugin& p, const clap_output_events* out, uint32_t time, uint64_t rows)
{
    rows &= p.refusedReports;
    while (rows)
    {
        const int row = __builtin_ctzll (rows);
        rows &= rows - 1;
        const double value = paramTable[row].kind == Kind::button ? 0.0 : p.values[row].load (std::memory_order_relaxed);
        if (tellHost (out, time, paramTable[row].id, value))
            p.refusedReports &= ~(uint64_t (1) << row);
    }
}

// The end of a call: the kept values, then, if any report still waits, a request for another call. A flush with no
// output queue while not active asks for nothing, as a host that answered with another such flush would loop; the
// next flush with a queue, or the next block, sends them.
[[gnu::cold, gnu::noinline]] void finishReports (Plugin& p, const clap_output_events* out, uint32_t time)
{
    resendReports (p, out, time, ~buttonRows);
    if (p.refusedReports == 0 && !p.outgoing.load (std::memory_order_relaxed))
        p.reportRefusals = 0; // a call that left nothing refused ends the streak
    if (p.refusedReports && (out || p.active)) askToReport (p);
}

// The rows the host sets in this call's events.
[[gnu::cold, gnu::noinline]] uint64_t hostRows (const clap_input_events* in)
{
    static_assert (paramCount <= 64);
    uint64_t rows = 0;
    for (uint32_t i = 0, count = in ? in->size (in) : 0; i < count; ++i)
    {
        const auto* e = in->get (in, i);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE) continue;
        const int row = paramIndex (reinterpret_cast<const clap_event_param_value*> (e)->param_id);
        if (row >= 0) rows |= uint64_t (1) << row;
    }
    return rows;
}

// Page edits are recordable parameter events, sent at the start of a block or flush. A full output queue keeps them
// for the next one, which the plug-in asks for. A value the host sets in the same call (`in`, still to be applied) is
// the newer one: the page's is dropped, or the host would show it while the engine plays the host's. (An edit made
// after the rows are taken waits for the next call.)
void sendPageValues (Plugin& p, const clap_input_events* in, const clap_output_events* out)
{
    static_assert (paramCount <= 64);
    if (!out || !p.outgoing.load (std::memory_order_relaxed)) return;
    uint64_t rows = p.outgoing.exchange (0, std::memory_order_acquire);
    rows &= ~hostRows (in);
    bool refused = false;
    while (rows)
    {
        const int row = __builtin_ctzll (rows);
        rows &= rows - 1;
        if (!tellHost (out, 0, paramTable[row].id, p.values[row].load (std::memory_order_relaxed)))
        {
            p.outgoing.fetch_or (uint64_t (1) << row, std::memory_order_release);
            refused = true;
        }
    }
    if (refused) askToReport (p);
}

#ifdef MOONBASS_SP16
// The SP-16 page's queued edits, told to the host at the start of a block or flush, and applied on the audio
// thread. Refused, the rest waits, in order, for the next call, which is asked for. Overflow edits (outgoing16) wait
// until queue16 finishes draining so ordering is preserved. Values the host sets in the same call (`in`) are newer than
// all of them: those rows' are dropped, sent or not, and the gestures around them still go.
void send16 (Plugin& p, const clap_input_events* in, const clap_output_events* out)
{
    uint32_t r = p.queue16Read.load (std::memory_order_relaxed);
    const uint32_t w = p.queue16Write.load (std::memory_order_acquire);
    if (r != w || p.outgoing16.load (std::memory_order_relaxed))
        if (const uint64_t rows = hostRows (in))
        {
            for (uint32_t i = r; i != w; ++i)
                if (auto& e = p.queue16[i % Plugin::queue16Size]; e.type == CLAP_EVENT_PARAM_VALUE && e.id != CLAP_INVALID_ID
                                                                  && (rows >> paramIndex (e.id) & 1u))
                    e.id = CLAP_INVALID_ID;
            p.outgoing16.fetch_and (~rows, std::memory_order_acq_rel);
        }
    if (out == nullptr)
        return;
    const uint16_t generation = p.generation16.load (std::memory_order_acquire);
    for (; r != w; ++r)
    {
        const auto& e = p.queue16[r % Plugin::queue16Size];
        bool told;
        if (e.type == CLAP_EVENT_PARAM_VALUE)
        {
            if (e.generation != generation || e.id == CLAP_INVALID_ID) // queued before a load, or the host's own value
                continue;
            told = tellHost (out, 0, e.id, e.value);
            if (told)
            {
                const int row = paramIndex (e.id);
                if (row >= 0)
                {
                    p.valuesMoved |= p.values[row].load (std::memory_order_relaxed) != e.value;
                    p.values[row].store (e.value, std::memory_order_relaxed);
                    p.applied[row] = e.value;
                    p.engine.set (e.id, e.value);
                }
            }
        }
        else
        {
            clap_event_param_gesture g {};
            g.header = { sizeof (g), 0, CLAP_CORE_EVENT_SPACE_ID, e.type, 0 };
            g.param_id = e.id;
            told = out->try_push (out, &g.header);
        }
        if (! told)
        {
            askToReport (p);
            p.queue16Read.store (r, std::memory_order_release);
            return;
        }
    }
    p.queue16Read.store (r, std::memory_order_release);
    if (r == p.queue16Write.load (std::memory_order_acquire) && p.outgoing16.load (std::memory_order_relaxed))
    {
        uint64_t rows = p.outgoing16.exchange (0, std::memory_order_acquire);
        bool refused = false;
        while (rows)
        {
            const int row = __builtin_ctzll (rows);
            rows &= rows - 1;
            const float v = p.outgoing16Val[row].load (std::memory_order_relaxed);
            if (tellHost (out, 0, paramTable[row].id, v))
            {
                p.valuesMoved |= p.values[row].load (std::memory_order_relaxed) != v;
                p.values[row].store (v, std::memory_order_relaxed);
                p.applied[row] = v;
                p.engine.set (paramTable[row].id, v);
            }
            else
            {
                p.outgoing16.fetch_or (uint64_t (1) << row, std::memory_order_release);
                refused = true;
            }
        }
        if (refused) askToReport (p);
    }
}
#endif

// The hardware's MIDI controller map (the ModBase 09's; the MBase 11 shares 100-117): a controller sets its parameter,
// as turning it would, and the host is told. Any MIDI channel: the host's track is the channel.
// 120, 121 and 123 at 0 are MIDI's All Sound Off, Reset All Controllers and All Notes Off, which hosts send on stop
// and panic (Melodee does, on every channel): those stop the sound or do nothing, and never move a parameter.
// `lastFrame` is the block's last frame: an event stamped past the block is applied at its end, and what it
// makes the plug-in tell the host is stamped no later than that.
void controller (Plugin& p, uint32_t time, int number, int value, const clap_output_events* out, uint32_t lastFrame)
{
    using namespace ParamId;
    if (value == 0 && (number == 120 || number == 121 || number == 123))
    {
        if (number == 120)
            p.engine.silence();
        return; // a note has no hold to let go of, and no controller here is MIDI's to reset
    }
    uint32_t id = count;
    float v = (float) value / 127.0f;
    switch (number)
    {
        case 100: id = tune; break;
        case 101: id = pitch; break;
        case 102: id = decay; break;
        case 103: id = harmonics; break;
        case 104: id = pulse; break;
        case 105: id = noise; break;
        case 106: id = attack; break;
        case 107: id = eq; break;
        case 113: id = compression; break;
        case 114: id = gateTime; break;
        // The metal noises: 0 Off, then (Metal Noise 1) 1 Noise, and the rest spread over the patterns to 499.
        case 115: id = metalNoise1, v = value < 2 ? (float) value : 2.0f + std::round ((float) (value - 2) * (float) (metalPatterns - 2) / 125.0f); break;
        case 116: id = metalNoise2, v = value < 1 ? 0.0f : 1.0f + std::round ((float) (value - 1) * (float) (metalPatterns - 1) / 126.0f); break;
        case 117: id = volume; break;
        case 119: id = lfo1Wave, v = (float) std::min (value, 15); break;
        case 120: id = noise2Mask, v = (float) (std::min (value, 15) + 1); break;
        case 121: id = lfo1Int; break;
        case 122: id = lfo1Speed; break;
        case 123: id = lfo2Wave, v = (float) std::min (value, 15); break;
        case 124: id = lfo2Int; break;
        case 125: id = lfo2Speed; break;
        default: return;
    }
    const int index = paramIndex (id);
    const float clamped = clampParam (paramTable[index], v);
    p.valuesMoved |= p.values[index].load (std::memory_order_relaxed) != clamped;
    p.values[index].store (clamped, std::memory_order_relaxed);
    p.applied[index] = clamped;
    p.engine.set (id, clamped);
    report (p, out, std::min (time, lastFrame), index, clamped);
}

// One event: parameter values go to the engine at once; notes trigger it.
void handle (Plugin& p, const clap_event_header* e, const clap_output_events* out, uint32_t lastFrame)
{
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    switch (e->type)
    {
        case CLAP_EVENT_PARAM_VALUE:
        {
            const auto* v = reinterpret_cast<const clap_event_param_value*> (e);
            const int index = paramIndex (v->param_id);
            if (index < 0)
                break;
            const auto& info = paramTable[index];
            const float value = clampParam (info, (float) v->value);
            if (info.kind == Kind::button)
            {
                // A press acts once; the button then reports itself released.
                if (value >= 0.5f)
                {
                    p.engine.press (info.id);
                    report (p, out, std::min (e->time, lastFrame), index, 0.0);
                }
                p.values[index].store (0.0f, std::memory_order_relaxed);
                p.applied[index] = 0.0f;
                break;
            }
            p.valuesMoved |= p.values[index].load (std::memory_order_relaxed) != value;
            p.values[index].store (value, std::memory_order_relaxed);
            p.applied[index] = value;
            p.engine.set (info.id, value);
            break;
        }
        case CLAP_EVENT_NOTE_ON:
        {
            // A note plays the kick, its pitch from its key and Key Range (a note off does nothing: Gate Time is the gate).
            const auto* n = reinterpret_cast<const clap_event_note*> (e);
            if (n->velocity > 0.0 && n->key >= 0 && n->key < 128)
#ifdef MOONBASS_SP16
                p.engine.note (n->key, (float) n->velocity, n->note_id, n->channel, n->port_index);
#else
                p.engine.note (n->key, (float) n->velocity, n->note_id);
#endif
            break;
        }
        case CLAP_EVENT_NOTE_CHOKE:
        {
            // A choke (Melodee's all sound off, a cut group) stops the hit its key played.
            const auto* n = reinterpret_cast<const clap_event_note*> (e);
#ifdef MOONBASS_SP16
            p.engine.choke (n->key, n->note_id, n->channel, n->port_index);
#else
            p.engine.choke (n->key, n->note_id);
#endif
            break;
        }
        case CLAP_EVENT_MIDI:
        {
            const auto* m = reinterpret_cast<const clap_event_midi*> (e);
            if ((m->data[0] & 0xf0) == 0x90 && (m->data[2] & 0x7f) > 0)
#ifdef MOONBASS_SP16
                p.engine.note (m->data[1] & 0x7f, (float) (m->data[2] & 0x7f) / 127.0f, -1, m->data[0] & 0x0f, m->port_index);
#else
                p.engine.note (m->data[1] & 0x7f, (float) (m->data[2] & 0x7f) / 127.0f);
#endif
            else if ((m->data[0] & 0xf0) == 0xb0)
                controller (p, e->time, m->data[1] & 0x7f, m->data[2] & 0x7f, out, lastFrame);
            break;
        }
        default: break;
    }
}

void paramsFlush (const clap_plugin* plugin, const clap_input_events* in, const clap_output_events* out)
{
    auto& p = of (plugin);
#ifdef MOONBASS_SP16
    send16 (p, in, out);
    if (p.queue16Read.load (std::memory_order_relaxed) == p.queue16Write.load (std::memory_order_acquire))
        sendPageValues (p, in, out);
#else
    sendPageValues (p, in, out);
#endif
    if (p.refusedReports & buttonRows) // kept releases first, before the flush's own events
        resendReports (p, out, 0, buttonRows);
    bool changed = false;
    const uint32_t count = in ? in->size (in) : 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* e = in->get (in, i);
        // Outside process the engine is not running: only values are kept (a button's press does nothing). Not
        // active, the engine takes them now, as setAll() does; active, at the next block.
        if (e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* v = reinterpret_cast<const clap_event_param_value*> (e);
            const int index = paramIndex (v->param_id);
            if (index >= 0 && paramTable[index].kind == Kind::button)
            {
                // A press does nothing here, but the button still reports itself released, as it does in a block,
                // so the host's copy does not stay pressed.
                if (clampParam (paramTable[index], (float) v->value) >= 0.5f)
                    report (p, out, 0, index, 0.0);
            }
            else if (index >= 0)
            {
                const float value = clampParam (paramTable[index], (float) v->value);
                changed |= p.values[index].exchange (value, std::memory_order_relaxed) != value;
                if (p.active)
                    p.mainChanged.store (true, std::memory_order_release);
                else
                    p.applied[index] = value, p.engine.set (paramTable[index].id, value);
            }
        }
    }
    if (p.refusedReports) // kept values after the flush's own events
        finishReports (p, out, 0);
    if (changed) requestPaint (p);
}

const clap_plugin_params paramsExtension { paramsCount, paramsInfo, paramsValue, paramsToText, paramsFromText, paramsFlush };

// State: "MOON", a version, the number of values, then (id, value) pairs; unknown ids are skipped, missing ones keep
// their defaults, so a state saved by a later build at this version still loads. Another version is refused.
constexpr char stateTag[4] = { 'M', 'O', 'O', 'N' };
constexpr uint32_t stateVersion = 1;

bool writeAll (const clap_ostream* s, const void* data, uint64_t size)
{
    const auto* at = static_cast<const uint8_t*> (data);
    while (size > 0)
    {
        const int64_t n = s->write (s, at, size);
        if (n <= 0)
            return false;
        at += n;
        size -= (uint64_t) n;
    }
    return true;
}

bool readAll (const clap_istream* s, void* data, uint64_t size)
{
    auto* at = static_cast<uint8_t*> (data);
    while (size > 0)
    {
        const int64_t n = s->read (s, at, size);
        if (n <= 0)
            return false;
        at += n;
        size -= (uint64_t) n;
    }
    return true;
}

#ifdef MOONBASS_SP16
// The SP-16 page's edits (main thread) --------------------------------------------------------------------------

uint32_t room16 (const Plugin& p)
{
    return Plugin::queue16Size - (p.queue16Write.load (std::memory_order_relaxed) - p.queue16Read.load (std::memory_order_acquire));
}

void queue16 (Plugin& p, uint16_t type, int row, float value = 0.0f)
{
    const uint32_t w = p.queue16Write.load (std::memory_order_relaxed);
    p.queue16[w % Plugin::queue16Size] = { type, p.generation16.load (std::memory_order_relaxed), paramTable[row].id, value };
    p.queue16Write.store (w + 1, std::memory_order_release);
}

// The open drag's gesture ends: the value the queue had no room for first (unless a load replaced it), then the end.
void endGesture16 (Plugin& p, bool sendHeld)
{
    if (p.gestureRow < 0)
        return;
    if (p.gestureSent)
    {
        if (p.valueHeld && sendHeld)
            queue16 (p, CLAP_EVENT_PARAM_VALUE, p.gestureRow, p.heldValue);
        queue16 (p, CLAP_EVENT_PARAM_GESTURE_END, p.gestureRow);
    }
    p.gestureRow = -1, p.gestureSent = p.valueHeld = false;
}

// The host is asked to take what is queued: a flush (or its next block), and a block (a sleeping instrument wakes).
void wake16 (const Plugin& p)
{
    if (p.hostParams != nullptr && p.hostParams->request_flush != nullptr)
        p.hostParams->request_flush (p.host);
    if (p.host->request_process != nullptr)
        p.host->request_process (p.host);
}

// The host's state is marked unsaved once an edit is done: a drag at its end, any other edit at once.
void markDirty16 (Plugin& p)
{
    if (! p.unsaved16 || p.gestureRow >= 0)
        return;
    p.unsaved16 = false;
    if (p.hostState != nullptr && p.hostState->mark_dirty != nullptr)
        p.hostState->mark_dirty (p.host);
}

// What the page asked: the kick played (as the MPC page's push: stamped in audio frames, sounded at the next block's
// frame 0); a drag's gesture begun or ended; a value set, which the engine takes at the next block and the host is
// told of, in the drag's gesture or in one of its own. Room is kept for every begin's end: a drag whose values find
// the queue full sends its last value before its end, and an edit with no room for a gesture goes as a plain value.
void apply16 (Plugin& p, const sp16::Page::Input& in, bool suggest)
{
    bool wake = false;
    if (in.press)
    {
        p.pressFrame.store (p.framesDone.load (std::memory_order_relaxed), std::memory_order_release);
        if (p.host->request_process != nullptr)
            p.host->request_process (p.host);
    }
    if (in.begin >= 0)
    {
        endGesture16 (p, true);
        p.gestureRow = in.begin;
        p.gestureSent = room16 (p) >= 3; // its begin, a value and its end
        p.valueHeld = false;
        if (p.gestureSent)
            queue16 (p, CLAP_EVENT_PARAM_GESTURE_BEGIN, in.begin);
        wake = true;
    }
    if (in.row >= 0)
    {
        const int row = in.row;
        const float v = clampParam (paramTable[row], in.value);
        if (! p.active)
        {
            p.values[row].store (v, std::memory_order_relaxed);
            p.applied[row] = v;
            p.engine.set (paramTable[row].id, v);
        }
        if (p.gestureRow == row && p.gestureSent)
        {
            p.valueHeld = room16 (p) < 3; // two places kept: the drag's last value and its end
            if (p.valueHeld)
                p.heldValue = v;
            else
            {
                p.outgoing16.fetch_and (~(uint64_t (1) << row), std::memory_order_acq_rel);
                queue16 (p, CLAP_EVENT_PARAM_VALUE, row, v);
            }
        }
        else if (p.gestureRow != row && room16 (p) >= 3)
        {
            p.outgoing16.fetch_and (~(uint64_t (1) << row), std::memory_order_acq_rel);
            queue16 (p, CLAP_EVENT_PARAM_GESTURE_BEGIN, row);
            queue16 (p, CLAP_EVENT_PARAM_VALUE, row, v);
            queue16 (p, CLAP_EVENT_PARAM_GESTURE_END, row);
        }
        else
        {
            p.outgoing16Val[row].store (v, std::memory_order_relaxed);
            p.outgoing16.fetch_or (uint64_t (1) << row, std::memory_order_release);
        }
        p.unsaved16 = true;
        wake = true;
    }
    if (in.end >= 0 && in.end == p.gestureRow)
    {
        endGesture16 (p, true);
        wake = true;
    }
    if (wake)
        wake16 (p);
    markDirty16 (p);
    if (in.pageChosen && suggest && p.hostRemote != nullptr && p.hostRemote->suggest_page != nullptr)
        p.hostRemote->suggest_page (p.host, p.page16.pageId());
}

// A load (main thread) replaces the page's edits: values queued before it are dropped, and a drag in progress ends
// there (its later moves change nothing).
void loaded16 (Plugin& p)
{
    p.generation16.fetch_add (1, std::memory_order_release);
    p.outgoing16.store (0, std::memory_order_relaxed);
    (void) p.page16.cancelDrag();
    if (p.gestureRow >= 0)
    {
        endGesture16 (p, false);
        wake16 (p);
    }
    p.unsaved16 = false;
}
#endif

// Test builds only (`make` with HDSLAVE_LOAD_HOOK, for tests/host.cpp): a host offering this extension is called at
// each step of a load, and runs a block there, as an audio thread may while the main thread loads. The shipped build
// has no hook.
#ifdef HDSLAVE_LOAD_HOOK
struct LoadHook { void (*point) (const clap_host* host, int step); };
#define LOAD_POINT(p, step) do { const auto* hook_ = (p).host != nullptr ? static_cast<const LoadHook*> ((p).host->get_extension ((p).host, "hdslave.test.load-point")) : nullptr; \
                                 if (hook_ != nullptr) hook_->point ((p).host, step); } while (0)
#else
#define LOAD_POINT(p, step) do {} while (0)
#endif

// Every value at once, from the main thread (a state or a preset loaded).
void setAll (Plugin& p, const float* values)
{
#ifdef MOONBASS_SP16
    loaded16 (p);
#endif
    LOAD_POINT (p, 1);
    const uint32_t count = p.loadCount.load (std::memory_order_relaxed);
    p.loadCount.store (count + 1, std::memory_order_relaxed); // odd: being written
    std::atomic_thread_fence (std::memory_order_release);     // ... before any value is
    p.outgoing.store (0, std::memory_order_relaxed);
    p.pressFrame.store (-1, std::memory_order_relaxed);
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        if (paramTable[i].id == ParamId::volume)
            LOAD_POINT (p, 2); // part of them written: those before Volume
        p.values[i].store (values[i], std::memory_order_relaxed);
    }
    LOAD_POINT (p, 3);
    p.loadCount.store (count + 2, std::memory_order_release); // even: whole, and settled by the block that takes it
    LOAD_POINT (p, 4);
    p.mainChanged.store (true, std::memory_order_release);
    if (! p.active) // not processing: the engine takes them now; otherwise at the next block
        for (uint32_t i = 0; i < paramCount; ++i)
            p.applied[i] = values[i], p.engine.set (paramTable[i].id, values[i]);
    requestPaint (p);
    LOAD_POINT (p, 5);
}

bool stateSave (const clap_plugin* plugin, const clap_ostream* stream)
{
    if (stream == nullptr)
        return false;
    auto& p = of (plugin);
    const uint32_t header[2] = { stateVersion, paramCount };
    if (! writeAll (stream, stateTag, 4) || ! writeAll (stream, header, sizeof (header)))
        return false;
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        const struct { uint32_t id; float value; } pair { paramTable[i].id, p.values[i].load (std::memory_order_relaxed) };
        if (! writeAll (stream, &pair, sizeof (pair)))
            return false;
    }
    return true;
}

bool stateLoad (const clap_plugin* plugin, const clap_istream* stream)
{
    if (stream == nullptr)
        return false;
    auto& p = of (plugin);
    char tag[4] = {};
    uint32_t header[2] = {};
    // Only the version this build writes is accepted: a future version's pairs are not guessed at, and a
    // refused load changes nothing. (Within v1, unknown ids are skipped, so a later v1 state still loads.)
    if (! readAll (stream, tag, 4) || std::memcmp (tag, stateTag, 4) != 0 || ! readAll (stream, header, sizeof (header))
        || header[0] != stateVersion || header[1] > 4096)
        return false;
    float loaded[paramCount];
    for (uint32_t i = 0; i < paramCount; ++i)
        loaded[i] = paramTable[i].def;
    // Sparse v1 states used All Keys when they omitted Key Range.
#ifdef MOONBASS_SP16
    loaded[paramIndex (ParamId::splitMode)] = splitAnyNote;
#else
    loaded[ParamId::splitMode] = splitAnyNote;
#endif
    for (uint32_t i = 0; i < header[1]; ++i)
    {
        struct { uint32_t id; float value; } pair {};
        if (! readAll (stream, &pair, sizeof (pair)))
            return false;
        const int index = paramIndex (pair.id);
        if (index >= 0 && paramTable[index].kind != Kind::button)
            loaded[index] = clampParam (paramTable[index], pair.value);
    }
    setAll (p, loaded);
    return true;
}

const clap_plugin_state stateExtension { stateSave, stateLoad };

// Presets (presets.h): inside the plug-in, listed by the preset-discovery factory below and loaded by their key.
// A preset sets every value, as a state does; then the host is told the values moved.
bool presetFromLocation (const clap_plugin* plugin, uint32_t kind, const char*, const char* key)
{
    auto& p = of (plugin);
    const Preset* preset = kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN ? findPreset (key) : nullptr;
    const auto* hostPresets = static_cast<const clap_host_preset_load*> (p.host->get_extension (p.host, CLAP_EXT_PRESET_LOAD));
    if (preset == nullptr)
    {
        if (hostPresets != nullptr && hostPresets->on_error != nullptr)
            hostPresets->on_error (p.host, kind, nullptr, key, 0, "no such preset");
        return false;
    }
    float values[paramCount];
    presetValuesOf (*preset, values);
    setAll (p, values);
    if (p.hostParams != nullptr && p.hostParams->rescan != nullptr) // cached at init, as elsewhere
        p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_VALUES);
    if (hostPresets != nullptr && hostPresets->loaded != nullptr)
        hostPresets->loaded (p.host, kind, nullptr, key);
    return true;
}

const clap_plugin_preset_load presetExtension { presetFromLocation };

// Ports: no audio in, one stereo out (the same signal both sides: Melodee plays a mono port on the left only), one
// note input (CLAP notes or MIDI, with the controller map).
uint32_t audioCount (const clap_plugin*, bool input) { return input ? 0 : 1; }
bool audioGet (const clap_plugin*, uint32_t index, bool input, clap_audio_port_info* info)
{
    if (input || index != 0)
        return false;
    *info = {};
    info->id = 0;
    std::snprintf (info->name, sizeof (info->name), "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports audioExtension { audioCount, audioGet };

uint32_t noteCount (const clap_plugin*, bool input) { return input ? 1 : 0; }
bool noteGet (const clap_plugin*, uint32_t index, bool input, clap_note_port_info* info)
{
    if (! input || index != 0)
        return false;
    *info = {};
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf (info->name, sizeof (info->name), "Notes");
    return true;
}
const clap_plugin_note_ports noteExtension { noteCount, noteGet };

// The plug-in -------------------------------------------------------------------------------------------------

bool pluginInit (const clap_plugin* plugin)
{
    auto& p = of (plugin);
#ifndef MOONBASS_SP16
    (void) padsJson();
    p.hostScreen = static_cast<const melodee_screen_host_t*> (p.host->get_extension (p.host, MELODEE_SCREEN_CLAP_HOST));
#endif
    p.hostParams = static_cast<const clap_host_params*> (p.host->get_extension (p.host, CLAP_EXT_PARAMS));
#ifdef MOONBASS_SP16
    const auto* screen16 = static_cast<const sixteen_host_screen_t*> (p.host->get_extension (p.host, SIXTEEN_EXT_SCREEN_HOST));
    if (screen16 != nullptr && screen16->struct_size >= offsetof (sixteen_host_screen_t, request_redraw) + sizeof (screen16->request_redraw)
        && screen16->version == SIXTEEN_SCREEN_VERSION && screen16->request_redraw != nullptr)
        p.hostScreen16 = screen16;
    p.hostRemote = static_cast<const clap_host_remote_controls*> (p.host->get_extension (p.host, CLAP_EXT_REMOTE_CONTROLS));
    if (p.hostRemote == nullptr)
        p.hostRemote = static_cast<const clap_host_remote_controls*> (p.host->get_extension (p.host, CLAP_EXT_REMOTE_CONTROLS_COMPAT));
    p.hostTimer = static_cast<const clap_host_timer_support*> (p.host->get_extension (p.host, CLAP_EXT_TIMER_SUPPORT));
    p.hostState = static_cast<const clap_host_state*> (p.host->get_extension (p.host, CLAP_EXT_STATE));
#endif
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        p.values[i].store (paramTable[i].def, std::memory_order_relaxed);
        p.applied[i] = paramTable[i].def;
        p.engine.set (paramTable[i].id, paramTable[i].def);
    }
    return true;
}

void pluginDestroy (const clap_plugin* plugin)
{
    auto* p = &of (plugin);
#ifdef MOONBASS_SP16
    if (p->timer16 != CLAP_INVALID_ID && p->hostTimer != nullptr && p->hostTimer->unregister_timer != nullptr)
        p->hostTimer->unregister_timer (p->host, p->timer16); // a page the host left open (it should close it first)
#endif
    p->~Plugin();
    ::operator delete (p, std::align_val_t (64));
}

#ifdef MOONBASS_SP16
void syncPending (Plugin& p, bool settle)
{
    if (p.mainChanged.exchange (false, std::memory_order_acquire))
    {
        const uint32_t count = p.loadCount.load (std::memory_order_acquire);
        float now[paramCount];
        for (uint32_t i = 0; i < paramCount; ++i)
            now[i] = p.values[i].load (std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_acquire);
        if ((count & 1u) != 0 || p.loadCount.load (std::memory_order_relaxed) != count)
            p.mainChanged.store (true, std::memory_order_relaxed);
        else
        {
            for (uint32_t i = 0; i < paramCount; ++i)
                if (now[i] != p.applied[i] && paramTable[i].kind != Kind::button)
                    p.applied[i] = now[i], p.engine.set (paramTable[i].id, now[i]);
            if (count != p.loadTaken)
            {
                p.loadTaken = count;
                if (settle) p.engine.settle();
            }
        }
    }
}
#endif

bool pluginActivate (const clap_plugin* plugin, double rate, uint32_t, uint32_t maxFrames)
{
    auto& p = of (plugin);
    if (! std::isfinite (rate) || rate <= 0.0) // the engine divides by the rate: no rate, no activation
        return false;
    p.sampleRate = rate;
    p.framesDone.store (0, std::memory_order_relaxed); // the engine's frame count restarts in prepare
    p.pressFrame.store (-1, std::memory_order_relaxed);
#ifdef MOONBASS_SP16
    syncPending (p, false);
#endif
    p.engine.prepare (rate, maxFrames);
    p.active = true;
    return true;
}

void pluginDeactivate (const clap_plugin* plugin) { of (plugin).active = false; }
bool pluginStart (const clap_plugin*) { return true; }
void pluginStop (const clap_plugin*) {}
void pluginReset (const clap_plugin* plugin)
{
#ifdef MOONBASS_SP16
    auto& p = of (plugin);
    syncPending (p, false);
    p.pressFrame.store (-1, std::memory_order_relaxed);
    p.engine.reset();
#else
    of (plugin).engine.reset();
#endif
}

// Denormals: flush them to zero for the block (the filter and envelopes decay into them), as the FPU had it after.
struct FlushDenormals
{
#if defined(__aarch64__)
    uint64_t saved;
    FlushDenormals() { asm volatile ("mrs %0, fpcr" : "=r"(saved)); asm volatile ("msr fpcr, %0" ::"r"(saved | (1ull << 24))); }
    ~FlushDenormals() { asm volatile ("msr fpcr, %0" ::"r"(saved)); }
#elif defined(__arm__)
    // The SP-16's Cortex-A9: FPSCR.FZ, the flush-to-zero the 64-bit path asks of FPCR (whatever the host left set).
    uint32_t saved;
    FlushDenormals() { asm volatile ("vmrs %0, fpscr" : "=r"(saved)); asm volatile ("vmsr fpscr, %0" ::"r"(saved | (1u << 24)) : "memory"); }
    ~FlushDenormals() { asm volatile ("vmsr fpscr, %0" ::"r"(saved) : "memory"); }
#elif defined(__SSE__)
    unsigned saved;
    FlushDenormals() { saved = __builtin_ia32_stmxcsr(); __builtin_ia32_ldmxcsr (saved | 0x8040); }
    ~FlushDenormals() { __builtin_ia32_ldmxcsr (saved); }
#endif
};

clap_process_status pluginProcess (const clap_plugin* plugin, const clap_process* process)
{
    auto& p = of (plugin);
    FlushDenormals flush;
    const uint32_t frames = process->frames_count;
    if (process->audio_outputs_count < 1 || process->audio_outputs == nullptr
        || process->audio_outputs[0].channel_count < 1 || process->audio_outputs[0].data32 == nullptr
        || process->audio_outputs[0].data32[0] == nullptr)
        return CLAP_PROCESS_ERROR;
#ifdef MOONBASS_SP16
    process->audio_outputs[0].constant_mask = 0;
#endif
    const int64_t blockStart = p.framesDone.load (std::memory_order_relaxed);
    const uint32_t lastFrame = frames > 0 ? frames - 1 : 0;
    float* left = process->audio_outputs[0].data32[0];
    float* right = process->audio_outputs[0].channel_count > 1 ? process->audio_outputs[0].data32[1] : nullptr;

    // Values the main thread changed (a state loaded while playing): looked through only when it wrote some. They are
    // taken only if no load was writing while this block read them; otherwise none are, and a later block takes them
    // all. A load among them settles every glide now, sounding or not: the loaded sound from this block.
    if (p.mainChanged.exchange (false, std::memory_order_acquire))
    {
        const uint32_t count = p.loadCount.load (std::memory_order_acquire);
        float now[paramCount];
        for (uint32_t i = 0; i < paramCount; ++i)
            now[i] = p.values[i].load (std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_acquire);
        if ((count & 1u) != 0 || p.loadCount.load (std::memory_order_relaxed) != count)
            p.mainChanged.store (true, std::memory_order_relaxed); // a load is being written: none of it yet
        else
        {
            for (uint32_t i = 0; i < paramCount; ++i)
                if (now[i] != p.applied[i] && paramTable[i].kind != Kind::button)
                    p.applied[i] = now[i], p.engine.set (paramTable[i].id, now[i]);
            if (count != p.loadTaken)
                p.loadTaken = count, p.engine.settle();
        }
    }

#ifdef MOONBASS_SP16
    send16 (p, process->in_events, process->out_events);
    if (p.queue16Read.load (std::memory_order_relaxed) == p.queue16Write.load (std::memory_order_acquire))
        sendPageValues (p, process->in_events, process->out_events);
#else
    sendPageValues (p, process->in_events, process->out_events);
#endif
    if (p.refusedReports & buttonRows) // rare: kept releases first, at frame 0, before the block's own events
        resendReports (p, process->out_events, 0, buttonRows);

    // Events at the block's first frame come first, the transport after them: a setting the host sends with Play is
    // in place for what Play does (a synced LFO taking its place in the song).
    const auto* in = process->in_events;
    const uint32_t count = in != nullptr ? in->size (in) : 0;
    uint32_t next = 0;
    for (; next < count && in->get (in, next)->time == 0; ++next)
        handle (p, in->get (in, next), process->out_events, lastFrame);

    // A page press sits with the frame-0 events, the same as a note: never after the transport, so a press
    // delivered with Play sounds as a host Play at frame 0 does. Its age counts audio frames since it was
    // stamped (half a second of them at most): a host asleep in between processed none, so the press still
    // auditions once at this block, however much wall time passed.
    if (p.pressFrame.load (std::memory_order_relaxed) >= 0)
    {
        const int64_t pressed = p.pressFrame.exchange (-1, std::memory_order_acquire);
        if (pressed >= 0 && blockStart - pressed <= (int64_t) (p.sampleRate * 0.5))
            p.engine.press (ParamId::play);
    }

    // The host's transport: the tempo for the LFOs whose Clock follows it, the song's place for those in step with it.
    if (const auto* t = process->transport)
    {
        const bool playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
        const bool placed = (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
        // A tempo that is no number, or none, is 120; the rest is held to 1-1000 BPM (an infinite one would make the
        // synced LFOs' places NaN, and the EQ would keep it).
        const bool tempo = (t->flags & CLAP_TRANSPORT_HAS_TEMPO) && std::isfinite (t->tempo) && t->tempo > 0.0;
        const double bpm = tempo ? std::min (std::max (t->tempo, 1.0), 1000.0) : 120.0;
        const double beats = placed ? (double) t->song_pos_beats / (double) CLAP_BEATTIME_FACTOR : 0.0;
        p.engine.transport (playing, placed, beats, bpm, frames);
    }
    else
        p.engine.transport (false, false, 0.0, 120.0, frames);

    uint32_t done = 0;
    while (done < frames)
    {
        // Every event due by now, then sound up to the next one.
        while (next < count)
        {
            const auto* e = in->get (in, next);
            if (e->time > done)
                break;
            handle (p, e, process->out_events, lastFrame);
            ++next;
        }
        uint32_t until = frames;
        if (next < count)
            until = std::min<uint32_t> (frames, std::max<uint32_t> (in->get (in, next)->time, done + 1));
        p.engine.render (left + done, right ? right + done : nullptr, until - done);
        done = until;
    }
    for (; next < count; ++next) // events stamped past the block (a host's mistake): applied at its end
        handle (p, in->get (in, next), process->out_events, lastFrame);
    if (p.refusedReports) // rare: kept values after the block's own events, at its last frame
        finishReports (p, process->out_events, lastFrame);
    p.framesDone.store (blockStart + (int64_t) frames, std::memory_order_release);
#ifndef MOONBASS_SP16
    if (p.hostScreen && (p.valuesMoved || p.hits.load (std::memory_order_relaxed) != p.engine.hitCount()))
    {
        p.hitStrength.store (p.engine.lastHitStrength(), std::memory_order_relaxed);
        p.hits.store (p.engine.hitCount(), std::memory_order_release);
        requestPaint (p);
    }
#else
    // The SP-16 page: the hits it shows and the values it draws, whatever host draws it (v1 hosts never ask).
    if (p.valuesMoved || p.hits.load (std::memory_order_relaxed) != p.engine.hitCount())
    {
        p.hitStrength.store (p.engine.lastHitStrength(), std::memory_order_relaxed);
        p.hits.store (p.engine.hitCount(), std::memory_order_release);
        askRedraw16 (p);
    }
#endif
    p.valuesMoved = false;
    // Never "sleep": a synced LFO must hear the next Play, which is no event. (Melodee puts an idle instrument to sleep
    // itself, and the engine does no work once the kick has died away.)
    return CLAP_PROCESS_CONTINUE;
}

#ifndef MOONBASS_SP16
// Melodee's page ---------------------------------------------------------------------------------------------
bool screenDraw (const void* plugin, const melodee_screen_frame_t* c)
{
    if (!plugin || !c || !c->pixels || c->area != MELODEE_SCREEN_PAGE || c->width != hdui::width || c->height != hdui::height || c->stride < c->width)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    const uint32_t hits = p.hits.load (std::memory_order_acquire);
    const bool drew = p.screen.paint (*c, p.values, hits, p.hitStrength.load (std::memory_order_relaxed));
    if (p.screen.animating()) requestPaint (p); // the next frame even after audio processing stops
    return drew;
}

bool screenInput (const void* plugin, const melodee_screen_input_t* e)
{
    if (!plugin || !e) return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    uint32_t flags = 0;
    switch (e->kind)
    {
        case MELODEE_SCREEN_STEP:
            p.screen.navigate (e->value);
            break;
        case MELODEE_SCREEN_PUSH:
            p.pressFrame.store (p.framesDone.load (std::memory_order_relaxed), std::memory_order_release);
            if (p.host->request_process) p.host->request_process (p.host);
            flags = MELODEE_SCREEN_RUN;
            break;
        case MELODEE_SCREEN_WHEEL:
        {
            const int row = p.screen.firstRow();
            const auto& par = paramTable[row];
            const float before = p.values[row].load (std::memory_order_relaxed);
            const float step = par.kind == Kind::continuous ? (par.max - par.min) / (e->shift ? 1024.0f : 128.0f) : 1.0f;
            const float v = clampParam (par, before + e->value * step);
            if (v == before) return true;
            p.values[row].store (v, std::memory_order_relaxed);
            p.mainChanged.store (true, std::memory_order_release);
            p.outgoing.fetch_or (uint64_t (1) << row, std::memory_order_release);
            if (p.hostParams && p.hostParams->rescan) p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_VALUES);
            if (p.hostParams && p.hostParams->request_flush) p.hostParams->request_flush (p.host);
            if (p.host->request_process) p.host->request_process (p.host);
            flags = MELODEE_SCREEN_RUN;
            break;
        }
        default: return false;
    }
    requestPaint (p, flags);
    return true;
}

void screenControls (const void* plugin, uint32_t ids[3])
{
    if (!plugin || !ids) return;
    of (static_cast<const clap_plugin*> (plugin)).screen.knobs (ids);
}
const melodee_screen_t screenExtension { screenDraw, screenInput, screenControls };
#else
// The SP-16 page: org.sixteen.screen/2 and /1, the remote-controls pages, the timer ---------------------------
constexpr uint32_t frameMs16 = 33; // the timer's period; it asks for a frame only while something moves

void open16 (Plugin& p, bool v2)
{
    if (! p.page16.open())
        return; // no memory for the globe: the page stays blank
    clearRedraw16 (p); // a request made while the page was closed was ignored: ask again
    if (v2 && p.timer16 == CLAP_INVALID_ID && p.hostTimer != nullptr && p.hostTimer->register_timer != nullptr)
    {
        clap_id id = CLAP_INVALID_ID;
        if (p.hostTimer->register_timer (p.host, frameMs16, &id))
            p.timer16 = id;
    }
    if (v2 && p.hostRemote != nullptr && p.hostRemote->suggest_page != nullptr)
        p.hostRemote->suggest_page (p.host, p.page16.pageId());
    if (v2) askRedraw16 (p);
}

void close16 (Plugin& p)
{
    if (p.timer16 != CLAP_INVALID_ID && p.hostTimer != nullptr && p.hostTimer->unregister_timer != nullptr)
        p.hostTimer->unregister_timer (p.host, p.timer16);
    p.timer16 = CLAP_INVALID_ID;
    if (p.page16.opened())
        apply16 (p, p.page16.close(), false); // a drag in progress ends with the page
}

Plugin* plugin16 (const void* plugin) { return plugin != nullptr ? &of (static_cast<const clap_plugin*> (plugin)) : nullptr; }

bool touch16 (const void* plugin, int32_t phase, int32_t x, int32_t y, bool v2)
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || ! p->page16.opened() || phase < SIXTEEN_TOUCH_DOWN || phase > SIXTEEN_TOUCH_UP)
        return false;
    sp16::Page::Input in;
    const bool used = p->page16.touch (phase, x, y, p->values, in);
    apply16 (*p, in, v2);
    if (in.end >= 0) askRedraw16 (*p);
    return used;
}

bool turn16 (const void* plugin, int32_t delta, bool v2)
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || ! p->page16.opened())
        return false;
    const auto in = p->page16.turn (delta);
    apply16 (*p, in, v2);
    return in.pageChosen;
}

bool push16 (const void* plugin, bool v2)
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || ! p->page16.opened())
        return false;
    apply16 (*p, p->page16.push(), v2);
    return true;
}

bool preferredSize16 (const void*, uint16_t* w, uint16_t* h)
{
    if (w == nullptr || h == nullptr)
        return false;
    *w = sp16::width, *h = sp16::height;
    return true;
}
void onOpen16 (const void* plugin, uint16_t, uint16_t)
{
    if (Plugin* p = plugin16 (plugin)) open16 (*p, true);
}
void onClose16 (const void* plugin)
{
    if (Plugin* p = plugin16 (plugin)) close16 (*p);
}
uint32_t render16 (const void* plugin, const sixteen_screen_surface_t* s, bool force, sixteen_screen_rect_t* dirty, uint32_t maxDirty)
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || s == nullptr || s->struct_size < offsetof (sixteen_screen_surface_t, now_ms) + sizeof (s->now_ms)
        || s->version != SIXTEEN_SCREEN_VERSION || s->pixels == nullptr || s->stride < s->width || dirty == nullptr || maxDirty == 0)
        return 0;
    clearRedraw16 (*p); // before the values are read
    const uint32_t hits = p->hits.load (std::memory_order_acquire);
    const uint32_t n = p->page16.render (s->pixels, s->width, s->height, s->stride, s->now_ms, force, p->values, hits,
                                         p->hitStrength.load (std::memory_order_relaxed), dirty,
                                         std::min<uint32_t> (maxDirty, SIXTEEN_SCREEN_MAX_DIRTY));
    if (p->timer16 == CLAP_INVALID_ID && p->page16.animating (hits))
        askRedraw16 (*p); // no timer: each moving frame asks for the next
    return n;
}
bool touchV2 (const void* plugin, int32_t phase, int32_t x, int32_t y) { return touch16 (plugin, phase, x, y, true); }
bool turnV2 (const void* plugin, int32_t delta) { return turn16 (plugin, delta, true); }
bool pushV2 (const void* plugin) { return push16 (plugin, true); }
const sixteen_plugin_screen_t screen16Extension { sizeof (sixteen_plugin_screen_t), SIXTEEN_SCREEN_VERSION, preferredSize16, onOpen16, onClose16,
                                                   render16, touchV2, turnV2, pushV2 };

// Version 1 (frozen): a fixed 780 x 285 canvas the host renders every frame; the encoders follow knobs().
void onOpenV1 (const void* plugin)
{
    if (Plugin* p = plugin16 (plugin)) open16 (*p, false);
}
bool renderV1 (const void* plugin, const sixteen_screen_surface_v1_t* s, bool force)
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || s == nullptr || s->pixels == nullptr || s->width != SIXTEEN_SCREEN_V1_WIDTH || s->height != SIXTEEN_SCREEN_V1_HEIGHT
        || s->stride < s->width)
        return false;
    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
    return p->page16.render (s->pixels, s->width, s->height, s->stride, s->now_ms, force, p->values, p->hits.load (std::memory_order_acquire),
                             p->hitStrength.load (std::memory_order_relaxed), dirty, SIXTEEN_SCREEN_MAX_DIRTY) > 0;
}
bool touchV1 (const void* plugin, int32_t phase, int32_t x, int32_t y) { return touch16 (plugin, phase, x, y, false); }
bool turnV1 (const void* plugin, int32_t delta) { return turn16 (plugin, delta, false); }
bool pushV1 (const void* plugin) { return push16 (plugin, false); }
bool knobsV1 (const void* plugin, uint32_t ids[SIXTEEN_SCREEN_V1_KNOB_COUNT], char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE])
{
    Plugin* p = plugin16 (plugin);
    if (p == nullptr || ids == nullptr || tab == nullptr)
        return false;
    p->page16.knobs (ids, tab, SIXTEEN_SCREEN_V1_TAB_NAME_SIZE);
    return true;
}
const sixteen_plugin_screen_v1_t screen16V1Extension { onOpenV1, onClose16, renderV1, touchV1, turnV1, pushV1, knobsV1 };

uint32_t remoteCount16 (const clap_plugin*) { return sp16::remotePageCount; }
bool remoteGet16 (const clap_plugin*, uint32_t index, clap_remote_controls_page_t* page) { return sp16::Page::remotePage (index, page); }
const clap_plugin_remote_controls remoteExtension16 { remoteCount16, remoteGet16 };

void onTimer16 (const clap_plugin* plugin, clap_id id)
{
    auto& p = of (plugin);
    if (id == p.timer16 && p.page16.animating (p.hits.load (std::memory_order_acquire)))
        askRedraw16 (p);
}
const clap_plugin_timer_support timerExtension16 { onTimer16 };
#endif

const void* pluginExtension (const clap_plugin*, const char* id)
{
    if (id == nullptr) return nullptr;
#ifdef MOONBASS_SP16
    if (std::strcmp (id, SIXTEEN_EXT_SCREEN) == 0) return &screen16Extension;
    if (std::strcmp (id, SIXTEEN_EXT_SCREEN_V1) == 0) return &screen16V1Extension;
    if (std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS) == 0 || std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS_COMPAT) == 0) return &remoteExtension16;
    if (std::strcmp (id, CLAP_EXT_TIMER_SUPPORT) == 0) return &timerExtension16;
#else
    if (std::strcmp (id, MELODEE_SCREEN_CLAP) == 0) return &screenExtension;
#endif
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &paramsExtension;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &stateExtension;
    if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &audioExtension;
    if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0) return &noteExtension;
    if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0) return &presetExtension;
    return nullptr;
}

void pluginMainThread (const clap_plugin*) {}

// Factory -----------------------------------------------------------------------------------------------------

uint32_t factoryCount (const clap_plugin_factory*) { return 1; }
const clap_plugin_descriptor* factoryDescriptor (const clap_plugin_factory*, uint32_t index) { return index == 0 ? &descriptor : nullptr; }

const clap_plugin* factoryCreate (const clap_plugin_factory*, const clap_host* host, const char* id)
{
    if (host == nullptr || id == nullptr || ! clap_version_is_compatible (host->clap_version) || std::strcmp (id, descriptor.id) != 0)
        return nullptr;
    void* memory = ::operator new (sizeof (Plugin), std::align_val_t (64), std::nothrow);
    if (memory == nullptr)
        return nullptr;
    auto* p = new (memory) Plugin();
    p->host = host;
    p->clap = { &descriptor, p, pluginInit, pluginDestroy, pluginActivate, pluginDeactivate, pluginStart, pluginStop,
                pluginReset, pluginProcess, pluginExtension, pluginMainThread };
    return &p->clap;
}

const clap_plugin_factory factory { factoryCount, factoryDescriptor, factoryCreate };

// Preset discovery: one provider, one location inside the plug-in, the presets of presets.h. Nothing to allocate:
// the provider is a constant.
const clap_preset_discovery_provider_descriptor presetProviderDescriptor { CLAP_VERSION, "com.hdslave.moonbass.presets",
                                                                           "hdslave MoonBass presets", "hdslave" };

bool providerInit (const clap_preset_discovery_provider* provider)
{
    const auto* indexer = static_cast<const clap_preset_discovery_indexer*> (provider->provider_data);
    const clap_preset_discovery_location location { CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "Factory",
                                                    CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr };
    return indexer->declare_location (indexer, &location);
}

void providerDestroy (const clap_preset_discovery_provider* provider) { delete provider; }

bool providerMetadata (const clap_preset_discovery_provider*, uint32_t kind, const char*, const clap_preset_discovery_metadata_receiver* r)
{
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN)
        return false;
    const clap_universal_plugin_id plugin { "clap", descriptor.id };
    for (const auto& preset : presetTable)
    {
        if (! r->begin_preset (r, preset.name, preset.key))
            break;
        r->add_plugin_id (r, &plugin);
        r->set_flags (r, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
        r->add_creator (r, "hdslave");
    }
    return true;
}

const void* providerExtension (const clap_preset_discovery_provider*, const char*) { return nullptr; }

uint32_t presetFactoryCount (const clap_preset_discovery_factory*) { return 1; }
const clap_preset_discovery_provider_descriptor* presetFactoryDescriptor (const clap_preset_discovery_factory*, uint32_t index)
{
    return index == 0 ? &presetProviderDescriptor : nullptr;
}
const clap_preset_discovery_provider* presetFactoryCreate (const clap_preset_discovery_factory*, const clap_preset_discovery_indexer* indexer,
                                                           const char* id)
{
    if (indexer == nullptr || id == nullptr || std::strcmp (id, presetProviderDescriptor.id) != 0)
        return nullptr;
    // provider_data holds the indexer, which init() declares the location to.
    return new (std::nothrow) clap_preset_discovery_provider { &presetProviderDescriptor, const_cast<clap_preset_discovery_indexer*> (indexer),
                                                               providerInit, providerDestroy, providerMetadata, providerExtension };
}

const clap_preset_discovery_factory presetFactory { presetFactoryCount, presetFactoryDescriptor, presetFactoryCreate };

bool entryInit (const char*) { return true; }
void entryDeinit() {}
const void* entryFactory (const char* id)
{
    if (id == nullptr) return nullptr;
    if (std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0) return &factory;
    if (std::strcmp (id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 || std::strcmp (id, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0)
        return &presetFactory;
    return nullptr;
}
} // namespace
} // namespace moonbass

extern "C" CLAP_EXPORT const clap_plugin_entry clap_entry { CLAP_VERSION, moonbass::entryInit, moonbass::entryDeinit, moonbass::entryFactory };
