// The desktop plug-in (src/moonbass.cpp, compiled into this test with HDSLAVE_LOAD_HOOK) loading a state while it plays.
// A load over a ringing kick settles every glide at the next block: Volume 0 loaded mid-ring is silence there,
// not a ~1 ms ease down. And a block that runs between two of the load's steps on the main thread, as the audio thread
// may, hears the whole load, settled, or none of it: that block and every one after it are the same, to the bit, as
// with the load just before it or just after it. Then again with a value a flush changed still waiting when the load
// starts: the block takes the load whole, or that value alone, or nothing yet (the value and the load both at the next
// block). Before this fix (the MPC build's 0.2.2 and 0.1.4, carried onto this copy) a load never settled here, and a block
// could take part of one.
//   load_test
#include <clap/clap.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

extern "C" const clap_plugin_entry clap_entry;

namespace
{
int checks = 0, failures = 0;
#define CHECK(c) do { ++checks; if (! (c)) { ++failures; std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

// The hook the plug-in calls at each step of a load: `loadPoint` runs there.
std::function<void (int)> loadPoint;
struct LoadHook { void (*point) (const clap_host*, int step); };
const LoadHook loadHook { [] (const clap_host*, int step) { if (loadPoint) loadPoint (step); } };

const void* hostExtension (const clap_host*, const char* id)
{
    return std::strcmp (id, "hdslave.test.load-point") == 0 ? &loadHook : nullptr;
}

clap_host host {
    CLAP_VERSION, nullptr, "MoonBass load test", "tests", "", "1",
    hostExtension, [] (const clap_host*) {}, [] (const clap_host*) {}, [] (const clap_host*) {},
};

// Events for one block, at its first frame.
struct InEvents
{
    std::vector<clap_event_param_value> values;
    std::vector<clap_event_note> notes;
    std::vector<const clap_event_header*> list;
    clap_input_events in { this,
                           [] (const clap_input_events* l) -> uint32_t { return (uint32_t) static_cast<const InEvents*> (l->ctx)->list.size(); },
                           [] (const clap_input_events* l, uint32_t i) -> const clap_event_header* {
                               return static_cast<const InEvents*> (l->ctx)->list[i];
                           } };
    void seal()
    {
        list.clear();
        for (const auto& n : notes) list.push_back (&n.header);
        for (const auto& v : values) list.push_back (&v.header);
    }
};
clap_output_events anyOut { nullptr, [] (const clap_output_events*, const clap_event_header*) { return true; } };

struct Bytes
{
    std::vector<uint8_t> data;
    size_t read = 0;
    clap_ostream out { this, [] (const clap_ostream* s, const void* d, uint64_t n) -> int64_t {
        auto& b = *static_cast<Bytes*> (s->ctx);
        b.data.insert (b.data.end(), static_cast<const uint8_t*> (d), static_cast<const uint8_t*> (d) + n);
        return (int64_t) n;
    } };
    clap_istream in { this, [] (const clap_istream* s, void* d, uint64_t n) -> int64_t {
        auto& b = *static_cast<Bytes*> (s->ctx);
        const size_t k = std::min<size_t> ((size_t) n, b.data.size() - b.read);
        std::memcpy (d, b.data.data() + b.read, k);
        b.read += k;
        return (int64_t) k;
    } };
};

// A plug-in running at 48 kHz, the transport stopped, one 128-frame block at a time.
struct Instance
{
    const clap_plugin_factory* factory = nullptr;
    const clap_plugin* plugin = nullptr;
    const clap_plugin_params* params = nullptr;
    const clap_plugin_state* state = nullptr;
    std::map<std::string, clap_id> ids;
    uint64_t played = 0;

