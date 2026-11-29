// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The ramp mix (whitebox): 1, 9, 16 and 17 outputs (odd counts leave
// one output to the single-output path where AVX2 pairs the rest),
// ramps rising, falling, flat, crossing zero and held at their ends,
// over frame counts from 1 to 1,000 (each width's tail included) and a
// count past a chunk. Every output is the scalar loop's bits (out +=
// maudRampGain(...) * in), by the kernels this CPU chose and by the
// baseline's, which therefore agree bit for bit.

#include "ramp.h"
#include "ramp_mix.h"
#include "test_avx2.h"
#include "test_harness.h"

#include <string.h>

enum
{
    OUTPUTS = 17,
    MOST = 1000
};

static float s_in[MOST];
static float s_expected[OUTPUTS][MOST];
static float s_mixed[OUTPUTS][MOST];
static float s_baseline[OUTPUTS][MOST];
static float s_place[MOST];

static uint32_t s_seed = 1;

static float Random(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (float)(s_seed >> 8) / 16777216.0f * 2.0f - 1.0f;
}

// Each output's ramp: from a to b over frames, as the encoders make it.
static void Ramps(maudRampTarget* targets, float (*out)[MOST], uint32_t outputs, uint32_t frames)
{
    for (uint32_t c = 0; c < outputs; ++c)
    {
        float a = Random();
        float b = c % 4 == 0 ? a : (c % 4 == 1 ? -a : Random());
        float step = (b - a) / (float)frames;
        targets[c] = (maudRampTarget){out[c], a, step, a < b ? a : b, a < b ? b : a};
    }
}

static void TestBits(uint32_t outputs, uint32_t frames)
{
    maudRampTarget targets[OUTPUTS];
    for (uint32_t n = 0; n < frames; ++n)
    {
        s_in[n] = Random();
    }
    for (uint32_t c = 0; c < outputs; ++c)
    {
        for (uint32_t n = 0; n < frames; ++n)
        {
            float start = Random();
            s_expected[c][n] = start;
            s_mixed[c][n] = start;
            s_baseline[c][n] = start;
        }
    }
    uint32_t seed = s_seed;
    Ramps(targets, s_expected, outputs, frames);
    for (uint32_t c = 0; c < outputs; ++c)
    {
        const maudRampTarget* t = &targets[c];
        for (uint32_t n = 0; n < frames; ++n)
        {
            s_expected[c][n] += maudRampGain(t->a, t->step, t->low, t->high, n, true) * s_in[n];
        }
    }
    s_seed = seed;
    Ramps(targets, s_mixed, outputs, frames);
    maudMixRamps(targets, outputs, s_in, frames, true);
    s_seed = seed;
    Ramps(targets, s_baseline, outputs, frames);
    for (uint32_t n = 0; n < frames; ++n)
    {
        s_place[n] = maudFramePlace(n, true);
    }
    maudRampMixBaseline(targets, outputs, s_in, s_place, 0, frames);
    bool mixed = true;
    bool baseline = true;
    for (uint32_t c = 0; c < outputs; ++c)
    {
        size_t bytes = frames * sizeof(float);
        mixed = mixed && memcmp(s_mixed[c], s_expected[c], bytes) == 0;
        baseline = baseline && memcmp(s_baseline[c], s_expected[c], bytes) == 0;
    }
    CHECK(mixed, "the chosen kernels' bits the scalar loop's");
    CHECK(baseline, "the baseline kernel's bits the scalar loop's");
}

int main(void)
{
    CheckAvx2Chosen(maudRampMixBackend());
    const uint32_t counts[] = {1, 9, 16, 17};
    for (uint32_t k = 0; k < sizeof(counts) / sizeof(counts[0]); ++k)
    {
        for (uint32_t frames = 1; frames <= 40; ++frames)
        {
            TestBits(counts[k], frames);
        }
        TestBits(counts[k], 255);
        TestBits(counts[k], 480);
        TestBits(counts[k], MOST);
    }
    return s_failures == 0 ? 0 : 1;
}
