// Reverie's effects, in the order they run: a stereo phaser on SP-16, an ensemble (three modulated delays a side, a slow and a quick LFO, as
// the string machines' ensembles did), a ping-pong delay locked to the tempo (filtered feedback), and a reverb: an
// eight-line feedback delay network (Hadamard mixing, each line damped and slowly modulated, lengths set by Size and
// gains by Decay), with input diffusion, a pre-delay, a high-pass ahead of it to keep the low end clear, and Shimmer:
// an octave-up pitch shifter fed back into the reverb's input.
//
// Each effect updates its own controls every control tick (16 samples, the engine's grid) and ramps them across
// it, so its output does not depend on how a host cuts its blocks. A reset (All Sound Off, the host's reset, falling
// asleep) does no work on the lines whatever their length (DelayLine), and none at all when nothing ran since the
// last one.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif


#if defined(REVERIE_SP16) && defined(__arm__)
// The audio thread's functions sit together in the SP-16 clap, in the order of these numbers: its link sorts these
// sections by name. The order spreads the code one callback runs evenly over the instruction cache's 256 sets of
// four lines (docs/sp16-software-map.md has the search and how to run it again after a function grows). A function
// made from a template cannot be placed and stays after the group. `end` is reverie.cpp's marker and stays last.
#define REVERIE_AUDIO_SECTION_NAME(place) ".text.sorted.reverie." #place
#define REVERIE_AUDIO_SECTION(place) __attribute__((section (REVERIE_AUDIO_SECTION_NAME (place))))
#define REVERIE_AUDIO_CODE(function) REVERIE_AUDIO_SECTION (REVERIE_PLACE_##function)
#define REVERIE_PLACE_renderFourWide 10
#define REVERIE_PLACE_fillVoicePan 11
#define REVERIE_PLACE_addStereoAir 12
#define REVERIE_PLACE_renderIntoMix 13
#define REVERIE_PLACE_renderPairIntoMix 14
#define REVERIE_PLACE_sinesOfPhases 15
#define REVERIE_PLACE_render 16
#define REVERIE_PLACE_playAudition 17
#define REVERIE_PLACE_prepareShortPan 18
#define REVERIE_PLACE_delayProcess 19
#define REVERIE_PLACE_routeMotion 20
#define REVERIE_PLACE_tick 21
#define REVERIE_PLACE_renderByVoice 22
#define REVERIE_PLACE_tellHost 23
#define REVERIE_PLACE_control 24
#define REVERIE_PLACE_derive 25
#define REVERIE_PLACE_handle 26
#define REVERIE_PLACE_limit 27
#define REVERIE_PLACE_finishOutput 28
#define REVERIE_PLACE_sharedMotionPoint 29
#define REVERIE_PLACE_renderStereoMix 30
#define REVERIE_PLACE_noteOn 31
#define REVERIE_PLACE_voiceModulation 32
#define REVERIE_PLACE_pluginProcess 33
#define REVERIE_PLACE_renderVoice 34
#define REVERIE_PLACE_requestPaint 35
#define REVERIE_PLACE_reverbControl 36
#define REVERIE_PLACE_end 99
#else
#define REVERIE_AUDIO_CODE(function)
#endif
// The scalar loops the SP-16 leaves for its vector paths stay out of line there, which keeps the audio thread's code
// small. Elsewhere they are part of their callers, as before.
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
#define REVERIE_RARE_PATH __attribute__((noinline))
#else
#define REVERIE_RARE_PATH __attribute__((always_inline))
#endif

