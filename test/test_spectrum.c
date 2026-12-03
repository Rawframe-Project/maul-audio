// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The spectrum analyzer: a sine read in its band at a^2 / 2 and in its
// frequencies' sum, the bands far from it near silence; a stereo pair
// adding; bands that tile the spectrum summing to the frequencies;
// results and hop counts independent of how the frames are cut; the
// release falling by its time and the attack rising by its; a reset;
// powers past the float range held; the band spacings; refusals; and no
// allocation after creation.

#include "test_harness.h"

#include "maul-audio/spectrum.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE   48000u
#define FRAMES (RATE * 2u)
#define PI     3.14159265358979323846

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

static float s_mono[FRAMES];
static float s_stereo[FRAMES * 2u];

static void Sine(float* out, uint32_t frames, uint32_t channels, double hertz, double amplitude)
{
    for (uint32_t i = 0; i < frames; ++i)
    {
        float x = (float)(amplitude * sin(2.0 * PI * hertz * i / RATE));
        for (uint32_t c = 0; c < channels; ++c)
        {
            out[(size_t)i * channels + c] = x;
        }
    }
}

static uint32_t s_state = 11u;

static float Noise(void)
{
    s_state = s_state * 1664525u + 1013904223u;
    return (float)(int32_t)s_state / 2147483648.0f;
}

static maudSpectrumAnalyzer* Make(const maudSpectrumAnalyzerDef* def)
{
    maudSpectrumAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSpectrumAnalyzer(def, &analyzer) == maud_success && analyzer != nullptr,
          "a spectrum analyzer");
    return analyzer;
}

static uint32_t Feed(maudSpectrumAnalyzer* analyzer, const float* frames, uint32_t count)
{
    uint32_t hops = 0;
    CHECK(maudSpectrumAnalyzer_Analyze(analyzer, frames, count, &hops) == maud_success,
          "frames analyzed");
    return hops;
}

// The default's ten octave bands: a full-scale 1 kHz sine in the band of
// 707 to 1,414 Hz reads -3.01 dB, and every band two octaves or more
// from it under -80 dB; its frequencies add to a^2 / 2. The bands start
// at silence. Without a release, since the sine's onset spreads over
// every band and a release keeps it for seconds.
static void TestSine(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.release = 0.0f;
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    float db[10];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, nullptr, db, 10) == maud_success &&
              db[0] == -200.0f && db[9] == -200.0f,
          "the bands start at silence");
    Sine(s_mono, FRAMES, 1, 1000.0, 1.0);
    CHECK(Feed(analyzer, s_mono, FRAMES) == FRAMES / def.hop, "a hop every 1,024 frames");
    float power[10];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, db, 10) == maud_success, "bands read");
    CHECK(fabsf(db[5] + 3.0103f) < 0.05f, "a full-scale sine reads -3.01 dB in its band");
    CHECK(fabsf(power[5] - 0.5f) < 0.006f, "its power is a^2 / 2");
    bool far = true;
    for (int b = 0; b < 10; ++b)
    {
        bool quiet = abs(b - 5) < 2 || db[b] < -80.0f;
        if (!quiet)
        {
            printf("band %d reads %.1f dB\n", b, (double)db[b]);
        }
        far = far && quiet;
    }
    CHECK(far, "bands two octaves away under -80 dB");
    float bins[1025];
    CHECK(maudSpectrumAnalyzer_GetBins(analyzer, bins, 1025) == maud_success, "bins read");
    double sum = 0.0;
    for (int k = 0; k < 1025; ++k)
    {
        sum += (double)bins[k];
    }
    CHECK(fabs(sum - 0.5) < 0.005, "the frequencies add to a^2 / 2");
    maudDestroySpectrumAnalyzer(analyzer);
}

// The same sine in both channels of a pair reads 0 dB: the channels'
// powers add.
static void TestStereo(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.layout = maud_layoutStereo;
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    Sine(s_stereo, FRAMES, 2, 1000.0, 1.0);
    (void)Feed(analyzer, s_stereo, FRAMES);
    float db[6];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, nullptr, db, 6) == maud_success &&
              fabsf(db[5]) < 0.05f,
          "a stereo pair's sine reads 0 dB");
    maudDestroySpectrumAnalyzer(analyzer);
}

