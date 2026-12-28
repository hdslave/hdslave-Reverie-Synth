// Check what bounds the SP-16's load: 16 voices in all, a stolen voice that leaves without a click and in its own time,
// a reverb that comes to rest after its Size moved, and silent notes and effects that end, but none that can be heard.
#include "engine.h"
#include <cmath>
#include <cstring>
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
    void alone() // the voices without the effects, in full level
    {
        using namespace ParamId;
        for (int id : { (int) air, (int) ensMix, (int) dlyMix, (int) revMix, (int) phaserMix }) set (id, 0.0f);
    }
    void still() // and nothing moves in their sound
    {
        using namespace ParamId;
        for (int id : { (int) motionDepth, (int) lfoPitch, (int) lfoWave, (int) lfoCutoff, (int) filterEnv, (int) drift }) set (id, 0.0f);
    }
    void ring (int from, float level) // sixteen single notes, let go together, over the tails or the release that was set
    {
        for (int n = 0; n < 16; ++n) engine->keyOn (from + n, level, 0), play (2);
        play (128), engine->inputModeChanged();
    }
    // The largest second difference: on pure low sines a click stands far above the sound's own.
    float roughest (size_t from, size_t to) const
    {
        float most = 0.0f;
        for (size_t i = std::max<size_t> (from, 2); i < std::min (to, left.size()); ++i)
            most = std::max (most, std::fabs (left[i] - 2.0f * left[i - 1] + left[i - 2]));
        return most;
    }
    float peak (double from, double to) const // seconds from the start
    {
        float most = 0.0f;
        for (size_t i = (size_t) (from * 44100.0); i < std::min (left.size(), (size_t) (to * 44100.0)); ++i) most = std::max (most, std::fabs (left[i]));
        return most;
    }
    double now() const { return (double) left.size() / 44100.0; }
    double until (int voices, double limit) // seconds until no more than this many voices sound
    {
        const double start = now();
        while (sounding() > voices && now() - start < limit) play (1);
        return now() - start;
    }
    double untilQuiet (double limit)
    {
        const double start = now();
        while (! engine->quiet() && now() - start < limit) play (1);
        return now() - start;
    }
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

// A tail ends when it has faded by itself, at -80 dB, or when a new note needs its voice: never because others are louder.
static void tailsRingOut()
{
    using namespace ParamId;
    Player p;
    p.alone(), p.set (velocity, 0.0f), p.set (ampRelease, envKnob (3000.0f));
    p.engine->prepare (44100.0);
    p.engine->noteOn (36, 0.8f), p.play (100);
    const int chord = p.sounding();
    p.engine->noteOff (36), p.play (4);
    const double own = p.until (0, 10.0);
    check (own > 3.7 && own < 4.3, "a chord that rings by itself keeps its whole release", own);

    p.engine->noteOn (36, 0.8f), p.play (100), p.engine->noteOff (36), p.play (4);
    p.engine->noteOn (43, 0.8f), p.play (20);
    const int both = p.sounding();
    const double under = p.until (both - chord, 10.0) + 20.0 * 64.0 / 44100.0;
    check (std::fabs (under - own) < 0.05, "it keeps it under a louder chord too", under);
}

