// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The voice parts' shared DSP (whitebox): a level in dBFS, silence at the
// floor; a high-pass and a band-pass biquad, after a second of noise at
// 48 kHz, through ten seconds of silence flushed every 10 ms: their states
// never subnormal, and zero at the end; the float exponential, logarithm
// and log-spectral gain against binary64, the gain's exponential integral
// by quadrature, itself checked against values computed to 60 digits.

#include "test_harness.h"
#include "voice_dsp.h"

#include <math.h>

// Noise, then silence: whether a state was ever subnormal, and whether
// it ends at zero.
static bool Decays(maudBiquad* filter)
{
    uint32_t state = 3;
    bool normal = true;
    for (uint32_t n = 0; n < 11u * 48000u; ++n)
    {
        float in = 0.0f;
        if (n < 48000u)
        {
            state = state * 1664525u + 1013904223u;
            in = (float)(state >> 8) / 16777216.0f - 0.5f;
        }
        (void)maudFilter(filter, in);
        if ((n + 1) % 480u == 0)
        {
            maudFlushBiquad(filter);
        }
        normal = normal && fpclassify(filter->z1) != FP_SUBNORMAL &&
                 fpclassify(filter->z2) != FP_SUBNORMAL;
    }
    return normal && filter->z1 == 0.0f && filter->z2 == 0.0f;
}

// The exponential integral E1(v), the integral of e^-t / t from v on.
// With t = e^u it is the integral of exp(-e^u) over u from ln v on, smooth
// everywhere, taken here by Simpson's rule in steps of 1 / STEPS: s_beyond
// holds it from each step on, summed from the top, where it is under 1e-25.
#define STEPS   1024
#define LOWEST  (-24)
#define HIGHEST 4
static double s_beyond[(HIGHEST - LOWEST) * STEPS + 1];

static double Panel(double from, double to)
{
    double middle = 0.5 * (from + to);
    return (to - from) / 6.0 * (exp(-exp(from)) + 4.0 * exp(-exp(middle)) + exp(-exp(to)));
}

static void SetupIntegral(void)
{
    for (int i = (HIGHEST - LOWEST) * STEPS - 1; i >= 0; --i)
    {
        double from = LOWEST + (double)i / STEPS;
        s_beyond[i] = s_beyond[i + 1] + Panel(from, from + 1.0 / STEPS);
    }
}

static double ExpIntegral(double v)
{
    double u = log(v);
    if (u >= HIGHEST)
    {
        return 0.0;
    }
    int next = (int)ceil((u - LOWEST) * STEPS);
    return s_beyond[next] + Panel(u, LOWEST + (double)next / STEPS);
}

int main(void)
{
    SetupIntegral();
    const double x[18] = {0.0000999, 0.0001, 0.001, 0.0099, 0.01, 0.0999, 0.1, 0.5,  0.999,
                          1.0,       1.001,  2.0,   2.999,  3.0,  3.001,  5.0, 10.0, 30.0};
    const double want[18] = {8.6342251049132859,    8.6332247045747046,     6.331539364136149,
                             4.0478804082456561,    4.0379295765381142,     1.8238292938315386,
                             1.8229239584193906,    0.55977359477616084,    0.21975218202294455,
                             0.21938393439552029,   0.21901642252746886,    0.048900510708061118,
                             0.01306498785267253,   0.013048381094197037,   0.013031796463311481,
                             0.0011482955912753257, 4.1569689296853246e-06, 3.0215520106888124e-15};
    double worst = 0.0;
    for (int i = 0; i < 18; ++i)
    {
        worst = fmax(worst, fabs(ExpIntegral(x[i]) / want[i] - 1.0));
    }
    printf("the reference E1: worst %.2e relative\n", worst);
    CHECK(worst < 1e-8, "the reference E1 within 1e-8");
    CHECK(maudLevelDbfs(0.0) == MAUD_FLOOR_DBFS && fabsf(maudLevelDbfs(1.0)) < 1e-4f &&
              fabsf(maudLevelDbfs(0.01) + 20.0f) < 1e-4f,
          "levels in dBFS, silence at the floor");
    maudBiquad high = {0};
    maudBiquad band = {0};
    maudDesignHighPass(&high, 80.0, 48000.0);
    maudDesignBandPass(&band, 250.0, 500.0, 48000.0);
    CHECK(Decays(&high) && Decays(&band), "a biquad's states decay to zero, never subnormal");
    // One state tiny and the other not: the flush keeps both.
    maudBiquad held = {.z1 = 0.0f, .z2 = 0.5f};
    maudFlushBiquad(&held);
    maudBiquad held2 = {.z1 = 0.5f, .z2 = 0.0f};
    maudFlushBiquad(&held2);
    CHECK(held.z2 == 0.5f && held2.z1 == 0.5f, "a flush needs both states tiny");
    // The float functions against binary64 references, over every range
    // their callers reach, in a million steps each.
    double worstExp = 0.0;
    for (int i = 0; i <= 1000000; ++i)
    {
        float at = -87.0f + 175.0f * (float)i / 1000000.0f;
        worstExp = fmax(worstExp, fabs((double)maudVoiceExp(at) / exp((double)at) - 1.0));
    }
    printf("exp: worst %.2e relative\n", worstExp);
    CHECK(worstExp < 3e-7, "the float exponential within 3e-7");
    CHECK(maudVoiceExp(-1000.0f) > 0.0f && isfinite(maudVoiceExp(1000.0f)),
          "the exponential clamped, never zero or infinite");
    // The logarithm's error in units of its result's last place (at least
    // that of 1): a float result near -69 carries 8e-6 absolute anyway.
    double worstLog = 0.0;
    for (int i = 0; i <= 1000000; ++i)
    {
        float point = (float)pow(10.0, -30.0 + 60.0 * (double)i / 1000000.0);
        double reference = log((double)point);
        double ulp = (double)nextafterf((float)fmax(fabs(reference), 1.0), INFINITY) -
                     fmax(fabs(reference), 1.0);
        worstLog = fmax(worstLog, fabs((double)maudVoiceLog(point) - reference) / ulp);
    }
    printf("log: worst %.2f ulp\n", worstLog);
    CHECK(worstLog < 2.0, "the float logarithm within 2 ulp");
    // OM-LSA's log gain against ln(xi / (1 + xi)) + E1(v) / 2 in binary64,
    // over the a priori SNRs and posterior SNRs the suppressors see.
    double worstGain = 0.0;
    for (int i = 0; i <= 1000; ++i)
    {
        for (int j = 0; j <= 1000; ++j)
        {
            float xi = (float)pow(10.0, -2.6 + 6.6 * (double)i / 1000.0);
            float gamma = (float)pow(10.0, -4.0 + 10.0 * (double)j / 1000.0);
            float v = gamma * xi / (1.0f + xi);
            double reference =
                log((double)xi / (1.0 + (double)xi)) + 0.5 * ExpIntegral(fmax((double)v, 1e-10));
            worstGain = fmax(worstGain, fabs((double)maudLogLsaGain(xi, v) - reference));
        }
    }
    printf("OM-LSA log gain: worst %.2e absolute\n", worstGain);
    CHECK(worstGain < 2e-5, "the log gain within 2e-5 (a gain within 0.0002 dB)");
    return s_failures == 0 ? 0 : 1;
}
