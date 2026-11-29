// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The noise suppressor: steady white noise taken down 12 dB within a
// second and 14 later (white noise still looks like speech to some of
// its bins now and then), its level reported; speech-like bursts over noise
// kept within a decibel while the gaps between them fall; the output
// lagging by exactly 20 ms and independent of how the frames are cut;
// stereo channels sharing one gain; the high-pass filter; refusals; and
// no allocation while processing. (Its quality on recorded speech and
// noise is measured outside the tests.)

#include "test_harness.h"

#include "maul-audio/voice.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE    16000u
#define SECONDS 6u
#define FRAMES  (RATE * SECONDS)
#define HOP     (RATE / 100u)
#define PI      3.14159265358979f
// The output's lag: two hops, since a hop goes out from the frame that
// reaches into the next.
#define LAG (2u * HOP)

static int s_allocations = 0;

static void* Counted(size_t size, size_t alignment, void* context)
{
    (void)alignment;
    (void)context;
    s_allocations++;
    return malloc(size);
}

static void Release(void* memory, size_t size, size_t alignment, void* context)
{
    (void)size;
    (void)alignment;
    (void)context;
    free(memory);
}

static uint32_t s_state = 7u;

static float Gaussian(void)
{
    float sum = 0.0f;
    for (int i = 0; i < 12; ++i)
    {
        s_state = s_state * 1664525u + 1013904223u;
        sum += (float)(s_state >> 8) / 16777216.0f;
    }
    return sum - 6.0f;
}

static double LevelDb(const float* x, uint32_t from, uint32_t to, uint32_t stride)
{
    double sum = 0.0;
    for (uint32_t i = from; i < to; ++i)
    {
        sum += (double)x[i * stride] * (double)x[i * stride];
    }
    return 10.0 * log10(sum / (to - from) + 1e-30);
}

static maudNoiseSuppressor* Make(maudChannelLayout layout, float highPassHz)
{
    maudNoiseSuppressorDef def = maudDefaultNoiseSuppressorDef();
    def.sampleRate = RATE;
    def.layout = layout;
    def.highPassHz = highPassHz;
    def.allocator = (maudAllocator){Counted, Release, nullptr};
    maudNoiseSuppressor* s = nullptr;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_success, "a noise suppressor");
    return s;
}

static float s_in[FRAMES];
static float s_out[FRAMES];

static void TestSteadyNoise(void)
{
    // White noise at -30 dBFS.
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        s_in[i] = 0.0316f * Gaussian();
    }
    memcpy(s_out, s_in, sizeof(s_in));
    maudNoiseSuppressor* s = Make(maud_layoutMono, 0.0f);
    maudNoiseState state;
    CHECK(maudNoiseSuppressor_Suppress(s, s_out, FRAMES, &state) == maud_success, "suppressed");
    double early = LevelDb(s_in, RATE / 2, RATE, 1) - LevelDb(s_out, RATE / 2, RATE, 1);
    double late = LevelDb(s_in, 3 * RATE, FRAMES, 1) - LevelDb(s_out, 3 * RATE, FRAMES, 1);
    printf("steady noise: %.1f dB down from 0.5 to 1 s, %.1f dB from 3 s; its level %.1f dBFS, "
           "speech %.2f\n",
           early, late, (double)state.noiseDbfs, (double)state.speechProbability);
    CHECK(early > 12.0 && late > 14.0, "taken down within a second");
    CHECK(fabsf(state.noiseDbfs + 30.0f) < 3.0f, "its level reported");
    CHECK(state.frameCount == FRAMES / HOP, "every 10 ms analysed");
    maudDestroyNoiseSuppressor(s);
}

// A voice-like burst: a 160 Hz harmonic series under a decaying
// spectrum, 300 ms on and 300 ms off, over white noise 20 dB down.
static bool Burst(uint32_t i)
{
    return (i / (RATE * 3 / 10)) % 2 == 1;
}

