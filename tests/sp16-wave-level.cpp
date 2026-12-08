// Compare oscillator band selection at each transition under the unit's FP modes.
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

int main()
{
    uint32_t saved;
    asm volatile ("vmrs %0, fpscr" : "=r" (saved));
    int failures = 0;
    for (uint32_t mode = 0; mode < 8; ++mode)
    {
        const uint32_t fpscr = (saved & ~(7u << 22)) | (mode << 22);
        asm volatile ("vmsr fpscr, %0" :: "r" (fpscr) : "memory");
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
    std::puts ("All nine wavetable transitions matched in all eight ARM FP modes.");
    return 0;
}