namespace reverie
{
constexpr int tickSize = 16;

namespace fast
{
// Wrapped phases are small and nonnegative; keep libm's result outside that range, including signed zero.
inline float floorPhase (float x)
{
#if defined(REVERIE_SP16) && defined(__arm__)
    if (x > 0.0f && x < 0x1p31f) return (float) (int32_t) x;
#endif
    return std::floor (x);
}

// The clocks' phases too: positive, far below 2^31, so the conversion's truncation is the floor exactly.
inline double floorPhase (double x)
{
#if defined(REVERIE_SP16) && defined(__arm__)
    if (x > 0.0 && x < 0x1p31) return (double) (int32_t) x;
#endif
    return std::floor (x);
}

constexpr float sineCoefficients[] = { 0.99997f, -0.16649f, 0.0080665f };
// sin (x) for any x (5th-order odd polynomial on the reduced range; error under 2e-4).
template <bool unitPhase = false>
constexpr float sin (float x)
{
    constexpr float invTwoPi = 0.15915494f, twoPi = 6.2831853f, pi = 3.14159265f;
#if defined(REVERIE_SP16) && defined(__arm__)
    const float turns = x * invTwoPi + 0.5f;
    // With a wrapped LFO or nonnegative phase, truncation gives the floor.
    if constexpr (unitPhase) x -= twoPi * (float) (int32_t) turns;
    else x -= twoPi * floorPhase (turns);
#else
    x -= twoPi * floorPhase (x * invTwoPi + 0.5f); // -pi..pi
#endif
    if (x > pi * 0.5f) x = pi - x;
    else if (x < -pi * 0.5f) x = -pi - x;
    const float x2 = x * x;
    return x * (sineCoefficients[0] + x2 * (sineCoefficients[1] + x2 * sineCoefficients[2]));
}
#if defined(REVERIE_SP16) && defined(__arm__)
inline float sinOfUnitPhase (float phase) { return sin<true> (6.2831853f * phase); }
#endif
template <bool unitPhase = false>
constexpr float cos (float x) { return sin<unitPhase> (x + 1.5707963f); }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
// The SP-16 toolchain's arm_neon.h writes the float comparisons and negation with C operators, and the compiler
// turns those into one scalar operation a lane. These are the single NEON instructions, with the same results
// wherever the scalar unit flushes subnormals as NEON does (and for values that are never subnormal anywhere).
inline uint32x4_t greaterThan (float32x4_t a, float32x4_t b)
{
    uint32x4_t mask;
    asm ("vcgt.f32 %q0, %q1, %q2" : "=w" (mask) : "w" (a), "w" (b));
    return mask;
}
inline uint32x2_t greaterThan (float32x2_t a, float32x2_t b)
{
    uint32x2_t mask;
    asm ("vcgt.f32 %P0, %P1, %P2" : "=w" (mask) : "w" (a), "w" (b));
    return mask;
}
inline float32x4_t negated (float32x4_t a)
{
    float32x4_t result;
    asm ("vneg.f32 %q0, %q1" : "=w" (result) : "w" (a));
    return result;
}
// One value in every lane, from a single literal word: a constant vector would take four in the function's pool.
inline float32x4_t lanes (float value)
{
    asm ("" : "+w" (value));
    return vdupq_n_f32 (value);
}
// sin (x) of `vectors` groups of four phases, in place: each lane with the scalar's reduction and polynomial in its
// order. For phases that are not negative, where the conversion's truncation is the scalar's floor. Out of line:
// the control ticks share one copy. (Static: the compiler refuses a placed section for an inline function here.)
REVERIE_AUDIO_CODE (sinesOfPhases) __attribute__((noinline, unused)) static void sinesOfPhases (float* phases, int vectors)
{
    constexpr float invTwoPi = 0.15915494f, twoPi = 6.2831853f, pi = 3.14159265f;
    const float32x4_t quarter = lanes (pi * 0.5f), half = lanes (pi);
    const float32x4_t first = lanes (sineCoefficients[0]), second = lanes (sineCoefficients[1]);
    const float32x4_t minusQuarter = negated (quarter), minusHalf = negated (half);
    asm ("" : "+r" (vectors)); // a count the compiler cannot see: one copy of the loop's body, not one a vector
    do
    {
        float32x4_t x = vld1q_f32 (phases);
        const float32x4_t turns = vmlaq_n_f32 (vdupq_n_f32 (0.5f), x, invTwoPi);
        x = vmlsq_n_f32 (x, vcvtq_f32_s32 (vcvtq_s32_f32 (turns)), twoPi); // -pi..pi
        x = vbslq_f32 (greaterThan (x, quarter), vsubq_f32 (half, x), x);
        x = vbslq_f32 (greaterThan (minusQuarter, x), vsubq_f32 (minusHalf, x), x);
        const float32x4_t x2 = vmulq_f32 (x, x);
        const float32x4_t inner = vmlaq_n_f32 (second, x2, sineCoefficients[2]);
        vst1q_f32 (phases, vmulq_f32 (x, vmlaq_f32 (first, x2, inner)));
        phases += 4;
    } while (--vectors > 0);
}
#endif
#if defined(REVERIE_SP16) && defined(__arm__)
inline uint32_t armScalarFpMode()
{
    uint32_t fpscr;
    asm volatile ("vmrs %0, fpscr" : "=r" (fpscr));
    // Bits 22–23 select rounding and bit 24 enables flush-to-zero.
    return (fpscr >> 22) & 7u;
}

inline bool neonMatchesScalar (uint32_t mode = armScalarFpMode())
{
    // ARMv7 NEON rounds to nearest and flushes subnormals.
    return mode == 4u;
}
#endif

constexpr float exp2Coefficients[] = { 0.69314720f, 0.24022652f, 0.05550411f, 0.00961813f, 0.00133336f, 0.00015403f };
// 2^x for any x a pitch needs (an error under 1e-6, 0.002 cent): the fraction by a polynomial, the rest in the
// exponent's bits.
inline float exp2 (float x)
{
    x = std::clamp (x, -126.0f, 126.0f);
#if defined(REVERIE_SP16) && defined(__arm__)
    // The bounded exponent fits in an integer. Correct truncation toward zero to floor.
    const int32_t truncated = (int32_t) x;
    const int32_t i = truncated - (x < (float) truncated);
    const float f = x - (float) i;
#else
    const float i = std::floor (x), f = x - i;
#endif
    const auto& c = exp2Coefficients;
    const float p = 1.0f + f * (c[0] + f * (c[1] + f * (c[2] + f * (c[3] + f * (c[4] + f * c[5])))));
    uint32_t bits;
    std::memcpy (&bits, &p, 4);
    bits += (uint32_t) (int32_t) i << 23; // the exponent moved by i (two's complement: a negative i wraps)
    float out;
    std::memcpy (&out, &bits, 4);
    return out;
}
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
// Same polynomial and exponent construction for the two oscillator pitches and filter cutoff.
inline float32x4_t exp2 (float32x4_t x)
{
    // Two bounds and six coefficients fit on one cache line. Load each once and
    // broadcast from registers instead of loading a vector literal per coefficient.
    constexpr auto& c = exp2Coefficients;
    alignas (32) static constexpr float coefficients[] = { c[0], c[1], c[2], c[3], c[4], c[5], -126.0f, 126.0f };
    const float32x4x2_t pairs = vld2q_f32 (coefficients);
    const float32x4_t even = pairs.val[0], odd = pairs.val[1];
    x = vminq_f32 (vmaxq_f32 (x, vdupq_lane_f32 (vget_high_f32 (even), 1)), vdupq_lane_f32 (vget_high_f32 (odd), 1));
    const int32x4_t truncated = vcvtq_s32_f32 (x);
    const int32x4_t below = vreinterpretq_s32_u32 (greaterThan (vcvtq_f32_s32 (truncated), x));
    const int32x4_t whole = vaddq_s32 (truncated, below);
    const float32x4_t f = vsubq_f32 (x, vcvtq_f32_s32 (whole));
    float32x4_t p = vmlaq_lane_f32 (vdupq_lane_f32 (vget_high_f32 (even), 0), f, vget_high_f32 (odd), 0);
    p = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (odd), 1), f, p);
    p = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (even), 1), f, p);
    p = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (odd), 0), f, p);
    p = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (even), 0), f, p);
    p = vmlaq_f32 (vdupq_n_f32 (1.0f), f, p);
    const uint32x4_t exponent = vshlq_n_u32 (vreinterpretq_u32_s32 (whole), 23);
    return vreinterpretq_f32_u32 (vaddq_u32 (vreinterpretq_u32_f32 (p), exponent));
}
#endif
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
// Zeroes a short scratch buffer in line. A libc call costs more than these few stores.
inline void clear (float* samples, int count)
{
    float32x4_t zero = vdupq_n_f32 (0.0f);
    asm ("" : "+w" (zero)); // opaque: the compiler would turn known zero stores back into the call
    for (int vectors = count >> 2; vectors > 0; --vectors, samples += 4) vst1q_f32 (samples, zero);
    for (int rest = count & 3; rest > 0; --rest, ++samples) vst1q_lane_f32 (samples, zero, 0);
}
#endif
// 2^x for |x| up to about 0.5 (detune, drift: an error under 0.1 cent).
constexpr float exp2SmallCoefficients[] = { 0.6931472f, 0.2402265f, 0.0555041f, 0.0096181f };
inline float exp2Small (float x)
{
    const auto& c = exp2SmallCoefficients;
    return 1.0f + x * (c[0] + x * (c[1] + x * (c[2] + x * c[3])));
}

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
inline float32x4_t exp2Small (float32x4_t x)
{
    const auto& c = exp2SmallCoefficients;
    // Load the four coefficients together. Keep GCC from expanding them into separate vector literals.
    float32x4_t coeff = vld1q_f32 (c);
    asm ("" : "+w" (coeff));
    const float32x4_t cubic = vmlaq_lane_f32 (vdupq_lane_f32 (vget_high_f32 (coeff), 0), x, vget_high_f32 (coeff), 1);
    const float32x4_t quadratic = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (coeff), 1), x, cubic);
    const float32x4_t linear = vmlaq_f32 (vdupq_lane_f32 (vget_low_f32 (coeff), 0), x, quadratic);
    return vmlaq_f32 (vdupq_n_f32 (1.0f), x, linear);
}
#endif
// tan (x) for 0 <= x < 1.5 (a Pade approximant; the filters' prewarping).
inline float tan (float x)
{
    const float x2 = x * x;
    return x * (135135.0f + x2 * (-17325.0f + x2 * (378.0f - x2))) / (135135.0f + x2 * (-62370.0f + x2 * (3150.0f - 28.0f * x2)));
}
// tanh, smooth to 1 (a rational fit; the limiter's knee).
inline float tanh (float x)
{
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}
} // namespace fast

// A delay line of a power-of-two length.
//
// A clear costs nothing, however long the line (the delay's are a megabyte each): it only forgets what was written.
// `fill` counts the samples written since (up to the length); until the line is full again, before each block the
// effect zeroes the few places that block will read and that were not written since (silenceStale), so the block
// reads exactly what a wiped line would give, through the same code.
struct DelayLine
{
    std::vector<float> buffer;
    uint32_t mask = 0, at = 0, fill = 0;
#if defined(REVERIE_SP16) && defined(__arm__)
    uint32_t origin = 0;
#else
    static constexpr uint32_t origin = 0;
#endif

    void allocate (size_t minimum, size_t padding = 0) // main thread
    {
        size_t n = 16;
        while (n < minimum) n <<= 1;
        buffer.assign (n + padding, 0.0f);
#if defined(REVERIE_SP16) && defined(__arm__)
        // A padded feedback ring has room to start on a 32-byte cache line.
        constexpr uintptr_t lineMask = 31u;
        constexpr size_t alignmentSlack = lineMask / sizeof (float);
        origin = padding < alignmentSlack ? 0u : ((uintptr_t (0) - reinterpret_cast<uintptr_t> (buffer.data())) & lineMask) / sizeof (float);
#endif
        mask = (uint32_t) n - 1;
        at = 0;
        fill = (uint32_t) n; // zeros: silence already
    }
    float* data() { return buffer.data() + origin; }
    const float* data() const { return buffer.data() + origin; }

    void clear() { at = 0, fill = 0; }
    bool full() const { return fill > mask; }
    // `n` samples written by a block.
    void wrote (uint32_t n) { fill = std::min (fill + n, mask + 1); }
    // Ahead of a block: the place it reads `back` samples before the newest once `pushed` of its samples are in (and
    // a place either side, for rounding) set to silence where nothing was written since the clear.
    void silenceStale (float back, uint32_t pushed)
    {
        const uint32_t written = fill + pushed;
        const uint32_t from = back >= 1.0f ? (uint32_t) back - 1u : 0u;
        for (uint32_t d = std::max (from, written); d <= from + 3u; ++d)
            data()[(at + pushed - 1u - d) & mask] = 0.0f;
    }
    // A fixed tap's successive read windows cover one run of stale slots, possibly across the wrap.
    void silenceStaleFixed (uint32_t back, uint32_t firstPush, uint32_t n)
    {
        const uint32_t from = back > 0 ? back - 1u : 0u;
        const uint32_t written = fill + firstPush;
        if (n == 0 || written >= from + 4u) return;
        const uint32_t count = std::min (n + 3u, from + 4u - written);
        const uint32_t begin = (at + firstPush - 4u - from) & mask;
        const uint32_t first = std::min (count, mask + 1u - begin);
        std::fill_n (data() + begin, first, 0.0f);
        if (first < count) std::fill_n (data(), count - first, 0.0f);
    }
    void push (float x) { data()[at] = x; at = (at + 1) & mask; }
    // `d` samples before the newest (0 = the newest).
    float tap (uint32_t d) const { return data()[(at - 1u - d) & mask]; }
    float tapFrac (float d) const
    {
        const uint32_t i = (uint32_t) d;
        const float f = d - (float) i;
        return interpolate (data(), mask, at - 1u - i, f);
    }
    static float interpolate (const float* buffer, uint32_t mask, uint32_t tap, float fraction)
    {
        const float a = buffer[tap & mask], b = buffer[(tap - 1u) & mask];
        return a + (b - a) * fraction;
    }
};