    Instance()
    {
        factory = static_cast<const clap_plugin_factory*> (clap_entry.get_factory (CLAP_PLUGIN_FACTORY_ID));
        plugin = factory->create_plugin (factory, &host, factory->get_plugin_descriptor (factory, 0)->id);
        CHECK (plugin != nullptr && plugin->init (plugin));
        params = static_cast<const clap_plugin_params*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state*> (plugin->get_extension (plugin, CLAP_EXT_STATE));
        for (uint32_t i = 0; params != nullptr && i < params->count (plugin); ++i)
        {
            clap_param_info info {};
            params->get_info (plugin, i, &info);
            ids[info.name] = info.id;
        }
        CHECK (plugin->activate (plugin, 48000.0, 1, 4096));
        CHECK (plugin->start_processing (plugin));
    }
    ~Instance()
    {
        plugin->stop_processing (plugin);
        plugin->deactivate (plugin);
        plugin->destroy (plugin);
    }
    clap_id id (const std::string& name)
    {
        CHECK (ids.count (name) == 1);
        return ids[name];
    }
    double value (const std::string& name)
    {
        double v = -1.0;
        CHECK (params->get_value (plugin, id (name), &v));
        return v;
    }
    // One block; `set` values (and a hit, if `hit`) at its first frame. Appends both channels to `heard`.
    void block (std::vector<float>& heard, const std::vector<std::pair<std::string, double>>& set = {}, bool hit = false)
    {
        float outL[128] {}, outR[128] {};
        InEvents e;
        for (const auto& [name, v] : set)
        {
            clap_event_param_value pv {};
            pv.header = { sizeof (pv), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            pv.param_id = id (name);
            pv.note_id = pv.port_index = pv.channel = pv.key = -1;
            pv.value = v;
            e.values.push_back (pv);
        }
        if (hit)
        {
            clap_event_note n {};
            n.header = { sizeof (n), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0 };
            n.note_id = -1, n.port_index = 0, n.channel = 0, n.key = 36, n.velocity = 1.0;
            e.notes.push_back (n);
        }
        e.seal();
        clap_event_transport tr {};
        tr.header = { sizeof (tr), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0 };
        tr.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE; // stopped
        tr.tempo = 120.0;
        float* outs[2] = { outL, outR };
        clap_audio_buffer output {};
        output.data32 = outs, output.channel_count = 2;
        clap_process p {};
        p.steady_time = (int64_t) played;
        p.frames_count = 128;
        p.transport = &tr;
        p.audio_outputs = &output;
        p.audio_outputs_count = 1;
        p.in_events = &e.in;
        p.out_events = &anyOut;
        CHECK (plugin->process (plugin, &p) != CLAP_PROCESS_ERROR);
        played += 128;
        heard.insert (heard.end(), outL, outL + 128);
        heard.insert (heard.end(), outR, outR + 128);
    }
    // A kick struck at the first block's first frame, then seven blocks of it ringing.
    void strike (std::vector<float>& heard)
    {
        block (heard, {}, true);
        for (int i = 0; i < 7; ++i)
            block (heard);
    }
    std::vector<uint8_t> save()
    {
        Bytes b;
        CHECK (state->save (plugin, &b.out));
        return b.data;
    }
    bool load (const std::vector<uint8_t>& saved)
    {
        Bytes b;
        b.data = saved;
        return state->load (plugin, &b.in);
    }
};

float peak (const std::vector<float>& v, size_t from = 0)
{
    float m = 0.0f;
    for (size_t i = from; i < v.size(); ++i)
        m = std::max (m, std::fabs (v[i]));
    return m;
}

// Volume 0 loaded while a kick rings: silence from the next block.
void testLoadSettlesWhileRinging()
{
    std::vector<uint8_t> silent;
    {
        Instance s;
        std::vector<float> ignored;
        s.block (ignored, { { "Volume", 0.0 } });
        silent = s.save();
    }
    Instance a;
    std::vector<float> ringing;
    a.strike (ringing);
    CHECK (peak (ringing) > 0.01f);
    CHECK (a.load (silent));
    for (int i = 0; i < 8; ++i)
    {
        std::vector<float> after;
        a.block (after);
        const float level = i == 0 ? std::max (peak ({ after.begin() + 0, after.begin() + 128 }), peak ({ after.begin() + 128 + 0, after.end() })) : peak (after);
        if (level != 0.0f)
            std::printf ("  block %d after a Volume 0 load over a ringing kick: peak %g\n", i, (double) level);
        CHECK (level == 0.0f);
    }
}

// Volume 0 set by hand (a flush) while a kick rings: no load, so no settle. It eases down, and the next block is not
// silence yet: only a load settles.
void testHandSetValueEases()
{
    Instance a;
    std::vector<float> ringing;
    a.strike (ringing);
    InEvents e;
    clap_event_param_value pv {};
    pv.header = { sizeof (pv), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
    pv.param_id = a.id ("Volume");
    pv.note_id = pv.port_index = pv.channel = pv.key = -1;
    pv.value = 0.0;
    e.values.push_back (pv);
    e.seal();
    a.params->flush (a.plugin, &e.in, &anyOut);
    CHECK (a.value ("Volume") == 0.0);
    std::vector<float> after;
    a.block (after);
    CHECK (std::max (peak ({ after.begin() + 0, after.begin() + 128 }), peak ({ after.begin() + 128 + 0, after.end() })) > 0.0f);
}

void testBlockInsideLoad()
{
    std::vector<uint8_t> state; // far from what plays: quiet, short, bright, tuned up
    {
        Instance s;
        std::vector<float> ignored;
        s.block (ignored, { { "Volume", 0.05 }, { "Decay", 0.1 }, { "EQ", 1.0 }, { "Tune", 1.0 } });
        state = s.save();
    }
    for (const bool waiting : { false, true })
    {
        // `where` -1: the load, then the blocks; -2: a block, the load, the rest; -3: a block before the edit too;
        // else a block at that step of the load.
        auto run = [&] (int where, int* steps)
        {
            Instance a;
            std::vector<float> heard;
            a.strike (heard);
            if (where == -3)
                a.block (heard);
            if (waiting)
            {
                // Volume set by a flush while the plug-in runs: the main thread's value (0.3 as a float), for the next block.
                InEvents e;
                clap_event_param_value pv {};
                pv.header = { sizeof (pv), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
                pv.param_id = a.id ("Volume");
                pv.note_id = pv.port_index = pv.channel = pv.key = -1;
                pv.value = 0.3;
                e.values.push_back (pv);
                e.seal();
                a.params->flush (a.plugin, &e.in, &anyOut);
                CHECK (a.value ("Volume") == (double) 0.3f);
            }
            if (where == -2)
                a.block (heard);
            loadPoint = [&] (int step) {
                if (steps != nullptr) *steps = std::max (*steps, step);
                if (step == where) a.block (heard);
            };
            CHECK (a.load (state));
            loadPoint = nullptr;
            if (where == -1)
                a.block (heard);
            for (int i = 0; i < 24; ++i)
                a.block (heard);
            return heard;
        };
        int steps = 0;
        const auto loadFirst = run (-1, &steps), blockFirst = run (-2, nullptr), blockBefore = run (-3, nullptr);
        CHECK (steps == 5);
        CHECK (loadFirst != blockFirst);
        CHECK (waiting == (blockBefore != blockFirst) && loadFirst != blockBefore);
        for (int step = 1; step <= steps; ++step)
        {
            const auto heard = run (step, nullptr);
            const bool whole = heard == loadFirst, none = heard == blockFirst, held = heard == blockBefore;
            if (! whole && ! none && ! held)
                std::printf ("  a block at step %d of %d of a load%s heard part of it\n", step, steps, waiting ? " (a value waiting)" : "");
            CHECK (whole || none || held);
            CHECK (step != 1 || none);
            CHECK (step != steps || whole);
        }
    }
}
} // namespace

int main()
{
    CHECK (clap_entry.init ("load_test"));
    testLoadSettlesWhileRinging();
    testHandSetValueEases();
    testBlockInsideLoad();
    clap_entry.deinit();
    std::printf ("%s  load test: %d checks, %d failed\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
    return failures == 0 ? 0 : 1;
}
