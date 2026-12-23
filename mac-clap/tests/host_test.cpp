#include <clap/clap.h>
#include "state_rescan.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern "C"
{
typedef struct hdslave_desktop_debug_api
{
    uint32_t version;
    bool (*ui_open) (const clap_plugin_t* plugin);
    void (*ui_close) (const clap_plugin_t* plugin);
    const uint32_t* (*ui_render) (const clap_plugin_t* plugin, int w, int h, int scale, int* physW, int* physH);
    void (*ui_mouse) (const clap_plugin_t* plugin, int kind, float x, float y, int button, uint32_t mods, float delta, int clicks);
    int (*preset_count) (const clap_plugin_t* plugin);
    bool (*preset_load) (const clap_plugin_t* plugin, int index);
    double (*ms_per_full_render) (const clap_plugin_t* plugin, int w, int h, int scale);
    // Version 2.
    void (*panel_set) (const clap_plugin_t* plugin, clap_id id, double value);
    const char* (*preset_key) (const clap_plugin_t* plugin, int index);
    clap_id (*ui_hover_param) (const clap_plugin_t* plugin);
} hdslave_desktop_debug_api_t;
}

namespace
{
constexpr uint64_t kHostCanary = 0x4844534C5544494Full;

struct StrictHostCtx
{
    uint64_t canary = kHostCanary;
    const clap_host_t* expectedHost = nullptr;
    int badHostCalls = 0;
    int paramRescans = 0;
    int flushRequests = 0;
    int presetLoadedCalls = 0;
    int stateDirtyCalls = 0;
    int callbackRequests = 0;
    int processRequests = 0;
    clap_id openGesture = CLAP_INVALID_ID;
    uint32_t lastOutTime = 0;
    int bareParamValues = 0;
    int outParamValues = 0;
};

void checkHostPtr (const clap_host_t* h, const char* fn)
{
    if (!h || !h->host_data)
    {
        std::fprintf (stderr, "FAIL: %s called with null host/host_data!\n", fn);
        std::abort();
    }
    auto* ctx = static_cast<StrictHostCtx*> (h->host_data);
    if (ctx->canary != kHostCanary || h != ctx->expectedHost)
    {
        std::fprintf (stderr, "FAIL: %s called with WRONG clap_host pointer (proxy leak — causes FL Studio crash)!\n", fn);
        std::abort();
    }
}

void CLAP_ABI hParamsRescan (const clap_host_t* h, clap_param_rescan_flags)
{
    checkHostPtr (h, "host_params.rescan");
    ++static_cast<StrictHostCtx*> (h->host_data)->paramRescans;
}
void CLAP_ABI hParamsClear (const clap_host_t* h, clap_id, clap_param_clear_flags)
{
    checkHostPtr (h, "host_params.clear");
}
void CLAP_ABI hParamsFlush (const clap_host_t* h)
{
    checkHostPtr (h, "host_params.request_flush");
    ++static_cast<StrictHostCtx*> (h->host_data)->flushRequests;
}
const clap_host_params_t kHostParams { hParamsRescan, hParamsClear, hParamsFlush };

void CLAP_ABI hPresetError (const clap_host_t* h, uint32_t, const char* loc, const char* key, int32_t, const char*)
{
    checkHostPtr (h, "host_preset_load.on_error");
    if (!loc || !key)
    {
        std::fprintf (stderr, "FAIL: host_preset_load.on_error received NULL string!\n");
        std::abort();
    }
}
void CLAP_ABI hPresetLoaded (const clap_host_t* h, uint32_t, const char* loc, const char* key)
{
    checkHostPtr (h, "host_preset_load.loaded");
    if (!loc || !key)
    {
        std::fprintf (stderr, "FAIL: host_preset_load.loaded received NULL location/key (crashes FL Studio)!\n");
        std::abort();
    }
    ++static_cast<StrictHostCtx*> (h->host_data)->presetLoadedCalls;
}
const clap_host_preset_load_t kHostPresetLoad { hPresetError, hPresetLoaded };

void CLAP_ABI hStateDirty (const clap_host_t* h)
{
    checkHostPtr (h, "host_state.mark_dirty");
    ++static_cast<StrictHostCtx*> (h->host_data)->stateDirtyCalls;
}
const clap_host_state_t kHostState { hStateDirty };

const void* CLAP_ABI hostGetExtension (const clap_host_t* h, const char* id)
{
    checkHostPtr (h, "host.get_extension");
    if (!id) return nullptr;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &kHostParams;
    if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0) return &kHostPresetLoad;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &kHostState;
    return nullptr;
}
void CLAP_ABI hostRequestRestart (const clap_host_t* h) { checkHostPtr (h, "host.request_restart"); }
void CLAP_ABI hostRequestProcess (const clap_host_t* h)
{
    checkHostPtr (h, "host.request_process");
    ++static_cast<StrictHostCtx*> (h->host_data)->processRequests;
}
void CLAP_ABI hostRequestCallback (const clap_host_t* h)
{
    checkHostPtr (h, "host.request_callback");
    ++static_cast<StrictHostCtx*> (h->host_data)->callbackRequests;
}

uint32_t CLAP_ABI emptyInSize (const clap_input_events_t*) { return 0; }
const clap_event_header_t* CLAP_ABI emptyInGet (const clap_input_events_t*, uint32_t) { return nullptr; }
bool CLAP_ABI strictOutPush (const clap_output_events_t* list, const clap_event_header_t* h)
{
    auto* ctx = static_cast<StrictHostCtx*> (list->ctx);
    if (!ctx || !h) return false;
    if (h->time < ctx->lastOutTime)
    {
        std::fprintf (stderr, "FAIL: out_events non-monotonic time (%u < %u)!\n", h->time, ctx->lastOutTime);
        std::abort();
    }
    ctx->lastOutTime = h->time;
    if (h->space_id == CLAP_CORE_EVENT_SPACE_ID)
    {
        if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
            ctx->openGesture = reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id;
        else if (h->type == CLAP_EVENT_PARAM_GESTURE_END)
            ctx->openGesture = CLAP_INVALID_ID;
        else if (h->type == CLAP_EVENT_PARAM_VALUE)
        {
            ++ctx->outParamValues;
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (h);
            if (ctx->openGesture != pv->param_id)
            {
                ++ctx->bareParamValues;
                std::fprintf (stderr, "FAIL: bare CLAP_EVENT_PARAM_VALUE without gesture (id=%u)!\n", pv->param_id);
                std::abort();
            }
        }
    }
    return true;
}

struct MemStream
{
    std::vector<uint8_t> data;
    size_t readPos = 0;

    static int64_t CLAP_ABI write (const clap_ostream_t* s, const void* buf, uint64_t size)
    {
        auto* self = static_cast<MemStream*> (s->ctx);
        const auto* b = static_cast<const uint8_t*> (buf);
        self->data.insert (self->data.end(), b, b + size);
        return int64_t (size);
    }