inline float onePoleCoef (float hz, float rate) { return 1.0f - std::exp (-6.2831853f * hz / rate); }

// Six first-order allpasses in series give three moving notches when mixed with the dry path.
// Each channel keeps its own history. A zero LFO rate parks both lanes for an envelope-only sweep.
class Phaser
{
public:
    void prepare (float sampleRate)
    {
        tickSeconds = (float) tickSize / sampleRate;
        radiansPerHz = 3.14159265f / sampleRate;
        maxHz = sampleRate * 0.40f;
        envelopeLag = 1.0f - std::exp (-tickSeconds / 0.008f);
        reset();
    }

    void reset()
    {
        if (! active) return;
        for (auto& lane : lanes) lane = {};
        phase = envelope = blend = feedback = 0.0f;
        active = false;
    }

    void control (float mix, float rateHz, float resonance, float envAmount, float filterEnv)
    {
        if (mix == 0.0f)
        {
            reset();
            return;
        }

        // A new strummed chord can take over halfway through the preceding chord's release.
        envelope += (filterEnv - envelope) * envelopeLag;
        const float envelopeOctaves = 3.4f * envAmount * (envelope - 0.5f);
        const float lfoDepth = 1.25f * std::min (1.0f, 20.0f * rateHz);
        phase += rateHz * tickSeconds;
        phase -= std::floor (phase);
        for (int c = 0; c < 2; ++c)
        {
            Lane& lane = lanes[c];
            const float lfo = fast::sin<true> (6.2831853f * (phase + 0.10f * (float) c));
            const float hz = std::min (maxHz, 465.0f * fast::exp2 (envelopeOctaves + lfoDepth * lfo));
            const float g = fast::tan (radiansPerHz * hz);
            const float target = (g - 1.0f) / (g + 1.0f);
            if (! active) lane.coefficient = target;
            lane.step = (target - lane.coefficient) / (float) tickSize;
        }

        const float targetFeedback = 0.78f * resonance;
        feedbackStep = (targetFeedback - feedback) / (float) tickSize;
        // Compensate the dry/wet balance for the feedback so the notches stay deep at full Mix.
        const float targetBlend = 0.5f * mix * (1.0f + targetFeedback);
        blendStep = (targetBlend - blend) / (float) tickSize;
        active = true;
    }

    void process (float* left, float* right, int n)
    {
        if (! active) return;
        for (int i = 0; i < n; ++i)
        {
            feedback += feedbackStep;
            blend += blendStep;
            left[i] = lanes[0].process (left[i], feedback, blend);
            right[i] = lanes[1].process (right[i], feedback, blend);
        }
    }

private:
    struct Lane
    {
        float state[6] {}, previous = 0.0f, coefficient = 0.0f, step = 0.0f;

        float process (float input, float feedback, float blend)
        {
            coefficient += step;
            float x = input + feedback * (previous - input);
            for (float& z : state)
            {
                const float y = coefficient * x + z;
                z = x - coefficient * y;
                x = y;
            }
            previous = x;
            return input + blend * (x - input);
        }
    };
    Lane lanes[2] {};
    float tickSeconds = 0.0f, radiansPerHz = 0.0f, maxHz = 0.0f, envelopeLag = 0.0f;
    float phase = 0.0f, envelope = 0.0f, feedback = 0.0f, feedbackStep = 0.0f, blend = 0.0f, blendStep = 0.0f;
    bool active = false;
};

// --- Ensemble ---------------------------------------------------------------------------------------------------
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
// Each tap's place on the slow LFO, as Ensemble::controlTaps() forms it (taps 0..2 left, 3..5 right). One cache line.
constexpr float ensembleTapThird = 2.0943951f, ensembleTapSixth = 1.0471976f;
alignas (32) constexpr float ensembleTapPhases[8] = {
    ensembleTapThird * 0.0f + 0.0f, ensembleTapThird * 1.0f + 0.0f, ensembleTapThird * 2.0f + 0.0f,
    ensembleTapThird * 0.0f + ensembleTapSixth, ensembleTapThird * 1.0f + ensembleTapSixth,
    ensembleTapThird * 2.0f + ensembleTapSixth
};
#endif
class Ensemble
{
public:
    void prepare (float sampleRate)
    {
        rate = sampleRate;
        clean = false;
        reset();
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // One slot past each ring mirrors its first sample for runWetPaired().
        for (auto& d : line) d.allocate ((size_t) (0.04f * rate) + 4, 1);
#else
        for (auto& d : line) d.allocate ((size_t) (0.04f * rate) + 4);
#endif
        filled = true; // zeros: nothing stale to read
    }
    // Silence: the lines cleared and the LFOs back at their start. Nothing to do if nothing ran since the last.
    void reset()
    {
        if (clean) return;
        for (auto& d : line) d.clear();
        filled = false;
        slow = fastPhase = 0.0f;
        primed = false;
        clean = true;
        ++resets;
    }
    uint32_t resets = 0; // the resets that had something to clear (for the tests)

    // Once a tick: mix, depth (0..1) and the slow LFO's rate (Hz).
    void control (float mix, float depth, float hz)
    {
        clean = false;
        wet = mix;
        dry = 1.0f - 0.4f * mix;
        const float tickSeconds = (float) tickSize / rate;
        slow += 6.2831853f * hz * tickSeconds;
        fastPhase += 6.2831853f * (5.9f + hz * 1.3f) * tickSeconds;
        if (slow > 6.2831853f) slow -= 6.2831853f;
        if (fastPhase > 6.2831853f) fastPhase -= 6.2831853f;
        const float base = 0.0075f * rate, swing = (0.0006f + 0.0032f * depth) * rate, quick = 0.00018f * rate * (0.3f + depth);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (primed && slow >= 0.0f && fastPhase >= 0.0f && fast::neonMatchesScalar())
        {
            // The six taps' two sines each, as controlTaps() forms them: the slow LFO of taps 0..3, the slow then the
            // quick LFO of taps 4 and 5, the quick LFO of taps 0..3.
            alignas (16) float sines[12];
            const float32x4_t slowPhase = vdupq_n_f32 (slow), quickPhase = vdupq_n_f32 (fastPhase);
            const float32x4_t first = vld1q_f32 (ensembleTapPhases);
            const float32x2_t last = vld1_f32 (ensembleTapPhases + 4);
            vst1q_f32 (sines, vaddq_f32 (slowPhase, first));
            vst1q_f32 (sines + 4, vcombine_f32 (vadd_f32 (vget_low_f32 (slowPhase), last),
                                                vadd_f32 (vget_low_f32 (quickPhase), vmul_n_f32 (last, 1.7f))));
            vst1q_f32 (sines + 8, vaddq_f32 (quickPhase, vmulq_n_f32 (first, 1.7f)));
            fast::sinesOfPhases (sines, 3);
            const float32x4_t half = vdupq_n_f32 (0.5f);
            float32x4_t d = vmlaq_n_f32 (vdupq_n_f32 (base), vmlaq_f32 (half, vld1q_f32 (sines), half), swing);
            d = vmlaq_n_f32 (d, vld1q_f32 (sines + 8), quick);
            const float32x4_t rest = vld1q_f32 (sines + 4);
            const float32x2_t lastSwing = vmla_f32 (vget_low_f32 (half), vget_low_f32 (rest), vget_low_f32 (half));
            float32x2_t lastTaps = vmla_n_f32 (vdup_n_f32 (base), lastSwing, swing);
            lastTaps = vmla_n_f32 (lastTaps, vget_high_f32 (rest), quick);
            vst1q_f32 (step, vmulq_n_f32 (vsubq_f32 (d, vld1q_f32 (now)), 1.0f / (float) tickSize));
            vst1_f32 (step + 4, vmul_n_f32 (vsub_f32 (lastTaps, vld1_f32 (now + 4)), 1.0f / (float) tickSize));
            return;
        }
#endif
        controlTaps (base, swing, quick);
        primed = true;
    }