// Linear bands from 0 to half the rate, their edges between
// frequencies, share every frequency out whole: on noise they add to the
// frequencies' sum.
static void TestTiling(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.fftSize = 256;
    def.hop = 256;
    def.bandCount = 7;
    def.release = 0.0f;
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLinear, 7, 0.0f, RATE / 2.0f, def.bandEdges) ==
              maud_success,
          "linear edges");
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < 512; ++i)
    {
        s_mono[i] = Noise();
    }
    CHECK(Feed(analyzer, s_mono, 512) == 2, "two hops");
    float bands[7];
    float bins[129];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, bands, nullptr, 7) == maud_success &&
              maudSpectrumAnalyzer_GetBins(analyzer, bins, 129) == maud_success,
          "bands and bins read");
    double banded = 0.0;
    double binned = 0.0;
    for (int b = 0; b < 7; ++b)
    {
        banded += (double)bands[b];
    }
    for (int k = 0; k < 129; ++k)
    {
        binned += (double)bins[k];
    }
    CHECK(binned > 0.1 && fabs(banded - binned) < 1e-5 * binned,
          "tiling bands add to the frequencies");
    maudDestroySpectrumAnalyzer(analyzer);
}

// Two analyzers given the same stereo noise, one whole and one in cuts
// of 1 to 700 frames, read the same bits and count the same hops.
static void TestCuts(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.layout = maud_layoutStereo;
    def.fftSize = 512;
    def.hop = 300;
    def.attack = 0.01f;
    maudSpectrumAnalyzer* whole = Make(&def);
    maudSpectrumAnalyzer* cut = Make(&def);
    if (whole == nullptr || cut == nullptr)
    {
        maudDestroySpectrumAnalyzer(whole);
        maudDestroySpectrumAnalyzer(cut);
        return;
    }
    uint32_t frames = 20000;
    for (uint32_t i = 0; i < frames * 2; ++i)
    {
        s_stereo[i] = Noise();
    }
    uint32_t wholeHops = Feed(whole, s_stereo, frames);
    uint32_t cutHops = 0;
    uint32_t seed = 5;
    for (uint32_t done = 0; done < frames;)
    {
        seed = seed * 1664525u + 1013904223u;
        uint32_t run = 1 + (seed >> 8) % 700;
        run = run < frames - done ? run : frames - done;
        cutHops += Feed(cut, s_stereo + (size_t)done * 2, run);
        done += run;
    }
    CHECK(wholeHops == frames / 300 && cutHops == wholeHops, "the same hops however cut");
    float a[10];
    float b[10];
    float binsA[257];
    float binsB[257];
    CHECK(maudSpectrumAnalyzer_GetBands(whole, a, nullptr, 10) == maud_success &&
              maudSpectrumAnalyzer_GetBands(cut, b, nullptr, 10) == maud_success &&
              memcmp(a, b, sizeof a) == 0,
          "the same bands however cut");
    CHECK(maudSpectrumAnalyzer_GetBins(whole, binsA, 257) == maud_success &&
              maudSpectrumAnalyzer_GetBins(cut, binsB, 257) == maud_success &&
              memcmp(binsA, binsB, sizeof binsA) == 0,
          "the same frequencies however cut");
    maudDestroySpectrumAnalyzer(whole);
    maudDestroySpectrumAnalyzer(cut);
}

// After a sine stops and the window holds only silence, each hop keeps
// e^(-hop / rate / release) of the band's power; with an attack, the
// first hop of the sine reads less than it settles at; a reset reads
// silence and counts hops again from the next frame.
static void TestSmoothing(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.attack = 0.05f;
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    Sine(s_mono, 3072, 1, 1000.0, 1.0);
    memset(s_mono + 3072, 0, 4096 * sizeof(float));
    float first;
    float settled;
    (void)Feed(analyzer, s_mono, 2048);
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, nullptr, nullptr, 6) == maud_success,
          "both outputs may be NULL");
    float power[6];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, nullptr, 6) == maud_success, "bands read");
    first = power[5];
    CHECK(maudSpectrumAnalyzer_Reset(analyzer) == maud_success, "reset");
    float db[1];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, nullptr, db, 1) == maud_success &&
              db[0] == -200.0f,
          "a reset reads silence");
    CHECK(Feed(analyzer, s_mono, 1023) == 0 && Feed(analyzer, s_mono + 1023, 1) == 1,
          "hops count again from the first frame after a reset");
    maudDestroySpectrumAnalyzer(analyzer);

    def.attack = 0.0f;
    analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    (void)Feed(analyzer, s_mono, 2048);
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, nullptr, 6) == maud_success, "bands read");
    settled = power[5];
    CHECK(first > 0.0f && first < 0.9f * settled, "an attack rises over time");
    // The sine runs to 3,072; from 5,120 the window holds silence alone.
    (void)Feed(analyzer, s_mono + 2048, 5120 - 2048);
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, nullptr, 6) == maud_success, "bands read");
    float before = power[5];
    (void)Feed(analyzer, s_mono + 5120, 1024);
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, nullptr, 6) == maud_success, "bands read");
    double kept = exp(-1024.0 / RATE / 0.3);
    CHECK(before > 0.0f && fabs((double)(power[5] / before) - kept) < 1e-5,
          "the release falls by its time");
    maudDestroySpectrumAnalyzer(analyzer);
}