    static int64_t CLAP_ABI read (const clap_istream_t* s, void* buf, uint64_t size)
    {
        auto* self = static_cast<MemStream*> (s->ctx);
        size_t avail = (self->readPos < self->data.size()) ? (self->data.size() - self->readPos) : 0;
        size_t n = avail < size ? avail : size_t (size);
        if (n > 0)
        {
            std::memcpy (buf, self->data.data() + self->readPos, n);
            self->readPos += n;
        }
        return int64_t (n);
    }
};

void writePpm (const std::string& path, const uint32_t* argb, int w, int h)
{
    FILE* f = std::fopen (path.c_str(), "wb");
    if (!f) return;
    std::fprintf (f, "P6\n%d %d\n255\n", w, h);
    std::vector<uint8_t> row (size_t (w) * 3);
    for (int y = 0; y < h; ++y)
    {
        const uint32_t* src = argb + size_t (y) * size_t (w);
        for (int x = 0; x < w; ++x)
        {
            const uint32_t p = src[x];
            row[size_t (x) * 3 + 0] = uint8_t ((p >> 16) & 0xFFu);
            row[size_t (x) * 3 + 1] = uint8_t ((p >> 8) & 0xFFu);
            row[size_t (x) * 3 + 2] = uint8_t (p & 0xFFu);
        }
        std::fwrite (row.data(), 1, row.size(), f);
    }
    std::fclose (f);
}

// Reports the host refuses (0.1.9). A desktop host may refuse an output event when its queue is full, and may flush a
// plug-in that is not active. A refused report is kept and sent once: Play's release first in the next block or
// flush, a value a MIDI controller set after the call's own events (the value then). The plug-in asks to be run (not
// active: flushed) again; a flush with no queue while not active asks for nothing; Play pressed through a flush does
// nothing but reports its release.

// The host's output queue, full for one parameter's events (gestures too) when `refused` names it.
struct ReportOut
{
    std::vector<std::pair<clap_id, double>> values;
    std::vector<uint32_t> times, flags;
    clap_id refused = CLAP_INVALID_ID;
    clap_id open = CLAP_INVALID_ID;
    bool bare = false; // a value outside its gesture
    clap_output_events_t list { this, push };

    static bool CLAP_ABI push (const clap_output_events_t* l, const clap_event_header_t* h)
    {
        auto* self = static_cast<ReportOut*> (l->ctx);
        if (!self || !h || h->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
        if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || h->type == CLAP_EVENT_PARAM_GESTURE_END)
        {
            const auto* g = reinterpret_cast<const clap_event_param_gesture_t*> (h);
            if (g->param_id == self->refused) return false;
            self->open = h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? g->param_id : CLAP_INVALID_ID;
            return true;
        }
        if (h->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*> (h);
            if (v->param_id == self->refused) return false;
            self->bare |= v->param_id != self->open;
            self->values.push_back ({ v->param_id, v->value });
            self->times.push_back (h->time);
            self->flags.push_back (h->flags);
        }
        return true;
    }
    size_t count (clap_id id, double value) const
    {
        return (size_t) std::count (values.begin(), values.end(), std::pair<clap_id, double> { id, value });
    }
    size_t countOf (clap_id id) const
    {
        return (size_t) std::count_if (values.begin(), values.end(), [id] (const auto& v) { return v.first == id; });
    }
    double lastOf (clap_id id) const
    {
        for (size_t i = values.size(); i-- > 0;)
            if (values[i].first == id) return values[i].second;
        return std::nan ("");
    }
    // Every report of `id` recordable (no flags) and at frame `time` (a kept release goes first in its block or flush,
    // at 0; a kept value after the call's own events, at a block's last frame or a flush's 0).
    bool plainAt (clap_id id, uint32_t time) const
    {
        for (size_t i = 0; i < values.size(); ++i)
            if (values[i].first == id && (flags[i] != 0 || times[i] != time)) return false;
        return true;
    }
};