    REVERIE_RARE_PATH void controlTaps (float base, float swing, float quick)
    {
        for (int s = 0; s < 2; ++s)
            for (int v = 0; v < 3; ++v)
            {
                const float offset = 2.0943951f * (float) v + (s == 1 ? 1.0471976f : 0.0f);
                const float d = base + swing * (0.5f + 0.5f * fast::sin (slow + offset)) + quick * fast::sin (fastPhase + offset * 1.7f);
                const int i = 3 * s + v;
                step[i] = primed ? (d - now[i]) / (float) tickSize : 0.0f;
                if (! primed) now[i] = d;
            }
    }

    void process (float* l, float* r, int n)
    {
        clean = false;
        if (! filled)
        {
            if (wet > 0.0f) // the taps, as below: three a side after each push
            {
                float d[6];
                std::memcpy (d, now, sizeof (d));
                for (int i = 0; i < n; ++i)
                    for (int v = 0; v < 6; ++v) line[v / 3].silenceStale (d[v], (uint32_t) i + 1), d[v] += step[v];
            }
            line[0].wrote ((uint32_t) n), line[1].wrote ((uint32_t) n);
            filled = line[0].full() && line[1].full();
        }
        run (l, r, n);
    }

private:
    void run (float* l, float* r, int n)
    {
        // Both equal-length channels advance together, including when bypassed.
        float* const left = line[0].data();
        float* const right = line[1].data();
        const uint32_t mask = line[0].mask;
        uint32_t at = line[0].at;
        if (wet <= 0.0f)
        {
            for (int i = 0; i < n; ++i, ++at)
            {
                left[at & mask] = l[i];
                right[at & mask] = r[i];
                for (int v = 0; v < 6; ++v) now[v] += step[v];
            }
        }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        else if (fast::neonMatchesScalar())
        {
            runWetPaired (l, r, n);
            return;
        }
#endif
        else
        {
            runWet (l, r, n);
            return;
        }
        line[0].at = line[1].at = at & mask;
    }

    REVERIE_RARE_PATH void runWet (float* l, float* r, int n)
    {
        float* const left = line[0].data();
        float* const right = line[1].data();
        const uint32_t mask = line[0].mask;
        uint32_t at = line[0].at;
        const float wetGain = wet * 0.3333f;
        float taps[6];
        std::memcpy (taps, now, sizeof (taps));
        for (int i = 0; i < n; ++i, ++at)
        {
            left[at & mask] = l[i];
            right[at & mask] = r[i];
            const auto tap = [mask, at] (const float* buffer, float delay)
            {
                const auto offset = (uint32_t) delay;
                return DelayLine::interpolate (buffer, mask, at - offset, delay - (float) offset);
            };
            const float a = tap (left, taps[0]) + tap (left, taps[1]) + tap (left, taps[2]);
            const float b = tap (right, taps[3]) + tap (right, taps[4]) + tap (right, taps[5]);
            for (int v = 0; v < 6; ++v) taps[v] += step[v];
            l[i] = l[i] * dry + a * wetGain;
            r[i] = r[i] * dry + b * wetGain;
        }
        std::memcpy (now, taps, sizeof (now));
        line[0].at = line[1].at = at & mask;
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The wet loop with one channel a lane: tap v of each side together, each with the scalar loop's operations in
    // its order. A tap loads its two neighbouring samples at once; the slot past the ring holds a copy of the
    // ring's first sample for the pair that spans the wrap.
    void runWetPaired (float* l, float* r, int n)
    {
        float* const left = line[0].data();
        float* const right = line[1].data();
        const uint32_t mask = line[0].mask;
        uint32_t at = line[0].at;
        // The scalar loop and the stale-slot clears do not keep the copies.
        left[mask + 1u] = left[0], right[mask + 1u] = right[0];
        const float wetGain = wet * 0.3333f;
        float32x2_t taps[3], steps[3];
        for (int v = 0; v < 3; ++v)
        {
            taps[v] = vset_lane_f32 (now[v + 3], vld1_dup_f32 (now + v), 1);
            steps[v] = vset_lane_f32 (step[v + 3], vld1_dup_f32 (step + v), 1);
        }
        static_assert (sizeof (uintptr_t) == sizeof (uint32_t), "ring addresses fit a lane");
        uint32x2_t bases = vdup_n_u32 ((uint32_t) reinterpret_cast<uintptr_t> (left));
        bases = vset_lane_u32 ((uint32_t) reinterpret_cast<uintptr_t> (right), bases, 1);
        const uint32x2_t ringMask = vdup_n_u32 (mask);
        for (int i = 0; i < n; ++i, ++at)
        {
            const uint32_t slot = at & mask;
            const float32x2_t in = vset_lane_f32 (r[i], vld1_dup_f32 (l + i), 1);
            vst1_lane_f32 (left + slot, in, 0);
            vst1_lane_f32 (right + slot, in, 1);
            if (slot == 0)
            {
                vst1_lane_f32 (left + mask + 1u, in, 0);
                vst1_lane_f32 (right + mask + 1u, in, 1);
            }
            const uint32x2_t newest = vdup_n_u32 (at - 1u);
            float32x2_t sum = vdup_n_f32 (0.0f);
            for (int v = 0; v < 3; ++v)
            {
                const uint32x2_t offset = vcvt_u32_f32 (taps[v]);
                const float32x2_t fraction = vsub_f32 (taps[v], vcvt_f32_u32 (offset));
                const uint32x2_t older = vand_u32 (vsub_u32 (newest, offset), ringMask);
                const uint32x2_t addresses = vadd_u32 (bases, vshl_n_u32 (older, 2));
                uint32_t leftAddress, rightAddress;
                asm ("vmov %0, %1, %P2" : "=r" (leftAddress), "=r" (rightAddress) : "w" (addresses));
                // each pair: the older sample, then the newer one
                const float32x2x2_t pair = vtrn_f32 (vld1_f32 (reinterpret_cast<const float*> (leftAddress)),
                                                     vld1_f32 (reinterpret_cast<const float*> (rightAddress)));
                const float32x2_t value = vmla_f32 (pair.val[1], vsub_f32 (pair.val[0], pair.val[1]), fraction);
                sum = v == 0 ? value : vadd_f32 (sum, value);
                taps[v] = vadd_f32 (taps[v], steps[v]);
            }
            const float32x2_t out = vmla_n_f32 (vmul_n_f32 (in, dry), sum, wetGain);
            vst1_lane_f32 (l + i, out, 0);
            vst1_lane_f32 (r + i, out, 1);
        }
        for (int v = 0; v < 3; ++v)
        {
            vst1_lane_f32 (now + v, taps[v], 0);
            vst1_lane_f32 (now + v + 3, taps[v], 1);
        }
        line[0].at = line[1].at = at & mask;
    }
#endif

    float rate = 48000.0f;
    DelayLine line[2];
    float slow = 0.0f, fastPhase = 0.0f, wet = 0.0f, dry = 1.0f;
    float now[6] {}, step[6] {};
    bool primed = false, clean = false, filled = true; // filled: every line written through since its clear
};

// --- Ping-pong delay --------------------------------------------------------------------------------------------
class PingPong
{
public:
    static constexpr float longest = 3.2f; // seconds (a half note at 40 BPM is 3 s)
    void prepare (float sampleRate)
    {
        rate = sampleRate;
        clean = false;
        reset();
        line[0].allocate ((size_t) (longest * rate) + 8);
        line[1].allocate ((size_t) (longest * rate) + 8);
        filled = true;
        lowCoef = onePoleCoef (4200.0f, rate);
        highCoef = onePoleCoef (160.0f, rate);
    }
    void reset() // as the ensemble's
    {
        if (clean) return;
        line[0].clear(), line[1].clear();
        filled = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        beforeFirstEcho = true;
#endif
        lp[0] = lp[1] = hp[0] = hp[1] = 0.0f;
        primed = false;
        clean = true;
        ++resets;
    }
    uint32_t resets = 0;
    void control (float mix, float seconds, float feedback)
    {
        clean = false;
        wet = mix;
        fb = std::min (feedback, 0.95f) * 0.92f;
        const float target = std::clamp (seconds * rate, 16.0f, longest * rate);
        if (! primed) time = target, primed = true;
        // Glide to a new time (a tape-like bend), within about 60 ms.
        const float next = time + (target - time) * std::min (1.0f, (float) tickSize / (0.06f * rate));
        step = (next - time) / (float) tickSize;
    }
    bool active() const { return wet > 0.0f; }
    REVERIE_AUDIO_CODE (delayProcess) void process (float* l, float* r, int n)
    {
        clean = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (beforeFirstEcho)
        {
            if (wet > 0.0f && step == 0.0f && line[0].at + (uint32_t) n <= (uint32_t) time + 1u
                && !std::signbit (fb) && fast::neonMatchesScalar())
                return writeFirstPass (l, r, n);
            beforeFirstEcho = false;
        }
#endif
        if (! filled)
        {
            if (wet > 0.0f && step == 0.0f)
            {
                for (auto& d : line) d.silenceStaleFixed ((uint32_t) time, 0u, (uint32_t) n);
            }
            else if (wet > 0.0f) // both lines tapped at the time, before each push
            {
                float d = time;
                for (int i = 0; i < n; ++i) line[0].silenceStale (d, (uint32_t) i), line[1].silenceStale (d, (uint32_t) i), d += step;
            }
            line[0].wrote ((uint32_t) n), line[1].wrote ((uint32_t) n);
            filled = line[0].full() && line[1].full();
        }
        run (l, r, n);
    }

private:
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Before the first tap reaches a written frame the feedback filters are
    // silent. Keep the right history logically empty until real repeats arrive.
    void writeFirstPass (float* l, float* r, int n)
    {
        auto& left = line[0];
        auto& right = line[1];
        // The first tap is before the end of the ring, so this write cannot wrap.
        // The +0 additions preserve signed-zero behavior on the feedback and wet paths.
        float* const dst = left.data() + left.at;
        for (int i = 0; i < n; ++i)
        {
            dst[i] = (l[i] + r[i]) * 0.5f + 0.0f;
            l[i] += 0.0f;
            r[i] += 0.0f;
        }
        left.at += (uint32_t) n;
        right.at = left.at;
        if (! filled)
        {
            left.fill = left.at;
            right.fill = 0;
        }
    }
#endif