static void TestBursts(void)
{
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        float voice = 0.0f;
        for (int h = 1; h <= 20; ++h)
        {
            voice += sinf(2.0f * PI * 160.0f * (float)h * (float)i / RATE) / (float)h;
        }
        s_in[i] = (Burst(i) ? 0.1f * voice : 0.0f) + 0.01f * Gaussian();
    }
    memcpy(s_out, s_in, sizeof(s_in));
    maudNoiseSuppressor* s = Make(maud_layoutMono, 0.0f);
    CHECK(maudNoiseSuppressor_Suppress(s, s_out, FRAMES, nullptr) == maud_success, "suppressed");
    // Compare the middle of each burst and gap after 1.2 s, the output
    // moved back by its 20 ms.
    double worstBurst = 0.0;
    double leastGap = 1e9;
    for (uint32_t start = 4 * (RATE * 3 / 10); start + RATE * 3 / 10 <= FRAMES - LAG;
         start += RATE * 3 / 10)
    {
        uint32_t from = start + RATE / 20;
        uint32_t to = start + RATE / 4;
        double in = LevelDb(s_in, from, to, 1);
        double out = LevelDb(s_out + LAG, from, to, 1);
        if (Burst(start))
        {
            worstBurst = fmax(worstBurst, fabs(out - in));
        }
        else
        {
            leastGap = fmin(leastGap, in - out);
        }
    }
    printf("bursts: kept within %.2f dB, gaps down at least %.1f dB\n", worstBurst, leastGap);
    CHECK(worstBurst < 1.0, "the bursts kept");
    CHECK(leastGap > 15.0, "the gaps taken down");
    maudDestroyNoiseSuppressor(s);
}

// The output's correlation with the input moved later by lag, from 1 s.
static double Correlation(uint32_t lag)
{
    double dot = 0.0;
    double in = 0.0;
    double out = 0.0;
    for (uint32_t i = RATE; i + lag < FRAMES; ++i)
    {
        dot += (double)s_in[i] * (double)s_out[i + lag];
        in += (double)s_in[i] * (double)s_in[i];
        out += (double)s_out[i + lag] * (double)s_out[i + lag];
    }
    return dot / sqrt(in * out);
}

static void TestLatencyAndCuts(void)
{
    // White noise, in bursts 300 ms long and 28 dB apart: its correlation
    // with itself is a spike, so the output's correlation with it peaks
    // only at the lag.
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        s_in[i] = (Burst(i) ? 0.01f : 0.25f) * Gaussian();
    }
    // The lag through the suppression alone: the high-pass would take
    // the noise's lowest frequencies out of the correlation.
    maudNoiseSuppressor* plain = Make(maud_layoutMono, 0.0f);
    memcpy(s_out, s_in, sizeof(s_in));
    CHECK(maudNoiseSuppressor_Suppress(plain, s_out, FRAMES, nullptr) == maud_success, "plain");
    maudDestroyNoiseSuppressor(plain);
    bool silent = true;
    for (uint32_t i = 0; i < HOP; ++i)
    {
        silent = silent && s_out[i] == 0.0f;
    }
    CHECK(silent, "the first 10 ms silent");
    uint32_t best = 0;
    for (uint32_t lag = 1; lag <= 4 * HOP; ++lag)
    {
        best = Correlation(lag) > Correlation(best) ? lag : best;
    }
    printf("lag: %u frames, correlation %.4f\n", (unsigned)best, Correlation(best));
    CHECK(best == LAG && Correlation(LAG) > 0.99, "the input out exactly 20 ms later");
    maudNoiseSuppressor* whole = Make(maud_layoutMono, 100.0f);
    memcpy(s_out, s_in, sizeof(s_in));
    CHECK(maudNoiseSuppressor_Suppress(whole, s_out, FRAMES, nullptr) == maud_success, "whole");
    static const uint32_t cuts[4] = {1, 7, 160, 479};
    for (int c = 0; c < 4; ++c)
    {
        static float pieces[FRAMES];
        memcpy(pieces, s_in, sizeof(s_in));
        maudNoiseSuppressor* cut = Make(maud_layoutMono, 100.0f);
        for (uint32_t at = 0; at < FRAMES; at += cuts[c])
        {
            uint32_t n = at + cuts[c] <= FRAMES ? cuts[c] : FRAMES - at;
            CHECK(maudNoiseSuppressor_Suppress(cut, pieces + at, n, nullptr) == maud_success,
                  "a piece");
        }
        CHECK(memcmp(pieces, s_out, sizeof(s_out)) == 0, "the same however cut");
        maudDestroyNoiseSuppressor(cut);
    }
    maudDestroyNoiseSuppressor(whole);
}

