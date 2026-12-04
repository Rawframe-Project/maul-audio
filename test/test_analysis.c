// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The signal analyzer and the analyses it saves: loudness as BS.1770-4
// and EBU Tech 3341 and 3342 measure it (a 1 kHz sine at -23 dBFS reads
// -23 LUFS, silence is gated out, a 10 LU step gives a 10 LU range, the
// low-frequency channel counts for nothing and a side speaker for 1.41);
// the true peak of a sine sampled off its crests; onsets, the tempo and
// the beats of click tracks at two rates; the same bytes however the
// frames are cut and after a reset; a fixed signal's bytes against the
// stored ones (MAUD_WRITE_GOLDEN set rewrites them); saving's size
// query; loading's checks; refusals; and no allocation after creation.

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
// fopen reads and writes the stored bytes; the C runtime's warning that
// it is unsafe does not apply to a test.
#define _CRT_SECURE_NO_WARNINGS

#include "test_harness.h"

#include "maul-audio/analysis.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI    3.14159265358979323846
#define BLOCK 4800u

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

// A signal, made a frame at a time.
typedef struct Signal
{
    uint32_t rate;
    uint32_t channels;
    // The sine's frequency and each channel's amplitude, which changes to
    // later after laterFrom frames.
    double hertz;
    double phase;
    double amplitude[6];
    double later[6];
    uint32_t laterFrom;
    // Clicks every clickEvery frames from clickFirst, over noise.
    uint32_t clickEvery;
    uint32_t clickFirst;
    float noise;
    uint32_t seed;
} Signal;

static float Noise(Signal* s)
{
    s->seed = s->seed * 1664525u + 1013904223u;
    return (float)(int32_t)s->seed / 2147483648.0f;
}

static void Make(Signal* s, uint32_t start, uint32_t frames, float* out)
{
    for (uint32_t i = 0; i < frames; ++i)
    {
        uint32_t n = start + i;
        double x = s->hertz > 0.0 ? sin(2.0 * PI * s->hertz * n / s->rate + s->phase) : 0.0;
        float click = 0.0f;
        if (s->clickEvery > 0 && n >= s->clickFirst)
        {
            uint32_t into = (n - s->clickFirst) % s->clickEvery;
            if (into < s->rate / 100u)
            {
                float decay = 1.0f - (float)into / (float)(s->rate / 100u);
                click = 0.5f * decay * Noise(s);
            }
        }
        float background = s->noise * Noise(s);
        for (uint32_t c = 0; c < s->channels; ++c)
        {
            double a = n >= s->laterFrom ? s->later[c] : s->amplitude[c];
            out[(size_t)i * s->channels + c] = (float)(a * x) + click + background;
        }
    }
}

static float s_block[BLOCK * 6u];

// Feeds frames of the signal in blocks, or in cuts of 1 to 7,000 frames
// when cut.
static bool FeedSignal(maudSignalAnalyzer* analyzer, Signal* s, uint32_t frames, bool cut)
{
    uint32_t seed = 9;
    bool ok = true;
    for (uint32_t done = 0; done < frames && ok;)
    {
        uint32_t run = BLOCK;
        if (cut)
        {
            seed = seed * 1664525u + 1013904223u;
            run = 1u + (seed >> 8) % BLOCK;
        }
        run = run < frames - done ? run : frames - done;
        Make(s, done, run, s_block);
        ok = maudSignalAnalyzer_Feed(analyzer, s_block, run) == maud_success;
        done += run;
    }
    return ok;
}

static uint8_t* SaveBytes(maudSignalAnalyzer* analyzer, size_t* sizeOut)
{
    size_t size = 0;
    CHECK(maudSignalAnalyzer_Save(analyzer, nullptr, 0, &size) == maud_errorCapacity && size > 0,
          "the size asked for");
    uint8_t* bytes = malloc(size);
    CHECK(bytes != nullptr &&
              maudSignalAnalyzer_Save(analyzer, bytes, size, sizeOut) == maud_success &&
              *sizeOut == size,
          "saved");
    return bytes;
}