    void run (float* l, float* r, int n)
    {
        if (wet <= 0.0f)
        {
            for (int i = 0; i < n; ++i) line[0].push (0.0f), line[1].push (0.0f), time += step;
            return;
        }
        if (step == 0.0f) runWet<false> (l, r, n);
        else runWet<true> (l, r, n);
    }

    template <bool gliding>
    void runWet (float* l, float* r, int n)
    {
        float* const left = line[0].data();
        float* const right = line[1].data();
        const uint32_t mask = line[0].mask;
        uint32_t at = line[0].at;
        float delay = time;
        uint32_t offset = (uint32_t) delay;
        float fraction = delay - (float) offset;
        for (int i = 0; i < n; ++i, ++at)
        {
            if constexpr (gliding)
            {
                offset = (uint32_t) delay;
                fraction = delay - (float) offset;
                delay += step;
            }
            const uint32_t tap = at - 1u - offset;
            const float a = DelayLine::interpolate (left, mask, tap, fraction);
            const float b = DelayLine::interpolate (right, mask, tap, fraction);
            // the feedback filtered: a gentle low-pass and high-pass, so the repeats darken and thin
            lp[0] += (b - lp[0]) * lowCoef;
            hp[0] += (lp[0] - hp[0]) * highCoef;
            lp[1] += (a - lp[1]) * lowCoef;
            hp[1] += (lp[1] - hp[1]) * highCoef;
            const float mono = (l[i] + r[i]) * 0.5f;
            left[at & mask] = mono + fb * (lp[0] - hp[0]);
            right[at & mask] = fb * (lp[1] - hp[1]);
            l[i] += wet * a;
            r[i] += wet * b;
        }
        line[0].at = line[1].at = at & mask;
        if constexpr (gliding) time = delay;
    }

    float rate = 48000.0f;
    DelayLine line[2];
    float time = 0.0f, step = 0.0f, wet = 0.0f, fb = 0.0f, lowCoef = 0.0f, highCoef = 0.0f;
    float lp[2] {}, hp[2] {};
    bool primed = false, clean = false, filled = true;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    bool beforeFirstEcho = true;
#endif
};

// The feedback lines' lengths (samples at 48 kHz) and modulation rates. At namespace scope: a class's own tables are
// reached through the SP-16 clap's offset table, one more cache line a tick.
struct ReverbLines
{
    float baseLength[8] = { 1693.0f, 1997.0f, 2333.0f, 2711.0f, 3109.0f, 3527.0f, 3967.0f, 4421.0f };
    float modHz[8] = { 0.11f, 0.17f, 0.23f, 0.31f, 0.13f, 0.19f, 0.29f, 0.37f };
};
alignas (32) constexpr ReverbLines reverbLines;

// --- Reverb -----------------------------------------------------------------------------------------------------
class Reverb
{
public:
    static constexpr int lines = 8;
    void prepare (float sampleRate)
    {
        rate = sampleRate;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        diffuserGain = 0.62f;
#endif
        clean = false;
        reset();
        const float scale = rate / 48000.0f;
#if defined(REVERIE_SP16) && defined(__arm__)
        // Stagger power-of-two buffers across cache sets at allocation time.
        // One line covers alignment and the mirrored slot. Extra spacing
        // changes neither the usable ring length nor any delay tap.
        static constexpr uint8_t paddingLines[lines] { 2, 2, 1, 2, 8, 1, 1, 1 };
        static_assert ([] {
            for (auto count : paddingLines)
                if (count == 0) return false;
            return true;
        } (), "each ring needs space for alignment and a mirrored sample");
        static_assert ([] {
            for (float length : reverbLines.baseLength)
                if (length < reverbLines.baseLength[0]) return false;
            return true;
        } (), "the first feedback ring must wrap at least as often as the others");
#endif
        for (int i = 0; i < lines; ++i)
        {
#if defined(REVERIE_SP16) && defined(__arm__)
            const size_t feedbackPadding = paddingLines[i] * (32 / sizeof (float));
#else
            constexpr size_t feedbackPadding = 0;
#endif
            fdn[i].allocate ((size_t) (baseLength[i] * maxSize * scale) + 64, feedbackPadding);
        }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        for (int j = 0; j < lines; ++j)
        {
            feedbackAddresses[j] = reinterpret_cast<uintptr_t> (fdn[j].data());
            feedbackMasks[j] = fdn[j].mask;
        }
#endif
        size_t samples = 0;
        maxDiffLength = 0;
        for (int c = 0; c < 2; ++c)
        {
            pre[c].allocate ((size_t) (0.26f * rate) + 4);
            for (int k = 0; k < diffusers; ++k)
            {
                auto& d = diff[c][k];
                d.length = std::max (1u, (uint32_t) std::lround (diffMs[c][k] * 0.001f * rate));
                samples += d.length;
                maxDiffLength = std::max (maxDiffLength, d.length);
            }
        }
        diffusion = std::make_unique<float[]> (samples);
        float* next = diffusion.get();
        for (auto& channel : diff)
            for (auto& d : channel)
            {
                d.begin = d.head = next;
                next += d.length;
            }
        diffWritten = maxDiffLength;
        shift.allocate ((size_t) (0.2f * rate) + 4);
        filled = shiftFilled = true;
        window = 0.065f * rate;
        highCoef = onePoleCoef (140.0f, rate);
        shimLow = onePoleCoef (5200.0f, rate);
        shimHigh = onePoleCoef (380.0f, rate);
    }
    void reset() // as the ensemble's
    {
        if (clean) return;
        clearLines();
        for (int i = 0; i < lines; ++i) mod[i] = 0.0f;
        mixNow = 0.0f;
        lastDecay = lastDamp = settledSize = -1.0f;
        primed = false;
        clean = true;
        ++resets;
    }
    uint32_t resets = 0;
    void clearLines()
    {
        filled = shiftFilled = false;
        writePosition = diffWritten = diffOffset = diffSpan = 0;
        for (auto& d : fdn)
        {
            d.clear();
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            if (! d.buffer.empty()) d.data()[d.mask + 1] = 0.0f;
#endif
        }
        for (int c = 0; c < 2; ++c)
        {
            pre[c].clear();
            for (auto& d : diff[c]) d.head = d.begin;
            hp[c] = 0.0f;
        }
        shift.clear();
        for (int i = 0; i < lines; ++i) damp[i] = 0.0f;
        shimFeed = shimLp = shimHp = 0.0f;
        shiftPhase = 0.0f;
    }