// How a chord takes over the voices of ringing notes: the sound it takes away, as the difference between a passage with
// and without the strike of a silent chord. Sixteen single notes ring, and the strike takes the first of them. Returns
// how much of them is missing 0-4, 8-12, 16-20 and 28-32 ms after the strike, against 60 ms on, when they are gone (over
// 1 because they fade by themselves too).
static std::vector<double> takenAway (float strumTime, float takenVelocity)
{
    using namespace ParamId;
    std::vector<float> sound[2];
    size_t strike = 0;
    for (int struck = 0; struck < 2; ++struck)
    {
        Player p;
        p.alone(), p.set (velocity, 1.0f), p.set (cutoff, 1.0f);
        for (int id : { (int) motionDepth, (int) lfoPitch, (int) lfoWave, (int) lfoCutoff, (int) filterEnv, (int) drift }) p.set (id, 0.0f);
        p.engine->prepare (44100.0);
        for (int n = 0; n < 16; ++n) p.engine->keyOn (60 + n, n < 8 ? takenVelocity : 0.9f, 0), p.play (2);
        p.play (60);
        p.set (strum, strumKnob (strumTime)), p.engine->inputModeChanged(), p.play (4);
        if (p.sounding() != 16) check (false, "sixteen notes ring before the strike", p.sounding());
        strike = p.left.size();
        if (struck != 0) p.engine->noteOn (41, 0.0f);
        p.play (100);
        sound[struck] = p.left;
    }
    const auto missing = [&] (double from, double to)
    {
        double sum = 0.0;
        const size_t a = strike + (size_t) (from * 44.1), b = strike + (size_t) (to * 44.1);
        for (size_t i = a; i < b; ++i) sum += std::pow ((double) sound[0][i] - sound[1][i], 2.0);
        return std::sqrt (sum / (double) (b - a));
    };
    const double all = missing (60.0, 120.0);
    return { missing (0.0, 4.0) / all, missing (8.0, 12.0) / all, missing (16.0, 20.0) / all, missing (28.0, 32.0) / all };
}

static void voicesHandOver()
{
    using namespace ParamId;
    const auto loud = takenAway (0.0f, 0.9f), quiet = takenAway (0.0f, 0.02f), strummed = takenAway (10.0f, 0.9f);
    check (loud[0] < 0.5, "a loud note leaves gently", loud[0]);
    check (loud[1] > 0.95, "and is gone 8 ms after the strike", loud[1]);
    check (quiet[0] > 0.8, "a quiet note leaves at once", quiet[0]);
    check (strummed[0] < 0.6 * loud[0] && strummed[1] < 0.8 * loud[1], "under a strum the old notes leave as the new ones come", strummed[1]);
    check (strummed[3] > 0.9, "and are gone with its first notes", strummed[3]);

    // Sixteen loud notes ring, then a slow strum. Only its first note, which begins at once, sounds beside the note it
    // replaces. The strike is on a tick boundary, where hosts put it, and then in the middle of a tick.
    for (uint32_t into : { 0u, 7u })
    {
        Player p;
        p.alone(), p.set (strum, strumKnob (18.0f)), p.engine->prepare (44100.0);
        for (int n = 0; n < 16; ++n) p.engine->keyOn (60 + n, 0.9f, 0), p.play (2);
        p.play (60), p.engine->inputModeChanged();
        float l[16], r[16];
        if (into != 0) p.engine->render (l, r, into);
        p.engine->noteOn (41, 0.9f);
        if (into != 0) p.engine->render (l, r, 16 - into);
        int first = 0, later = 0;
        for (int tick = 0; tick < 400; ++tick)
        {
            p.engine->render (l, r, 16);
            int& most = tick < 24 ? first : later;
            most = std::max (most, p.engine->mixedVoices());
        }
        check (first == 17, "the first note of a strum begins over the note it replaces", first);
        check (later == 16, "and no later one does", later);
    }
}

// How many voices are mixed while fades run: a strum's own beside at most eight long ones.
static void fadesAreCounted()
{
    using namespace ParamId;
    float l[64], r[64];
    {
        Player p; // two slow strums 1.5 ms apart: ten notes give way, and none of them is hurried
        p.alone(), p.set (strum, strumKnob (18.0f)), p.engine->prepare (44100.0), p.ring (60, 0.9f), p.play (8);
        p.engine->noteOn (41, 0.9f), p.engine->render (l, r, 64);
        const int one = p.engine->mixedVoices();
        p.engine->noteOn (43, 0.9f), p.engine->render (l, r, 64);
        check (one == 17 && p.engine->mixedVoices() == 18, "strummed chords add one voice each while their old notes leave", p.engine->mixedVoices());
    }
    {
        Player p; // four chords at once, Strum at 0: all sixteen notes give way, eight of them slowly
        p.alone(), p.engine->prepare (44100.0), p.ring (60, 0.9f), p.play (8);
        for (int c = 0; c < 4; ++c) p.engine->noteOn (41 + c, 0.9f);
        p.engine->render (l, r, 32);
        const int all = p.engine->mixedVoices();
        p.engine->render (l, r, 64);
        check (all == 32 && p.engine->mixedVoices() == 24, "at most eight long fades sound beside their new notes", p.engine->mixedVoices());
    }
}

