// Reverie's waves: twelve sources made for pads, each four frames that Position morphs between (crossfading two
// neighbours: their harmonics share phases, so the crossfade is a smooth morph of the spectrum, never a phasey
// cancellation). Every frame is built once, band-limited, for ten ranges of pitch: level L holds harmonics up to
// 512 / 2^L in a table eight times as long (at least 64 samples), so linear interpolation stays clean (its images
// under -45 dB). The bank is
// made the first time a plug-in is created and shared by every instance; it is read only after that. The SP-16's libm
// makes that wait long, so each sine, power and exponential that frames or pitch bands share is worked out once.
//
// The oscillators read a segment (the span between frame f and f + 1) laid out for one 128-bit load a sample: each
// point i holds the pair (frame f at i, frame f + 1 less frame f at i), so the four floats at 2i are both frames at
// i and i + 1, and the morph is value + position * difference.
#pragma once

#include "params.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace reverie
{
constexpr int waveFrames = 4;
constexpr int waveLevels = 10;
constexpr int topHarmonics = 512;

class WaveBank
{
public:
    static const WaveBank& get()
    {
        static const WaveBank bank;
        return bank;
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    // Every segment starts on a 32-byte boundary. Its five unused address bits
    // carry the phase shift so a live oscillator and its steal fade need only one word.
    static constexpr uintptr_t segmentAlignment = 32;
    struct Segment
    {
        uintptr_t location = 0;
        const float* data() const { return reinterpret_cast<const float*> (location & ~(segmentAlignment - 1u)); }
        uint32_t shift() const { return location & (segmentAlignment - 1u); }
    };
    const Segment* bandTable (int wave) const { return segments + wave * (waveFrames - 1) * waveLevels; }
    const Segment& view (int wave, int seg, int level) const { return bandTable (wave)[seg * waveLevels + level]; }
    const float* segment (int wave, int seg, int level) const { return view (wave, seg, level).data(); }
#else
    // A segment interleaves each sample of frame seg and its difference to frame seg + 1.
    const float* segment (int wave, int seg, int level) const { return segments[((wave * (waveFrames - 1)) + seg) * waveLevels + level]; }
#endif
    static constexpr int harmonicsAt (int level) { return topHarmonics >> level; }
    static constexpr uint32_t lengthAt (int level) { return 1u << tableBits (level); }
    static constexpr uint32_t shiftAt (int level) { return 32u - tableBits (level); }

    static constexpr float bandLimit = 0.46f;

    // The level whose harmonics stay under `limit` (as a share of the sample rate) at `cycles` a sample.
    static int levelFor (float cycles, float limit = bandLimit)
    {
        // smallest L with (512 >> L) * cycles <= limit: L = ceil (log2 (512 * cycles / limit)), from the float's bits
        const float r = (float) topHarmonics * cycles / limit;
        if (! (r > 1.0f)) return 0;
        uint32_t bits;
        std::memcpy (&bits, &r, 4);
        const int level = (int) ((bits >> 23) & 0xff) - 127 + ((bits & 0x7fffff) != 0 ? 1 : 0);
        return level < waveLevels ? level : waveLevels - 1;
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    static int levelForOscillatorBits (uint32_t bits, uint32_t fpMode)
    {
        // For nonnegative oscillator frequencies, doubling a threshold adds 1 << 23
        // to its float bits. Downward and toward-zero division round the first
        // float above each threshold back onto the boundary in levelFor().
        constexpr float first = bandLimit / topHarmonics;
        uint32_t threshold;
        std::memcpy (&threshold, &first, sizeof (threshold));
        threshold += (fpMode >> 1) & 1u;
        if (static_cast<int32_t> (bits) <= static_cast<int32_t> (threshold)) return 0;
        return std::min ((bits - threshold + 0x7fffffu) >> 23, uint32_t (waveLevels - 1));
    }

    static int levelForOscillator (float cycles, uint32_t fpMode)
    {
        uint32_t bits;
        std::memcpy (&bits, &cycles, sizeof (bits));
        return levelForOscillatorBits (bits, fpMode);
    }
#endif

private:
    static constexpr int tableBits (int level)
    {
        constexpr int maxBits = 12, minBits = 6;
        static_assert ((1u << maxBits) == 8u * topHarmonics);
        return std::max (minBits, maxBits - level);
    }

    std::vector<float> pairs;
#if defined(REVERIE_SP16) && defined(__arm__)
    Segment segments[waveCount * (waveFrames - 1) * waveLevels] {};
#else
    const float* segments[waveCount * (waveFrames - 1) * waveLevels] {};
#endif

    using Spectrum = std::vector<double>; // amplitudes of harmonics 1..512 (index h - 1); negative flips the phase

    // Plain pairs: std::complex checks every product for NaN.
    struct Complex { double re = 0.0, im = 0.0; };
    using Bins = std::vector<Complex>;
    static Complex times (Complex a, Complex b) { return { a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re }; }

    WaveBank()
    {
        size_t total = 0;
        for (int l = 0; l < waveLevels; ++l) total += lengthAt (l) + 1;
        // Only the interpolated segments are kept after construction.
        std::vector<float> storage (total * waveCount * waveFrames);
        const float* frames[waveCount][waveFrames][waveLevels];
        float* at = storage.data();
        const Bins factors = fftFactors();
        const Complex natural = turn (0.0); // the turn of every harmonic whose phase is 0
        Bins turns (topHarmonics), bins (topHarmonics), work (lengthAt (0));
        std::vector<double> shared (topHarmonics);
        for (int w = 0; w < waveCount; ++w)
        {
            std::vector<bool> turned (topHarmonics, naturalPhases (w));
            if (naturalPhases (w)) std::fill (turns.begin(), turns.end(), natural);
            for (int h = 1; h <= topHarmonics; ++h) shared[(size_t) (h - 1)] = sharedTerm (w, h);
            for (int f = 0; f < waveFrames; ++f)
            {
                Spectrum a (topHarmonics, 0.0);
                spectrum (w, f, shared, a);
                for (size_t i = 0; i < topHarmonics; ++i)
                {
                    if (! turned[i] && a[i] != 0.0)
                    {
                        turns[i] = turn (hashPhase (w, (int) i + 1));
                        turned[i] = true;
                    }
                    const double half = 0.5 * a[i];
                    bins[i] = { half * turns[i].re, half * turns[i].im };
                }
                // The same loudness at every frame: the full table's RMS set to 0.3.
                double power = 0.0;
                for (double x : a) power += 0.5 * x * x;
                const double gain = power > 0.0 ? 0.3 / std::sqrt (power) : 0.0;
                for (int l = 0; l < waveLevels; ++l)
                {
                    const uint32_t n = lengthAt (l);
                    synthesize (bins, factors, harmonicsAt (l), n, gain, work, at);
                    frames[w][f][l] = at;
                    at += n + 1;
                }
            }
        }
#if defined(REVERIE_SP16) && defined(__arm__)
        constexpr int segmentCount = waveCount * (waveFrames - 1) * waveLevels;
        // Group the same pitch bands together and give each segment a whole
        // cache-line start, keeping the original adjacent sample pairs.
        static_assert (shiftAt (waveLevels - 1) < segmentAlignment);
        constexpr uintptr_t lineBytes = segmentAlignment;
        const auto alignSegment = [] (float* p) {
            return reinterpret_cast<float*> ((reinterpret_cast<uintptr_t> (p) + lineBytes - 1) & ~(lineBytes - 1));
        };
        constexpr size_t lineFloats = lineBytes / sizeof (float);
        // Physical order and gaps measured with the SP-16 chord workloads (README, Cost).
        // Interleave short bands with long ones to spread their reads across the A9's
        // cache sets. The segment index stays in pitch order for the audio thread.
        // In each group of four waves, space the two pairs apart to reduce
        // conflicts between simultaneous oscillators. Both gaps count cache lines.
        struct Band { uint8_t level, gapLines, pairGap; };
        constexpr Band layout[] {
            { 5, 0, 0 }, { 6, 12, 2 }, { 3, 2, 1 }, { 2, 8, 0 }, { 9, 8, 0 },
            { 8, 4, 1 }, { 4, 1, 0 }, { 1, 0, 0 }, { 7, 12, 1 }, { 0, 9, 6 }
        };
        // Each pitch band can place simultaneous waves in different cache sets.
        // Only construction uses this order. Audio still indexes by wave, frame and level.
        static constexpr uint8_t sourceOrder[][waveCount] {
            { 6, 8, 0, 4, 10, 2, 1, 11, 7, 9, 5, 3 },
            { 7, 11, 0, 3, 6, 1, 8, 4, 2, 5, 10, 9 },
            { 8, 9, 4, 10, 7, 0, 11, 2, 3, 5, 1, 6 },
            { 3, 5, 0, 10, 11, 2, 4, 9, 1, 8, 7, 6 },
            { 6, 10, 1, 8, 4, 2, 0, 3, 11, 9, 7, 5 },
            { 9, 3, 0, 8, 7, 2, 11, 1, 10, 5, 6, 4 },
            { 6, 8, 0, 4, 10, 2, 1, 11, 7, 9, 5, 3 },
            { 6, 8, 0, 4, 10, 2, 1, 11, 7, 9, 5, 3 },
            { 6, 8, 0, 4, 10, 2, 1, 11, 7, 9, 5, 3 },
            { 6, 8, 0, 4, 10, 2, 1, 11, 7, 9, 5, 3 },
        };
        static_assert ([] (const uint8_t (&orders)[waveLevels][waveCount]) {
            for (const auto& order : orders)
            {
                bool seen[waveCount] {};
                for (uint8_t wave : order)
                {
                    if (wave >= waveCount || seen[wave]) return false;
                    seen[wave] = true;
                }
            }
            return true;
        } (sourceOrder), "each wave must appear once per band");
        // The allocation counts every pitch band exactly once.
        static_assert ([] (const Band (&bands)[waveLevels]) {
            bool seen[waveLevels] {};
            for (auto band : bands)
            {
                if (band.level >= waveLevels || seen[band.level]) return false;
                seen[band.level] = true;
            }
            return true;
        } (layout), "each pitch band must appear once");
        constexpr auto countLines = [] (const Band (&bands)[waveLevels]) {
            size_t lines = 0;
            // The second pair starts at wave indices 2, 6, 10, ...
            constexpr size_t secondPairs = (waveCount + 1) / 4;
            for (auto band : bands) lines += band.gapLines + secondPairs * band.pairGap;
            return lines;
        };
        constexpr size_t gapFloats = countLines (layout) * lineFloats;
        // Every segment holds an integral number of lines plus one float pair.
        static_assert ((2 * lengthAt (waveLevels - 1)) % lineFloats == 0);
        constexpr size_t alignmentSlack = lineFloats - 1 + (segmentCount - 1) * (lineFloats - 2);
        pairs.resize (2 * total * waveCount * (waveFrames - 1) + alignmentSlack + gapFloats);
#else
        pairs.resize (2 * total * waveCount * (waveFrames - 1) + 4);
#endif
        float* out = pairs.data();
        const auto copySegment = [&] (int w, int s, int l)
        {
#if defined(REVERIE_SP16) && defined(__arm__)
            out = alignSegment (out);
#endif
            const float* a = frames[w][s][l];
            const float* b = frames[w][s + 1][l];
#if defined(REVERIE_SP16) && defined(__arm__)
            segments[((w * (waveFrames - 1)) + s) * waveLevels + l] = { reinterpret_cast<uintptr_t> (out) | shiftAt (l) };
#else
            segments[((w * (waveFrames - 1)) + s) * waveLevels + l] = out;
#endif
            for (uint32_t i = 0; i <= lengthAt (l); ++i)
            {
                *out++ = a[i];
                *out++ = b[i] - a[i];
            }
        };
#if defined(REVERIE_SP16) && defined(__arm__)
        for (auto band : layout)
        {
            const int l = band.level;
            out += band.gapLines * lineFloats;
            for (int slot = 0; slot < waveCount; ++slot)
            {
                const int w = sourceOrder[l][slot];
                if ((slot & 3) == 2) out += band.pairGap * lineFloats;
                for (int s = 0; s < waveFrames - 1; ++s)
                    copySegment (w, s, l);
            }
        }
#else
        for (int w = 0; w < waveCount; ++w)
            for (int s = 0; s < waveFrames - 1; ++s)
                for (int l = 0; l < waveLevels; ++l)
                    copySegment (w, s, l);
#endif
    }

    // A fixed pseudo-random phase a harmonic, per wave (low crest factor, the same at every frame).
    static double hashPhase (int wave, int h)
    {
        uint32_t x = (uint32_t) (wave * 7919 + h * 104729) ^ 0x9e3779b9u;
        x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
        return (double) x / 4294967296.0 * 2.0 * M_PI;
    }

    static bool naturalPhases (int w) { return w == 0 || w == 1 || w == 3 || w == 6 || w == 8 || w == 11; } // the shapes look as named

    // e^{i (phase - pi / 2)}, which every frame and pitch band of a harmonic shares. Worked out once each: the SP-16's
    // libm needs its slow exact path for some angles, pi / 2 among them.
    static Complex turn (double phase)
    {
        const double angle = phase - M_PI / 2.0;
        return { std::cos (angle), std::sin (angle) };
    }

    static double bump (double x, double centre, double width) { const double d = (x - centre) / width; return std::exp (-0.5 * d * d); }
    static double resonance (double f, double centre, double bandwidth) { const double d = (f - centre) / bandwidth; return 1.0 / (1.0 + d * d); }

    static constexpr double ref = 220.0; // the pitch the formants are tuned for (they move with the note, as a wavetable's do)

    // What spectrum() needs of harmonic h at every frame of a wave, worked out once.
    static double sharedTerm (int w, int h)
    {
        const double x = h, hz = ref * h;
        switch (w)
        {
            case 2: return std::exp (-hz / 9000.0);
            case 3: return std::exp (-hz / 12000.0);
            case 6: case 7: return std::log2 (x);
            case 10: return std::pow (x, 1.1);
            default: return 0.0;
        }
    }

    // Each wave's four frames, as harmonic amplitudes.
    static void spectrum (int w, int f, const std::vector<double>& shared, Spectrum& a)
    {
        for (int h = 1; h <= topHarmonics; ++h)
        {
            const double x = h, hz = ref * h, common = shared[(size_t) (h - 1)];
            double v = 0.0;
            switch (w)
            {
                case 0: // Velvet Saw: soft, full, brighter, a glowing band
                {
                    static const double roll[waveFrames] = { 22.0, 70.0, 1e9, 1e9 };
                    v = 1.0 / x * std::exp (-(x - 1.0) / roll[f]);
                    if (f == 3) v *= 1.0 + 1.8 * bump (std::log2 (x), 3.3, 0.45);
                    break;
                }
                case 1: // Hollow Pulse: square to a narrow pulse
                {
                    static const double duty[waveFrames] = { 0.5, 0.36, 0.22, 0.11 };
                    if (f > 0 || h % 2 == 1) v = std::sin (M_PI * x * duty[f]) / x; // a square has no even harmonics
                    break;
                }
                case 2: // Choir: Oo, Oh, Ah, Eh
                {
                    static const double F[waveFrames][3] = { { 325, 700, 2530 }, { 450, 800, 2830 }, { 730, 1090, 2440 }, { 530, 1840, 2480 } };
                    static const double B[3] = { 90, 110, 170 }, G[3] = { 1.0, 0.55, 0.22 };
                    double env = 0.012;
                    for (int k = 0; k < 3; ++k) env += G[k] * resonance (hz, F[f][k], B[k]);
                    v = env / std::sqrt (x) * common;
                    break;
                }
                case 3: // Strings: bowed, the bow at four places, a body
                {
                    static const double beta[waveFrames] = { 1.0 / 7.3, 1.0 / 9.6, 1.0 / 5.4, 1.0 / 12.5 };
                    const double body = 1.0 + 0.7 * resonance (hz, 440, 160) + 0.45 * resonance (hz, 2600, 900);
                    v = (0.2 + 0.8 * std::fabs (std::sin (M_PI * x * beta[f]))) / x * body * common;
                    if (h % 2 == 0) v = -v;
                    break;
                }
                case 4: // Drawbar: flute, jazz, full, gospel
                {
                    static const double bars[waveFrames][9] = { { 1, 0.65, 0, 0, 0, 0, 0, 0, 0 },
                                                                { 1, 0.75, 0.55, 0.45, 0, 0, 0, 0, 0 },
                                                                { 1, 0.8, 0.8, 0.65, 0, 0.45, 0, 0.35, 0 },
                                                                { 0.9, 0.85, 0.85, 0.8, 0.5, 0.6, 0, 0.55, 0.3 } };
                    static const int at[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 10 };
                    for (int k = 0; k < 9; ++k) if (at[k] == h) v = bars[f][k];
                    if (f == 3 && (h == 12 || h == 16)) v = 0.25;
                    break;
                }
                case 5: // Crystal: sparse partials up high (glass)
                {
                    static const int sets[waveFrames][7] = { { 1, 3, 5, 0, 0, 0, 0 }, { 1, 4, 9, 16, 0, 0, 0 },
                                                             { 1, 5, 8, 13, 21, 0, 0 }, { 1, 7, 11, 17, 23, 31, 0 } };
                    for (int k = 0; k < 7; ++k)
                        if (sets[f][k] == h) v = k == 0 ? 1.0 : 0.72 * std::pow (0.82, k);
                    break;
                }
                case 6: // Spectra: a resonant band swept up the harmonics
                {
                    static const double centre[waveFrames] = { 1.6, 3.0, 4.4, 5.8 };
                    v = 0.12 / x + bump (common, centre[f], 0.38) / std::sqrt (x);
                    break;
                }
                case 7: // Octaves: octave stacks, then fifths among them
                {
                    const int p = (int) std::lround (common);
                    static const double tilt[waveFrames] = { 0.55, 0.72, 0.86, 0.86 };
                    if ((1 << p) == h) v = std::pow (tilt[f], p);
                    if (f >= 2 && h % 3 == 0)
                    {
                        const int q = (int) std::lround (std::log2 (x / 3.0));
                        if (3 * (1 << q) == h) v = (f == 2 ? 0.25 : 0.5) * std::pow (tilt[f], q + 1);
                    }
                    break;
                }
                case 8: // Warm: triangle to a soft square
                {
                    const bool odd = h % 2 == 1;
                    if (f == 0) v = odd ? ((h / 2) % 2 == 0 ? 1.0 : -1.0) / (x * x) : 0.0;
                    else if (f == 1) v = 1.0 / std::pow (x, 1.7);
                    else if (f == 2) v = 1.0 / std::pow (x, 1.35);
                    else v = odd ? std::exp (-x / 28.0) / x : 0.08 / (x * x);
                    break;
                }
                case 9: // Breath: dense, airy, shaped
                {
                    static const double tilt[waveFrames] = { 0.85, 0.7, 0.55, 0.45 };
                    static const double centre[waveFrames] = { 900, 1500, 2600, 4200 };
                    const double r = 0.35 + 0.65 * (0.5 + 0.5 * std::sin (hashPhase (9 + f, h)));
                    v = r / std::pow (x, tilt[f]) * (0.25 + resonance (hz, centre[f], centre[f] * 0.9));
                    break;
                }
                case 10: // Reed: clarinet to oboe
                {
                    static const double even[waveFrames] = { 0.04, 0.25, 0.55, 0.85 };
                    static const double formant[waveFrames] = { 1500, 1300, 1150, 1800 };
                    v = (h % 2 == 1 ? 1.0 : even[f]) / common * (0.4 + resonance (hz, formant[f], 600));
                    break;
                }
                default: // Sine: pure, then gentle organ partials
                {
                    static const double mix[waveFrames][4] = { { 1, 0, 0, 0 }, { 1, 0.25, 0, 0 }, { 1, 0.35, 0.15, 0 }, { 1, 0.5, 0.3, 0.2 } };
                    if (h <= 4) v = mix[f][h - 1];
                    break;
                }
            }
            a[(size_t) (h - 1)] = v;
        }
    }

    // The factors of an inverse FFT's passes, the same at every length: pass `half` joins blocks of that length with
    // e^{i pi k / half} at half + k.
    static Bins fftFactors()
    {
        Bins factors (lengthAt (0));
        for (size_t half = 1; half < factors.size(); half *= 2)
        {
            const double angle = 2.0 * M_PI / (double) (2 * half);
            const Complex step { std::cos (angle), std::sin (angle) };
            Complex w { 1.0, 0.0 };
            for (size_t k = 0; k < half; ++k, w = times (w, step)) factors[half + k] = w;
        }
        return factors;
    }

    // x[i] = gain * sum over h <= harmonics of a[h] sin (2 pi h i / n + phase[h]), by an inverse FFT of
    // bins[h - 1] = -i/2 a[h] e^{i phase[h]} (sin (t + p) = Im (e^{i (t + p)})) and, at n - h, its conjugate.
    static void synthesize (const Bins& bins, const Bins& factors, int harmonics, uint32_t n, double gain, Bins& x, float* out)
    {
        // The harmonics fill at most an eighth of the table, so of the four bins that the first two passes join (b and
        // b + n/4, n/2, 3n/4) the middle two are always empty: both passes are done as each harmonic is placed.
        std::fill_n (x.begin(), n, Complex {});
        const uint32_t quarter = n / 4;
        const auto group = [&] (uint32_t b) { // where the bit-reversed order puts bins b, b + n/2, b + n/4, b + 3n/4
            uint32_t at = 0;
            for (uint32_t bit = 1; bit < quarter; bit *= 2, b /= 2) at = 2 * at + (b & 1u);
            return &x[4 * at];
        };
        const Complex quarterTurn = factors[3];
        for (uint32_t h = 1; h <= (uint32_t) harmonics; ++h)
        {
            const Complex c = bins[h - 1];
            std::fill_n (group (h), 4, c);
        }
        for (uint32_t h = 1; h <= (uint32_t) harmonics; ++h)
        {
            const Complex c { bins[h - 1].re, -bins[h - 1].im }, d = times ({ -c.re, -c.im }, quarterTurn);
            Complex* const g = group (quarter - h);
            g[0] = { g[0].re + c.re, g[0].im + c.im };
            g[1] = { g[1].re + d.re, g[1].im + d.im };
            g[2] = { g[2].re - c.re, g[2].im - c.im };
            g[3] = { g[3].re - d.re, g[3].im - d.im };
        }
        // The other passes but the last, two at a time.
        size_t half = 4;
        for (; 4 * half < n; half *= 4)
            for (size_t i = 0; i < n; i += 4 * half)
                for (size_t k = 0; k < half; ++k)
                {
                    Complex* const p = &x[i + k];
                    const Complex a = p[0], b = times (p[half], factors[half + k]);
                    const Complex c = p[2 * half], d = times (p[3 * half], factors[half + k]);
                    const Complex e = times ({ c.re + d.re, c.im + d.im }, factors[2 * half + k]);
                    const Complex g = times ({ c.re - d.re, c.im - d.im }, factors[3 * half + k]);
                    const Complex sum { a.re + b.re, a.im + b.im }, difference { a.re - b.re, a.im - b.im };
                    p[0] = { sum.re + e.re, sum.im + e.im };
                    p[half] = { difference.re + g.re, difference.im + g.im };
                    p[2 * half] = { sum.re - e.re, sum.im - e.im };
                    p[3 * half] = { difference.re - g.re, difference.im - g.im };
                }
        for (; half < n / 2; half *= 2)
            for (size_t k = 0; k < half; ++k)
                for (size_t i = k; i < n; i += 2 * half)
                {
                    const Complex u = x[i], v = times (x[i + half], factors[half + k]);
                    x[i] = { u.re + v.re, u.im + v.im };
                    x[i + half] = { u.re - v.re, u.im - v.im };
                }
        // The last pass keeps only the real parts.
        for (size_t k = 0; k < half; ++k)
        {
            const double u = x[k].re, v = x[k + half].re * factors[half + k].re - x[k + half].im * factors[half + k].im;
            out[k] = (float) (gain * (u + v));
            out[k + half] = (float) (gain * (u - v));
        }
        out[n] = out[0];
    }
};
} // namespace reverie