    // Once a tick. size 0..1, decay in seconds (to -60 dB), dampHz the lines' low-pass, predelay in ms.
    REVERIE_AUDIO_CODE (reverbControl) void control (float mix, float size, float decay, float dampHz, float predelayMs, float shimmer)
    {
        clean = false;
        wetGain = std::sqrt (mix) * 0.62f;
        dryGain = std::sqrt (1.0f - mix);
        const float s = minSize + (maxSize - minSize) * size;
        const float scale = rate / 48000.0f;
        const float tickSeconds = (float) tickSize / rate;
        predelay = std::clamp (predelayMs * 0.001f * rate, 0.0f, 0.25f * rate);
        if (dampHz != lastDamp) dampCoef = onePoleCoef (std::min (dampHz, 0.45f * rate), rate), lastDamp = dampHz;
        bool lengths = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // With Size at rest no length moves: the eight lines' modulation then runs four lanes at a time, each lane
        // with the loop's operations in its order.
        if (primed && size == settledSize && fast::neonMatchesScalar())
        {
            const float depth = (3.0f + 9.0f * size) * scale;
            const float32x4_t turn = fast::lanes (6.2831853f);
            alignas (16) float sines[lines];
            for (int j = 0; j < lines; j += 4)
            {
                const float32x4_t turnRate = vmulq_n_f32 (vld1q_f32 (modHz + j), 6.2831853f);
                float32x4_t at = vmlaq_n_f32 (vld1q_f32 (phase + j), turnRate, tickSeconds);
                at = vbslq_f32 (fast::greaterThan (at, turn), vsubq_f32 (at, turn), at);
                vst1q_f32 (phase + j, at);
                vst1q_f32 (sines + j, at);
            }
            fast::sinesOfPhases (sines, lines / 4);
            for (int j = 0; j < lines; j += 4)
            {
                const float32x4_t swing = vaddq_f32 (vdupq_n_f32 (1.0f), vld1q_f32 (sines + j));
                const float32x4_t d = vmlaq_n_f32 (vld1q_f32 (length + j), swing, depth);
                vst1q_f32 (modStep + j, vmulq_n_f32 (vsubq_f32 (d, vld1q_f32 (mod + j)), 1.0f / (float) tickSize));
            }
        }
        else
#endif
            lengths = controlLines (size, s, scale, tickSeconds);
        if (lengths || decay != lastDecay || ! primed) controlGains (decay);
        shimmerGain = shimmer * 0.55f;
        if (mix > 0.0f && mixNow <= 0.0f && primed) clearLines(); // turned on again: no stale tail
        mixNow = mix;
        primed = true;
    }

    bool settled() const { return settledSize >= 0.0f; } // no length moves any more (for the tests)

    // The lines' lengths and modulation, one at a time: while Size glides, on the first tick, and wherever the
    // vector path does not run. True when a length moved.
    REVERIE_RARE_PATH bool controlLines (float size, float s, float scale, float tickSeconds)
    {
        bool lengths = false;
        for (int i = 0; i < lines; ++i)
        {
            const float target = baseLength[i] * s * scale;
            if (! primed) length[i] = target;
            if (length[i] != target)
            {
                [[maybe_unused]] const float before = length[i];
                length[i] += (target - length[i]) * std::min (1.0f, tickSeconds / 0.25f); // Size glides (a quarter second)
                if (std::fabs (length[i] - target) < 0.01f) length[i] = target;
#ifdef REVERIE_SP16
                // Near the target a step is less than half of the float's last place and no longer moves the length.
                // It arrives then too: short of the target it never settled, and every tick worked out the gains again.
                // (The MPC edition keeps its samples: its lines stay up to a tenth of a sample short.)
                else if (length[i] == before) length[i] = target;
#endif
                lengths = true;
            }
            phase[i] += 6.2831853f * modHz[i] * tickSeconds;
            if (phase[i] > 6.2831853f) phase[i] -= 6.2831853f;
            const float depth = (3.0f + 9.0f * size) * scale;
            const float d = length[i] + depth * (1.0f + fast::sin (phase[i]));
            modStep[i] = primed ? (d - mod[i]) / (float) tickSize : 0.0f;
            if (! primed) mod[i] = d;
        }
        settledSize = lengths ? -1.0f : size;
        return lengths;
    }

    // The lines' feedback gains for a decay time, after a length or Decay moved.
    REVERIE_RARE_PATH void controlGains (float decay)
    {
        lastDecay = decay;
        float sumG = 0.0f;
        for (int i = 0; i < lines; ++i)
        {
            gain[i] = std::pow (10.0f, -3.0f * (length[i] / rate) / std::max (decay, 0.05f));
            sumG += gain[i] * gain[i];
        }
        // Longer decays gather more energy: the input is turned down part of the way to keep the level even.
        const float energy = 1.0f / std::max (1e-3f, 1.0f - sumG / (float) lines);
        inputGain = 0.45f * std::pow (energy, -0.3f);
    }

    void process (float* l, float* r, int n)
    {
        clean = false;
        if (mixNow > 0.0f)
        {
            if (! filled) silenceStale (n);
            if (shimmerGain > 0.0f && ! shiftFilled) silenceStaleShift (n); // the shimmer's line runs only with it
        }
        run (l, r, n);
    }

private:
    // Ahead of a block while a line is not full: every place the block reads (as run does) that was not written
    // since the clear, set to silence.
    void silenceStale (int n)
    {
        // Only stale-read clearing needs the individual cursors. The wet
        // renderer advances the shared cursor and masks it at each tap.
        for (auto& d : pre)
            if (predelay >= 1.0f)
            {
#if defined(REVERIE_SP16) && defined(__arm__)
                d.at = writePosition & d.mask;
#endif
                d.silenceStaleFixed ((uint32_t) predelay, 1u, (uint32_t) n);
            }
        // A clear rewinds all six rings. Before the first turn of each ring, only
        // the slots this block can read need clearing. Later turns read our own writes.
        if (diffWritten < maxDiffLength)
        {
            const uint32_t end = std::min (maxDiffLength, diffWritten + (uint32_t) n);
            for (auto& channel : diff)
                for (auto& d : channel)
                    if (diffWritten < d.length)
                        std::fill (d.begin + diffWritten, d.begin + std::min (end, d.length), 0.0f);
            diffWritten = end;
        }
        for (int j = 0; j < lines; ++j)
        {
#if defined(REVERIE_SP16) && defined(__arm__)
            fdn[j].at = writePosition & fdn[j].mask;
#endif
            float m = mod[j];
            for (int i = 0; i < n; ++i)
            {
                fdn[j].silenceStale (m, (uint32_t) i);
                m += modStep[j];
            }
        }
        filled = true;
        for (auto& d : fdn) d.wrote ((uint32_t) n), filled &= d.full();
        for (auto& d : pre) d.wrote ((uint32_t) n), filled &= d.full();
        filled &= diffWritten == maxDiffLength;
    }
    void silenceStaleShift (int n)
    {
        float phase = shiftPhase;
        for (int i = 0; i < n; ++i)
        {
            phase += 1.0f / window;
            if (phase >= 1.0f) phase -= 1.0f;
            float p2 = phase + 0.5f;
            if (p2 >= 1.0f) p2 -= 1.0f;
            shift.silenceStale (2.0f + window * (1.0f - phase), (uint32_t) i + 1);
            shift.silenceStale (2.0f + window * (1.0f - p2), (uint32_t) i + 1);
        }
        shift.wrote ((uint32_t) n);
        shiftFilled = shift.full();
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    __attribute__((noinline, cold))
#endif
    void advanceDry (int n)
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        static_assert (lines == 8);
        // Bypass still advances each delay by one rounded step per sample.
        if (fast::neonMatchesScalar())
        {
            float32x4_t a = vld1q_f32 (mod), b = vld1q_f32 (mod + 4);
            const float32x4_t da = vld1q_f32 (modStep), db = vld1q_f32 (modStep + 4);
            for (int k = 0; k < n; ++k)
            {
                a = vaddq_f32 (a, da);
                b = vaddq_f32 (b, db);
            }
            vst1q_f32 (mod, a);
            vst1q_f32 (mod + 4, b);
            return;
        }
#endif
        for (int k = 0; k < n; ++k)
            for (int i = 0; i < lines; ++i) mod[i] += modStep[i];
    }

    void run (float* l, float* r, int n)
    {
        if (mixNow <= 0.0f) return advanceDry (n);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (fast::neonMatchesScalar())
            return runWet<true> (l, r, n);
#endif
        runWet<false> (l, r, n);
    }