// A tone at 2^64 in four channels, 2^129 of power, reads FLT_MAX at its
// frequency and in its band, and a finite level in dB.
static void TestHuge(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.layout = maud_layoutQuad;
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    static float quad[4096 * 4];
    Sine(quad, 4096, 4, 1000.0, 0x1p64);
    (void)Feed(analyzer, quad, 4096);
    float power[6];
    float db[6];
    float bins[1025];
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, power, db, 6) == maud_success &&
              maudSpectrumAnalyzer_GetBins(analyzer, bins, 1025) == maud_success,
          "bands and bins read");
    float peak = 0.0f;
    for (int k = 0; k < 1025; ++k)
    {
        peak = bins[k] > peak ? bins[k] : peak;
    }
    CHECK(power[5] == FLT_MAX && peak == FLT_MAX, "powers past the float range read FLT_MAX");
    CHECK(isfinite(db[5]) && fabsf(db[5] - 388.33f) < 0.1f, "and a finite level in dB");
    maudDestroySpectrumAnalyzer(analyzer);
}

static void TestEdges(void)
{
    float edges[MAUD_MAX_SPECTRUM_BANDS + 1];
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLogarithmic, 4, 100.0f, 1600.0f, edges) ==
                  maud_success &&
              edges[0] == 100.0f && fabsf(edges[1] - 200.0f) < 1e-3f &&
              fabsf(edges[2] - 400.0f) < 1e-3f && fabsf(edges[3] - 800.0f) < 1e-3f &&
              edges[4] == 1600.0f,
          "octave edges");
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLinear, 4, 0.0f, 24000.0f, edges) ==
                  maud_success &&
              edges[0] == 0.0f && edges[1] == 6000.0f && edges[2] == 12000.0f &&
              edges[3] == 18000.0f && edges[4] == 24000.0f,
          "linear edges");
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLogarithmic, MAUD_MAX_SPECTRUM_BANDS, 20.0f,
                                   20000.0f, edges) == maud_success,
          "the most bands");
    float kept[2] = {7.0f, 7.0f};
    bool refused =
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 0, 0.0f, 1.0f, kept) ==
            maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, MAUD_MAX_SPECTRUM_BANDS + 1, 0.0f, 1.0f,
                                 kept) == maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 1, -1.0f, 1.0f, kept) ==
            maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 1, 2.0f, 2.0f, kept) ==
            maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 1, 0.0f, NAN, kept) == maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 1, 0.0f, INFINITY, kept) ==
            maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLogarithmic, 1, 0.0f, 1.0f, kept) ==
            maud_errorInvalid &&
        maudGetSpectrumBandEdges(2, 1, 1.0f, 2.0f, kept) == maud_errorInvalid &&
        maudGetSpectrumBandEdges(maud_bandSpacingLinear, 1, 1.0f, 2.0f, nullptr) ==
            maud_errorInvalid;
    CHECK(refused && kept[0] == 7.0f && kept[1] == 7.0f,
          "spacings refused, the edges left as they were");
    // Edges a float cannot hold apart.
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLinear, 64, 1000.0f, 1000.001f, edges) ==
              maud_errorInvalid,
          "edges too close for a float refused");
}