static maudSignalAnalysis* LoadBytes(const uint8_t* bytes, size_t size)
{
    maudSignalAnalysisDef def = maudDefaultSignalAnalysisDef();
    def.bytes = bytes;
    def.byteCount = size;
    maudSignalAnalysis* analysis = nullptr;
    CHECK(maudLoadSignalAnalysis(&def, &analysis) == maud_success && analysis != nullptr, "loaded");
    return analysis;
}

// Analyzes frames of a signal and loads the result.
static maudSignalAnalysis* Analyze(const maudSignalAnalyzerDef* def, Signal* s, uint32_t frames)
{
    maudSignalAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSignalAnalyzer(def, &analyzer) == maud_success, "an analyzer");
    if (analyzer == nullptr)
    {
        return nullptr;
    }
    CHECK(FeedSignal(analyzer, s, frames, false), "fed");
    size_t size = 0;
    uint8_t* bytes = SaveBytes(analyzer, &size);
    maudDestroySignalAnalyzer(analyzer);
    maudSignalAnalysis* analysis = bytes != nullptr ? LoadBytes(bytes, size) : nullptr;
    free(bytes);
    return analysis;
}

static maudSignalAnalysisInfo Info(const maudSignalAnalysis* analysis)
{
    maudSignalAnalysisInfo info = {0};
    CHECK(maudSignalAnalysis_GetInfo(analysis, &info) == maud_success, "info read");
    return info;
}

static Signal Sine(uint32_t rate, uint32_t channels, double hertz, double amplitude)
{
    Signal s = {
        .rate = rate, .channels = channels, .hertz = hertz, .laterFrom = UINT32_MAX, .seed = 3};
    for (uint32_t c = 0; c < channels; ++c)
    {
        s.amplitude[c] = amplitude;
        s.later[c] = amplitude;
    }
    return s;
}

// EBU Tech 3341's first case: a stereo 1 kHz sine at -23 dBFS reads
// -23 LUFS, integrated and on both curves once their windows fill.
static void TestLoudness(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    Signal s = Sine(48000, 2, 1000.0, pow(10.0, -23.0 / 20.0));
    maudSignalAnalysis* analysis = Analyze(&def, &s, 48000u * 20u);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    printf("sine at -23 dBFS: %.3f LUFS, range %.3f LU, peaks %.3f and %.3f\n",
           (double)info.integratedLoudness, (double)info.loudnessRange, (double)info.samplePeak,
           (double)info.truePeak);
    CHECK(info.sampleRate == 48000 && info.channelCount == 2 && info.frameCount == 960000 &&
              info.curvePointCount == 200,
          "the signal's shape");
    CHECK(fabsf(info.integratedLoudness + 23.0f) < 0.1f, "integrated -23 LUFS");
    CHECK(info.loudnessRange < 0.1f, "a steady sine has no range");
    CHECK(fabsf(info.samplePeak + 23.0f) < 0.01f && fabsf(info.truePeak + 23.0f) < 0.05f,
          "its peaks at -23");
    float points[200];
    CHECK(maudSignalAnalysis_GetLoudnessCurve(analysis, maud_loudnessMomentary, 0, 200, points) ==
              maud_success,
          "the momentary curve");
    CHECK(fabsf(points[3] + 23.0f) < 0.1f && fabsf(points[199] + 23.0f) < 0.1f &&
              points[0] < -28.0f,
          "momentary -23 once 400 ms have passed, lower before");
    CHECK(maudSignalAnalysis_GetLoudnessCurve(analysis, maud_loudnessShortTerm, 29, 171, points) ==
                  maud_success &&
              fabsf(points[0] + 23.0f) < 0.1f && fabsf(points[170] + 23.0f) < 0.1f,
          "short-term -23 once 3 s have passed");
    maudDestroySignalAnalysis(analysis);
}