// A stolen note never outlasts itself: choked, in a short release, or ended by All Sound Off just after the strike.
static void endedNotesEnd()
{
    using namespace ParamId;
    const char* const what[] = { "a choked note ends under a new strum", "so does one in a 5 ms release", "All Sound Off ends the fades too",
                                 "and so does a choke of the old notes' pads", "a pluck of 5 ms ends under a new strum" };
    for (int how = 0; how < 5; ++how)
    {
        Player p;
        p.alone(), p.still(), p.set (strum, strumKnob (20.0f)), p.set (velocity, 1.0f);
        if (how == 1) p.set (ampRelease, envKnob (5.0f));
        p.engine->prepare (44100.0);
        if (how == 4) p.set (ampAttack, 0.0f), p.set (ampSustain, 0.0f), p.set (ampDecay, envKnob (5.0f)), p.play (400);
        for (int n = 0; n < 16; ++n) p.engine->keyOn (48 + n, 0.3f, 0), p.play (how == 4 ? 0 : 2);
        p.play (how == 4 ? 1 : 128);
        if (how == 0) p.engine->choke (-1);
        else if (how < 4) p.engine->inputModeChanged();
        p.engine->noteOn (41, 0.0f);
        if (how == 2) p.play (1), p.engine->controller (120, 0, 0);
        if (how == 3)
        {
            p.play (1);
            for (int n = 0; n < 16; ++n) p.engine->choke (48 + n, 0);
        }
        const double at = p.now();
        p.play (40);
        check (p.peak (at - 0.01, at) > 0.05f && p.peak (at + 0.006, at + 0.03) < 0.01f, what[how], p.peak (at + 0.006, at + 0.03));
    }
}

// Pads struck 1.5 to 6 ms apart over sixteen ringing notes, with a long strum: every note that gives way still fades.
static void fastPadsDoNotClick()
{
    using namespace ParamId;
    for (int gap : { 1, 2, 4 })
    {
        Player p;
        p.alone(), p.still();
        for (int o = 0; o < 2; ++o) p.set ((int) osc (o, 0), 11.0f), p.set ((int) osc (o, 1), 0.0f), p.set ((int) osc (o, 5), 1.0f);
        p.set (cutoff, 1.0f), p.set (velocity, 1.0f), p.set (octave, -1.0f), p.set (strum, strumKnob (20.0f)), p.set (ampAttack, envKnob (5.0f));
        p.engine->prepare (44100.0), p.ring (36, 0.4f), p.play (8);
        const size_t at = p.left.size();
        for (int c = 0; c < 8; ++c) p.engine->noteOn (36 + c, 0.4f), p.play (gap);
        p.play (60);
        const double rough = p.roughest (at, p.left.size()) / p.roughest (at - 4000, at);
        check (rough < 5.0, "eight pads in a row take their voices without a click", rough);
    }
}