struct InEvents
{
    union Any
    {
        clap_event_header_t header;
        clap_event_param_value_t param;
        clap_event_midi_t midi;
    };
    std::vector<Any> list;
    clap_input_events_t in { this, size, get };
    static uint32_t CLAP_ABI size (const clap_input_events_t* l) { return (uint32_t) static_cast<const InEvents*> (l->ctx)->list.size(); }
    static const clap_event_header_t* CLAP_ABI get (const clap_input_events_t* l, uint32_t i)
    {
        return &static_cast<const InEvents*> (l->ctx)->list[i].header;
    }
    void param (uint32_t time, clap_id id, double value)
    {
        Any a;
        std::memset (&a, 0, sizeof (a));
        a.param.header = { sizeof (clap_event_param_value_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        a.param.param_id = id;
        a.param.note_id = a.param.port_index = a.param.channel = a.param.key = -1;
        a.param.value = value;
        list.push_back (a);
    }
    void midi (uint32_t time, uint8_t status, uint8_t a1, uint8_t a2)
    {
        Any a;
        std::memset (&a, 0, sizeof (a));
        a.midi.header = { sizeof (clap_event_midi_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
        a.midi.data[0] = status, a.midi.data[1] = a1, a.midi.data[2] = a2;
        list.push_back (a);
    }
};

// One wrapped plug-in on its own strict host.
struct Wrapped
{
    StrictHostCtx ctx {};
    clap_host_t host { CLAP_VERSION, &ctx, "hdslave-strict-host", "hdslave", "", "1.0.0",
                       hostGetExtension, hostRequestRestart, hostRequestProcess, hostRequestCallback };
    const clap_plugin_t* plug = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    clap_id play = CLAP_INVALID_ID, tune = CLAP_INVALID_ID;
    bool active = false;

    Wrapped (const clap_plugin_factory_t* factory, const char* id)
    {
        ctx.expectedHost = &host;
        plug = factory->create_plugin (factory, &host, id);
        if (!plug || !plug->init (plug)) return;
        params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
        for (uint32_t i = 0; params && i < params->count (plug); ++i)
        {
            clap_param_info_t info {};
            if (!params->get_info (plug, i, &info)) continue;
            if (std::strcmp (info.name, "Play") == 0) play = info.id;
            if (std::strcmp (info.name, "Tune") == 0) tune = info.id;
        }
        start();
    }
    ~Wrapped()
    {
        if (!plug) return;
        stop();
        plug->destroy (plug);
    }
    bool ok() const { return plug && params && state && play != CLAP_INVALID_ID && tune != CLAP_INVALID_ID; }
    bool start()
    {
        active = plug->activate (plug, 48000.0, 32, 512) && plug->start_processing (plug);
        return active;
    }
    void stop()
    {
        if (!active) return;
        plug->stop_processing (plug);
        plug->deactivate (plug);
        active = false;
    }
    // A 256-frame block, its left channel added to `heard`.
    void block (InEvents* events, ReportOut& out, std::vector<float>& heard)
    {
        InEvents none;
        float l[256] {}, r[256] {};
        float* outs[2] = { l, r };
        clap_audio_buffer_t buffer { outs, nullptr, 2, 0, 0 };
        clap_process_t proc {};
        proc.frames_count = 256;
        proc.audio_outputs = &buffer;
        proc.audio_outputs_count = 1;
        proc.in_events = events ? &events->in : &none.in;
        proc.out_events = &out.list;
        plug->process (plug, &proc);
        heard.insert (heard.end(), l, l + 256);
    }
    void flush (InEvents* events, ReportOut* out)
    {
        InEvents none;
        params->flush (plug, events ? &events->in : &none.in, out ? &out->list : nullptr);
    }
    double value (clap_id id)
    {
        double v = -1.0;
        params->get_value (plug, id, &v);
        return v;
    }
};

float peakOf (const std::vector<float>& x)
{
    float p = 0.0f;
    for (float v : x) p = std::max (p, std::fabs (v));
    return p;
}

int reportFailures = 0, reportChecks = 0;
#define RCHECK(c) do { ++reportChecks; if (!(c)) { ++reportFailures; std::fprintf (stderr, "FAIL host_test.cpp:%d  %s\n", __LINE__, #c); } } while (0)

// Play's own release, refused in a block and the blocks after it: sent once at the first block or flush with room
// (inactive by then, too), and the retries never press Play again: the sound is the same as when it was taken at once.
void testReleaseRetry (const clap_plugin_factory_t* factory, const char* id)
{
    for (int retry = 0; retry < 3; ++retry) // the next block; a flush; a flush while not active
    {
        std::vector<float> heard[2];
        for (int refuse = 0; refuse < 2; ++refuse)
        {
            Wrapped w (factory, id);
            RCHECK (w.ok() && w.active);
            if (!w.ok()) return;
            ReportOut out;
            out.refused = refuse ? w.play : CLAP_INVALID_ID;
            InEvents press;
            press.param (5, w.play, 1.0);
            const int before = w.ctx.processRequests;
            w.block (&press, out, heard[refuse]);
            for (int b = 0; b < 8; ++b) w.block (nullptr, out, heard[refuse]);
            RCHECK (out.values.size() == (refuse ? 0u : 1u));
            if (refuse) RCHECK (w.ctx.processRequests > before);
            out.refused = CLAP_INVALID_ID;
            if (retry == 2) w.stop();
            if (retry != 0) w.flush (nullptr, &out);
            if (retry == 2) RCHECK (w.start());
            for (int b = 0; b < 30; ++b) w.block (nullptr, out, heard[refuse]);
            RCHECK (out.values.size() == 1 && out.count (w.play, 0.0) == 1);
            if (refuse) RCHECK (out.plainAt (w.play, 0));
            RCHECK (!out.bare && w.value (w.play) == 0.0);
        }
        RCHECK (peakOf (heard[0]) > 0.1f);
        RCHECK (heard[0] == heard[1]);
    }
}

// An inactive flush with no output queue keeps a waiting report and asks for no flush from inside it (a host that
// answered with another such flush would loop): the next flush with a queue sends it.
void testNullFlushNoLoop (const clap_plugin_factory_t* factory, const char* id)
{
    Wrapped w (factory, id);
    RCHECK (w.ok());
    if (!w.ok()) return;
    ReportOut out;
    out.refused = w.play;
    InEvents press;
    press.param (0, w.play, 1.0);
    std::vector<float> heard;
    w.block (&press, out, heard);
    w.stop();
    const int before = w.ctx.flushRequests;
    w.flush (nullptr, nullptr);
    w.flush (&press, nullptr); // another press, with nowhere to report its release
    RCHECK (w.ctx.flushRequests == before);
    out.refused = CLAP_INVALID_ID;
    w.flush (nullptr, &out);
    RCHECK (out.values.size() == 1 && out.count (w.play, 0.0) == 1 && out.plainAt (w.play, 0));
}

// Play pressed through a flush does nothing, active or not, but reports itself released, as it does in a block, so a
// host's copy never stays pressed. Refused, the release waits for the next call, which the plug-in asks for. A value
// under 0.5 is no press and reports nothing.
void testFlushRelease (const clap_plugin_factory_t* factory, const char* id)
{
    for (int active = 0; active < 2; ++active)
        for (int refuse = 0; refuse < 2; ++refuse)
        {
            Wrapped w (factory, id);
            RCHECK (w.ok());
            if (!w.ok()) return;
            if (!active) w.stop();
            ReportOut out;
            out.refused = refuse ? w.play : CLAP_INVALID_ID;
            InEvents press, soft;
            press.param (0, w.play, 1.0);
            soft.param (0, w.play, 0.4);
            const int processBefore = w.ctx.processRequests, flushesBefore = w.ctx.flushRequests;
            w.flush (&press, &out);
            if (refuse)
            {
                RCHECK (out.values.empty());
                RCHECK (active ? w.ctx.processRequests > processBefore : w.ctx.flushRequests > flushesBefore);
                out.refused = CLAP_INVALID_ID;
                w.flush (nullptr, &out);
            }
            RCHECK (out.values.size() == 1 && out.count (w.play, 0.0) == 1 && out.plainAt (w.play, 0));
            w.flush (&soft, &out);
            RCHECK (out.values.size() == 1);
            if (!active) RCHECK (w.start());
            std::vector<float> heard;
            for (int b = 0; b < 20; ++b) w.block (nullptr, out, heard);
            RCHECK (peakOf (heard) == 0.0f); // the press did not act, then or later
            RCHECK (out.values.size() == 1 && !out.bare);
        }
}

// A value a MIDI controller set, refused: kept and sent at the next block, the latest value once; refused again, asked
// for again.
void testControllerRetry (const clap_plugin_factory_t* factory, const char* id)
{
    Wrapped w (factory, id);
    RCHECK (w.ok());
    if (!w.ok()) return;
    ReportOut out;
    out.refused = w.tune;
    InEvents cc;
    cc.midi (3, 0xb0, 100, 64);
    cc.midi (9, 0xb0, 100, 127);
    std::vector<float> heard;
    int before = w.ctx.processRequests;
    w.block (&cc, out, heard);
    RCHECK (w.ctx.processRequests > before && out.values.empty() && w.value (w.tune) == 1.0);
    before = w.ctx.processRequests;
    w.block (nullptr, out, heard); // still full
    RCHECK (w.ctx.processRequests > before && out.values.empty());
    out.refused = CLAP_INVALID_ID;
    for (int b = 0; b < 4; ++b) w.block (nullptr, out, heard);
    RCHECK (out.values.size() == 1 && out.count (w.tune, 1.0) == 1 && out.plainAt (w.tune, 255) && !out.bare);
}

// A refused report never lands after the host's own newer value. A controller sets Tune and the queue refuses its
// report; in the next call (a block, or a flush) the host sets Tune itself at frame 0, with room in the queue. The
// last Tune the host hears is the plug-in's own.
void testRetryAfterHostValue (const clap_plugin_factory_t* factory, const char* id)
{
    for (int viaFlush = 0; viaFlush < 2; ++viaFlush)
    {
        Wrapped w (factory, id);
        RCHECK (w.ok());
        if (!w.ok()) return;
        ReportOut out;
        out.refused = w.tune;
        InEvents cc, host;
        cc.midi (3, 0xb0, 100, 38);
        host.param (0, w.tune, 1.0);
        std::vector<float> heard;
        w.block (&cc, out, heard);
        RCHECK (out.values.empty() && w.value (w.tune) == 38.0f / 127.0f);
        out.refused = CLAP_INVALID_ID;
        if (viaFlush)
            w.flush (&host, &out);
        else
            w.block (&host, out, heard);
        for (int b = 0; b < 4; ++b) w.block (nullptr, out, heard);
        RCHECK (w.value (w.tune) == 1.0);
        const double told = out.countOf (w.tune) ? out.lastOf (w.tune) : 1.0; // told nothing: the host's own value
        RCHECK (told == w.value (w.tune) && !out.bare);
    }
}

// A state or preset loaded while Play's refused release waits does not lose it: the next block sends it.
void testLoadKeepsRelease (const clap_plugin_factory_t* factory, const char* id)
{
    Wrapped w (factory, id);
    RCHECK (w.ok());
    if (!w.ok()) return;
    MemStream saved;
    clap_ostream_t os { &saved, MemStream::write };
    RCHECK (w.state->save (w.plug, &os));
    ReportOut out;
    out.refused = w.play;
    InEvents press;
    press.param (0, w.play, 1.0);
    std::vector<float> heard;
    w.block (&press, out, heard);
    RCHECK (out.values.empty());
    clap_istream_t is { &saved, MemStream::read };
    RCHECK (w.state->load (w.plug, &is));
    out.refused = CLAP_INVALID_ID;
    w.block (nullptr, out, heard);
    RCHECK (out.values.size() == 1 && out.count (w.play, 0.0) == 1 && !out.bare);
}

// A kept release goes first in the next call, before the call's own events. Play's release is refused in one block,
// and again at the next block's start; then, with room, the host presses Play at frame 3 of a block. For Play the host
// hears 0 at frame 0 and 0 at frame 3, nothing else, so its copy goes back to 0 between the two presses.
void testReleaseBeforeNextPress (const clap_plugin_factory_t* factory, const char* id)
{
    Wrapped w (factory, id);
    RCHECK (w.ok());
    if (!w.ok()) return;
    ReportOut out;
    out.refused = w.play;
    InEvents first, again;
    first.param (5, w.play, 1.0);
    again.param (3, w.play, 1.0);
    std::vector<float> heard;
    w.block (&first, out, heard);
    w.block (nullptr, out, heard);
    RCHECK (out.values.empty());
    out.refused = CLAP_INVALID_ID;
    w.block (&again, out, heard);
    std::vector<uint32_t> times;
    for (size_t i = 0; i < out.values.size(); ++i)
        if (out.values[i].first == w.play)
        {
            RCHECK (out.values[i].second == 0.0 && out.flags[i] == 0);
            times.push_back (out.times[i]);
        }
    RCHECK ((times == std::vector<uint32_t> { 0, 3 }));
    RCHECK (std::is_sorted (out.times.begin(), out.times.end()) && !out.bare);
}

bool testReportRetries (const clap_plugin_factory_t* factory, const char* id)
{
    reportFailures = reportChecks = 0;
    testReleaseRetry (factory, id);
    testNullFlushNoLoop (factory, id);
    testFlushRelease (factory, id);
    testControllerRetry (factory, id);
    testRetryAfterHostValue (factory, id);
    testLoadKeepsRelease (factory, id);
    testReleaseBeforeNextPress (factory, id);
    std::printf ("%s  report retries: %d checks, %d failed\n", reportFailures == 0 ? "PASS" : "FAIL", reportChecks, reportFailures);
    return reportFailures == 0;
}

std::string resolveBinaryPath (const std::string& clapPath, std::string& baseOut)
{
    size_t slash = clapPath.find_last_of ("/\\");
    std::string base = (slash == std::string::npos) ? clapPath : clapPath.substr (slash + 1);
    if (base.size() > 5 && base.substr (base.size() - 5) == ".clap")
        base = base.substr (0, base.size() - 5);
    baseOut = base;
#ifdef __APPLE__
    return clapPath + "/Contents/MacOS/" + base;
#else
    return clapPath;
#endif
}

// What a test block told the host, passed on to the strict host's checks: its values, and its gestures, each
// begun once and ended once.
struct ToldHost
{
    StrictHostCtx* ctx;
    std::vector<std::pair<clap_id, double>> values;
    std::set<clap_id> open;
    bool unpaired = false;
    static bool CLAP_ABI push (const clap_output_events_t* list, const clap_event_header_t* h)
    {
        auto* self = static_cast<ToldHost*> (list->ctx);
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (h);
            self->values.emplace_back (pv->param_id, pv->value);
        }
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
            self->unpaired |= !self->open.insert (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id).second;
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_GESTURE_END)
            self->unpaired |= self->open.erase (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id) == 0;
        const clap_output_events_t strict { self->ctx, strictOutPush };
        return strictOutPush (&strict, h);
    }
};

// A panel edit still queued (no block or flush has taken it yet) when a state or a preset loads is dropped: neither
// applied over the load nor told to the host. That holds for a state with or without the desktop header, the panel's
// preset pick, the host's preset load, and a flush while inactive. An edit made after the load lands, and so does one
// queued before a load that fails. A drag held across a load does not write its old value back, and every gesture
// the host was told of ends.
bool testQueuedPanelEdits (const clap_plugin_t* plug, const hdslave_desktop_debug_api_t* dbg, StrictHostCtx& ctx,
                           uint32_t gw, uint32_t gh)
{
    const auto* params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
    const auto* presetLoad = static_cast<const clap_plugin_preset_load_t*> (plug->get_extension (plug, CLAP_EXT_PRESET_LOAD));
    if (!params || !state || dbg->version < 2 || !dbg->panel_set || !dbg->preset_key || !dbg->ui_hover_param)
    {
        std::fprintf (stderr, "FAIL: no panel_set test hook\n");
        return false;
    }
    // Parameters the panel can set to either end of their range.
    std::vector<clap_param_info_t> usable;
    for (uint32_t i = 0; i < params->count (plug); ++i)
    {
        clap_param_info_t info {};
        if (params->get_info (plug, i, &info) && (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0
            && (info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) == 0 && info.max_value > info.min_value)
            usable.push_back (info);
    }
    if (usable.empty())
    {
        std::fprintf (stderr, "FAIL: no parameter for the queued-edit test\n");
        return false;
    }
    auto value = [&] (const clap_param_info_t& p) { double v = 0.0; params->get_value (plug, p.id, &v); return v; };
    auto other = [] (const clap_param_info_t& p, double v) { return v - p.min_value < p.max_value - v ? p.max_value : p.min_value; };
    auto same = [] (const clap_param_info_t& p, double a, double b) { return std::fabs (a - b) <= 1.0e-6 * (p.max_value - p.min_value); };
    float inL[256] {}, inR[256] {}, outL[256] {}, outR[256] {};
    float* inPtrs[2] = { inL, inR };
    float* outPtrs[2] = { outL, outR };
    clap_audio_buffer_t inBuf { inPtrs, nullptr, 2, 0, 0 };
    clap_audio_buffer_t outBuf { outPtrs, nullptr, 2, 0, 0 };
    clap_input_events_t none { nullptr, emptyInSize, emptyInGet };
    ToldHost told { &ctx, {} };
    clap_output_events_t out { &told, ToldHost::push };
    int64_t steady = 1 << 20;
    auto block = [&] {
        ctx.lastOutTime = 0;
        told.values.clear();
        clap_process_t proc {};
        proc.steady_time = steady;
        steady += 256;
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &none;
        proc.out_events = &out;
        plug->process (plug, &proc);
        if (plug->on_main_thread) plug->on_main_thread (plug);
    };
    auto flush = [&] {
        ctx.lastOutTime = 0;
        told.values.clear();
        params->flush (plug, &none, &out);
    };
    auto save = [&] { MemStream m; clap_ostream_t os { &m, MemStream::write }; state->save (plug, &os); return m; };
    auto load = [&] (MemStream m) { m.readPos = 0; clap_istream_t is { &m, MemStream::read }; return state->load (plug, &is); };
    // The plug-in's own state inside the desktop one (an MPC state): after "HDSD", a version and its size.
    auto innerOf = [] (const MemStream& m) {
        MemStream inner;
        uint32_t size = 0;
        if (m.data.size() >= 12 && std::memcmp (m.data.data(), "HDSD", 4) == 0)
        {
            std::memcpy (&size, m.data.data() + 8, 4);
            if (m.data.size() >= size_t (12) + size)
                inner.data.assign (m.data.begin() + 12, m.data.begin() + 12 + long (size));
        }
        return inner;
    };
    auto toldHost = [&] (const clap_param_info_t& p, double v) {
        for (const auto& [id, told] : told.values)
            if (id == p.id && std::fabs (told - v) <= 1.0e-6 * (p.max_value - p.min_value)) return true;
        return false;
    };
    bool ok = true;
    auto check = [&] (bool c, const char* what, const clap_param_info_t& p) {
        if (!c) std::fprintf (stderr, "FAIL: %s (%s)\n", what, p.name);
        ok = ok && c;
    };
    // Dropped: the value is the loaded one, and the host was not told the edit.
    auto dropped = [&] (const clap_param_info_t& p, double loaded, double edit, const char* what) {
        check (same (p, value (p), loaded) && !toldHost (p, edit), what, p);
        check (told.open.empty() && !told.unpaired, "a gesture left open", p);
    };
    // Landed: the value is the edit's, and the host was told it.
    auto landed = [&] (const clap_param_info_t& p, double edit, const char* what) {
        check (same (p, value (p), edit) && toldHost (p, edit), what, p);
        check (told.open.empty() && !told.unpaired, "a gesture left open", p);
    };

    // States, with and without the desktop header, and one that fails to load.
    const auto& info = usable.front();
    block();
    const double kept = value (info);
    const MemStream saved = save();
    dbg->panel_set (plug, info.id, other (info, kept));
    check (load (saved), "state load", info);
    block();
    dropped (info, kept, other (info, kept), "a panel edit queued before a state load was not dropped");
    dbg->panel_set (plug, info.id, other (info, kept));
    block();
    landed (info, other (info, kept), "a panel edit made after a state load did not land");
    const MemStream inner = innerOf (saved);
    check (!inner.data.empty(), "no plug-in state inside the desktop state", info);
    dbg->panel_set (plug, info.id, other (info, kept));
    check (load (inner), "state load without the desktop header", info);
    block();
    dropped (info, kept, other (info, kept), "a panel edit queued before a state load without the desktop header was not dropped");
    MemStream junk;
    junk.data.assign (64, 0x5a);
    dbg->panel_set (plug, info.id, other (info, kept));
    check (!load (junk), "a state of junk loaded", info);
    block();
    landed (info, other (info, kept), "a panel edit queued before a state load that failed was dropped");

    // Presets: the panel's pick, the host's load, and a host load that fails.
    if (dbg->preset_count (plug) > 0)
    {
        // A parameter the preset sets: a sound may keep some as they are (Reverie's keeps its chord section).
        const clap_param_info_t* set = nullptr;
        double preset = 0.0;
        for (const auto& p : usable)
        {
            check (dbg->preset_load (plug, 0), "preset load", p);
            block();
            preset = value (p);
            dbg->panel_set (plug, p.id, other (p, preset));
            block();
            check (dbg->preset_load (plug, 0), "preset load", p);
            block();
            if (same (p, value (p), preset))
            {
                set = &p;
                break;
            }
        }
        if (!set)
            check (false, "no parameter the first preset sets", info);
        else
        {
            dbg->panel_set (plug, set->id, other (*set, preset));
            check (dbg->preset_load (plug, 0), "preset load", *set);
            block();
            dropped (*set, preset, other (*set, preset), "a panel edit queued before a panel preset pick was not dropped");
            dbg->panel_set (plug, set->id, other (*set, preset));
            block();
            landed (*set, other (*set, preset), "a panel edit made after a preset pick did not land");
            const char* key = dbg->preset_key (plug, 0);
            check (presetLoad != nullptr && key != nullptr, "no preset-load extension or key", *set);
            if (presetLoad && key)
            {
                dbg->panel_set (plug, set->id, other (*set, preset));
                check (presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key), "host preset load", *set);
                block();
                dropped (*set, preset, other (*set, preset), "a panel edit queued before a host preset load was not dropped");
                dbg->panel_set (plug, set->id, other (*set, preset));
                check (!presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "no such preset"),
                       "an unknown preset loaded", *set);
                block();
                landed (*set, other (*set, preset), "a panel edit queued before a preset load that failed was dropped");
            }
        }
    }

    // A drag held across a load (each kind): its next move does not write a value worked out from before the load.
    int dragged = 0;
    if (gw > 0 && gh > 0 && dbg->ui_open (plug))
    {
        int pw = 0, ph = 0;
        dbg->ui_render (plug, int (gw), int (gh), 1, &pw, &ph);
        const clap_param_info_t* knob = nullptr;
        float kx = 0.0f, ky = 0.0f;
        for (int y = 40; y < int (gh) && !knob; y += 6)
            for (int x = 4; x < int (gw) && !knob; x += 6)
            {
                dbg->ui_mouse (plug, 1, float (x), float (y), 0, 0, 0.0f, 0);
                const clap_id id = dbg->ui_hover_param (plug);
                for (const auto& p : usable)
                    if (id != CLAP_INVALID_ID && p.id == id && (p.flags & CLAP_PARAM_IS_STEPPED) == 0)
                        knob = &p, kx = float (x), ky = float (y);
            }
        const char* key = dbg->preset_key (plug, 0);
        const char* kinds[4] = { "a state load", "a state load without the desktop header", "a panel preset pick",
                                 "a host preset load" };
        for (int kind = 0; knob && kind < 4; ++kind)
        {
            if (kind >= 2 && (dbg->preset_count (plug) == 0 || (kind == 3 && (!presetLoad || !key))))
                continue;
            dbg->panel_set (plug, knob->id, 0.5 * (knob->min_value + knob->max_value));
            block();
            const double mid = value (*knob);
            const MemStream before = save();
            dbg->ui_mouse (plug, 0, kx, ky, 0, 0, 0.0f, 1);
            dbg->ui_mouse (plug, 1, kx, ky - 30.0f, 0, 0, 0.0f, 1);
            block();
            dragged += !same (*knob, value (*knob), mid);
            bool loadedOk = false;
            if (kind == 0) loadedOk = load (before);
            else if (kind == 1) loadedOk = load (innerOf (before));
            else if (kind == 2) loadedOk = dbg->preset_load (plug, 0);
            else loadedOk = presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key);
            check (loadedOk, kinds[kind], *knob);
            block();
            const double loaded = value (*knob);
            dbg->ui_mouse (plug, 1, kx, ky - 60.0f, 0, 0, 0.0f, 1);
            block();
            if (!same (*knob, value (*knob), loaded))
                std::fprintf (stderr, "FAIL: a drag held across %s wrote over it (%s)\n", kinds[kind], knob->name), ok = false;
            dbg->ui_mouse (plug, 2, kx, ky - 60.0f, 0, 0, 0.0f, 1);
            block();
            if (!same (*knob, value (*knob), loaded))
                std::fprintf (stderr, "FAIL: a drag let go after %s wrote over it (%s)\n", kinds[kind], knob->name), ok = false;
            check (told.open.empty() && !told.unpaired, "a drag's gesture left open or ended twice", *knob);
        }
        dbg->ui_close (plug);
    }
    check (dragged >= 2, "no panel control the test could drag", info);