// Ten seconds at -20 LUFS and ten of silence: the silence is gated out.
static void TestGate(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    Signal s = Sine(48000, 2, 1000.0, pow(10.0, -20.0 / 20.0));
    s.laterFrom = 480000;
    s.later[0] = 0.0;
    s.later[1] = 0.0;
    maudSignalAnalysis* analysis = Analyze(&def, &s, 960000);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    CHECK(fabsf(info.integratedLoudness + 20.0f) < 0.1f, "silence gated out");
    float last;
    CHECK(maudSignalAnalysis_GetLoudnessCurve(analysis, maud_loudnessMomentary, 199, 1, &last) ==
                  maud_success &&
              last == MAUD_ANALYSIS_SILENT_DB,
          "silence reads the silent level");
    maudDestroySignalAnalysis(analysis);
}

// EBU Tech 3342's first case: twenty seconds at -20 LUFS, then twenty at
// -30, a range of 10 LU.
static void TestRange(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.maxFrames = 48000u * 40u;
    Signal s = Sine(48000, 2, 1000.0, pow(10.0, -20.0 / 20.0));
    s.laterFrom = 960000;
    s.later[0] = pow(10.0, -30.0 / 20.0);
    s.later[1] = s.later[0];
    maudSignalAnalysis* analysis = Analyze(&def, &s, 48000u * 40u);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    printf("a 10 LU step: range %.3f LU\n", (double)info.loudnessRange);
    CHECK(fabsf(info.loudnessRange - 10.0f) < 1.0f, "a range of 10 LU");
    maudDestroySignalAnalysis(analysis);
}

// In 5.1, a sine in the low-frequency channel counts for nothing, and in
// a side speaker for 1.41 of a front one.
static void TestWeights(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.layout = maud_layout5Point1;
    float level[3];
    uint32_t channels[3] = {3, 0, 4};
    for (int i = 0; i < 3; ++i)
    {
        Signal s = Sine(48000, 6, 1000.0, 0.0);
        s.amplitude[channels[i]] = 0.1;
        s.later[channels[i]] = 0.1;
        maudSignalAnalysis* analysis = Analyze(&def, &s, 96000);
        level[i] = analysis != nullptr ? Info(analysis).integratedLoudness : 0.0f;
        maudDestroySignalAnalysis(analysis);
    }
    CHECK(level[0] == MAUD_ANALYSIS_SILENT_DB, "the low-frequency channel counts for nothing");
    CHECK(fabsf(level[2] - level[1] - 1.4922f) < 0.02f, "a side speaker counts for 1.41");
}

// A sine at a quarter of the rate sampled 45 degrees off its crests: the
// samples reach -3.01 dB, the signal between them 0 dB.
static void TestTruePeak(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.layout = maud_layoutMono;
    Signal s = Sine(48000, 1, 12000.0, 1.0);
    s.phase = PI / 4.0;
    maudSignalAnalysis* analysis = Analyze(&def, &s, 48000);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    printf("quarter-rate sine: sample peak %.3f, true peak %.3f\n", (double)info.samplePeak,
           (double)info.truePeak);
    CHECK(fabsf(info.samplePeak + 3.0103f) < 0.01f, "the samples reach -3.01 dB");
    CHECK(fabsf(info.truePeak) < 0.2f, "the true peak 0 dBTP");
    maudDestroySignalAnalysis(analysis);
}