// Ten pads within a third of a millisecond, the most expensive block there is: the first five's notes have barely begun
// when the others take their voices. They stop, and only the chord that sounded before them fades.
static void flamsAddNoFades()
{
    using namespace ParamId;
    for (const float attack : { 1000.0f, 5.0f })
    {
        Player p;
        p.alone(), p.still(), p.set (voicing, (float) Voicing::open), p.set (strum, 0.0f), p.set (ampAttack, envKnob (attack));
        p.engine->prepare (44100.0);
        for (int key : { 44, 45, 46, 47, 48 }) p.engine->noteOn (key, 0.8f);
        p.play (128);
        for (int key : { 44, 45, 46, 47, 48 }) p.engine->noteOff (key);
        for (int key : { 36, 37, 49, 50, 51 }) p.engine->noteOn (key, 0.8f);
        float l[12], r[12];
        p.engine->render (l, r, 12);
        const int one = p.engine->mixedVoices();
        for (int key : { 44, 45, 46, 47, 48 }) p.engine->noteOn (key, 0.8f);
        const int both = p.engine->mixedVoices();
        if (attack > 5.0f) check (one == 32 && both == 32, "a second strike within a millisecond adds no fades", both);
        else check (one == 32 && both == 48, "but for notes that are already loud", both);
    }
}

// Unison moves on the sample of a strike (a sound change, a locked step): the notes that give way keep their own. With
// the new count they played streams without a pitch. All sixteen give way to silent notes, so nothing else is heard.
static void fadesKeepTheirUnison()
{
    using namespace ParamId;
    const auto strike = [] (float strumTime, int from, int to)
    {
        Player p;
        p.alone(), p.still(), p.set (velocity, 1.0f), p.set (strum, strumKnob (strumTime));
        for (int o = 0; o < 2; ++o) p.set ((int) osc (o, 5), (float) from);
        p.engine->prepare (44100.0), p.ring (60, 0.2f), p.play (4);
        p.left.clear();
        for (int o = 0; o < 2; ++o) p.set ((int) osc (o, 5), (float) to);
        for (int c = 0; c < 4; ++c) p.engine->noteOn (41 + c, 0.0f);
        p.play (32);
        return p.left;
    };
    for (float strumTime : { 0.0f, 10.0f })
        for (int from : { 1, 4 })
        {
            const std::vector<float> still = strike (strumTime, from, from), moved = strike (strumTime, from, 5 - from);
            float most = 0.0f, loudest = 0.0f;
            for (size_t i = 0; i < still.size(); ++i)
                most = std::max (most, std::fabs (still[i] - moved[i])), loudest = std::max (loudest, std::fabs (still[i]));
            check (loudest > 0.1f && most < 0.001f, "fades keep their unison counts when Unison moves", most);
        }
}

// Held at a Sustain of 0: silent, still held, and back when Sustain is raised.
static void silentNotesStayHeld()
{
    using namespace ParamId;
    Player p;
    p.alone(), p.set (ampSustain, 0.0f), p.set (ampDecay, envKnob (300.0f));
    p.engine->prepare (44100.0);
    p.engine->noteOn (36, 0.8f), p.play (100);
    const int chord = p.sounding();
    p.play (1400);
    check (p.peak (0.0, 0.1) > 0.01f && p.peak (p.now() - 0.5, p.now()) == 0.0f, "a held chord at Sustain 0 decays to silence", p.peak (p.now() - 0.5, p.now()));
    check (p.sounding() == chord && (p.telemetry.padsHeld.load() & 1u), "it is still held", p.sounding());
    p.set (ampSustain, 1.0f), p.play (700);
    check (p.peak (p.now() - 0.2, p.now()) > 0.01f, "raising Sustain brings it back", p.peak (p.now() - 0.2, p.now()));

    Player r; // under the reverb: its tail ends too, and both come back
    r.alone(), r.set (revMix, 0.5f), r.set (revDecay, 0.0f), r.set (ampSustain, 0.0f), r.set (ampDecay, envKnob (300.0f));
    r.engine->prepare (44100.0);
    r.engine->noteOn (36, 0.8f), r.play (100);
    const uint32_t resets = r.engine->fxResets();
    r.play (5900);
    check (r.engine->fxResets() > resets, "the effects sleep under it", r.engine->fxResets() - resets);
    check (r.peak (r.now() - 0.5, r.now()) == 0.0f && r.sounding() == chord, "the reverb ends under a silent held chord", r.peak (r.now() - 0.5, r.now()));
    r.set (ampSustain, 1.0f), r.play (700);
    const uint32_t before = r.engine->fxResets();
    r.engine->controller (120, 0, 1);
    check (r.engine->fxResets() == before, "All Sound Off on another channel leaves its reverb alone", r.engine->fxResets() - before);
    r.engine->noteOff (36), r.set (ampRelease, envKnob (5.0f));
    r.until (0, 1.0), r.play (70); // the chord itself has ended: what is left is the reverb
    check (r.sounding() == 0 && r.peak (r.now() - 0.05, r.now()) > 1e-4f, "and the reverb is back with the chord", r.peak (r.now() - 0.05, r.now()));
}

