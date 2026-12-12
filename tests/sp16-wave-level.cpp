// Compare oscillator band selection and the wrapped LFO under the unit's FP modes.
#include "fx.h"
#include "waves.h"
#include <cstdio>

using reverie::WaveBank;

// Keep the reference divide in the current FPSCR mode for every call.
__attribute__((noinline)) static int referenceLevel (float cycles)
{
    return WaveBank::levelFor (cycles);
}

static bool matches (uint32_t bits, uint32_t mode)
{
    float cycles;
    std::memcpy (&cycles, &bits, sizeof (cycles));
    const int expected = referenceLevel (cycles);
    const int actual = WaveBank::levelForOscillator (cycles, mode);
    if (actual == expected) return true;
    std::fprintf (stderr, "FP mode %u, cycles %08x: expected %d, got %d\n",
                  mode, bits, expected, actual);
    return false;
}

// Keep the generic range reduction independent of the wrapped phase shortcut.
__attribute__((noinline)) static float referenceSine (float angle)
{
    return reverie::fast::sin (angle);
}

static bool phaseMatches (uint32_t bits, uint32_t mode)
{
    float phase;
    std::memcpy (&phase, &bits, sizeof (phase));
    const float expected = referenceSine (6.2831853f * phase);
    const float actual = reverie::fast::sinOfUnitPhase (phase);
    if (std::memcmp (&actual, &expected, sizeof (actual)) == 0) return true;
    std::fprintf (stderr, "FP mode %u, LFO phase %08x: expected %a, got %a\n", mode, bits, expected, actual);
    return false;
}

int main()
{
    uint32_t saved;
    asm volatile ("vmrs %0, fpscr" : "=r" (saved));
    int failures = 0;
    for (uint32_t mode = 0; mode < 8; ++mode)
    {
        const uint32_t fpscr = (saved & ~(7u << 22)) | (mode << 22);
        asm volatile ("vmsr fpscr, %0" :: "r" (fpscr) : "memory");
        // Check both sides of the sine folds and reduction boundary, including the wrap at one.
        for (uint32_t edge : { 0x3e800000u, 0x3f000000u, 0x3f400000u, 0x3f800000u })
            for (uint32_t bits = edge - 8; bits <= edge + 8 && bits < 0x3f800000u; ++bits)
                if (! phaseMatches (bits, mode)) ++failures;
        for (uint32_t bits : { 0u, 1u, 0x00800000u })
            if (! phaseMatches (bits, mode)) ++failures;
        // Positive/negative zero, the smallest subnormal, and a frequency above the last band.
        for (uint32_t bits : { 0u, 0x80000000u, 1u, 0x3f000000u })
            if (! matches (bits, mode)) ++failures;
        for (int band = 0; band < reverie::waveLevels - 1; ++band)
        {
            const float edge = WaveBank::bandLimit / WaveBank::harmonicsAt (band);
            uint32_t edgeBits;
            std::memcpy (&edgeBits, &edge, sizeof (edge));
            for (uint32_t bits = edgeBits - 4; bits <= edgeBits + 4; ++bits)
                if (! matches (bits, mode)) ++failures;
        }
    }
    asm volatile ("vmsr fpscr, %0" :: "r" (saved) : "memory");
    if (failures != 0) return 1;
    std::puts ("All nine wavetable transitions and wrapped LFO boundaries matched in all eight ARM FP modes.");
    return 0;
}