// Clicks every period frames from the first over quiet noise: an onset
// where the noise starts and one within 10 ms of every click, the tempo
// within a beat a minute, and the beats on the clicks.
static void Rhythm(uint32_t rate, maudChannelLayout layout, uint32_t channels, double tempo)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.sampleRate = rate;
    def.layout = layout;
    uint32_t period = (uint32_t)(60.0 * rate / tempo + 0.5);
    Signal s = Sine(rate, channels, 0.0, 0.0);
    s.clickEvery = period;
    s.clickFirst = rate / 4u;
    s.noise = 0.001f;
    uint32_t frames = rate * 20u;
    maudSignalAnalysis* analysis = Analyze(&def, &s, frames);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    uint32_t clicks = (frames - s.clickFirst + period - 1u) / period;
    printf("clicks at %.0f a minute, %u Hz: %u onsets of %u clicks, tempo %.2f (%.2f sure), "
           "%u beats\n",
           tempo, rate, info.onsetCount, clicks, (double)info.tempo, (double)info.tempoConfidence,
           info.beatCount);
    CHECK(info.onsetCount == clicks + 1u, "an onset at the start and one a click");
    CHECK(fabs((double)info.tempo - tempo) < 1.0 && info.tempoConfidence > 0.3f, "the tempo");
    static maudOnset onsets[64];
    static uint32_t beats[64];
    double worst = 0.0;
    double mean = 0.0;
    if (info.onsetCount > 1 && info.onsetCount <= 64 &&
        maudSignalAnalysis_GetOnsets(analysis, 0, info.onsetCount, onsets) == maud_success)
    {
        printf("the first onset at frame %u\n", onsets[0].frame);
        CHECK(onsets[0].frame < rate / 20u, "the noise's start an onset");
        for (uint32_t i = 1; i < info.onsetCount; ++i)
        {
            int64_t click =
                (int64_t)s.clickFirst +
                ((int64_t)onsets[i].frame - s.clickFirst + period / 2) / period * period;
            double off = (double)((int64_t)onsets[i].frame - click) / rate;
            mean += off / (info.onsetCount - 1u);
            worst = fabs(off) > worst ? fabs(off) : worst;
        }
    }
    printf("onsets off their clicks: mean %.1f ms, worst %.1f ms\n", 1000.0 * mean, 1000.0 * worst);
    CHECK(worst < 0.01, "onsets within 10 ms of their clicks");
    worst = 0.0;
    CHECK(info.beatCount >= clicks - 4u && info.beatCount <= clicks &&
              maudSignalAnalysis_GetBeats(analysis, 0, info.beatCount, beats) == maud_success,
          "a beat a click, but for the ends");
    for (uint32_t i = 0; i < info.beatCount && i < 64; ++i)
    {
        int64_t click = (int64_t)s.clickFirst +
                        ((int64_t)beats[i] - s.clickFirst + period / 2) / period * period;
        double off = fabs((double)((int64_t)beats[i] - click) / rate);
        worst = off > worst ? off : worst;
    }
    printf("beats off their clicks: worst %.1f ms\n", 1000.0 * worst);
    CHECK(worst < 0.03, "beats within 30 ms of the clicks");
    maudDestroySignalAnalysis(analysis);
}

static void TestRhythm(void)
{
    Rhythm(48000, maud_layoutStereo, 2, 120.0);
    Rhythm(44100, maud_layoutMono, 1, 100.0);
}

static Signal Busy(void)
{
    Signal s = Sine(48000, 2, 220.0, 0.2);
    s.later[0] = 0.05;
    s.later[1] = 0.1;
    s.laterFrom = 150000;
    s.clickEvery = 22050;
    s.clickFirst = 3000;
    s.noise = 0.003f;
    return s;
}

// The same bytes whole, in cuts, and after a reset.
static void TestCuts(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.maxFrames = 300000;
    maudSignalAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSignalAnalyzer(&def, &analyzer) == maud_success, "an analyzer");
    if (analyzer == nullptr)
    {
        return;
    }
    Signal s = Busy();
    CHECK(FeedSignal(analyzer, &s, 300000, false), "fed whole");
    size_t wholeSize = 0;
    uint8_t* whole = SaveBytes(analyzer, &wholeSize);
    CHECK(maudSignalAnalyzer_Reset(analyzer) == maud_success, "reset");
    s = Busy();
    CHECK(FeedSignal(analyzer, &s, 300000, true), "fed in cuts");
    size_t cutSize = 0;
    uint8_t* cut = SaveBytes(analyzer, &cutSize);
    CHECK(whole != nullptr && cut != nullptr && wholeSize == cutSize &&
              memcmp(whole, cut, wholeSize) == 0,
          "the same bytes however cut, and after a reset");
    size_t again = 0;
    uint8_t* twice = SaveBytes(analyzer, &again);
    CHECK(twice != nullptr && again == cutSize && memcmp(twice, cut, cutSize) == 0,
          "saving twice gives the same bytes");
    free(whole);
    free(cut);
    free(twice);
    maudDestroySignalAnalyzer(analyzer);
}