static void effectsEnd()
{
    using namespace ParamId;
    const auto shortNote = [] (Player& p)
    {
        p.set (ampRelease, envKnob (20.0f)), p.engine->prepare (44100.0);
        p.engine->noteOn (36, 0.8f), p.play (100), p.engine->noteOff (36);
    };
    {
        Player p; // the reverb: heard to -96 dBFS, then asleep without a step
        p.alone(), p.set (revMix, 0.5f), shortNote (p);
        const double end = p.untilQuiet (60.0), now = p.now();
        check (p.engine->quiet() && p.peak (now - 0.7, now) < 2e-5f, "the reverb is under -94 dBFS before it sleeps", p.peak (now - 0.7, now));
        check (p.peak (now - 1.2, now - 0.5) > 5e-6f, "it sleeps within a second of getting there", end);
        float step = 0.0f;
        p.play (4);
        for (size_t i = (size_t) (now * 44100.0) - 3000; i < p.left.size(); ++i) step = std::max (step, std::fabs (p.left[i] - p.left[i - 1]));
        check (step < 1e-5f && p.left.back() == 0.0f, "and ends without a step", step);
    }
    {
        Player p; // one echo, 3 s after a short note: silence in between is not the end
        p.alone(), p.set (dlyMix, 0.8f), p.set (dlyFeedback, 0.0f), p.set (dlyTime, (float) (sizeof (delayBeats) / sizeof (delayBeats[0]) - 1));
        p.engine->transport (false, 0.0, 40.0);
        shortNote (p);
        const double end = p.untilQuiet (30.0);
        check (p.peak (1.0, 2.5) < 1e-5f && p.peak (2.9, 3.6) > 1e-3f, "an echo after 3 s of silence is heard", p.peak (2.9, 3.6));
        check (end < 9.0, "and the delay sleeps after the last one", end);
    }
    {
        Player p; // Volume at 0 hides the tail for a second: it is still there
        p.alone(), p.set (revMix, 0.5f), shortNote (p);
        p.play (100), p.set (volume, 0.0f), p.play (1400), p.set (volume, 0.8f), p.play (200);
        check (p.peak (p.now() - 0.2, p.now()) > 1e-4f, "a tail returns when Volume comes back up", p.peak (p.now() - 0.2, p.now()));
    }
    for (int hidden : { 700, 1500, 2200 })
    {
        Player p; // echoes a second apart, and Volume comes back between two of them
        int beats = 0;
        while (delayBeats[beats] < 2.0) ++beats;
        p.alone(), p.set (dlyMix, 0.8f), p.set (dlyFeedback, 0.9f), p.set (dlyTime, (float) beats), p.engine->transport (false, 0.0, 120.0);
        shortNote (p);
        p.play (344), p.set (volume, 0.0f), p.play (hidden), p.set (volume, 0.7f);
        const double at = p.now();
        p.play (2800);
        check (p.peak (at + 2.0, at + 4.0) > 0.005f, "and so do echoes", p.peak (at + 2.0, at + 4.0)); // one side has every other
    }
    {
        Player p; // the effects slept under a silent held note, which then ended: its channel no longer keeps them ringing
        p.alone(), p.set (revMix, 0.5f), p.set (revDecay, 0.0f), p.set (ampSustain, 0.0f), p.set (ampDecay, envKnob (300.0f)), p.set (ampRelease, envKnob (5.0f));
        p.engine->prepare (44100.0);
        p.engine->noteOn (36, 0.8f, 0), p.play (5500), p.engine->noteOff (36, 0), p.play (70);
        p.set (ampSustain, 1.0f), p.engine->noteOn (40, 0.8f, 1), p.play (140), p.engine->controller (120, 0, 1);
        const double at = p.now();
        p.play (300);
        check (p.peak (at + 0.1, at + 0.4) < 0.02f, "All Sound Off on the one channel that plays clears the reverb", p.peak (at + 0.1, at + 0.4));
    }
}