// Each field out of range, alone.
static void TestDefRefusals(void)
{
    struct
    {
        const char* what;
        maudSpectrumAnalyzerDef def;
    } cases[24];
    int n = 0;
    maudSpectrumAnalyzerDef base = maudDefaultSpectrumAnalyzerDef();
#define ADD(label, change)                                                                         \
    do                                                                                             \
    {                                                                                              \
        cases[n].what = (label);                                                                   \
        cases[n].def = base;                                                                       \
        maudSpectrumAnalyzerDef* d = &cases[n].def;                                                \
        change;                                                                                    \
        n++;                                                                                       \
    } while (0)
    ADD("a rate under 8,000", d->sampleRate = 7999);
    ADD("a rate over 384,000", d->sampleRate = 384001);
    ADD("no layout", d->layout = maud_layoutNone);
    ADD("a size not a power of two", d->fftSize = 1000);
    ADD("a size under 64", d->fftSize = 32);
    ADD("a size over the limit", d->fftSize = MAUD_MAX_SPECTRUM_SIZE * 2);
    ADD("a hop of 0", d->hop = 0);
    ADD("a hop over the size", d->hop = d->fftSize + 1);
    ADD("no bands", d->bandCount = 0);
    ADD("bands over the limit", d->bandCount = MAUD_MAX_SPECTRUM_BANDS + 1);
    ADD("an edge below 0", d->bandEdges[0] = -1.0f);
    ADD("edges not rising", d->bandEdges[3] = d->bandEdges[2]);
    ADD("an edge past half the rate", d->bandEdges[10] = 24001.0f);
    ADD("an edge not a number", d->bandEdges[4] = NAN);
    ADD("a negative attack", d->attack = -0.1f);
    ADD("an attack over 10 s", d->attack = 10.5f);
    ADD("a release not a number", d->release = NAN);
    ADD("an infinite release", d->release = INFINITY);
    ADD("no allocator function", d->allocator.alloc = Counted);
    bool all = true;
    for (int i = 0; i < n; ++i)
    {
        maudSpectrumAnalyzer* analyzer = (maudSpectrumAnalyzer*)&cases[i];
        bool refused = maudCreateSpectrumAnalyzer(&cases[i].def, &analyzer) == maud_errorInvalid &&
                       analyzer == nullptr;
        if (!refused)
        {
            printf("not refused: %s\n", cases[i].what);
        }
        all = all && refused;
    }
    CHECK(all, "every field out of range refused, nothing made");
    maudSpectrumAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSpectrumAnalyzer(nullptr, &analyzer) == maud_errorInvalid &&
              maudCreateSpectrumAnalyzer(&base, nullptr) == maud_errorInvalid,
          "NULL pointers refused");
#undef ADD
}

// The calls' refusals, and no allocation from creation on.
static void TestCalls(void)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.allocator.alloc = Counted;
    def.allocator.free = Release;
    maudSpectrumAnalyzer* analyzer = Make(&def);
    if (analyzer == nullptr)
    {
        return;
    }
    int made = s_allocations;
    float out[1025] = {0};
    uint32_t hops = 9;
    bool refused =
        maudSpectrumAnalyzer_Analyze(nullptr, s_mono, 1, &hops) == maud_errorInvalid && hops == 0 &&
        maudSpectrumAnalyzer_Analyze(analyzer, nullptr, 1, nullptr) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBands(nullptr, out, nullptr, 1) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBands(analyzer, out, nullptr, 0) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBands(analyzer, out, nullptr, 11) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBins(nullptr, out, 1) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBins(analyzer, nullptr, 1) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBins(analyzer, out, 0) == maud_errorInvalid &&
        maudSpectrumAnalyzer_GetBins(analyzer, out, 1026) == maud_errorInvalid &&
        maudSpectrumAnalyzer_Reset(nullptr) == maud_errorInvalid;
    CHECK(refused, "calls refused");
    CHECK(maudSpectrumAnalyzer_Analyze(analyzer, nullptr, 0, &hops) == maud_success && hops == 0,
          "no frames, no hops");
    Sine(s_mono, FRAMES, 1, 440.0, 0.5);
    (void)Feed(analyzer, s_mono, FRAMES);
    CHECK(maudSpectrumAnalyzer_GetBands(analyzer, out, out, 10) == maud_success &&
              maudSpectrumAnalyzer_GetBins(analyzer, out, 1025) == maud_success &&
              maudSpectrumAnalyzer_Reset(analyzer) == maud_success,
          "every call");
    CHECK(s_allocations == made, "no allocation after creation");
    maudDestroySpectrumAnalyzer(analyzer);
    maudDestroySpectrumAnalyzer(nullptr);
}

int main(void)
{
    TestSine();
    TestStereo();
    TestTiling();
    TestCuts();
    TestSmoothing();
    TestHuge();
    TestEdges();
    TestDefRefusals();
    TestCalls();
    return s_failures == 0 ? 0 : 1;
}
