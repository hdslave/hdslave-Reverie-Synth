// Check ARMv7 reverb reflections, ring wraps and tail resets against reference audio, and the ensemble's vector paths
// against its scalar loops.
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

// Read past every diffuser wrap, clear while the old tail is loud, and clear again
// before the newly started rings have filled. Event-sized spans change each tick.
static uint64_t diffuserTail (float rate)
{
    reverie::Reverb effect;
    effect.prepare (rate);
    uint64_t hash = 14695981039346656037ull;
    for (int tick = 0; tick < 1600; ++tick)
    {
        if (tick == 901 || tick == 905) effect.reset();
        const float mix = tick == 1300 ? 0.0f : 0.85f;
        effect.control (mix, 0.4f, 3.0f, 3200.0f, tick % 97 < 55 ? 12.75f : 0.0f, 0.6f);
        float left[reverie::tickSize] {}, right[reverie::tickSize] {};
        if (tick % 31 == 0) left[3] = 0.75f;
        if (tick % 53 == 0) right[5] = -0.5f;
        const int first = 1 + tick % reverie::tickSize;
        effect.process (left, right, first);
        if (first < reverie::tickSize) effect.process (left + first, right + first, reverie::tickSize - first);
        for (int i = 0; i < reverie::tickSize; ++i)
            for (float sample : { left[i], right[i] })
            {
                uint32_t bits;
                std::memcpy (&bits, &sample, sizeof (bits));
                hash = (hash ^ bits) * 1099511628211ull;
            }
    }
    return hash;
}

// The first wet sample reads one frame behind the delay offset. Dirty both
// histories before the reset so a stale right-channel repeat is observable.
static bool firstPingPongEcho()
{
    reverie::PingPong effect;
    effect.prepare (8000.0f);
    constexpr float seconds = 16.5f / 8000.0f;
    for (int tick = 0; tick < 64; ++tick)
    {
        float left[16] { 1.0f }, right[16] { -0.25f };
        effect.control (1.0f, seconds, 0.8f);
        effect.process (left, right, 16);
    }
    for (int split : { 15, 16, 17, 18 })
    {
        effect.reset();
        effect.control (1.0f, seconds, 0.0f);
        float left[48] { 2.0f }, right[48] {};
        // Divide at the echo boundary while keeping calls within a control tick.
        int at = 0;
        for (int end : { split, 48 })
            while (at < end)
            {
                const int count = std::min (reverie::tickSize, end - at);
                effect.process (left + at, right + at, count);
                at += count;
            }
        for (int i = 0; i < 48; ++i)
        {
            const float expected = i == 0 ? 2.0f : (i == 17 || i == 18 ? 0.5f : 0.0f);
            if (left[i] != expected || right[i] != 0.0f) return false;
        }
    }
    return true;
}

// The ensemble's vector paths (its control tick and its wet loop) follow flush-to-zero with nearest rounding; any
// other mode keeps the scalar loops. This signal never comes near a subnormal, so both must agree to the bit.
// Event-sized spans change each tick, the rings wrap many times, and the effect is cleared, bypassed and resumed.
// One last span is longer than the rings: its taps read samples the same call wrote, across the wrap too.
static uint64_t ensembleRun (float rate)
{
    reverie::Ensemble effect;
    effect.prepare (rate);
    uint64_t hash = 14695981039346656037ull;
    uint32_t noise = 0x2545f491u;
    const auto addToHash = [&hash] (const float* left, const float* right, int n)
    {
        for (int i = 0; i < n; ++i)
            for (float sample : { left[i], right[i] })
            {
                uint32_t bits;
                std::memcpy (&bits, &sample, sizeof (bits));
                hash = (hash ^ bits) * 1099511628211ull;
            }
    };
    const auto fillNoise = [&noise] (float* left, float* right, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            noise ^= noise << 13, noise ^= noise >> 17, noise ^= noise << 5;
            left[i] = 0.25f + (float) (noise & 0xffffu) * (1.0f / 131072.0f);
            right[i] = (float) (noise >> 16) * (1.0f / 131072.0f) - 0.75f;
        }
    };
    for (int tick = 0; tick < 1500; ++tick)
    {
        if (tick == 600) effect.reset();
        const float mix = tick >= 900 && tick < 930 ? 0.0f : 0.6f;
        effect.control (mix, 0.2f + 0.012f * (float) (tick % 50), 0.4f + 0.01f * (float) (tick % 7));
        float left[reverie::tickSize], right[reverie::tickSize];
        fillNoise (left, right, reverie::tickSize);
        const int first = 1 + tick % reverie::tickSize;
        effect.process (left, right, first);
        if (first < reverie::tickSize) effect.process (left + first, right + first, reverie::tickSize - first);
        addToHash (left, right, reverie::tickSize);
    }
    static float longLeft[6000], longRight[6000];
    fillNoise (longLeft, longRight, 6000);
    effect.control (0.6f, 0.5f, 0.45f);
    effect.process (longLeft, longRight, 6000);
    addToHash (longLeft, longRight, 6000);
    return hash;
}

