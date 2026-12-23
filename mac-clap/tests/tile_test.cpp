// The Orbital Impact tile (tile 0) as the desktop panel paints it: whole, every 16 ms while the panel is open. A note
// through process() must set off the hit's animation there and end on the resting picture; a hit while the panel
// was shut (no paint for a quarter of a second) must not play when it opens again. Built with the inner plug-in's
// sources, as the bundle's inner object is. Also checks the inner plug-in's output events directly (the desktop
// wrapper sorts and clamps them, which would hide a mistake): in time order and inside the block.
#include "moonbass.cpp"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace
{
int failures = 0;
void check (bool ok, const char* what)
{
    if (! ok) std::fprintf (stderr, "FAIL: %s\n", what), ++failures;
}

const melodee_screen_host_t screenHost { [] (const void*, uint32_t) {} };
const void* hostExtension (const clap_host_t*, const char* id)
{
    return std::strcmp (id, MELODEE_SCREEN_CLAP_HOST) == 0 ? &screenHost : nullptr;
}
const clap_host_t host { CLAP_VERSION, nullptr, "tile_test", "", "", "1", hostExtension,
                         [] (const clap_host_t*) {}, [] (const clap_host_t*) {}, [] (const clap_host_t*) {} };

clap_event_note pending {};
bool notePending = false;
uint32_t inSize (const clap_input_events_t*) { return notePending ? 1u : 0u; }
const clap_event_header_t* inGet (const clap_input_events_t*, uint32_t) { return &pending.header; }
bool outPush (const clap_output_events_t*, const clap_event_header_t*) { return true; }

struct Tile
{
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_hdslave_tiles_t* tiles = nullptr;
    std::vector<uint32_t> pixels = std::vector<uint32_t> (320 * 218, 0xff0a0c10u);
    float left[256] {}, right[256] {};

    Tile()
    {
        auto* factory = static_cast<const clap_plugin_factory*> (clap_entry.get_factory (CLAP_PLUGIN_FACTORY_ID));
        plugin = factory->create_plugin (factory, &host, "com.hdslave.moonbass");
        plugin->init (plugin);
        plugin->activate (plugin, 48000.0, 1, 256);
        plugin->start_processing (plugin);
        tiles = static_cast<const clap_plugin_hdslave_tiles_t*> (plugin->get_extension (plugin, CLAP_EXT_HDSLAVE_TILES));
    }
    ~Tile()
    {
        plugin->stop_processing (plugin);
        plugin->deactivate (plugin);
        plugin->destroy (plugin);
    }
    void block (bool note)
    {
        float* channels[2] = { left, right };
        clap_audio_buffer_t out {};
        out.data32 = channels, out.channel_count = 2;
        const clap_input_events_t in { nullptr, inSize, inGet };
        const clap_output_events_t outEvents { nullptr, outPush };
        notePending = note;
        pending = { { sizeof (clap_event_note), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0 }, -1, 0, 0, 36, 1.0 };
        clap_process_t process {};
        process.frames_count = 256, process.audio_outputs = &out, process.audio_outputs_count = 1;
        process.in_events = &in, process.out_events = &outEvents, process.steady_time = -1;
        plugin->process (plugin, &process);
        notePending = false;
    }
    // The tile at `ms`, as the panel paints it; the Orbital Impact panel's pixels (0, 45, 164 x 122).
    std::vector<uint32_t> paint (uint64_t ms)
    {
        melodee_screen_frame_t frame {};
        frame.pixels = pixels.data(), frame.width = 320, frame.height = 218, frame.stride = 320;
        frame.area = MELODEE_SCREEN_PAGE, frame.redraw_all = 1, frame.time_ms = ms;
        for (int k = 0; k < 3; ++k) frame.pots[k] = -1;
        clap_id knobs[3];
        tiles->paint (plugin, 0, &frame, knobs);
        std::vector<uint32_t> globe;
        for (int y = 45; y < 167; ++y) globe.insert (globe.end(), pixels.begin() + y * 320, pixels.begin() + y * 320 + 164);
        return globe;
    }
};
// What the inner plug-in tells the host stays inside the block and in time order, even for inputs a host stamps past
// the block's end (applied at its end): a controller and Play stamped past it, in the block after a controller report
// the host refused, which goes again at that block's last frame.
struct Told
{
    std::vector<uint32_t> times;
    std::vector<clap_id> ids; // the parameters' values among them
    bool refuse = false;
};
bool toldPush (const clap_output_events_t* list, const clap_event_header_t* h)
{
    auto* told = static_cast<Told*> (list->ctx);
    if (told->refuse) return false;
    told->times.push_back (h->time);
    if (h->type == CLAP_EVENT_PARAM_VALUE) told->ids.push_back (reinterpret_cast<const clap_event_param_value_t*> (h)->param_id);
    return true;
}
struct Inputs
{
    union Any
    {
        clap_event_header_t header;
        clap_event_param_value_t param;
        clap_event_midi_t midi;
    };
    std::vector<Any> list;
    static uint32_t size (const clap_input_events_t* l) { return (uint32_t) static_cast<const Inputs*> (l->ctx)->list.size(); }
    static const clap_event_header_t* get (const clap_input_events_t* l, uint32_t i) { return &static_cast<const Inputs*> (l->ctx)->list[i].header; }
    void param (uint32_t time, clap_id id, double value)
    {
        Any a;
        std::memset (&a, 0, sizeof (a));
        a.param.header = { sizeof (clap_event_param_value_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        a.param.param_id = id, a.param.note_id = a.param.port_index = a.param.channel = a.param.key = -1, a.param.value = value;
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
void testOutputTimes()
{
    auto* factory = static_cast<const clap_plugin_factory*> (clap_entry.get_factory (CLAP_PLUGIN_FACTORY_ID));
    const clap_plugin_t* plugin = factory->create_plugin (factory, &host, "com.hdslave.moonbass");
    plugin->init (plugin);
    plugin->activate (plugin, 48000.0, 1, 256);
    plugin->start_processing (plugin);
    Told told;
    auto block = [&] (Inputs& inputs) {
        float left[256] {}, right[256] {};
        float* channels[2] = { left, right };
        clap_audio_buffer_t audio {};
        audio.data32 = channels, audio.channel_count = 2;
        const clap_input_events_t in { &inputs, Inputs::size, Inputs::get };
        const clap_output_events_t out { &told, toldPush };
        clap_process_t process {};
        process.frames_count = 256, process.audio_outputs = &audio, process.audio_outputs_count = 1;
        process.in_events = &in, process.out_events = &out, process.steady_time = -1;
        plugin->process (plugin, &process);
    };
    Inputs refused, late;
    refused.midi (10, 0xb0, 100, 64); // Tune, its report refused
    late.midi (300, 0xb0, 101, 64); // Pitch, stamped past the block
    late.param (400, moonbass::ParamId::play, 1.0); // Play, stamped past the block
    told.refuse = true;
    block (refused);
    told.refuse = false;
    block (late);
    check (told.times.size() == 3, "the late controller, Play's release and the kept controller value are told");
    check (std::is_sorted (told.times.begin(), told.times.end()), "the output events are in time order");
    check (std::all_of (told.times.begin(), told.times.end(), [] (uint32_t t) { return t <= 255; }),
           "the output events are inside the block");
    // The Melodee page's edit of a parameter the host sets in the same block: the host's value is the newer, so the
    // page's is not told. An edit of another parameter than the host's is.
    const auto* screen = static_cast<const melodee_screen_t*> (plugin->get_extension (plugin, MELODEE_SCREEN_CLAP));
    const auto* params = static_cast<const clap_plugin_params_t*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
    check (screen && params, "the page and the parameters");
    const melodee_screen_input_t wheel { MELODEE_SCREEN_WHEEL, 1, 0 };
    auto edited = [&] { // the page's edit: which parameter it moved
        std::vector<double> before (params->count (plugin)), after (before.size());
        clap_param_info_t info {};
        for (int pass = 0; pass < 2; ++pass)
        {
            for (uint32_t i = 0; i < before.size(); ++i)
                params->get_info (plugin, i, &info), params->get_value (plugin, info.id, &(pass ? after : before)[i]);
            if (! pass) check (screen->input (plugin, &wheel), "the wheel edits the page's row");
        }
        for (uint32_t i = 0; i < before.size(); ++i)
            if (before[i] != after[i]) return params->get_info (plugin, i, &info), info;
        check (false, "the page's edit moved a parameter");
        return info;
    };
    const auto row = edited();
    Inputs own, another;
    own.param (0, row.id, row.min_value);
    told.ids.clear();
    block (own);
    double now = -1.0;
    params->get_value (plugin, row.id, &now);
    check (now == row.min_value && told.ids.empty(), "the page's older value is not told after the host's own");
    edited();
    another.param (0, row.id == moonbass::ParamId::tune ? moonbass::ParamId::decay : moonbass::ParamId::tune, 0.5);
    told.ids.clear();
    block (another);
    check (told.ids == std::vector<clap_id> { row.id }, "the page's value is told beside another parameter's");
    plugin->stop_processing (plugin);
    plugin->deactivate (plugin);
    plugin->destroy (plugin);
}
} // namespace

int main()
{
    clap_entry.init ("");
    testOutputTimes();
    {
        Tile t;
        check (t.tiles != nullptr, "the tiles extension");
        if (! t.tiles) return 1;
        hdslave_tile_hotspot_t slot {};
        for (int k = 0; k < 3; ++k)
            check (t.tiles->hit_test (t.plugin, 5, k * 107 + 50, 21, &slot)
                   && slot.param_id == moonbass::ParamId::sweep + k, "the top row controls the three envelope times");
        check (t.tiles->hit_test (t.plugin, 5, 44, 146, &slot) && slot.param_id == moonbass::ParamId::play, "kick pad is still playable");
        uint64_t ms = 1000;
        std::vector<uint32_t> rest;
        for (; ms < 2000; ms += 16) t.block (false), rest = t.paint (ms);
        t.block (true);
        int moved = 0;
        for (int n = 0; n < 10; ++n, ms += 16) moved += t.paint (ms) != rest;
        check (moved == 10, "a hit animates the Orbital Impact tile from its first frame");
        for (int n = 0; n < 40; ++n, ms += 16) t.paint (ms);
        check (t.paint (ms) == rest, "the hit's animation ends on the resting picture");

        // The panel shut for a second: a hit meanwhile is not played when it opens again.
        ms += 1000;
        t.block (true);
        check (t.paint (ms) == rest && t.paint (ms + 16) == rest && t.paint (ms + 48) == rest,
               "a hit while the panel was shut does not play when it opens");
    }
    clap_entry.deinit();
    std::printf ("tile_test: %d failed\n", failures);
    return failures != 0;
}