// Where a host cuts its blocks must not decide when a tail goes: fast chord changes over 16 voices, then a held chord at
// Sustain 0, then the effects' own end.
static std::vector<float> inBlocksOf (uint32_t size)
{
    using namespace ParamId;
    Player p;
    p.set (ampRelease, envKnob (900.0f)), p.set (humanize, 0.4f), p.set (revMix, 0.4f), p.set (revDecay, 0.0f), p.set (dlyMix, 0.0f);
    p.engine->prepare (44100.0);
    std::vector<float> out;
    const auto until = [&] (uint32_t end)
    {
        while (out.size() < end)
        {
            const uint32_t at = (uint32_t) out.size(), n = std::min (size, end - at);
            float r[4096];
            out.resize (at + n);
            p.engine->render (out.data() + at, r, n);
        }
    };
    for (uint32_t c = 0; c < 12; ++c)
    {
        until (c * 9001);
        if (c > 0) p.engine->noteOff ((int) (36 + (c - 1) % 3 * 3));
        p.engine->noteOn ((int) (36 + c % 3 * 3), c % 4 == 0 ? 1.0f : 0.5f);
    }
    until (112001), p.set (ampDecay, envKnob (100.0f)), p.set (ampSustain, 0.0f);
    until (150001), p.engine->noteOff (42);
    until (340000);
    out.push_back (p.engine->quiet() ? 1.0f : 0.0f);
    return out;
}

// Held notes that fall silent one after another, a Sustain that brings them back, and effects that sleep under them.
static std::vector<float> silentInBlocksOf (uint32_t size, int key, float level)
{
    using namespace ParamId;
    Player p;
    p.alone(), p.set (ensMix, 0.6f), p.set (ampSustain, 0.0f), p.set (ampDecay, envKnob (300.0f)), p.set (humanize, 0.5f);
    p.engine->prepare (44100.0);
    std::vector<float> out;
    const auto until = [&] (uint32_t end)
    {
        while (out.size() < end)
        {
            const uint32_t at = (uint32_t) out.size(), n = std::min (size, end - at);
            float r[4096];
            out.resize (at + n);
            p.engine->render (out.data() + at, r, n);
        }
    };
    p.engine->noteOn (key, level), until (36864), p.set (ampSustain, 0.7f);
    until (49152), p.set (ampSustain, 0.0f);
    until (159744), p.engine->noteOn (key + 1, 0.8f); // the effects slept before it
    until (180224);
    return out;
}

static void sameInEveryBlockSize()
{
    const std::vector<float> want = inBlocksOf (64);
    check (want.back() == 1.0f, "the passage for the block sizes ends asleep", want.back());
    for (uint32_t size : { 1u, 37u, 128u, 4096u })
        check (inBlocksOf (size) == want, "the same samples in blocks of", size);
    int same = 0, all = 0;
    for (int key : { 36, 44, 47 })
        for (float level : { 0.1f, 0.4f, 1.0f })
        {
            const std::vector<float> byTick = silentInBlocksOf (16, key, level);
            for (uint32_t size : { 37u, 64u, 128u, 4096u }) ++all, same += silentInBlocksOf (size, key, level) == byTick;
        }
    check (same == all, "and where held notes fall silent", same);
}