// A fixed signal made of integers and float products alone, so that its
// samples are the same everywhere, gives the stored bytes.
static void TestGolden(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.maxFrames = 300000;
    maudSignalAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSignalAnalyzer(&def, &analyzer) == maud_success, "an analyzer");
    if (analyzer == nullptr)
    {
        return;
    }
    Signal s = Sine(48000, 2, 0.0, 0.0);
    s.clickEvery = 21000;
    s.clickFirst = 1000;
    s.noise = 0.01f;
    CHECK(FeedSignal(analyzer, &s, 300000, false), "fed");
    size_t size = 0;
    uint8_t* bytes = SaveBytes(analyzer, &size);
    maudDestroySignalAnalyzer(analyzer);
    if (bytes == nullptr)
    {
        return;
    }
    uint64_t hash = 1469598103934665603u;
    for (size_t i = 0; i < size; ++i)
    {
        hash = (hash ^ bytes[i]) * 1099511628211u;
    }
    printf("golden: %zu bytes, hash %016llx\n", size, (unsigned long long)hash);
    CHECK(hash == 0x420cb9d9500f24f9u, "the stored analysis's hash");
#ifndef __EMSCRIPTEN__
    const char* path = MAUD_DATA_DIR "/analysis/clicks.maudanalysis";
    if (getenv("MAUD_WRITE_GOLDEN") != nullptr)
    {
        FILE* out = fopen(path, "wb");
        CHECK(out != nullptr && fwrite(bytes, 1, size, out) == size && fclose(out) == 0,
              "the golden file written");
    }
    FILE* in = fopen(path, "rb");
    uint8_t* golden = malloc(size + 1);
    size_t read = in != nullptr && golden != nullptr ? fread(golden, 1, size + 1, in) : 0;
    if (in != nullptr)
    {
        fclose(in);
    }
    CHECK(read == size && memcmp(golden, bytes, size) == 0, "the stored analysis, byte for byte");
    free(golden);
#endif
    free(bytes);
}

