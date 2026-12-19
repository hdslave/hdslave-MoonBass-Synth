// MoonBass's sound: one analog-style kick drum voice, run at the host's rate.
//
//   note / Play --> trigger: Gate Time opens the gate; the VCO's phase starts at 0
//   Pitch (+ key, Key Range and Pitch Mode) + Tune x pitch envelope + LFOs --> VCO: sine, bent toward a cusped wave (Harmonics)
//   gate --> Pulse (the gate's edge through a coupling high pass) + Noise (Metal Noise 1 + 2, during the gate) --> Attack
//   VCO --> VCA (held for the gate and Amp Hold, then Decay; Compression cuts the tail) + attack --> EQ (one-pole low pass) --> Volume --> out
//
// Every hit takes Tune, Decay, Pulse, Noise, Attack, both metal noises and Gate Time as they are at the hit, as the
// hardware's analog circuit does (its CV list calls these "not realtime"); Pitch, Harmonics, EQ, Compression, Volume
// and the LFOs move while it sounds.
//
// Cost: no allocation, no locks; the knobs are worked out every 8 frames, the attack section only for the gate and
// the moment after it, and nothing at all once the kick has died away (the LFOs' places are worked out from the time).
#pragma once

#include "params.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace moonbass
{
// --- Fast math ------------------------------------------------------------------------------------------------

// Two branch-free instructions (fmaxnm, fminnm); a NaN comes out as `lo`.
inline float clampf (float x, float lo, float hi)
{
#if defined(__arm__) && defined(MOONBASS_SP16)
    const float y = (x > lo) ? x : lo;
    return (y < hi) ? y : hi;
#else
    return std::fmin (std::fmax (x, lo), hi);
#endif
}

#if defined(__arm__) && defined(MOONBASS_SP16)
inline float rintVfp (float x)
{
    if (std::fabs (x) < 8388608.0f)
    {
        float raw;
        asm ("vcvtr.s32.f32 %0, %1" : "=t"(raw) : "t"(x));
        int32_t i;
        std::memcpy (&i, &raw, sizeof (i));
        return i == 0 ? std::copysign (0.0f, x) : (float) i;
    }
    return std::rint (x);
}

inline long lrintVfp (float x)
{
    if (std::fabs (x) < 2147483648.0f)
    {
        float raw;
        asm ("vcvtr.s32.f32 %0, %1" : "=t"(raw) : "t"(x));
        int32_t i;
        std::memcpy (&i, &raw, sizeof (i));
        return (long) i;
    }
    return std::lrint (x);
}
#endif

// 2^x to about 3e-6 relative (0.005 cent): the integer part by rounding, so the polynomial only spans [-0.5, 0.5].
// For pitch and the EQ's cutoff, whose octaves stay within [-30, 30]; envelope rates use exp.
inline float exp2Fast (float x)
{
#if defined(__arm__) && defined(MOONBASS_SP16)
    int32_t k;
    float xi;
    if (__builtin_expect (std::fabs (x) < 126.0f, 1))
    {
        float raw;
        asm ("vcvtr.s32.f32 %0, %1" : "=t"(raw) : "t"(x));
        std::memcpy (&k, &raw, sizeof (k));
        xi = (float) k;
    }
    else
    {
        xi = std::rint (x);
        k = (int32_t) xi;
    }
    const float f = x - xi;
    const float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    const int32_t bits = (k + 127) << 23;
    float scale;
    std::memcpy (&scale, &bits, sizeof (scale));
    return p * scale;
#else
    const float xi = std::rint (x), f = x - xi;
    const float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    const int32_t bits = ((int32_t) xi + 127) << 23;
    float scale;
    std::memcpy (&scale, &bits, sizeof (scale));
    return p * scale;
#endif
}

// tanh, rational, exact at 0 and +-3 where it reaches +-1 and holds: bounded, smooth, cheap.
inline float tanhFast (float x)
{
    x = clampf (x, -3.0f, 3.0f);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// sin(2 pi p) for a phase p in [0, 1]: folded to a quarter wave, then an odd polynomial (Taylor to x^9, under 4e-6).
inline float sinTurns (float p)
{
    float q = p - 0.5f; // sin(2 pi p) = -sin(2 pi q)
    q = q > 0.25f ? 0.5f - q : (q < -0.25f ? -0.5f - q : q);
    const float x = 6.28318531f * q, x2 = x * x;
    return -x * (1.0f + x2 * (-0.166666667f + x2 * (0.00833333333f + x2 * (-0.000198412698f + x2 * 2.75573192e-6f))));
}

// The trapezoidal one-pole's gain G = g / (1 + g), g = tan(x), x in [0, 1.26] (the cutoff's angle a sample): tan as
// a Pade (3,2), folded in so it costs one division.
inline float onePoleGain (float x)
{
    const float x2 = x * x, top = x * (15.0f - x2);
    return top / (15.0f - 6.0f * x2 + top);
}

inline int parity (uint32_t x)
{
#if defined(__arm__) && defined(MOONBASS_SP16)
    x ^= x >> 16;
    x ^= x >> 8;
    x ^= x >> 4;
    return (int) ((0x6996u >> (x & 15u)) & 1u);
#else
    return __builtin_parity (x);
#endif
}

#if defined(__arm__) && defined(MOONBASS_SP16)
inline float fmaNeg09 (float squeeze, float c)
{
    const double d = (double) (-0.9f) * (double) squeeze + (double) c;
    uint64_t dbits;
    std::memcpy (&dbits, &d, sizeof (dbits));
    if (__builtin_expect ((uint32_t) (dbits & 0x1fffffffu) == 0x10000000u, 0))
        return std::fma (-0.9f, squeeze, c);
    return (float) d;
}
#endif

// --- LFO ------------------------------------------------------------------------------------------------------------
// Its place is a function of the time (frames since prepare): the phase it had at an anchor plus the frames since
// times its rate. So it costs nothing while nothing sounds, and the same frames give the same place whatever the
// host's block size. A new rate, a retrigger, or the song's place (Clock synced, Mode Free) sets a new anchor. An
// anchor still to come holds it where it is until then (the song's place told a little behind where it got to).
struct Lfo
{
    double phase0 = 0.0;  // its place at the anchor, in cycles
    int64_t t0 = 0;       // the anchor's frame
    double inc = 0.0;     // cycles a frame
    bool once = false;    // One Shot: stops at the end of the cycle
    uint8_t wave = 2;

    double phaseAt (int64_t t) const
    {
#if defined(__arm__) && defined(MOONBASS_SP16)
        double df = 0.0;
        if (t > t0)
        {
            const uint64_t d = (uint64_t) (t - t0);
            df = d <= 0x7fffffffu ? (double) (int32_t) d : (double) d;
        }
        const double p = phase0 + df * inc;
        if (once)
            return p < 1.0 ? p : 1.0;
        if (p >= 0.0 && p < 2147483648.0)
            return p - (double) (int32_t) p;
        return p - std::floor (p);
#else
        const double p = phase0 + (double) std::max<int64_t> (t - t0, 0) * inc;
        if (once)
            return p < 1.0 ? p : 1.0;
        return p - std::floor (p);
#endif
    }
    void anchor (int64_t t, double phase) { phase0 = phase, t0 = t; }
    void setRate (int64_t t, double newInc)
    {
        if (newInc == inc)
            return;
        if (t < t0) // held: from its anchor on at the new rate
        {
            inc = newInc;
            return;
        }
        const double p = phaseAt (t);
        inc = newInc;
        anchor (t, p);
    }

    // The waves, -1..1, each starting where the manual draws it: at the end of a cycle (phase 1) a One Shot holds
    // the value the cycle ends on.
    static float shape (uint8_t wave, float p)
    {
        static constexpr float widths[8] = { 0.60f, 0.70f, 0.80f, 0.88f, 0.40f, 0.30f, 0.20f, 0.12f };
        switch (wave)
        {
            case 0: return 2.0f * p - 1.0f;                        // Saw Up
            case 1: return 1.0f - 2.0f * p;                        // Saw Down
            case 2: return sinTurns (p);                           // Sine
            case 3: return -sinTurns (p);                          // Sine -
            case 4: return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p; // Triangle /\ from the bottom
            case 5: return p < 0.5f ? 1.0f - 4.0f * p : 4.0f * p - 3.0f; // Triangle - \/
            case 6: return p < 0.5f ? 1.0f : -1.0f;                // Square: the top first
            case 7: return p < 0.5f ? -1.0f : 1.0f;                // Square -
            default: return p < widths[(wave - 8) & 7] ? 1.0f : -1.0f; // Pulse NN: NN % of the cycle on top
        }
    }
    float valueAt (int64_t t) const { return shape (wave, (float) phaseAt (t)); }
};

// --- Metal noise ----------------------------------------------------------------------------------------------------
// Metal Noise 1: Noise is white noise; 2-499 switch on, by the number's bits, nine square waves at unrelated high
// frequencies, combined by exclusive-or (each bit pattern periodic, together aperiodic: metallic, noise-like).
// Metal Noise 2: a 16-bit counter clocked at 20 kHz, its output the parity of (counter AND the number's bits), where
// Noise 2 Mask M01-M16 keeps that many of the counter's low bits: periodic, tone-like patterns, very high with a small
// mask, long with a large one. The number has nine bits: up to M09 the mask cuts it (a number with no bit inside the
// mask is silent; numbers differing only above it sound alike), from M10 it moves up into the mask's top bits, so
// each wider mask reaches slower counter bits (M16: up to 2^16 ticks, 3.3 s). Each edge is band-limited (a polynomial
// BLEP), so the output runs a frame behind the rest of the attack.
constexpr float metalHz[9] = { 587.3f, 845.1f, 1173.7f, 1637.9f, 2245.6f, 3091.2f, 4216.4f, 5803.9f, 7951.3f };
constexpr float metal2ClockHz = 20000.0f;

struct MetalNoise
{
    float phase[9] {};     // the squares' phases; bit i of `state` is square i's level (1: high)
    float dt[9] {};
    uint32_t state = 0;
    float clockPhase = 0.0f, clockDt = 0.0f;
    uint32_t counter = 0;
    uint32_t noiseSeed = 0x2545f491u;
    float held1 = 0.0f, held2 = 0.0f; // the samples still being built (emitted at the next frame)
    float last1 = 0.0f, last2 = 0.0f; // the last naive values (for a change of number)

    void prepare (float rate)
    {
        // Held under half a cycle (and the counter under a tick) a frame, which only bites below 20 kHz.
        for (int i = 0; i < 9; ++i)
            dt[i] = std::min (metalHz[i] / rate, 0.45f);
        clockDt = std::min (metal2ClockHz / rate, 1.0f);
        restart();
    }
    // Where the generators start (activation, and the host's reset).
    void restart()
    {
        state = 0;
        for (int i = 0; i < 9; ++i)
        {
            phase[i] = 0.1f * (float) i;
            state |= (phase[i] >= 0.5f ? 1u : 0u) << i;
        }
        clockPhase = 0.0f;
        counter = 0;
        noiseSeed = 0x2545f491u;
        restartEdges();
    }
    // A new attack: the band-limiting starts afresh (the generators run on).
    void restartEdges() { held1 = held2 = last1 = last2 = 0.0f; }

    static void blep (float h, float d, float& before, float& now)
    {
        before += 0.5f * h * d * d;
        now -= 0.5f * h * (1.0f - d) * (1.0f - d);
    }

    // The counter bits Metal Noise 2 reads, for its number (0 Off) and Noise 2 Mask (1-16).
    static uint32_t selection (int number, int maskWidth)
    {
        const uint32_t bits = (1u << maskWidth) - 1u, n = (uint32_t) number;
        return (maskWidth > 9 ? n << (maskWidth - 9) : n) & bits;
    }

    // One frame of both generators, summed; n1 is Metal Noise 1's number (0 Off, 1 Noise), sel the counter bits Metal
    // Noise 2 reads (0: off or silent).
    float next (int n1, uint32_t sel)
    {
        // Metal Noise 1.
        float before1 = 0.0f, now1 = 0.0f, naive1;
        if (n1 >= 2)
        {
            // The squares that change this frame, earliest first (at most one edge each: the fastest is under half
            // a cycle a frame).
            float when[9];
            uint8_t which[9];
            int flips = 0;
            for (int i = 0; i < 9; ++i)
            {
                const float from = phase[i];
                float to = from + dt[i];
                float d = -1.0f;
                if (from < 0.5f && to >= 0.5f)
                    d = (to - 0.5f) / dt[i];
                else if (to >= 1.0f)
                    d = (to - 1.0f) / dt[i];
                if (to >= 1.0f)
                    to -= 1.0f;
                phase[i] = to;
                if (d >= 0.0f)
                {
                    int k = flips++;
                    for (; k > 0 && when[k - 1] < d; --k) // larger d: longer ago
                        when[k] = when[k - 1], which[k] = which[k - 1];
                    when[k] = d, which[k] = (uint8_t) i;
                }
            }
            const uint32_t bits = (uint32_t) n1;
            float level = parity (state & bits) ? 1.0f : -1.0f;
            if (level != last1) // the number changed since the last frame: a step at its start
                blep (level - last1, 1.0f, before1, now1);
            for (int k = 0; k < flips; ++k)
            {
                state ^= 1u << which[k];
                if (bits & (1u << which[k]))
                    blep (-2.0f * level, when[k], before1, now1), level = -level;
            }
            naive1 = level;
        }
        else
        {
            for (int i = 0; i < 9; ++i) // the squares run on underneath
            {
                float to = phase[i] + dt[i];
                if (to >= 1.0f)
                    to -= 1.0f;
                if ((phase[i] < 0.5f) != (to < 0.5f))
                    state ^= 1u << i;
                phase[i] = to;
            }
            if (n1 == 1)
            {
                noiseSeed ^= noiseSeed << 13, noiseSeed ^= noiseSeed >> 17, noiseSeed ^= noiseSeed << 5;
                naive1 = (float) (int32_t) noiseSeed * (1.0f / 2147483648.0f);
            }
            else
                naive1 = 0.0f;
        }
        last1 = naive1;
        const float out1 = held1 + before1;
        held1 = naive1 + now1;

        // Metal Noise 2.
        float before2 = 0.0f, now2 = 0.0f;
        float to = clockPhase + clockDt;
        float tickAgo = -1.0f;
        if (to >= 1.0f)
            to -= 1.0f, tickAgo = to / clockDt;
        clockPhase = to;
        const float startLevel = sel == 0 ? 0.0f : (parity (counter & sel) ? 1.0f : -1.0f);
        if (startLevel != last2)
            blep (startLevel - last2, 1.0f, before2, now2);
        float naive2 = startLevel;
        if (tickAgo >= 0.0f)
        {
            counter = (counter + 1) & 0xffffu;
            naive2 = sel == 0 ? 0.0f : (parity (counter & sel) ? 1.0f : -1.0f);
            if (naive2 != startLevel)
                blep (naive2 - startLevel, tickAgo, before2, now2);
        }
        last2 = naive2;
        const float out2 = held2 + before2;
        held2 = naive2 + now2;
        return 0.8f * (out1 + out2);
    }
};

// --- Engine -------------------------------------------------------------------------------------------------------
constexpr float ln1000 = 6.90775528f; // a fall of 60 dB in natural-log units: Decay's time
// The song's place told no more than this (beats) from where its count has got to is CLAP's rounding of it.
constexpr double jumpSlack = 1.0e-3;
// By more than a 64th note (in quarters: hdslaveOS's own jump tolerance), it is a jump (a locate, a loop going round).
// Less is drift: hdslaveOS works the place out from its ticks, so it is not quite a straight line from block to block
// (a swung tick, a tick on a block's edge, MTC's trim: up to 0.0021 of a quarter), and a plug-in two tracks play is run
// twice a block (its second call told a block on, the next block's first a block back).
constexpr double jumpBeats = 1.0 / 16.0;

class Engine
{
public:
    void prepare (double hostRate, uint32_t)
    {
        rate = hostRate;
        const float r = (float) hostRate;
        invRate = 1.0f / r;
        lastSweepMs = 0.0f; // invalidate the cached coefficient on a rate change
        gateRise = 1.0f - std::exp (-1.0f / (25.0e-6f * r));            // the gate's edges: about 25 us
        couplingHp = 1.0f - std::exp (-6.28318531f * 150.0f / r);        // the pulse's coupling high pass: 150 Hz
        metal.prepare (r);
        reset();
    }

    void reset()
    {
        phase = 0.0f;
        pitchEnv = vcaEnv = 0.0f;
        gateLeft = pitchHoldLeft = ampHoldLeft = 0;
        gate = coupling = eqState = 0.0f;
        attacking = false;
        sounding = false;
        metal.restart();
        now = 0;
        hitFrame = -1;
        for (auto& l : lfo)
            l = Lfo {};
        playing = false;
        expectBeats = -1.0;
        songBeats0 = 0.0;
        songT0 = 0;
        bpm = 120.0;
        lastClock[0] = lastClock[1] = lastMode[0] = lastMode[1] = -1;
        eqForValid = false; // the rate may have changed, so the memoised EQ gain no longer holds
#if defined(__arm__) && defined(MOONBASS_SP16)
        compForValid = false;
        gateForValid = false;
        decayForValid = false;
#endif
        dirty = true;
        retarget();
        for (int i = 0; i < smoothed; ++i)
            smooth[i] = target[i];
#if defined(__arm__) && defined(MOONBASS_SP16)
        updateComp();
#endif
        moving = false;
        for (int i = 0; i < 2; ++i)
            if (knob[lfoId (i, lfoModeOf)] >= 1.5f) // a One Shot that has not been started holds its end
                lfo[i].anchor (0, 1.0);
    }

    // A parameter's value, from the frame the next render starts.
    void set (uint32_t id, float v)
    {
        if (id >= ParamId::count || knob[id] == v)
            return;
        knob[id] = v;
        dirty = true;
    }

    void press (uint32_t id)
    {
        if (id == ParamId::play)
            trigger (1.0f, 0.0f, -1, -1); // the panel's Play: full velocity, the pitch as set
    }

    // A state or preset was loaded: every glide is where it is going, from the next frame (a fresh instance
    // has no glide in flight). Only the load does this; a knob turned while a kick rings still eases.
    void settle()
    {
        if (dirty)
            retarget();
        for (int k = 0; k < smoothed; ++k)
            smooth[k] = target[k];
        moving = false;
        updateEq();
#if defined(__arm__) && defined(MOONBASS_SP16)
        updateComp();
#endif
    }

    // All sound off (MIDI CC 120, or a choke): the kick stops on this frame (a hit after it on the frame plays).
    void silence()
    {
        sounding = attacking = false;
        vcaEnv = pitchEnv = gate = coupling = eqState = 0.0f;
        gateLeft = 0;
        hitFrame = -1;
        hitNoteId = -1;
#ifdef MOONBASS_SP16
        hitChannel = hitPort = -1;
#endif
    }
    // A choke stops the hit its key played (key -1: whatever plays). A choke carrying a note id (hosts other
    // than Melodee send them) stops only the hit that id played.
#ifdef MOONBASS_SP16
    void choke (int key, int noteId = -1, int channel = -1, int port = -1)
    {
        if ((port >= 0 && hitPort >= 0 && port != hitPort)
            || (channel >= 0 && hitChannel >= 0 && channel != hitChannel))
            return;
        if (noteId >= 0)
        {
            if (noteId == hitNoteId)
                silence();
            return;
        }
        if (key < 0 || key == hitKey)
            silence();
    }
#else
    void choke (int key, int noteId = -1)
    {
        if (noteId >= 0)
        {
            if (noteId == hitNoteId)
                silence();
            return;
        }
        if (key < 0 || key == hitKey)
            silence();
    }
#endif

    // A MIDI note: the pitch counted from the Key Range's lowest key. A key outside the range (silent up to 0.1.8)
    // plays the key of its name inside the range, the nearest octave in (C1, a range of one key: C1), so a pad bank
    // (the drum map's - / +) is never silent; a key inside it plays as it always has.
#ifdef MOONBASS_SP16
    void note (int key, float velocity, int noteId = -1, int channel = -1, int port = -1)
#else
    void note (int key, float velocity, int noteId = -1)
#endif
    {
        const int split = std::min (std::max ((int) knob[ParamId::splitMode], 0), 6);
        const KeyRange range = splitRanges[split];
        int n = split == 0 ? 0 : key - range.low;
        const int span = range.high - range.low;
        if (n < 0)
            n = span < 12 ? 0 : (n % 12 + 12) % 12;
        else if (n > span)
            n = span < 12 ? 0 : n - 12 * ((n - span + 11) / 12);
        const float octaves = knob[ParamId::pitchMode] >= 0.5f ? (float) n / 12.0f
                                                                : std::log2 (1.0f + (float) n * linearKeyStep); // a semitone at the bottom, then equal Hz
#ifdef MOONBASS_SP16
        trigger (clampf (velocity, 0.0f, 1.0f), octaves, key, noteId, channel, port);
#else
        trigger (clampf (velocity, 0.0f, 1.0f), octaves, key, noteId);
#endif
    }

    // The host's transport for the block about to play: where the song is (beats) and its tempo. The LFOs whose
    // Clock follows the tempo use it; one running Free keeps in step with the song's beats from Play and after a jump.
    void transport (bool isPlaying, bool placed, double beats, double tempo, uint32_t frames)
    {
        // The song played on from the last block: how far the place told is from where that block's frames led (the
        // host's own test for a jump), and from where the song's count has got to (at the tempo it was counted at).
        const bool going = isPlaying && placed && playing && expectBeats >= 0.0;
        const double reached = going ? songAt (now) : 0.0;
        const double off = going ? beats - reached : 0.0;
        // Play, or a jump: more than a 64th note from either (as the host's `> jump_quarters`).
        const bool started = isPlaying && placed && (! going || std::fabs (beats - expectBeats) > jumpBeats || -off > jumpBeats);
        // Drift: the count more than CLAP's rounding from the place told, either way. Taken every time, so it never
        // builds up (MTC's trim moves the place at its speed while the tempo told stays as it is).
        const bool drifted = going && ! started && std::fabs (off) > jumpSlack;
        const bool newTempo = tempo != bpm;
        // The song's place is counted on from Play, a jump, drift or a new tempo, not from each block's (rounded)
        // start, so it is the same at a frame whatever the block size.
        const bool count = started || drifted || (isPlaying && placed && newTempo);
        playing = isPlaying && placed;
        if (newTempo)
            bpm = tempo, dirty = true; // the synced LFOs' rates, at the next tick
        if (count)
        {
            // Drift behind holds the count, and the LFOs in step with the song, where they got to until the song is
            // there again: no edge or cycle start comes twice. Else (Play, a jump, drift ahead, a new tempo) it goes
            // on from the place told, from this frame.
            if (drifted && off < 0.0)
                songBeats0 = reached, songT0 = now + (int64_t) std::ceil (-off / (bpm / 60.0 / rate));
            else
                songBeats0 = beats, songT0 = now;
            for (int i = 0; i < 2; ++i) // a new tempo too: in step from this frame, not from the next tick
                alignToSong (i);
        }
        expectBeats = playing ? beats + (double) frames * bpm / 60.0 / rate : -1.0;
    }

    void render (float* left, float* right, uint32_t frames)
    {
#if defined(__arm__) && defined(MOONBASS_SP16)
        uint32_t i = 0;
        while (i < frames)
        {
            if (! sounding)
            {
                // Nothing sounds: the rest of this run is silence. The knobs need no easing while nothing plays.
                if (dirty)
                    retarget();
                for (int k = 0; k < smoothed; ++k)
                    smooth[k] = target[k];
                moving = false;
                updateEq();
                updateComp();
                const uint32_t n = frames - i;
                std::memset (left + i, 0, sizeof (float) * n);
                if (right)
                    std::memset (right + i, 0, sizeof (float) * n);
                now += n;
                return;
            }
            if ((now & 7) == 0) // every 8 frames of the time (not of the block), whatever the block size
            {
                if (dirty)
                    retarget();
                if (moving)
                {
                    float far = 0.0f;
                    for (int k = 0; k < smoothed; ++k)
                    {
                        smooth[k] += (target[k] - smooth[k]) * 0.25f;
                        far = std::max (far, std::fabs (target[k] - smooth[k]));
                    }
                    if (far < 1.0e-5f)
                    {
                        for (int k = 0; k < smoothed; ++k)
                            smooth[k] = target[k];
                        moving = false;
                    }
                    updateEq();
                    updateComp();
                }
            }
            const uint32_t chunk = std::min (frames - i, 8u - (uint32_t) (now & 7u));
            const uint32_t end = i + chunk;
            do
            {
                const float y = voice();
                left[i] = y;
                if (right)
                    right[i] = y;
                ++i;
                ++now;
            } while (i < end && sounding);
        }
#else
        uint32_t i = 0;
        while (i < frames)
        {
            if (! sounding)
            {
                // Nothing sounds: the rest of this run is silence. The knobs need no easing while nothing plays.
                if (dirty)
                    retarget();
                for (int k = 0; k < smoothed; ++k)
                    smooth[k] = target[k];
                moving = false;
                updateEq();
#if defined(__arm__) && defined(MOONBASS_SP16)
                updateComp();
#endif
                const uint32_t n = frames - i;
                std::memset (left + i, 0, sizeof (float) * n);
                if (right)
                    std::memset (right + i, 0, sizeof (float) * n);
                now += n;
                return;
            }
            if ((now & 7) == 0) // every 8 frames of the time (not of the block), whatever the block size
            {
                if (dirty)
                    retarget();
                if (moving)
                {
                    // About 1 ms to arrive at 48 kHz: no zipper noise, no lag a hand would notice.
                    float far = 0.0f;
                    for (int k = 0; k < smoothed; ++k)
                    {
                        smooth[k] += (target[k] - smooth[k]) * 0.25f;
                        far = std::max (far, std::fabs (target[k] - smooth[k]));
                    }
                    if (far < 1.0e-5f)
                    {
                        for (int k = 0; k < smoothed; ++k)
                            smooth[k] = target[k];
                        moving = false;
                    }
                    updateEq(); // only the eased EQ moves it
#if defined(__arm__) && defined(MOONBASS_SP16)
                    updateComp();
#endif
                }
            }
            const float y = voice();
            left[i] = y;
            if (right)
                right[i] = y;
            ++i;
            ++now;
        }
#endif
    }

    uint32_t hitCount() const { return hits; }
    // The newest hit's strength (velocity through Dynamics, times Accent: 1 a full hit, up to 2), for the screen's
    // shockwave; the gate's charge is left out, so a full hit is a full wave at any Gate Time.
    float lastHitStrength() const { return hitStrength; }

private:
    uint32_t hits = 0; // screen notification; counts the kicks, one a frame
    enum Smoothed { pitchKnobS, harmonicsS, eqKnobS, compressionS, gainS, lfo1IntS, lfo2IntS, smoothed };
    enum LfoParam { lfoWaveOf, lfoSpeedOf, lfoIntOf, lfoDestOf, lfoModeOf, lfoClockOf };
    static uint32_t lfoId (int which, LfoParam p) { return (which == 0 ? ParamId::lfo1Wave : ParamId::lfo2Wave) + (uint32_t) p; }

    // The gain is a pure function of the eased EQ knob (and the rate, fixed between prepares): memoised on the
    // knob's exact bits, so a silent block whose EQ has not moved recomputes nothing, to the bit.
    void updateEq()
    {
        uint32_t bits;
        std::memcpy (&bits, &smooth[eqKnobS], sizeof (bits));
        if (eqForValid && bits == eqForBits)
            return;
        eqForValid = true, eqForBits = bits;
        eqGain = onePoleGain (std::min (exp2Fast (eqSpanOctaves * smooth[eqKnobS]) * eqOpenHz, 0.4f * (float) rate) * 3.14159265f * invRate);
    }
#if defined(__arm__) && defined(MOONBASS_SP16)
    void updateComp()
    {
        uint32_t bits;
        std::memcpy (&bits, &smooth[compressionS], sizeof (bits));
        if (compForValid && bits == compForBits)
            return;
        compForValid = true, compForBits = bits;
        compDenom = std::fma (-0.9f, smooth[compressionS], 1.0f);
    }
#endif

    // The CV inputs, summed into each destination: CV n In (0-5 V) times CV n Amt (-128..127, over 128), so 5 V at
    // +127 adds nearly the whole of the destination's range.
    void sumCvs()
    {
        cv[CvDest::off] = 0.0f;
        for (int dest = CvDest::off + 1; dest < CvDest::count; ++dest)
            cv[dest] = cvSum (knob, dest);
    }
    float withCv (uint32_t id, int dest) const { return clampf (knob[id] + cv[dest], 0.0f, 1.0f); }

    // The knobs' new targets (and the LFOs' rates), after a change.
    void retarget()
    {
        sumCvs();
        target[pitchKnobS] = withCv (ParamId::pitch, CvDest::pitch);
        target[harmonicsS] = withCv (ParamId::harmonics, CvDest::harmonics);
        target[eqKnobS] = withCv (ParamId::eq, CvDest::eq);
        target[compressionS] = withCv (ParamId::compression, CvDest::compression);
        target[gainS] = knob[ParamId::volume] * knob[ParamId::volume];
        target[lfo1IntS] = withCv (ParamId::lfo1Int, CvDest::lfo1Int);
        target[lfo2IntS] = withCv (ParamId::lfo2Int, CvDest::lfo2Int);
        for (int i = 0; i < 2; ++i)
        {
            Lfo& l = lfo[i];
            l.wave = (uint8_t) clampf (knob[lfoId (i, lfoWaveOf)], 0.0f, 15.0f);
            const int clock = (int) clampf (knob[lfoId (i, lfoClockOf)], 0.0f, 10.0f);
            const int mode = (int) knob[lfoId (i, lfoModeOf)];
            if (l.once != (mode == 2))
            {
                // Into One Shot: the cycle under way finishes, then holds. Out of it: on from where it stopped.
                const double at = l.phaseAt (now);
                l.once = mode == 2;
                l.anchor (now, at >= 1.0 ? 0.0 : at);
            }
            const double inc = clock == 0 ? (double) lfoHz (withCv (lfoId (i, lfoSpeedOf), i == 0 ? CvDest::lfo1Rate : CvDest::lfo2Rate)) / rate
                                          : syncedInc (clock);
            l.setRate (now, inc);
            if (clock != lastClock[i] || mode != lastMode[i])
            {
                lastClock[i] = clock, lastMode[i] = mode;
                alignToSong (i);
            }
            lfoDestMetal[i] = knob[lfoId (i, lfoDestOf)] >= 0.5f;
        }
        dirty = false;
        moving = true;
    }

    // Cycles a frame for a Clock that follows the tempo (one expression, so a rate set here and in retarget() is the
    // same to the bit and setRate() sees no change).
    double syncedInc (int clock) const { return bpm / 60.0 / lfoClockBeats[clock] / rate; }

    // The song's place at frame t, as counted from the place last told (held until songT0 when it was told behind).
    double songAt (int64_t t) const { return songBeats0 + (double) std::max<int64_t> (t - songT0, 0) * bpm / 60.0 / rate; }

    // An LFO whose Clock follows the tempo and whose Mode is Free sits where the song's beats put it, while the host
    // plays: a cycle starts on each multiple of its note value from the song's top. Held, it stands where it got to
    // until the hold ends.
    void alignToSong (int i)
    {
        const int clock = (int) knob[lfoId (i, lfoClockOf)];
        if (! playing || clock <= 0 || clock > 10 || (int) knob[lfoId (i, lfoModeOf)] != 0)
            return;
        const int64_t from = std::max (now, songT0);
        const double cycles = songAt (from) / lfoClockBeats[clock];
        lfo[i].inc = syncedInc (clock); // the tempo's rate from here, if it just changed
        lfo[i].anchor (from, cycles - std::floor (cycles));
    }

    // A hit's strength: velocity as far as Dynamics lets it, and the Accent CV (1 a full hit, up to 2).
    float strengthOf (float velocity) const
    {
        const float dynamics = knob[ParamId::dynamics];
        const float accent = clampf (1.0f + cv[CvDest::accent], 0.0f, 2.0f);
        return (1.0f - dynamics * (1.0f - velocity)) * accent;
    }

    // A hit's level: its strength, and how much a gate `ms` long charged the envelope (a short gate puts less energy
    // into it).
    float levelOf (float velocity, float ms) const
    {
        const float charge = 0.6f + 0.4f * (1.0f - std::exp (-ms / 2.0f));
        return strengthOf (velocity) * charge;
    }

    // A hit, from a note (its key) or Play (-1). Two on one frame (pads struck together, a pad over the sequence: a
    // host may give all of a block's notes its first frame) are one hit: the louder plays as if the other had not come,
    // its key, pitch, gate and level with it (equal, the later); nothing of the softer is taken.
#ifdef MOONBASS_SP16
    void trigger (float velocity, float keyOctaves, int key, int noteId, int channel = -1, int port = -1)
#else
    void trigger (float velocity, float keyOctaves, int key, int noteId)
#endif
    {
#if defined(__arm__) && defined(MOONBASS_SP16)
        uint32_t gbits;
        std::memcpy (&gbits, &knob[ParamId::gateTime], sizeof (gbits));
        if (! gateForValid || gbits != gateForBits)
        {
            gateForValid = true, gateForBits = gbits;
            memoGateMs = gateMs (knob[ParamId::gateTime]);
            memoGateCharge = 0.6f + 0.4f * (1.0f - std::exp (-memoGateMs / 2.0f));
        }
        const float ms = memoGateMs;
        const float charge = memoGateCharge;
#else
        const float ms = gateMs (knob[ParamId::gateTime]);
#endif
        if (now == hitFrame)
        {
            if (dirty)
                sumCvs(); // the Accent CV as it is now (retarget() works it out again)
#if defined(__arm__) && defined(MOONBASS_SP16)
            if (strengthOf (velocity) * charge < hitLevel)
#else
            if (levelOf (velocity, ms) < hitLevel)
#endif
                return;
            for (int i = 0; i < 2; ++i) // the LFOs as the hit it replaces found them: this one retriggers its own
                if (retriggered & (1u << i))
                    lfo[i] = lfoBefore[i];
        }
        else
            ++hits, hitFrame = now, hitWasSilent = ! sounding; // the screen counts one hit a frame
        if (dirty)
            retarget();
        hitKey = key;
        hitNoteId = noteId;
#ifdef MOONBASS_SP16
        hitChannel = channel;
        hitPort = port;
#endif
        // The first cycles can sit above the body before falling. Neither hold
        // lengthens the pulse or the noise. Latch all three times on the winning hit.
        const float sweepMs = knob[ParamId::sweep] > 0.0f ? knob[ParamId::sweep] : defaultSweepMs;
        if (sweepMs != lastSweepMs)
        {
            lastSweepMs = sweepMs;
            pitchFall = std::exp (-1.0f / ((sweepMs / 1000.0f) * (float) rate));
        }
        pitchHoldLeft = (int32_t) std::lrint (knob[ParamId::pitchHold] * 0.001 * rate);
        ampHoldLeft = (int32_t) std::lrint (knob[ParamId::ampHold] * 0.001 * rate);
        hitTune = withCv (ParamId::tune, CvDest::tune) * tuneOctavesMax;
#if defined(__arm__) && defined(MOONBASS_SP16)
        const float dec = withCv (ParamId::decay, CvDest::decay);
        uint32_t dbits;
        std::memcpy (&dbits, &dec, sizeof (dbits));
        if (! decayForValid || dbits != decayForBits)
        {
            decayForValid = true, decayForBits = dbits;
            memoVcaFall = std::exp (-ln1000 / (decaySeconds (dec) * (float) rate));
        }
        vcaFall = memoVcaFall;
#else
        vcaFall = std::exp (-ln1000 / (decaySeconds (withCv (ParamId::decay, CvDest::decay)) * (float) rate));
#endif
        hitPulse = withCv (ParamId::pulse, CvDest::pulse);
        hitNoise = withCv (ParamId::noise, CvDest::noise);
        hitAttack = withCv (ParamId::attack, CvDest::attack);
#if defined(__arm__) && defined(MOONBASS_SP16)
        metal1 = (int) lrintVfp (clampf (knob[ParamId::metalNoise1] + cv[CvDest::metal1] * (float) metalPatterns, 0.0f, (float) metalPatterns));
        const int metal2 = (int) lrintVfp (clampf (knob[ParamId::metalNoise2] + cv[CvDest::metal2] * (float) metalPatterns, 0.0f, (float) metalPatterns));
#else
        metal1 = (int) std::lrint (clampf (knob[ParamId::metalNoise1] + cv[CvDest::metal1] * (float) metalPatterns, 0.0f, (float) metalPatterns));
        const int metal2 = (int) std::lrint (clampf (knob[ParamId::metalNoise2] + cv[CvDest::metal2] * (float) metalPatterns, 0.0f, (float) metalPatterns));
#endif
        metal2Bits = MetalNoise::selection (metal2, (int) clampf (knob[ParamId::noise2Mask], 1.0f, 16.0f));
        gateLeft = std::max<int32_t> (1, (int32_t) std::lrint (ms * 0.001 * rate));
#if defined(__arm__) && defined(MOONBASS_SP16)
        const float str = strengthOf (velocity);
        hitLevel = str * charge;
        hitStrength = str;
#else
        hitLevel = levelOf (velocity, ms);
        hitStrength = strengthOf (velocity);
#endif
        keyOct = keyOctaves;

        phase = 0.0f;
        pitchEnv = 1.0f;
        vcaEnv = 1.0f;
        if (! attacking)
            metal.restartEdges();
        attacking = true;
        sounding = true;
        retriggered = 0;
        for (int i = 0; i < 2; ++i)
            if ((int) knob[lfoId (i, lfoModeOf)] != 0)
                lfoBefore[i] = lfo[i], retriggered |= 1u << i, lfo[i].anchor (now, 0.0);
        if (hitWasSilent) // nothing was sounding: the knobs are where they are, from the hit's first frame
        {
            for (int k = 0; k < smoothed; ++k)
                smooth[k] = target[k];
            moving = false;
            updateEq();
#if defined(__arm__) && defined(MOONBASS_SP16)
            updateComp();
#endif
        }
    }

    [[gnu::always_inline]] float voice()
    {
        // The LFOs.
        float lfoPitch = 0.0f, lfoMetal = 0.0f;
        for (int i = 0; i < 2; ++i)
        {
            const float depth = smooth[i == 0 ? lfo1IntS : lfo2IntS];
            if (depth <= 0.0f)
                continue;
            const float v = lfo[i].valueAt (now) * depth;
            if (lfoDestMetal[i]) lfoMetal += v;
            else lfoPitch += v;
        }

        // The VCO: Pitch, the key, the Tune envelope and the LFOs, in octaves above pitchLowHz.
        // (Memoising exp2Fast on the exact `octaves` was measured and dropped: with hits 13 ms apart the
        // pitch envelope moves the sum every frame, so the test only added instructions in the worst case.)
        const float octaves = smooth[pitchKnobS] * pitchSpanOctaves + keyOct + hitTune * pitchEnv + lfoPitch * lfoPitchOctaves;
        const float dt = std::min (exp2Fast (octaves) * pitchLowHz * invRate, maxDt);
        if (pitchHoldLeft > 0)
            --pitchHoldLeft;
        else
            pitchEnv *= pitchFall;
        float p = phase + dt;
        if (p >= 1.0f)
            p -= 1.0f;
        phase = p;
        const float sine = sinTurns (p);
        float q = p + 0.25f; // the cusped wave, its fundamental in phase with the sine: kinks at 3/4 of the cycle
        if (q >= 1.0f)
            q -= 1.0f;
        const float c = 2.0f * q - 1.0f;
        const float cusp = 2.46740110f * (0.333333333f - c * c);
        const float body = sine + smooth[harmonicsS] * (cusp - sine);

        // The VCA: held through the gate and Amp Hold, then Decay; Compression takes a threshold off the falling
        // envelope (the decay grows quieter and ends sooner; at the top only a click is left).
        const bool gateOpen = gateLeft > 0; // this frame is one of the gate's (the attack below hears the same)
        if (gateOpen)
            --gateLeft;
        else if (ampHoldLeft > 0)
            --ampHoldLeft;
        else
            vcaEnv *= vcaFall;
        // Compression takes 0.9 x its value off the envelope and scales back up; at 0 (the usual) there is nothing to
        // take, and no division. Both multiply-adds are fused, as the compiler fused them before this was spelled out.
        const float squeeze = smooth[compressionS];
        float amp = vcaEnv;
        if (squeeze != 0.0f)
#if defined(__arm__) && defined(MOONBASS_SP16)
            amp = fmaNeg09 (squeeze, vcaEnv) / compDenom;
#else
            amp = std::fma (-0.9f, squeeze, vcaEnv) / std::fma (-0.9f, squeeze, 1.0f);
#endif
        if (amp <= 3.0e-5f)
            amp = 0.0f, vcaEnv = 0.0f;
        float y = body * amp * hitLevel;

        // The attack: the gate's pulse and the noise during it, mixed by Attack.
        if (attacking)
        {
            gate += ((gateOpen ? 1.0f : 0.0f) - gate) * gateRise;
            coupling += (gate - coupling) * couplingHp;
            const int n1 = lfoMetal != 0.0f && metal1 >= 1
#if defined(__arm__) && defined(MOONBASS_SP16)
                               ? (int) lrintVfp (clampf ((float) metal1 + lfoMetal * lfoMetalPatterns, 1.0f, (float) metalPatterns))
#else
                               ? (int) std::lrint (clampf ((float) metal1 + lfoMetal * lfoMetalPatterns, 1.0f, (float) metalPatterns))
#endif
                               : metal1;
            const float noise = metal.next (n1, metal2Bits);
            y += hitAttack * (hitPulse * (gate - coupling) + hitNoise * noise * gate) * hitLevel;
            if (gateLeft == 0 && gate < 1.0e-6f && std::fabs (coupling) < 1.0e-6f)
                attacking = false, gate = coupling = 0.0f;
        }

        // EQ, Volume and a soft ceiling.
        const float v = (y - eqState) * eqGain;
        const float lp = v + eqState;
        eqState = lp + v;
        if (vcaEnv == 0.0f && ! attacking && std::fabs (eqState) < 1.0e-7f)
            sounding = false, eqState = 0.0f;
        // tanhFast tops out at exactly 1 (at 3); its multiply-adds can round a step past it there, so the last word
        // is +-1 (two instructions; nothing inside the range moves).
        return clampf (tanhFast (1.5f * lp * smooth[gainS]), -1.0f, 1.0f);
    }

    double rate = 48000.0;
    float invRate = 1.0f / 48000.0f;
    float pitchFall = 0.0f, gateRise = 0.0f, couplingHp = 0.0f;
    static constexpr float maxDt = 0.45f; // the VCO's step a frame at most: under Nyquist

    float knob[ParamId::count] {};
    float cv[CvDest::count] {};
    float target[smoothed] {}, smooth[smoothed] {};
    float eqGain = 0.5f;
    uint32_t eqForBits = 0; // the eased EQ knob's bits eqGain was worked out for (updateEq's memo)
    bool eqForValid = false;
#if defined(__arm__) && defined(MOONBASS_SP16)
    float compDenom = 1.0f;
    uint32_t compForBits = 0;
    bool compForValid = false;
    float memoGateMs = 0.0f, memoGateCharge = 0.0f, memoVcaFall = 0.0f;
    uint32_t gateForBits = 0, decayForBits = 0;
    bool gateForValid = false, decayForValid = false;
#endif
    bool dirty = true, moving = false;

    // The hit.
    float hitTune = 0.0f, vcaFall = 0.0f, hitPulse = 0.0f, hitNoise = 0.0f, hitAttack = 0.0f, hitLevel = 0.0f, keyOct = 0.0f;
    float hitStrength = 0.0f; // the screen's only
    int metal1 = 1;
    uint32_t metal2Bits = 0;
    int hitKey = -1; // the key that played the hit (-1: Play), for a choke
    int hitNoteId = -1; // its note id where the host sends one (-1: none), for a choke carrying an id
#ifdef MOONBASS_SP16
    int hitChannel = -1, hitPort = -1;
#endif
    int32_t gateLeft = 0, pitchHoldLeft = 0, ampHoldLeft = 0;
    float lastSweepMs = 0.0f;
    int64_t hitFrame = -1;       // the frame the hit started on (-1: none since a silence), for another on it
    bool hitWasSilent = false;   // nothing sounded before it
    uint32_t retriggered = 0;    // the LFOs it retriggered (bit i: LFO i + 1), and their places before
    Lfo lfoBefore[2];

    // The voice.
    float phase = 0.0f, pitchEnv = 0.0f, vcaEnv = 0.0f;
    float gate = 0.0f, coupling = 0.0f, eqState = 0.0f;
    bool attacking = false, sounding = false;
    MetalNoise metal;

    // Time and the LFOs.
    int64_t now = 0;
    Lfo lfo[2];
    bool lfoDestMetal[2] {};
    int lastClock[2] { -1, -1 }, lastMode[2] { -1, -1 };
    bool playing = false;
    double expectBeats = -1.0, songBeats0 = 0.0, bpm = 120.0;
    int64_t songT0 = 0;
};
} // namespace moonbass