// Check both sides of each stroke boundary as well as phases across a wrap.
// The panel uses the scalar path. The audio thread may use the cached strokes.
static void motionCoordinates()
{
    int compared = 0, different = 0;
    const auto compare = [&] (int shape, float phase)
    {
        float x, y, quickX, quickY;
        motionPoint (shape, phase, x, y);
        motionPoint (shape, phase, quickX, quickY, fast::armScalarFpMode());
        ++compared;
        if (std::memcmp (&x, &quickX, sizeof x) || std::memcmp (&y, &quickY, sizeof y)) ++different;
    };
    for (int i = 0; i <= 10; ++i)
    {
        const float boundary = (float) i / 5.0f;
        compare (Motion::star, boundary);
        compare (Motion::star, std::nextafter (boundary, 3.0f));
        if (i) compare (Motion::star, std::nextafter (boundary, 0.0f));
    }
    for (int i = 0; i < 8192; ++i)
        compare (Motion::star, (float) i / 4096.0f);
    check (different == 0, "Motion coordinates match at every tested phase", compared);
}

// Stress the 1-3 sample paths while old unison counts are still fading.
// The same timeline must give identical stereo samples with larger buffers.
static void shortUnisonSpans()
{
    using namespace ParamId;
    const auto play = [] (uint32_t block)
    {
        Player p;
        p.set (ampAttack, 0.0f);
        p.set (osc1Unison, 4), p.set (osc2Unison, 4);
        p.set (motionShape, Motion::star), p.set (motionDepth, 1.0f), p.set (motionRetrig, 1);
        p.set (motionSpread, 0.0f), p.set (xDest1, Dest::width), p.set (yDest1, Dest::waves);
        p.engine->prepare (44100.0);
        constexpr uint32_t frames = 4096;
        std::vector<float> stereo (2 * frames);
        uint32_t at = 0;
        const auto until = [&] (uint32_t end)
        {
            while (at < end)
            {
                const uint32_t n = std::min (block, end - at);
                p.engine->render (stereo.data() + at, stereo.data() + frames + at, n);
                at += n;
            }
        };
        for (int key = 44; key <= 48; ++key) p.engine->noteOn (key, 0.8f);
        for (uint32_t i = 0; i < 8; ++i)
        {
            const uint32_t hit = 1024 + 321 * i;
            until (hit);
            p.set (motionX, (i & 1) ? 1.0f : -1.0f);
            p.set (motionSync, (i & 2) ? 1.0f : 0.0f);
            p.set (osc2Unison, (i & 1) ? 4.0f : 2.0f);
            for (int key = 44; key <= 48; ++key) p.engine->noteOff (key), p.engine->noteOn (key - 8, 0.8f);
            until (hit + 12);
            p.set (osc2Unison, 4);
            for (int key = 44; key <= 48; ++key) p.engine->noteOff (key - 8), p.engine->noteOn (key, 0.8f);
        }
        until (frames);
        return stereo;
    };
    const auto want = play (64);
    check (std::any_of (want.begin(), want.end(), [] (float v) { return std::fabs (v) > 0.001f; }),
           "the short-span passage sounds", (double) (want.size() / 2));
    for (uint32_t block : { 1u, 2u, 3u, 37u })
        check (std::memcmp (play (block).data(), want.data(), want.size() * sizeof (float)) == 0,
               "same stereo samples on split unison retriggers in blocks of", block);
}

int main()
{
    uint32_t mode; // as the plug-in's process call: flush to zero
    asm volatile ("vmrs %0, fpscr" : "=r" (mode));
    asm volatile ("vmsr fpscr, %0" :: "r" (mode | (1u << 24)));
    motionCoordinates();
    shortUnisonSpans();
    sixteenVoices();
    stealsAreSmooth();
    reverbSettles();
    voicesHandOver();
    fadesAreCounted();
    endedNotesEnd();
    fastPadsDoNotClick();
    flamsAddNoFades();
    fadesKeepTheirUnison();
    tailsRingOut();
    silentNotesStayHeld();
    effectsEnd();
    sameInEveryBlockSize();
    std::printf ("%d failures\n", failures);
    return failures != 0;
}