static uint32_t Crc32(const uint8_t* bytes, size_t count)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < count; ++i)
    {
        crc ^= bytes[i];
        for (int k = 0; k < 8; ++k)
        {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static void Seal(uint8_t* bytes, size_t size)
{
    uint32_t crc = Crc32(bytes + 16, size - 16);
    for (int k = 0; k < 4; ++k)
    {
        bytes[12 + k] = (uint8_t)(crc >> (8 * k));
    }
}

static maudResult LoadCopy(const uint8_t* bytes, size_t size)
{
    maudSignalAnalysisDef def = maudDefaultSignalAnalysisDef();
    def.bytes = bytes;
    def.byteCount = size;
    maudSignalAnalysis* analysis = (maudSignalAnalysis*)&def;
    maudResult result = maudLoadSignalAnalysis(&def, &analysis);
    CHECK((result == maud_success) == (analysis != nullptr), "made only on success");
    maudDestroySignalAnalysis(analysis);
    return result;
}

// Loading refuses what is not a whole, consistent analysis.
static void TestLoad(void)
{
    maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();
    def.maxFrames = 300000;
    maudSignalAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSignalAnalyzer(&def, &analyzer) == maud_success, "an analyzer");
    if (analyzer == nullptr)
    {
        return;
    }
    Signal s = Busy();
    CHECK(FeedSignal(analyzer, &s, 300000, false), "fed");
    size_t size = 0;
    uint8_t* bytes = SaveBytes(analyzer, &size);
    maudDestroySignalAnalyzer(analyzer);
    if (bytes == nullptr)
    {
        return;
    }
    uint8_t* copy = malloc(size);
    CHECK(LoadCopy(bytes, size) == maud_success, "the saved bytes load");
    // The head field starts at 16: its tag, its length, then from 24 the
    // rate, the channels, the frames, the points, the onsets and the beats,
    // and from 48 the integrated loudness. Each case sets one or two bytes.
    struct
    {
        const char* what;
        size_t at;
        uint8_t value;
        size_t at2;
        uint8_t value2;
        bool seal;
        maudResult expected;
    } cases[] = {
        {"a flipped byte", 40, 0x5A, 40, 0x5A, false, maud_errorFormat},
        {"another magic", 0, 'X', 0, 'X', true, maud_errorFormat},
        {"another version", 8, 2, 8, 2, true, maud_errorVersion},
        {"an unknown tag", 16, 'x', 16, 'x', true, maud_errorVersion},
        {"a rate past the limit", 27, 0x7F, 27, 0x7F, true, maud_errorFormat},
        {"a channel count of 0", 28, 0, 28, 0, true, maud_errorFormat},
        {"another frame count", 34, 0x01, 34, 0x01, true, maud_errorFormat},
        {"a curve count off", 36, 0x01, 36, 0x01, true, maud_errorFormat},
        {"a loudness not a number", 50, 0xC0, 51, 0x7F, true, maud_errorFormat},
    };
    bool all = true;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
    {
        memcpy(copy, bytes, size);
        copy[cases[i].at] = cases[i].value;
        copy[cases[i].at2] = cases[i].value2;
        if (cases[i].seal)
        {
            Seal(copy, size);
        }
        maudResult result = LoadCopy(copy, size);
        if (result != cases[i].expected)
        {
            printf("%s: %d\n", cases[i].what, (int)result);
            all = false;
        }
    }
    CHECK(all, "each fault refused as what it is");
    CHECK(LoadCopy(bytes, size - 8) == maud_errorFormat && LoadCopy(bytes, 12) == maud_errorFormat,
          "cut short");
    // The beats, the last field: a beat moved before the one ahead of it.
    memcpy(copy, bytes, size);
    memcpy(copy + size - 4, copy + size - 8, 4);
    Seal(copy, size);
    CHECK(LoadCopy(copy, size) == maud_errorFormat, "beats that do not rise");
    maudSignalAnalysisDef loadDef = maudDefaultSignalAnalysisDef();
    maudSignalAnalysis* analysis = nullptr;
    CHECK(maudLoadSignalAnalysis(&loadDef, &analysis) == maud_errorInvalid &&
              maudLoadSignalAnalysis(nullptr, &analysis) == maud_errorInvalid,
          "no bytes refused");
    free(copy);
    free(bytes);
}

static void TestRefusals(void)
{
    maudSignalAnalyzerDef base = maudDefaultSignalAnalyzerDef();
    struct
    {
        const char* what;
        maudSignalAnalyzerDef def;
    } cases[16];
    int n = 0;
#define ADD(label, change)                                                                         \
    do                                                                                             \
    {                                                                                              \
        cases[n].what = (label);                                                                   \
        cases[n].def = base;                                                                       \
        maudSignalAnalyzerDef* d = &cases[n].def;                                                  \
        change;                                                                                    \
        n++;                                                                                       \
    } while (0)
    ADD("a rate under 8,000", d->sampleRate = 7999);
    ADD("a rate over 384,000", d->sampleRate = 384001);
    ADD("no layout", d->layout = maud_layoutNone);
    ADD("no frames", d->maxFrames = 0);
    ADD("frames past the limit", d->maxFrames = MAUD_MAX_ANALYSIS_FRAMES + 1u);
    ADD("a negative threshold", d->onsetThreshold = -1.0f);
    ADD("a threshold not a number", d->onsetThreshold = NAN);
    ADD("a tempo under 30", d->lowestTempo = 29.0f);
    ADD("a tempo over 300", d->highestTempo = 301.0f);
    ADD("tempos the wrong way", (d->lowestTempo = 150.0f, d->highestTempo = 100.0f));
    ADD("half an allocator", d->allocator.alloc = Counted);
#undef ADD
    bool all = true;
    for (int i = 0; i < n; ++i)
    {
        maudSignalAnalyzer* analyzer = (maudSignalAnalyzer*)&cases[i];
        bool refused = maudCreateSignalAnalyzer(&cases[i].def, &analyzer) == maud_errorInvalid &&
                       analyzer == nullptr;
        if (!refused)
        {
            printf("not refused: %s\n", cases[i].what);
        }
        all = all && refused;
    }
    CHECK(all, "every field out of range refused, nothing made");

    base.maxFrames = 1000;
    base.allocator.alloc = Counted;
    base.allocator.free = Release;
    maudSignalAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSignalAnalyzer(&base, &analyzer) == maud_success, "a small analyzer");
    if (analyzer == nullptr)
    {
        return;
    }
    int made = s_allocations;
    static float frames[2002];
    memset(frames, 0, sizeof frames);
    CHECK(maudSignalAnalyzer_Feed(analyzer, frames, 1001) == maud_errorCapacity &&
              maudSignalAnalyzer_Feed(analyzer, frames, 1000) == maud_success &&
              maudSignalAnalyzer_Feed(analyzer, frames, 1) == maud_errorCapacity &&
              maudSignalAnalyzer_Feed(analyzer, nullptr, 0) == maud_success,
          "frames past maxFrames refused, none taken");
    CHECK(maudSignalAnalyzer_Feed(nullptr, frames, 1) == maud_errorInvalid &&
              maudSignalAnalyzer_Feed(analyzer, nullptr, 1) == maud_errorInvalid &&
              maudSignalAnalyzer_Reset(nullptr) == maud_errorInvalid,
          "calls refused");
    uint8_t small[16];
    size_t size = 0;
    CHECK(maudSignalAnalyzer_Save(nullptr, small, 16, &size) == maud_errorInvalid &&
              maudSignalAnalyzer_Save(analyzer, small, 16, nullptr) == maud_errorInvalid &&
              maudSignalAnalyzer_Save(analyzer, small, 16, &size) == maud_errorCapacity &&
              size > 16,
          "saving refused");
    uint8_t* bytes = malloc(size);
    size_t written = 0;
    CHECK(bytes != nullptr &&
              maudSignalAnalyzer_Save(analyzer, bytes, size, &written) == maud_success,
          "saved");
    CHECK(s_allocations == made, "no allocation after creation");
    maudDestroySignalAnalyzer(analyzer);
    maudSignalAnalysis* analysis = bytes != nullptr ? LoadBytes(bytes, written) : nullptr;
    free(bytes);
    if (analysis == nullptr)
    {
        return;
    }
    maudSignalAnalysisInfo info = Info(analysis);
    CHECK(info.frameCount == 1000 && info.curvePointCount == 0 && info.onsetCount == 0 &&
              info.beatCount == 0 && info.tempo == 0.0f &&
              info.integratedLoudness == MAUD_ANALYSIS_SILENT_DB &&
              info.truePeak == MAUD_ANALYSIS_SILENT_DB,
          "silence too short for anything");
    float point = 0.0f;
    maudOnset onset;
    uint32_t beat;
    CHECK(maudSignalAnalysis_GetInfo(nullptr, &info) == maud_errorInvalid &&
              maudSignalAnalysis_GetInfo(analysis, nullptr) == maud_errorInvalid &&
              maudSignalAnalysis_GetLoudnessCurve(analysis, maud_loudnessMomentary, 0, 1, &point) ==
                  maud_errorInvalid &&
              maudSignalAnalysis_GetLoudnessCurve(analysis, 2, 0, 0, &point) == maud_errorInvalid &&
              maudSignalAnalysis_GetOnsets(analysis, 0, 1, &onset) == maud_errorInvalid &&
              maudSignalAnalysis_GetBeats(analysis, 0, 1, &beat) == maud_errorInvalid,
          "reads past the ends refused");
    maudDestroySignalAnalysis(analysis);
    maudDestroySignalAnalysis(nullptr);
    maudDestroySignalAnalyzer(nullptr);
}

int main(void)
{
    TestLoudness();
    TestGate();
    TestRange();
    TestWeights();
    TestTruePeak();
    TestRhythm();
    TestCuts();
    TestGolden();
    TestLoad();
    TestRefusals();
    return s_failures == 0 ? 0 : 1;
}
