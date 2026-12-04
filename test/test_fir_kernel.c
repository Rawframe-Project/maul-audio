// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The FIR's kernels (whitebox): 1, 7 and 128 taps over every frame count
// from 1 to 200 (each block width's tail included), 480 and 1,000, added
// onto outputs that start nonzero. maudFirAdd, by the kernels this CPU
// chose, the baseline's kernel and, where AVX-512 was chosen, the AVX2
// kernel all give the scalar loop's bits (each output adding its taps in
// order), so they agree bit for bit.

#include "binaural_dsp.h"
#include "fir_kernel.h"
#include "test_avx2.h"
#include "test_harness.h"

#include <string.h>

enum
{
    MOST_TAPS = 128,
    MOST = 1000
};

static float s_x[MOST_TAPS - 1 + MOST];
static float s_h[MOST_TAPS];
static float s_expected[MOST];
static float s_chosen[MOST];
static float s_baseline[MOST];
static float s_avx2[MOST];

static uint32_t s_seed = 3;

static float Random(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (float)(s_seed >> 8) / 16777216.0f * 2.0f - 1.0f;
}

static bool Same(uint32_t taps, uint32_t frames)
{
    const float* x = s_x + MOST_TAPS - 1;
    for (uint32_t i = 0; i < MOST_TAPS - 1 + frames; ++i)
    {
        s_x[i] = Random();
    }
    for (uint32_t k = 0; k < taps; ++k)
    {
        s_h[k] = Random();
    }
    for (uint32_t n = 0; n < frames; ++n)
    {
        float start = Random();
        s_expected[n] = start;
        s_chosen[n] = start;
        s_baseline[n] = start;
        s_avx2[n] = start;
    }
    for (uint32_t n = 0; n < frames; ++n)
    {
        for (uint32_t k = 0; k < taps; ++k)
        {
            s_expected[n] += s_h[k] * x[(int32_t)n - (int32_t)k];
        }
    }
    maudFirAdd(x, s_h, taps, s_chosen, frames);
    maudFirAddBaseline(x, s_h, taps, s_baseline, frames);
    size_t bytes = frames * sizeof(float);
    bool avx2 = true;
#if defined(MAUD_HAS_AVX2)
    if (maudCpuHasAvx2())
    {
        maudFirAddAvx2(x, s_h, taps, s_avx2, frames);
        avx2 = memcmp(s_avx2, s_expected, bytes) == 0;
    }
#endif
    return memcmp(s_chosen, s_expected, bytes) == 0 && memcmp(s_baseline, s_expected, bytes) == 0 &&
           avx2;
}

int main(void)
{
    const char* backend = maudFirAddBackend();
    if (maudCpuRunsAvx512())
    {
        printf("kernels chosen: %s\n", backend);
        CHECK(strcmp(backend, "avx512") == 0,
              "the AVX-512 kernels chosen on a machine that runs AVX-512");
    }
    else
    {
        CheckAvx2Chosen(backend);
    }
    const uint32_t taps[] = {1, 7, MOST_TAPS};
    for (uint32_t t = 0; t < sizeof(taps) / sizeof(taps[0]); ++t)
    {
        bool same = true;
        for (uint32_t frames = 1; frames <= 200; ++frames)
        {
            same = same && Same(taps[t], frames);
        }
        same = same && Same(taps[t], 480) && Same(taps[t], MOST);
        CHECK(same, "the kernels' bits the scalar loop's");
    }
    return s_failures == 0 ? 0 : 1;
}
