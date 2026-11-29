// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The reverb network's loop (whitebox): random lines, filter states and
// filters run 300 samples through the scalar loop below (the network's
// arithmetic, line by line and in order), through the baseline's kernel
// and through maudReverbRun, the library's entry, which must choose the
// AVX2 kernel on a machine with AVX2. The bed, the lines, their
// positions and the filter states come out the same bits from all three.

#include "reverb_run.h"
#include "test_harness.h"

#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

enum
{
    LINES = MAUD_REVERB_LINES,
    FILTERS = MAUD_REVERB_FILTERS,
    LENGTH = 97,
    FRAMES = 300
};

typedef struct Copy
{
    float lines[LINES][LENGTH];
    uint32_t positions[LINES];
    float s1[FILTERS][LINES];
    float s2[FILTERS][LINES];
    float bed[4][FRAMES];
} Copy;

static Copy s_start;
static Copy s_copies[3];
static maudReverbBank s_bank;
static float s_encode[4][LINES];
static float s_in[FRAMES];
static uint32_t s_lengths[LINES];
static uint32_t s_seed = 5;

static float Random(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (float)(s_seed >> 8) / 16777216.0f * 2.0f - 1.0f;
}

static void Fill(float* values, size_t count, float scale)
{
    for (size_t i = 0; i < count; ++i)
    {
        values[i] = scale * Random();
    }
}

// The network's loop as it was written before the kernels: each line's
// filters, the bed's sums line by line, the Hadamard butterflies, the
// write with the send.
static void ScalarFilter(const maudReverbLines* r, const maudReverbBank* k, float* v)
{
    for (int f = 0; f < FILTERS; ++f)
    {
        for (int i = 0; i < LINES; ++i)
        {
            float x = v[i];
            float y = k->b0[f][i] * x + r->s1[f][i];
            r->s1[f][i] = k->b1[f][i] * x - k->a1[f][i] * y + r->s2[f][i];
            r->s2[f][i] = k->b2[f][i] * x - k->a2[f][i] * y;
            v[i] = y;
        }
    }
    for (int i = 0; i < LINES; ++i)
    {
        v[i] *= k->gain[i];
    }
}

static void ScalarHadamard(float* v)
{
    for (int span = 1; span < LINES; span *= 2)
    {
        for (int i = 0; i < LINES; i += 2 * span)
        {
            for (int j = i; j < i + span; ++j)
            {
                float a = v[j];
                float b = v[j + span];
                v[j] = a + b;
                v[j + span] = a - b;
            }
        }
    }
}

static void Scalar(const maudReverbLines* r, const maudReverbBank* k, const float* in,
                   float* const* bed, uint32_t count)
{
    for (uint32_t n = 0; n < count; ++n)
    {
        float v[LINES];
        for (int i = 0; i < LINES; ++i)
        {
            v[i] = r->lines[i][r->positions[i]];
        }
        ScalarFilter(r, k, v);
        for (int c = 0; c < 4; ++c)
        {
            float sum = 0.0f;
            for (int i = 0; i < LINES; ++i)
            {
                sum += r->encode[c][i] * v[i];
            }
            bed[c][n] += sum;
        }
        ScalarHadamard(v);
        float send = 0.25f * in[n];
        for (int i = 0; i < LINES; ++i)
        {
            v[i] *= 0.25f;
            r->lines[i][r->positions[i]] =
                v[i] + ((MAUD_REVERB_SEND_SIGNS >> i) & 1u ? -send : send);
            r->positions[i] = r->positions[i] + 1 == r->lengths[i] ? 0 : r->positions[i] + 1;
        }
    }
}

static void Run(Copy* c, maudReverbRunKernel* kernel)
{
    float* lines[LINES];
    for (int i = 0; i < LINES; ++i)
    {
        lines[i] = c->lines[i];
    }
    const maudReverbLines r = {lines, c->positions, s_lengths, c->s1, c->s2, s_encode};
    float* bed[4] = {c->bed[0], c->bed[1], c->bed[2], c->bed[3]};
    kernel(&r, &s_bank, s_in, bed, FRAMES);
}

// Whether this machine runs AVX2 and FMA3, asked apart from the
// library (whose answer depends on how it was built), so that a library
// that left its AVX2 kernel out, or never chose it, fails here on such a
// machine.
static bool MachineHasAvx2(void)
{
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(MAUL_AUDIO_SIMD_FORCE_SCALAR)
#if defined(_WIN32)
    return IsProcessorFeaturePresent(40) != 0; // PF_AVX2_INSTRUCTIONS_AVAILABLE
#else
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
#else
    return false;
#endif
}

int main(void)
{
    const char* backend = maudReverbRunBackend();
    printf("kernels chosen: %s\n", backend);
    CHECK(!MachineHasAvx2() || strcmp(backend, "avx2") == 0,
          "the AVX2 kernel chosen on a machine with AVX2");
    Fill(&s_start.lines[0][0], sizeof(s_start.lines) / sizeof(float), 1.0f);
    Fill(&s_start.s1[0][0], sizeof(s_start.s1) / sizeof(float), 0.1f);
    Fill(&s_start.s2[0][0], sizeof(s_start.s2) / sizeof(float), 0.1f);
    Fill(&s_start.bed[0][0], sizeof(s_start.bed) / sizeof(float), 1.0f);
    // Stable filters: small feedback, gains under 1.
    Fill(&s_bank.b0[0][0], sizeof(s_bank.b0) / sizeof(float), 0.5f);
    Fill(&s_bank.b1[0][0], sizeof(s_bank.b1) / sizeof(float), 0.3f);
    Fill(&s_bank.b2[0][0], sizeof(s_bank.b2) / sizeof(float), 0.2f);
    Fill(&s_bank.a1[0][0], sizeof(s_bank.a1) / sizeof(float), 0.3f);
    Fill(&s_bank.a2[0][0], sizeof(s_bank.a2) / sizeof(float), 0.2f);
    Fill(s_bank.gain, LINES, 0.9f);
    Fill(&s_encode[0][0], sizeof(s_encode) / sizeof(float), 1.0f);
    Fill(s_in, FRAMES, 1.0f);
    for (int i = 0; i < LINES; ++i)
    {
        s_lengths[i] = LENGTH - (uint32_t)i;
        s_start.positions[i] = (uint32_t)(7 * i) % s_lengths[i];
    }
    maudReverbRunKernel* kernels[3] = {Scalar, maudReverbRunBaseline, maudReverbRun};
    for (int k = 0; k < 3; ++k)
    {
        s_copies[k] = s_start;
        Run(&s_copies[k], kernels[k]);
    }
    CHECK(memcmp(&s_copies[1], &s_copies[0], sizeof(Copy)) == 0,
          "the baseline kernel's bits the scalar loop's");
    CHECK(memcmp(&s_copies[2], &s_copies[0], sizeof(Copy)) == 0,
          "the chosen kernel's bits the scalar loop's");
    return s_failures == 0 ? 0 : 1;
}
