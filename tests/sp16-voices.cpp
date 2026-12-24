// Check what bounds the SP-16's load: 16 voices in all, a stolen voice that leaves without a click, and a reverb that
// comes to rest after its Size moved.
#include "engine.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace reverie;

static int failures = 0;
static void check (bool ok, const char* what, double value)
{
    std::printf ("%s %s (%g)\n", ok ? "ok  " : "FAIL", what, value);
    if (! ok) ++failures;
}

struct Player
{
    Telemetry telemetry;
    std::unique_ptr<Engine> engine { new Engine (&telemetry) };
    std::vector<float> left;
    int most = 0;

    Player()
    {
        using namespace ParamId;
        set (strum, 0.0f), set (humanize, 0.0f), set (ampAttack, envKnob (2.0f)), set (ampSustain, 1.0f), set (ampRelease, envKnob (6000.0f));
        engine->prepare (44100.0);
    }
    void set (int index, float value) { engine->set ((uint32_t) index, value); }
    int sounding() const { return __builtin_popcount (telemetry.sounding.load()); }
    void play (int blocks)
    {
        for (int b = 0; b < blocks; ++b)
        {
            float l[64], r[64];
            engine->render (l, r, 64);
            left.insert (left.end(), l, l + 64);
            most = std::max (most, sounding());
        }
    }
};

// The pads' chords have three to seven notes, so 16 voices are three to four chords.
static void sixteenVoices()
{
    Player p; // tails: the quietest go first, so the chord struck last always sounds whole
    bool whole = true;
    for (int c = 0; c < 16; ++c)
    {
        const int key = 36 + c % 8;
        p.engine->noteOn (key, 0.8f);
        p.play (100);
        whole = whole && (p.telemetry.padsHeld.load() >> (key - 36) & 1u);
        p.engine->noteOff (key);
        p.play (20);
    }
    check (p.most == 16, "chords over long tails reach 16 voices and no more", p.most);
    check (whole, "every struck chord is held until its release", whole);

    Player q; // held notes: with no tail left, the oldest go
    for (int c = 0; c < 7; ++c) q.engine->noteOn (44 + c, 0.8f), q.play (40);
    check (q.sounding() == 16 && q.most == 16, "held notes reach 16 voices and no more", q.most);
    check (q.telemetry.padsHeld.load() >> 14 & 1u, "the newest held chord sounds", q.telemetry.padsHeld.load());

    Player r; // a held chord outlasts the tails of others
    r.engine->noteOn (36, 0.8f), r.play (40);
    for (int c = 1; c < 8; ++c) r.engine->noteOn (36 + c, 0.8f), r.play (20), r.engine->noteOff (36 + c), r.play (20);
    check (r.telemetry.padsHeld.load() & 1u, "a held chord outlasts seven chords that let go", r.telemetry.padsHeld.load());
}

// A nearly silent chord takes the tails of loud ones: what is left to hear is how they leave. On pure low sines with the
// effects off, a click shows as a second difference far above the sound's own.
static void stealsAreSmooth()
{
    using namespace ParamId;
    Player p;
    for (int o = 0; o < 2; ++o)
        p.set ((int) osc (o, 0), 11.0f), p.set ((int) osc (o, 1), 0.0f), p.set ((int) osc (o, 5), 1.0f);
    for (int id : { (int) air, (int) ensMix, (int) dlyMix, (int) revMix, (int) motionDepth, (int) lfoPitch, (int) lfoWave, (int) lfoCutoff, (int) filterEnv })
        p.set (id, 0.0f);
    p.set (cutoff, 1.0f), p.set (velocity, 1.0f), p.set (octave, -1.0f);
    p.engine->prepare (44100.0);
    for (int c = 0; c < 4; ++c) p.engine->noteOn (36 + c, 0.9f), p.play (60), p.engine->noteOff (36 + c), p.play (4);
    const auto roughest = [&p] (size_t from, size_t to)
    {
        float most = 0.0f;
        for (size_t i = from + 2; i < to; ++i) most = std::max (most, std::fabs (p.left[i] - 2.0f * p.left[i - 1] + p.left[i - 2]));
        return most;
    };
    const size_t strike = p.left.size();
    p.engine->noteOn (41, 0.0f);
    p.play (12);
    const float before = roughest (strike - 1024, strike), at = roughest (strike - 2, strike + 512);
    check (before > 0.0f && at < 2.0f * before, "tails leave without a click: roughness at the strike over before", at / before);
}

static void reverbSettles()
{
    for (float rate : { 44100.0f, 48000.0f, 96000.0f })
        for (float size : { 0.85f, 0.95f, 0.5f, 1.0f })
        {
            std::unique_ptr<Reverb> reverb (new Reverb);
            reverb->prepare (rate);
            const auto run = [&] (float at, float seconds)
            {
                for (int t = 0; t < (int) (seconds * rate / (float) tickSize); ++t) reverb->control (0.4f, at, 5.0f, 5000.0f, 10.0f, 0.2f);
            };
            run (0.7f, 0.1f);
            const bool rested = reverb->settled();
            run (size, 0.05f);
            const bool moved = ! reverb->settled();
            run (size, 5.0f);
            check (rested && moved && reverb->settled(), "the reverb settles after Size moved from 0.7 to", size);
        }
}

int main()
{
    uint32_t mode; // as the plug-in's process call: flush to zero
    asm volatile ("vmrs %0, fpscr" : "=r" (mode));
    asm volatile ("vmsr fpscr, %0" :: "r" (mode | (1u << 24)));
    sixteenVoices();
    stealsAreSmooth();
    reverbSettles();
    std::printf ("%d failures\n", failures);
    return failures != 0;
}