    template <bool vectorFeedback>
    void runWet (float* l, float* r, int n)
    {
        // Until the next diffuser wraps, each stage reads its expired sample and
        // writes its replacement at the same address. Event splits share that span.
        while (n > 0)
        {
            if (diffOffset == diffSpan)
            {
                uint32_t available = UINT32_MAX;
                for (auto& channel : diff)
                    for (auto& d : channel)
                    {
                        d.head += diffSpan;
                        float* const end = d.begin + d.length;
                        if (d.head == end) d.head = d.begin;
                        available = std::min (available, (uint32_t) (end - d.head));
                    }
                diffSpan = available;
                diffOffset = 0;
            }
            int count = std::min ((uint32_t) n, diffSpan - diffOffset);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            // The other feedback ring lengths are multiples of the shortest.
            if constexpr (vectorFeedback)
                count = std::min (count, int ((feedbackMasks[0] + 1u) - (writePosition & feedbackMasks[0])));
#endif
            runWetSpan<vectorFeedback> (l, r, count);
            diffOffset += (uint32_t) count;
            l += count;
            r += count;
            n -= count;
        }
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Adjacent points feed the two interpolation lanes together. The last
    // slot of each ring is followed by a copy of slot zero for a wrapped pair.
    static float32x4x2_t readFeedback (uint32x4_t addresses)
    {
        uint32_t a, b, c, d;
        asm ("vmov %0, %1, %P2" : "=r" (a), "=r" (b) : "w" (vget_low_u32 (addresses)));
        asm ("vmov %0, %1, %P2" : "=r" (c), "=r" (d) : "w" (vget_high_u32 (addresses)));
        using Tap = float[2];
        register float32x4_t even asm ("q8");
        register float32x4_t odd asm ("q9");
        asm ("vld2.32 {%e0[0], %e1[0]}, %2\n\t"
             "vld2.32 {%e0[1], %e1[1]}, %3\n\t"
             "vld2.32 {%f0[0], %f1[0]}, %4\n\t"
             "vld2.32 {%f0[1], %f1[1]}, %5"
             : "=w" (even), "=w" (odd)
             : "Q" (*reinterpret_cast<const Tap*> (a)), "Q" (*reinterpret_cast<const Tap*> (b)),
               "Q" (*reinterpret_cast<const Tap*> (c)), "Q" (*reinterpret_cast<const Tap*> (d)));
        return { even, odd };
    }

    static void writeFeedback (uint32x4_t addresses, float32x4_t values)
    {
        uint32_t a, b, c, d;
        asm ("vmov %0, %1, %P2" : "=r" (a), "=r" (b) : "w" (vget_low_u32 (addresses)));
        asm ("vmov %0, %1, %P2" : "=r" (c), "=r" (d) : "w" (vget_high_u32 (addresses)));
        vst1q_lane_f32 (reinterpret_cast<float*> (a), values, 0);
        vst1q_lane_f32 (reinterpret_cast<float*> (b), values, 1);
        vst1q_lane_f32 (reinterpret_cast<float*> (c), values, 2);
        vst1q_lane_f32 (reinterpret_cast<float*> (d), values, 3);
    }
#endif

    template <bool vectorFeedback>
    void runWetSpan (float* l, float* r, int n)
#if defined(REVERIE_SP16) && defined(__arm__)
        __restrict__
#endif
    {
        uint32_t at = writePosition;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        const auto feedbackLine = [this] (int j) { return reinterpret_cast<float*> (feedbackAddresses[j]); };
        const uint32_t* lineMask = feedbackMasks;
#else
        // Local copies: the compiler keeps them in registers (the buffers cannot be seen to move).
        float* line[lines];
        uint32_t lineMask[lines];
        for (int j = 0; j < lines; ++j) line[j] = fdn[j].data(), lineMask[j] = fdn[j].mask;
        const auto feedbackLine = [&] (int j) { return line[j]; };
#endif
        float* dbuf[2][diffusers];
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < diffusers; ++k)
                dbuf[c][k] = diff[c][k].head + diffOffset;
        float* const preBuffer[2] = { pre[0].data(), pre[1].data() };
        const uint32_t preMask = pre[0].mask;
        const bool tapPre = predelay >= 1.0f;
        const uint32_t preOffset = (uint32_t) predelay;
        const float preFraction = predelay - (float) preOffset;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        uint32x4_t heads[2] {};
        float32x4_t m0 {}, m1 {};
        float m[lines];
        if constexpr (vectorFeedback)
        {
            for (int g = 0; g < 2; ++g)
            {
                const uint32x4_t wrapped = vandq_u32 (vdupq_n_u32 (at), vld1q_u32 (lineMask + 4 * g));
                heads[g] = vaddq_u32 (vld1q_u32 (feedbackAddresses + 4 * g), vshlq_n_u32 (wrapped, 2));
            }
            m0 = vld1q_f32 (mod);
            m1 = vld1q_f32 (mod + 4);
        }
        else
        {
            for (int j = 0; j < lines; ++j) m[j] = mod[j];
        }
        const float diffusion = diffuserGain;
        const bool hasShimmer = shimmerGain > 0.0f;
#else
        float m[lines];
        for (int j = 0; j < lines; ++j) m[j] = mod[j];
        constexpr float diffusion = 0.62f;
        const bool hasShimmer = shimmerGain > 0.0f;
#endif
        // Both pitch taps read relative to the sample just written. Advance
        // the head once after both reads and publish its state at span end.
        float* const pitchBuffer = shift.data();
        const uint32_t pitchMask = shift.mask;
        uint32_t pitchAt = shift.at;
        const float phaseStep = 1.0f / window;
        float upPhase = shiftPhase, low = shimLp, high = shimHp, loopFeed = shimFeed;
        for (int i = 0; i < n; ++i)
        {
            // input: high-passed, delayed, diffused (the shimmer joins it)
            float in[2] = { l[i], r[i] };
            for (int c = 0; c < 2; ++c)
            {
                hp[c] += (in[c] - hp[c]) * highCoef;
                float x = in[c] - hp[c] + loopFeed;
                preBuffer[c][at & preMask] = x;
                if (tapPre) x = DelayLine::interpolate (preBuffer[c], preMask, at - preOffset, preFraction);
                for (int k = 0; k < diffusers; ++k)
                {
                    float* b = dbuf[c][k];
                    const float delayed = b[i];
                    const float v = x + diffusion * delayed;
                    b[i] = v;
                    x = delayed - diffusion * v;
                }
                in[c] = x * inputGain;
            }
            float y[lines];
            float outL, outR;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            float32x4_t y0 {}, y1 {};
            if constexpr (vectorFeedback)
            {
                const auto readGroup = [this, at] (int j, float32x4_t d)
                {
                    const uint32x4_t k = vcvtq_u32_f32 (d);
                    const float32x4_t f = vsubq_f32 (d, vcvtq_f32_u32 (k));
                    const uint32x4_t mask = vld1q_u32 (feedbackMasks + j);
                    const uint32x4_t raw = vsubq_u32 (vdupq_n_u32 (at - 2u), k);
                    const auto bases = vld1q_u32 (feedbackAddresses + j);
                    const auto taps = readFeedback (vaddq_u32 (bases, vshlq_n_u32 (vandq_u32 (raw, mask), 2)));
                    return vmlaq_f32 (taps.val[1], vsubq_f32 (taps.val[0], taps.val[1]), f);
                };
                y0 = readGroup (0, m0);
                m0 = vaddq_f32 (m0, vld1q_f32 (modStep));
                y1 = readGroup (4, m1);
                m1 = vaddq_f32 (m1, vld1q_f32 (modStep + 4));
                // Keep the taps in VFP-addressable lanes. Interleave left and right
                // sums without changing the order or rounding of either one.
                register float32x4_t front asm ("q2") = y0, back asm ("q3") = y1;
                asm ("vsub.f32 %0, s8, s9\n\t"
                     "vadd.f32 %1, s8, s9\n\t"
                     "vadd.f32 %0, %0, s10\n\t"
                     "vsub.f32 %1, %1, s10\n\t"
                     "vsub.f32 %0, %0, s11\n\t"
                     "vsub.f32 %1, %1, s11\n\t"
                     "vadd.f32 %0, %0, s12\n\t"
                     "vadd.f32 %1, %1, s12\n\t"
                     "vsub.f32 %0, %0, s13\n\t"
                     "vadd.f32 %1, %1, s13\n\t"
                     "vadd.f32 %0, %0, s14\n\t"
                     "vsub.f32 %1, %1, s14\n\t"
                     "vsub.f32 %0, %0, s15\n\t"
                     "vsub.f32 %1, %1, s15"
                     : "=&t" (outL), "=&t" (outR) : "t" (front), "t" (back));
                outL *= 0.5f, outR *= 0.5f;
            }
            else
#endif
            {
                for (int j = 0; j < lines; ++j)
                {
                    const float d = m[j];
                    const uint32_t k = (uint32_t) d;
                    const float f = d - (float) k;
                    const float a = feedbackLine (j)[(at - 1u - k) & lineMask[j]], b = feedbackLine (j)[(at - 2u - k) & lineMask[j]];
                    y[j] = a + (b - a) * f;
                    m[j] += modStep[j];
                }
                outL = (y[0] - y[1] + y[2] - y[3] + y[4] - y[5] + y[6] - y[7]) * 0.5f;
                outR = (y[0] + y[1] - y[2] - y[3] + y[4] + y[5] - y[6] - y[7]) * 0.5f;
            }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            if constexpr (vectorFeedback)
            {
                float32x4_t z[2];
                const float32x4_t yv[2] = { y0, y1 };
                for (int g = 0; g < 2; ++g)
                {
                    const int j = 4 * g;
                    const float32x4_t previous = vld1q_f32 (damp + j);
                    const float32x4_t current = vmlaq_n_f32 (previous, vsubq_f32 (yv[g], previous), dampCoef);
                    vst1q_f32 (damp + j, current);
                    z[g] = vmulq_f32 (current, vld1q_f32 (gain + j));
                }
                const float32x4x2_t partners = vuzpq_f32 (z[0], z[1]);
                const float32x4x2_t a = vzipq_f32 (vaddq_f32 (partners.val[0], partners.val[1]), vsubq_f32 (partners.val[0], partners.val[1]));
                float32x4_t b[2];
                for (int g = 0; g < 2; ++g)
                {
                    const float32x2_t lo = vget_low_f32 (a.val[g]), hi = vget_high_f32 (a.val[g]);
                    b[g] = vcombine_f32 (vadd_f32 (lo, hi), vsub_f32 (lo, hi));
                }
                const float32x4_t input = vcombine_f32 (vld1_f32 (in), vld1_f32 (in));
                const float32x4_t h0 = vmlaq_n_f32 (input, vaddq_f32 (b[0], b[1]), 0.35355339f);
                const float32x4_t h1 = vmlaq_n_f32 (input, vsubq_f32 (b[0], b[1]), 0.35355339f);
                writeFeedback (heads[0], h0);
                writeFeedback (heads[1], h1);
                heads[0] = vaddq_u32 (heads[0], vdupq_n_u32 (sizeof (float)));
                heads[1] = vaddq_u32 (heads[1], vdupq_n_u32 (sizeof (float)));
            }
            else
#endif
            {
                float z[lines];
                for (int j = 0; j < lines; ++j)
                {
                    damp[j] += (y[j] - damp[j]) * dampCoef;
                    z[j] = damp[j] * gain[j];
                }
                // Hadamard (8), three butterflies; the 1 / sqrt (8) keeps the energy
                const float a0 = z[0] + z[1], a1 = z[0] - z[1], a2 = z[2] + z[3], a3 = z[2] - z[3];
                const float a4 = z[4] + z[5], a5 = z[4] - z[5], a6 = z[6] + z[7], a7 = z[6] - z[7];
                const float b0 = a0 + a2, b1 = a1 + a3, b2 = a0 - a2, b3 = a1 - a3;
                const float b4 = a4 + a6, b5 = a5 + a7, b6 = a4 - a6, b7 = a5 - a7;
                const float h[lines] = { b0 + b4, b1 + b5, b2 + b6, b3 + b7, b0 - b4, b1 - b5, b2 - b6, b3 - b7 };
                for (int j = 0; j < lines; ++j)
                    feedbackLine (j)[at & lineMask[j]] = h[j] * 0.35355339f + in[j & 1];
            }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            // Ring lengths are powers of two and the first ring is the shortest.
            if (__builtin_expect ((at & lineMask[0]) == 0, false))
                for (int j = 0; j < lines; ++j)
                    if ((at & lineMask[j]) == 0)
                        feedbackLine (j)[lineMask[j] + 1] = feedbackLine (j)[0];
#endif
            ++at;
            // Shimmer: the reverb an octave up (two heads sliding through a short line, crossfaded), filtered
            if (hasShimmer)
            {
                pitchBuffer[pitchAt] = (outL + outR) * 0.5f;
                upPhase += phaseStep;
                if (upPhase >= 1.0f) upPhase -= 1.0f;
                float p2 = upPhase + 0.5f;
                if (p2 >= 1.0f) p2 -= 1.0f;
                const auto head = [=] (float phase)
                {
                    const float d = 2.0f + window * (1.0f - phase);
                    const uint32_t k = (uint32_t) d;
                    return DelayLine::interpolate (pitchBuffer, pitchMask, pitchAt - k, d - (float) k);
                };
                const float a = head (upPhase), b = head (p2);
                pitchAt = (pitchAt + 1u) & pitchMask;
                const float wa = 1.0f - std::fabs (2.0f * upPhase - 1.0f);
                const float up = a * wa + b * (1.0f - wa);
                low += (up - low) * shimLow;
                high += (low - high) * shimHigh;
                loopFeed = (low - high) * shimmerGain;
            }
            else
                loopFeed = 0.0f;
            l[i] = l[i] * dryGain + outL * wetGain;
            r[i] = r[i] * dryGain + outR * wetGain;
        }
        shift.at = pitchAt;
        shiftPhase = upPhase, shimLp = low, shimHp = high, shimFeed = loopFeed;
        writePosition = at;
#if defined(REVERIE_SP16) && defined(__arm__)
#if defined(__ARM_NEON)
        if constexpr (vectorFeedback)
        {
            vst1q_f32 (mod, m0);
            vst1q_f32 (mod + 4, m1);
        }
        else
#endif
            std::copy_n (m, lines, mod);
#else
        pre[0].at = pre[1].at = at & preMask;
        for (int j = 0; j < lines; ++j) fdn[j].at = at & lineMask[j], mod[j] = m[j];
#endif
    }