static float s_stereo[2 * FRAMES];

static void TestChannels(void)
{
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        s_in[i] = 0.05f * Gaussian() + (Burst(i) ? 0.2f * sinf(0.1f * (float)i) : 0.0f);
        s_stereo[2 * i] = s_in[i];
        s_stereo[2 * i + 1] = s_in[i];
    }
    memcpy(s_out, s_in, sizeof(s_in));
    maudNoiseSuppressor* mono = Make(maud_layoutMono, 100.0f);
    maudNoiseSuppressor* stereo = Make(maud_layoutStereo, 100.0f);
    maudNoiseState one;
    maudNoiseState two;
    CHECK(maudNoiseSuppressor_Suppress(mono, s_out, FRAMES, &one) == maud_success &&
              maudNoiseSuppressor_Suppress(stereo, s_stereo, FRAMES, &two) == maud_success,
          "both");
    CHECK(one.noiseDbfs == two.noiseDbfs, "the same noise level: the channels' mean");
    bool same = true;
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        same = same && s_stereo[2 * i] == s_out[i] && s_stereo[2 * i + 1] == s_out[i];
    }
    CHECK(same, "identical channels come out as the mono input does");
    maudDestroyNoiseSuppressor(mono);
    maudDestroyNoiseSuppressor(stereo);
}

static void TestFloor(void)
{
    // At a floor of -6 dB, steady noise comes down no further.
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        s_in[i] = 0.0316f * Gaussian();
    }
    memcpy(s_out, s_in, sizeof(s_in));
    maudNoiseSuppressorDef def = maudDefaultNoiseSuppressorDef();
    def.sampleRate = RATE;
    def.floorDb = -6.0f;
    def.highPassHz = 0.0f;
    maudNoiseSuppressor* s = nullptr;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_success &&
              maudNoiseSuppressor_Suppress(s, s_out, FRAMES, nullptr) == maud_success,
          "suppressed");
    double down =
        LevelDb(s_in, RATE, FRAMES - LAG, 1) - LevelDb(s_out + LAG, RATE, FRAMES - LAG, 1);
    printf("a -6 dB floor: noise %.2f dB down\n", down);
    CHECK(down > 5.0 && down < 6.3, "down to the floor and no further");
    maudDestroyNoiseSuppressor(s);
}

static void TestHighPass(void)
{
    // A loud 30 Hz hum: the 100 Hz high-pass takes it down by its
    // response there (about 21 dB) before suppression even starts.
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        s_in[i] = 0.3f * sinf(2.0f * PI * 30.0f * (float)i / RATE);
    }
    memcpy(s_out, s_in, sizeof(s_in));
    maudNoiseSuppressorDef def = maudDefaultNoiseSuppressorDef();
    def.sampleRate = RATE;
    def.floorDb = -6.0f;
    maudNoiseSuppressor* s = nullptr;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_success &&
              maudNoiseSuppressor_Suppress(s, s_out, FRAMES, nullptr) == maud_success,
          "a hum");
    double down =
        LevelDb(s_in, RATE, FRAMES - LAG, 1) - LevelDb(s_out + LAG, RATE, FRAMES - LAG, 1);
    printf("a 30 Hz hum: %.1f dB down\n", down);
    CHECK(down > 20.0, "the hum taken out");
    maudDestroyNoiseSuppressor(s);
}