// Write slot zero using the scalar path, then read across it in the NEON
// path. Alternate modes at ring wraps and clear once while the tail rings.
static uint64_t feedbackWrap (float rate, bool cycleBypass = false)
{
    const uint32_t saved = fpscr();
    reverie::Reverb effect;
    effect.prepare (rate);
    uint64_t hash = 14695981039346656037ull;
    for (int block = 0; block < 3200; ++block)
    {
        if (block == 1711) effect.reset();
        const int tick = block < 1711 ? block : block - 1711;
        setFpscr ((saved & ~(7u << 22)) | (tick % 32 == 0 ? 0u : 1u << 24));
        const bool dry = cycleBypass && tick % 211 < 23;
        effect.control (dry ? 0.0f : 0.85f, 0.45f, 3.0f, 3200.0f, 0.0f, 0.0f);
        float left[reverie::tickSize] {}, right[reverie::tickSize] {};
        left[tick & 15] = 0.625f;
        right[(tick + 7) & 15] = -0.375f;
        effect.process (left, right, 1);
        setFpscr ((saved & ~(7u << 22)) | (1u << 24));
        effect.process (left + 1, right + 1, reverie::tickSize - 1);
        for (int i = 0; i < reverie::tickSize; ++i)
            for (float sample : { left[i], right[i] })
            {
                uint32_t bits;
                std::memcpy (&bits, &sample, sizeof (bits));
                hash = (hash ^ bits) * 1099511628211ull;
            }
    }
    setFpscr (saved);
    return hash;
}

int main()
{
    const uint32_t saved = fpscr();
    bool passed = true;
    for (int rate : { 8000, 44100 })
    {
        uint64_t hash[2];
        for (int flush = 0; flush <= 1; ++flush)
        {
            setFpscr ((saved & ~(7u << 22)) | ((uint32_t) flush << 24));
            hash[flush] = ensembleRun ((float) rate);
        }
        passed &= hash[0] == hash[1];
        std::printf ("ensemble at %d Hz: scalar %016llx, vector %016llx\n", rate, (unsigned long long) hash[0], (unsigned long long) hash[1]);
    }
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
    setFpscr ((saved & ~(7u << 22)) | (1u << 24));
    for (int rate : { 8000, 44100 })
    {
        const uint64_t hash = diffuserTail ((float) rate);
        const uint64_t expected = rate == 8000 ? 0x8148d8d47b125090ull : 0xefb557ccc2ec7c11ull;
        passed &= hash == expected;
        std::printf ("diffuser tail at %d Hz: %016llx\n", rate, (unsigned long long) hash);
    }
    // Reference output from the independent, separately masked tap reads.
    for (int rate : { 8000, 44100 })
    {
        const uint64_t hash = feedbackWrap ((float) rate);
        const uint64_t expected = rate == 8000 ? 0xd9f5c86a7ef6dab8ull : 0xdfde57886998df3eull;
        passed &= hash == expected;
        std::printf ("feedback wrap at %d Hz: %016llx\n", rate, (unsigned long long) hash);
    }
    // Resume from bypass across event splits and changes in the host FP mode.
    // Compare the wet tails with the original scalar modulation steps.
    for (int rate : { 8000, 44100 })
    {
        const uint64_t hash = feedbackWrap ((float) rate, true);
        const uint64_t expected = rate == 8000 ? 0xb2eeee55ee6610a4ull : 0xfcdf4d7fe39baf97ull;
        passed &= hash == expected;
        std::printf ("bypass and resume at %d Hz: %016llx\n", rate, (unsigned long long) hash);
    }
    const bool echo = firstPingPongEcho();
    std::printf ("fractional first echo across event splits: %s\n", echo ? "passed" : "failed");
    passed &= echo;
    setFpscr (saved);
    return passed ? 0 : 1;
}