    static constexpr int diffusers = 3;
    static constexpr float minSize = 0.3f, maxSize = 1.6f;
    static constexpr auto& baseLength = reverbLines.baseLength;
    static constexpr auto& modHz = reverbLines.modHz;
    static constexpr float diffMs[2][diffusers] = { { 4.77f, 3.59f, 12.73f }, { 4.31f, 3.11f, 11.23f } };
    float rate = 48000.0f;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The diffusers' coefficient, set in prepare(). It fills padding ahead of the aligned tap table, on a
    // line the reverb reads anyway; as a literal in the code it shared a cache set with the wavetables.
    float diffuserGain;
    // The underlying rings can move only in prepare(). Store their byte
    // addresses and wrap masks in the same lane order as the feedback taps.
    alignas (16) uintptr_t feedbackAddresses[lines] {};
    alignas (16) uint32_t feedbackMasks[lines] {};
#endif
    DelayLine fdn[lines], pre[2], shift;
    struct Diffuser
    {
        float* begin = nullptr;
        float* head = nullptr;
        uint32_t length = 0;
    };
    std::unique_ptr<float[]> diffusion;
    Diffuser diff[2][diffusers];
    uint32_t diffWritten = 0, maxDiffLength = 0;
    uint32_t diffOffset = 0, diffSpan = 0; // frames consumed and available before the next wrap
    uint32_t writePosition = 0; // feedback lines advance together while the reverb runs
    float length[lines] {}, phase[lines] { 0.0f, 0.9f, 1.7f, 2.6f, 3.3f, 4.1f, 4.9f, 5.6f }, mod[lines] {}, modStep[lines] {};
    float gain[lines] {}, damp[lines] {};
    float hp[2] {}, highCoef = 0.0f, dampCoef = 0.5f, predelay = 0.0f, inputGain = 0.4f;
    float wetGain = 0.0f, dryGain = 1.0f, mixNow = 0.0f;
    float shimmerGain = 0.0f, shimFeed = 0.0f, shimLp = 0.0f, shimHp = 0.0f, shimLow = 0.0f, shimHigh = 0.0f;
    float shiftPhase = 0.0f, window = 3000.0f;
    float lastDecay = -1.0f, lastDamp = -1.0f;
    float settledSize = -1.0f; // the Size at which controlLines() last found every length on its target
    bool primed = false, clean = false, filled = true, shiftFilled = true;
};
} // namespace reverie