static void TestRefused(void)
{
    maudNoiseSuppressor* s = (maudNoiseSuppressor*)&s_state;
    maudNoiseSuppressorDef def = maudDefaultNoiseSuppressorDef();
    def.sampleRate = 44110;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid && s == nullptr,
          "a rate not a multiple of 100");
    def = maudDefaultNoiseSuppressorDef();
    def.floorDb = -41.0f;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid, "a floor out of range");
    def.floorDb = NAN;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid, "a floor not a number");
    def = maudDefaultNoiseSuppressorDef();
    def.highPassHz = 10.0f;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid, "a corner out of range");
    def.highPassHz = 400.0f;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_success, "the highest corner");
    maudDestroyNoiseSuppressor(s);
    def = maudDefaultNoiseSuppressorDef();
    def.layout = maud_layoutNone;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid, "no channels");
    def = maudDefaultNoiseSuppressorDef();
    def.cookie = 0;
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_errorInvalid, "no cookie");
    CHECK(maudCreateNoiseSuppressor(nullptr, &s) == maud_errorInvalid, "no def");
    CHECK(maudNoiseSuppressor_Suppress(nullptr, s_out, 1, nullptr) == maud_errorInvalid,
          "no suppressor");
    def = maudDefaultNoiseSuppressorDef();
    CHECK(maudCreateNoiseSuppressor(&def, &s) == maud_success, "a suppressor");
    CHECK(maudNoiseSuppressor_Suppress(s, nullptr, 1, nullptr) == maud_errorInvalid &&
              maudNoiseSuppressor_Suppress(s, nullptr, 0, nullptr) == maud_success,
          "no frames, with and without a count");
    maudDestroyNoiseSuppressor(s);
    maudDestroyNoiseSuppressor(nullptr);
}

// voice.h promises a finite output and state for samples within 2^64 of
// zero. A stereo tone at 2^62 for 4 s squares past float's range in
// every frame: a float power held nowhere was infinite from the first
// frame, whose noise estimate starts at that power, so its speech
// probability was inf / inf, NaN, and the stagnation guard of those
// frequencies NaN for good. Every 10 ms through the tone and through 2 s
// of ordinary noise after it, the level and speech probability must be
// finite, and so must every sample out.
static void TestHugeTone(void)
{
    maudNoiseSuppressor* s = Make(maud_layoutStereo, 0.0f);
    const uint32_t loud = 4 * RATE;
    for (uint32_t i = 0; i < FRAMES; ++i)
    {
        float tone = 0x1p62f * sinf(2.0f * PI * 440.0f * (float)i / (float)RATE);
        s_stereo[2 * i] = i < loud ? tone : 0.01f * Gaussian();
        s_stereo[2 * i + 1] = i < loud ? -tone : 0.01f * Gaussian();
    }
    bool suppressed = true;
    uint32_t spoilt = 0;
    maudNoiseState state = {0};
    for (uint32_t at = 0; at < FRAMES; at += HOP)
    {
        suppressed = suppressed && maudNoiseSuppressor_Suppress(s, s_stereo + 2 * at, HOP,
                                                                &state) == maud_success;
        spoilt += !isfinite(state.noiseDbfs) || !isfinite(state.speechProbability);
    }
    bool finite = true;
    for (uint32_t i = 0; i < 2 * FRAMES; ++i)
    {
        finite = finite && isfinite(s_stereo[i]);
    }
    printf("a 2^62 tone, then noise: %u of %u hops with a level or speech probability not "
           "finite; at the end level %.1f dBFS, speech %.2f\n",
           spoilt, FRAMES / HOP, (double)state.noiseDbfs, (double)state.speechProbability);
    CHECK(suppressed, "suppressed");
    CHECK(finite, "every sample out finite");
    CHECK(spoilt == 0, "its level and speech probability finite every 10 ms");
    maudDestroyNoiseSuppressor(s);
}

static void TestNoAllocation(void)
{
    maudNoiseSuppressor* s = Make(maud_layoutStereo, 100.0f);
    int before = s_allocations;
    CHECK(maudNoiseSuppressor_Suppress(s, s_stereo, FRAMES, nullptr) == maud_success, "processed");
    CHECK(s_allocations == before, "without allocating");
    maudDestroyNoiseSuppressor(s);
}

int main(void)
{
    TestSteadyNoise();
    TestBursts();
    TestLatencyAndCuts();
    TestChannels();
    TestFloor();
    TestHighPass();
    TestHugeTone();
    TestRefused();
    TestNoAllocation();
    return s_failures == 0 ? 0 : 1;
}
