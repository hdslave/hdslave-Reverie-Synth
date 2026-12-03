// The first reverb reflections of a subnormal impulse must follow the thread's ARMv7 FP mode.
#include "fx.h"
#include <cstdio>
#include <cstdint>
#include <cstring>

static uint32_t fpscr()
{
    uint32_t word;
    asm volatile ("vmrs %0, fpscr" : "=r" (word));
    return word;
}

static void setFpscr (uint32_t word)
{
    asm volatile ("vmsr fpscr, %0" :: "r" (word) : "memory");
}

int main()
{
    const uint32_t saved = fpscr();
    bool passed = true;
    for (int flush = 0; flush <= 1; ++flush)
    {
        const uint32_t mask = 7u << 22; // FZ and the two rounding bits
        setFpscr ((saved & ~mask) | ((uint32_t) flush << 24));
        reverie::Reverb effect;
        effect.prepare (8000.0f);
        uint64_t hash = 14695981039346656037ull;
        unsigned nonzero = 0;
        for (int block = 0; block < 64; ++block)
        {
            float left[reverie::tickSize] {}, right[reverie::tickSize] {};
            if (block == 0) left[0] = 0x1p-127f;
            effect.control (1.0f, 0.0f, 0.6f, 2200.0f, 0.0f, 0.0f);
            effect.process (left, right, reverie::tickSize);
            for (int i = 0; i < reverie::tickSize; ++i)
                for (float value : { left[i], right[i] })
                {
                    uint32_t bits;
                    std::memcpy (&bits, &value, sizeof (bits));
                    if (bits & 0x7fffffffu) ++nonzero;
                    hash = (hash ^ bits) * 1099511628211ull;
                }
        }
        // The scalar 0.4.4-sp16.22 feedback network produces subnormal reflections
        // with gradual underflow. The identical impulse flushes to silence with FZ.
        const uint64_t expected = flush ? 0x28c31cf8df2ec325ull : 0xc19225101edd4e4bull;
        passed &= hash == expected;
        std::printf ("FZ %d: %u nonzero samples, %016llx\n", flush, nonzero, (unsigned long long) hash);
    }
    setFpscr (saved);
    return passed ? 0 : 1;
}