    // Inactive: a flush takes the queue.
    plug->stop_processing (plug);
    plug->deactivate (plug);
    const double before = value (info);
    const MemStream saved2 = save();
    dbg->panel_set (plug, info.id, other (info, before));
    check (load (saved2), "state load", info);
    flush();
    dropped (info, before, other (info, before), "a panel edit queued before a state load was not dropped by a flush");
    dbg->panel_set (plug, info.id, other (info, before));
    flush();
    landed (info, other (info, before), "a panel edit made after a state load did not land at a flush");
    check (plug->activate (plug, 48000.0, 1, 512) && plug->start_processing (plug), "activate again", info);
    if (ok)
        std::printf ("ok    a panel edit queued before a state or preset load is dropped; one after it, or before a "
                     "failed load, lands; a drag held across a load stops\n");
    return ok;
}

// The host's own value stands. A panel edit, or a mapped controller, and a value the host sets later in the same block for
// that parameter: the plug-in ends on the host's, so the host must not be told the older one (its knob and readout would
// stay on it). A value set no later than the edit, or another parameter's, leaves the report as it was.
bool testHostValueStands (const clap_plugin_factory_t* factory, const char* pluginId)
{
    bool ok = true;
    auto check = [&] (bool c, const char* what) {
        if (!c) std::fprintf (stderr, "FAIL: the host's value stands: %s\n", what), ok = false;
    };
    StrictHostCtx ctx {};
    clap_host_t host { CLAP_VERSION, &ctx, "hdslave-strict-host", "hdslave", "", "1.0.0",
                       hostGetExtension, hostRequestRestart, hostRequestProcess, hostRequestCallback };
    ctx.expectedHost = &host;
    const clap_plugin_t* plug = factory->create_plugin (factory, &host, pluginId);
    if (!plug || !plug->init (plug)) return false;
    const auto* params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
    const auto* dbg = static_cast<const hdslave_desktop_debug_api_t*> (plug->get_extension (plug, "com.hdslave.desktop.debug/1"));
    if (!params || !state || !dbg || !plug->activate (plug, 48000.0, 1, 512) || !plug->start_processing (plug)) return false;

    // One block: the host's events in, what it is told out.
    union Any { clap_event_header_t header; clap_event_param_value_t param; clap_event_midi_t midi; };
    std::vector<Any> events;
    struct Told
    {
        std::vector<std::pair<clap_id, double>> values;
        int open = 0;
        bool unpaired = false;
        static bool CLAP_ABI push (const clap_output_events_t* l, const clap_event_header_t* h)
        {
            auto* t = static_cast<Told*> (l->ctx);
            if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
            if (h->type == CLAP_EVENT_PARAM_VALUE)
            {
                const auto* v = reinterpret_cast<const clap_event_param_value_t*> (h);
                t->values.push_back ({ v->param_id, v->value });
            }
            t->open += (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN) - (h->type == CLAP_EVENT_PARAM_GESTURE_END);
            t->unpaired |= t->open < 0 || t->open > 1;
            return true;
        }
    } told;
    auto param = [&] (uint32_t time, clap_id id, double v) {
        Any a;
        std::memset (&a, 0, sizeof (a));
        a.param.header = { sizeof (clap_event_param_value_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        a.param.param_id = id;
        a.param.note_id = a.param.port_index = a.param.channel = a.param.key = -1;
        a.param.value = v;
        events.push_back (a);
    };
    constexpr uint8_t cc = 20; // no plug-in here has a use of its own for it
    auto controller = [&] (uint32_t time, uint8_t v) {
        Any a;
        std::memset (&a, 0, sizeof (a));
        a.midi.header = { sizeof (clap_event_midi_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
        a.midi.data[0] = 0xb0, a.midi.data[1] = cc, a.midi.data[2] = v;
        events.push_back (a);
    };
    auto block = [&] {
        float l[256] {}, r[256] {};
        float* outs[2] = { l, r };
        clap_audio_buffer_t buffer { outs, nullptr, 2, 0, 0 };
        const clap_input_events_t in { &events,
            [] (const clap_input_events_t* e) { return (uint32_t) static_cast<const std::vector<Any>*> (e->ctx)->size(); },
            [] (const clap_input_events_t* e, uint32_t i) { return &(*static_cast<const std::vector<Any>*> (e->ctx))[i].header; } };
        const clap_output_events_t out { &told, Told::push };
        told.values.clear();
        clap_process_t proc {};
        proc.frames_count = 256;
        proc.audio_outputs = &buffer;
        proc.audio_outputs_count = 1;
        proc.in_events = &in;
        proc.out_events = &out;
        plug->process (plug, &proc);
        events.clear();
        check (told.open == 0 && !told.unpaired, "a gesture left open");
    };
    auto value = [&] (clap_id id) { double v = -1.0; params->get_value (plug, id, &v); return v; };
    auto toldOf = [&] (clap_id id) { int n = 0; for (const auto& v : told.values) n += v.first == id; return n; };

    // Two continuous parameters: `a`, which the panel edits, and `b`.
    std::vector<clap_param_info_t> knobs;
    for (uint32_t i = 0; i < params->count (plug); ++i)
    {
        clap_param_info_t info {};
        if (params->get_info (plug, i, &info) && (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0
            && (info.flags & (CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) == 0)
            knobs.push_back (info);
    }
    if (knobs.size() < 2) return false;
    const clap_param_info_t a = knobs[0], b = knobs[1];
    bool high = false;
    auto edit = [&] { high = !high; dbg->panel_set (plug, a.id, high ? a.max_value : a.min_value); };
    auto mid = [&] (const clap_param_info_t& p, double at) { return p.min_value + at * (p.max_value - p.min_value); };
    auto is = [&] (const clap_param_info_t& p, double v) { return std::fabs (value (p.id) - v) <= 1.0e-6 * (p.max_value - p.min_value); };
    auto lastIsValue = [&] { return !told.values.empty() && std::fabs (told.values.back().second - value (a.id)) <= 1.0e-6 * (a.max_value - a.min_value); };

    edit();
    param (100, a.id, mid (a, 0.4));
    block();
    check (is (a, mid (a, 0.4)) && toldOf (a.id) == 0, "a panel edit, then the host's value in the block");
    edit();
    param (100, b.id, mid (b, 0.4));
    block();
    check (is (b, mid (b, 0.4)) && toldOf (a.id) > 0 && lastIsValue(), "a panel edit, and the host's value of another parameter");
    edit();
    param (0, a.id, mid (a, 0.4));
    block();
    check (toldOf (a.id) == 0 ? is (a, mid (a, 0.4)) : lastIsValue(), "a panel edit, and the host's value on the first frame");

    // A controller mapped to `a`, as a saved project holds it: the last 128 words of the desktop state.
    MemStream saved;
    clap_ostream_t os { &saved, MemStream::write };
    check (state->save (plug, &os) && saved.data.size() > 512, "state save");
    if (saved.data.size() <= 512) return false;
    const uint32_t target = a.id;
    std::memcpy (saved.data.data() + saved.data.size() - 512 + 4 * cc, &target, 4);
    clap_istream_t is2 { &saved, MemStream::read };
    check (state->load (plug, &is2), "state load");
    block();
    controller (10, 127);
    param (100, a.id, mid (a, 0.4));
    block();
    check (is (a, mid (a, 0.4)) && toldOf (a.id) == 0, "a controller, then the host's value in the block");
    param (100, a.id, mid (a, 0.4));
    controller (200, 127);
    block();
    check (is (a, a.max_value) && toldOf (a.id) == 1 && lastIsValue(), "the host's value, then a controller in the block");
    controller (10, 0);
    param (100, b.id, mid (b, 0.6));
    block();
    check (is (a, a.min_value) && toldOf (a.id) == 1 && lastIsValue(), "a controller, and the host's value of another parameter");

    plug->stop_processing (plug);
    plug->deactivate (plug);
    plug->destroy (plug);
    if (ok) std::printf ("ok    the host is not told an older panel or controller value over its own\n");
    return ok;
}

bool testOnePlugin (const std::string& clapPath, const std::string& snapDir)
{
    std::string baseName;
    const std::string binPath = resolveBinaryPath (clapPath, baseName);

#ifdef _WIN32
    HMODULE lib = LoadLibraryA (binPath.c_str());
    if (!lib)
    {
        std::fprintf (stderr, "FAIL: LoadLibrary(%s) failed\n", binPath.c_str());
        return false;
    }
    const auto* entry = reinterpret_cast<const clap_plugin_entry_t*> (GetProcAddress (lib, "clap_entry"));
#else
    void* lib = dlopen (binPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        std::fprintf (stderr, "FAIL: dlopen(%s): %s\n", binPath.c_str(), dlerror());
        return false;
    }
    const auto* entry = reinterpret_cast<const clap_plugin_entry_t*> (dlsym (lib, "clap_entry"));
#endif

    if (!entry || !entry->init (clapPath.c_str()))
    {
        std::fprintf (stderr, "FAIL: entry missing or init failed for %s\n", binPath.c_str());
        return false;
    }

    const auto* factory = static_cast<const clap_plugin_factory_t*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (!factory || factory->get_plugin_count (factory) == 0)
    {
        std::fprintf (stderr, "FAIL: no plugins in factory for %s\n", clapPath.c_str());
        return false;
    }

    const auto* desc = factory->get_plugin_descriptor (factory, 0);
    if (!staterescan::stateLoadRescanCheck (factory, desc->id))
    {
        std::fprintf (stderr, "FAIL: %s: the state-load checks above failed\n", desc->id);
        return false;
    }
    StrictHostCtx ctx {};
    clap_host_t host { CLAP_VERSION, &ctx, "hdslave-strict-host", "hdslave", "", "1.0.0",
                       hostGetExtension, hostRequestRestart, hostRequestProcess, hostRequestCallback };
    ctx.expectedHost = &host;

    const clap_plugin_t* plug = factory->create_plugin (factory, &host, desc->id);
    if (!plug || !plug->init (plug))
    {
        std::fprintf (stderr, "FAIL: create/init failed for %s\n", desc->id);
        return false;
    }

    // 1. Verify CLAP_EXT_GUI
    const auto* gui = static_cast<const clap_plugin_gui_t*> (plug->get_extension (plug, CLAP_EXT_GUI));
    const char* api = nullptr;
    bool floating = true;
    uint32_t gw = 0, gh = 0;
    if (!gui || !gui->get_preferred_api (plug, &api, &floating) || floating || !api || !gui->get_size (plug, &gw, &gh) || gw < 1000 || gh < 640)
    {
        std::fprintf (stderr, "FAIL: invalid GUI config for %s (%ux%u)\n", desc->id, gw, gh);
        return false;
    }

    // 2. Verify CLAP_EXT_PARAMS
    const auto* params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
    if (!params) return false;
    const uint32_t pCount = params->count (plug);
    std::set<std::string> modules;
    bool expectedParam = std::strcmp (desc->id, "com.hdslave.moonbass") != 0;
    for (uint32_t i = 0; i < pCount; ++i)
    {
        clap_param_info_t info {};
        if (params->get_info (plug, i, &info))
        {
            modules.insert (info.module);
            if (std::strcmp (info.name, "Key Range") == 0)
            {
                double current = -1.0;
                char label[16] = {};
                expectedParam = info.default_value == 6.0 && params->get_value (plug, info.id, &current) && current == 6.0
                    && params->value_to_text (plug, info.id, current, label, sizeof (label)) && std::strcmp (label, "C1-F3") == 0;
            }
        }
    }
    if (!expectedParam)
    {
        std::fprintf (stderr, "FAIL: missing or incorrect Key Range parameter\n");
        return false;
    }

    // 3. Verify CLAP_EXT_STATE round-trip
    const auto* state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
    MemStream ms;
    clap_ostream_t os { &ms, MemStream::write };
    if (!state || !state->save (plug, &os) || ms.data.size() < 12 || std::memcmp (ms.data.data(), "HDSD", 4) != 0)
    {
        std::fprintf (stderr, "FAIL: state save envelope invalid for %s\n", desc->id);
        return false;
    }
    clap_istream_t is { &ms, MemStream::read };
    if (!state->load (plug, &is))
    {
        std::fprintf (stderr, "FAIL: state load failed for %s\n", desc->id);
        return false;
    }

    // 4. Audio processing
    if (!plug->activate (plug, 48000.0, 32, 512) || !plug->start_processing (plug))
        return false;

    float inL[256] {}, inR[256] {}, outL[256] {}, outR[256] {};
    float* inPtrs[2] = { inL, inR };
    float* outPtrs[2] = { outL, outR };
    clap_audio_buffer_t inBuf { inPtrs, nullptr, 2, 0, 0 };
    clap_audio_buffer_t outBuf { outPtrs, nullptr, 2, 0, 0 };
    clap_input_events_t inEv { nullptr, emptyInSize, emptyInGet };
    clap_output_events_t outEv { &ctx, strictOutPush };

    for (int blk = 0; blk < 4; ++blk)
    {
        ctx.lastOutTime = 0;
        clap_process_t proc {};
        proc.steady_time = blk * 256;
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &inEv;
        proc.out_events = &outEv;
        plug->process (plug, &proc);
        for (int i = 0; i < 256; ++i)
        {
            if (!std::isfinite (outL[i]) || !std::isfinite (outR[i]))
                return false;
        }
    }

    // 5. Strict Preset Load stress test (exercises proxy host trampolines + deferred on_main_thread!) + UI render
    const auto* dbg = static_cast<const hdslave_desktop_debug_api_t*> (plug->get_extension (plug, "com.hdslave.desktop.debug/1"));
    int pPresets = 0;
    double renderMs = 0.0;
    if (dbg)
    {
        if (!dbg->ui_open (plug)) return false;
        pPresets = dbg->preset_count (plug);
        clap_event_note_t testNote {};
        testNote.header = { sizeof (testNote), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0 };
        testNote.note_id = -1;
        testNote.port_index = 0;
        testNote.channel = 0;
        testNote.key = 48;
        testNote.velocity = 0.85;
        auto oneNoteSize = [] (const clap_input_events_t*) -> uint32_t { return 1; };
        auto oneNoteGet = [] (const clap_input_events_t* l, uint32_t) -> const clap_event_header_t* {
            return static_cast<const clap_event_header_t*> (l->ctx);
        };
        clap_input_events_t noteIn { &testNote.header, oneNoteSize, oneNoteGet };

        for (int pi = 0; pi < pPresets; ++pi)
        {
            if (!dbg->preset_load (plug, pi))
            {
                std::fprintf (stderr, "FAIL: preset_load(%d) failed for %s\n", pi, desc->id);
                return false;
            }
            if (plug->on_main_thread) plug->on_main_thread (plug);

            // Render 6 blocks with a note-on + subtle audio input to catch any NaN/Inf in every single preset!
            for (int blk = 0; blk < 6; ++blk)
            {
                for (int i = 0; i < 256; ++i) inL[i] = inR[i] = 0.1f * std::sin (float (i) * 0.05f);
                ctx.lastOutTime = 0;
                clap_process_t proc {};
                proc.steady_time = (pi * 6 + blk) * 256;
                proc.frames_count = 256;
                proc.audio_inputs = &inBuf;
                proc.audio_inputs_count = 1;
                proc.audio_outputs = &outBuf;
                proc.audio_outputs_count = 1;
                proc.in_events = (blk == 0) ? &noteIn : &inEv;
                proc.out_events = &outEv;
                plug->process (plug, &proc);
                for (int i = 0; i < 256; ++i)
                {
                    if (!std::isfinite (outL[i]) || !std::isfinite (outR[i]))
                    {
                        std::fprintf (stderr, "FAIL: non-finite audio on preset %d in %s\n", pi, desc->id);
                        return false;
                    }
                }
            }
        }
        if (pPresets > 0)
        {
            dbg->preset_load (plug, 0);
            if (plug->on_main_thread) plug->on_main_thread (plug);
        }

        // Exercise live screen click/drag + process block to prove SafeOutputEvents brackets every tellHost push
        dbg->ui_mouse (plug, 0, 200, 200, 0, 0, 0, 1);
        dbg->ui_mouse (plug, 1, 260, 200, 0, 0, 0, 1);
        dbg->ui_mouse (plug, 2, 260, 200, 0, 0, 0, 1);
        dbg->ui_mouse (plug, 0, 200, 200, 0, 0, 0, 1);
        dbg->ui_mouse (plug, 2, 200, 200, 0, 0, 0, 1);
        ctx.lastOutTime = 0;
        clap_process_t proc {};
        proc.steady_time = 1024;
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &inEv;
        proc.out_events = &outEv;
        plug->process (plug, &proc);
        if (plug->on_main_thread) plug->on_main_thread (plug);

        int pw = 0, ph = 0;
        const uint32_t* px = dbg->ui_render (plug, int (gw), int (gh), 1, &pw, &ph);
        if (!px || pw != int (gw) || ph != int (gh))
        {
            std::fprintf (stderr, "FAIL: ui_render failed for %s\n", desc->id);
            return false;
        }
        renderMs = dbg->ms_per_full_render (plug, int (gw), int (gh), 1);

        if (!snapDir.empty())
            writePpm (snapDir + "/" + baseName + ".ppm", px, pw, ph);

        dbg->ui_close (plug);
        if (!testQueuedPanelEdits (plug, dbg, ctx, gw, gh))
            return false;
    }

    std::printf ("PASS  %-22s  gui=%s (%ux%u)  params=%3u  mods=%2zu  presets=%2d  render=%.1fms  rescans=%d\n",
                 desc->name, api, gw, gh, pCount, modules.size(), pPresets, renderMs, ctx.paramRescans);

    plug->stop_processing (plug);
    plug->deactivate (plug);
    plug->destroy (plug);
    const bool hostStands = testHostValueStands (factory, desc->id);
    const bool reportsKept = testReportRetries (factory, desc->id) && hostStands;
    entry->deinit();

#ifdef _WIN32
    FreeLibrary (lib);
#else
    dlclose (lib);
#endif
    return reportsKept;
}
} // namespace

int main (int argc, char** argv)
{
    std::string snapDir;
    std::vector<std::string> plugins;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp (argv[i], "--snap") == 0 && i + 1 < argc)
            snapDir = argv[++i];
        else
            plugins.push_back (argv[i]);
    }
    if (plugins.empty())
    {
        std::fprintf (stderr, "Usage: %s [--snap <dir>] <plugin1.clap> ...\n", argv[0]);
        return 1;
    }
    int failures = 0;
    for (const auto& p : plugins)
    {
        if (!testOnePlugin (p, snapDir))
            ++failures;
    }
    if (failures > 0)
    {
        std::fprintf (stderr, "%d plugin(s) failed.\n", failures);
        return 1;
    }
    std::printf ("All %zu plugins passed strict host, preset & UI tests!\n", plugins.size());
    return 0;
}
