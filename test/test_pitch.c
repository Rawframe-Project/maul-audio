// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The pitch shifter: sines moved to their shifted frequency at their
// level, up and down by up to two octaves, and six channels of six sines
// at 44.1 kHz in a short window each moved alone; 0 semitones giving the
// frames
// back after the latency; a click coming out at the latency; channels
// keeping their relations; frames independent of how they are cut; a
// shift moving across a call; a harmonic tone's spectrum near the same
// tone made at the shifted pitch; refusals; and no allocation after
// creation.

#include "test_harness.h"

#include "maul-audio/pitch.h"
#include "maul-audio/spectrum.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RATE   48000u
#define WINDOW 2048u
#define FRAMES (RATE * 3u)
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

static float s_in[FRAMES * 2u];
static float s_out[FRAMES * 2u];
static float s_other[FRAMES * 2u];

static uint32_t s_state = 7u;

static float Noise(void)
{
    s_state = s_state * 1664525u + 1013904223u;
    return (float)(int32_t)s_state / 2147483648.0f;
}

static maudPitchShifter* Make(maudChannelLayout layout)
{
    maudPitchShifterDef def = maudDefaultPitchShifterDef();
    def.layout = layout;
    maudPitchShifter* shifter = nullptr;
    CHECK(maudCreatePitchShifter(&def, &shifter) == maud_success && shifter != nullptr,
          "a pitch shifter");
    return shifter;
}

static void Shift(maudPitchShifter* shifter, float semitones, const float* in, float* out,
                  uint32_t frames)
{
    maudPitchShiftParams params = {.semitones = semitones};
    CHECK(maudPitchShifter_Process(shifter, &params, in, out, frames) == maud_success,
          "frames shifted");
}

static void Sine(float* out, uint32_t frames, double hertz, double amplitude)
{
    for (uint32_t i = 0; i < frames; ++i)
    {
        out[i] = (float)(amplitude * sin(2.0 * PI * hertz * i / RATE));
    }
}

// A mono signal's frequency from its upward zero crossings, placed between
// samples, over count frames.
static double Frequency(const float* x, uint32_t count)
{
    double first = -1.0;
    double last = -1.0;
    uint32_t crossings = 0;
    for (uint32_t i = 1; i < count; ++i)
    {
        if (x[i - 1] < 0.0f && x[i] >= 0.0f)
        {
            double at = (double)(i - 1) + (double)x[i - 1] / (double)(x[i - 1] - x[i]);
            first = first < 0.0 ? at : first;
            last = at;
            crossings++;
        }
    }
    return crossings > 1 ? (double)(crossings - 1) * RATE / (last - first) : 0.0;
}

static double Rms(const float* x, uint32_t count)
{
    double sum = 0.0;
    for (uint32_t i = 0; i < count; ++i)
    {
        sum += (double)x[i] * (double)x[i];
    }
    return sqrt(sum / count);
}

// How far below a signal a sine fitted at its frequency leaves the rest,
// in dB.
static double Purity(const float* x, uint32_t count, double hertz)
{
    double c = 0.0;
    double s = 0.0;
    for (uint32_t i = 0; i < count; ++i)
    {
        c += (double)x[i] * cos(2.0 * PI * hertz * i / RATE);
        s += (double)x[i] * sin(2.0 * PI * hertz * i / RATE);
    }
    c *= 2.0 / count;
    s *= 2.0 / count;
    double rest = 0.0;
    for (uint32_t i = 0; i < count; ++i)
    {
        double fit = c * cos(2.0 * PI * hertz * i / RATE) + s * sin(2.0 * PI * hertz * i / RATE);
        double e = (double)x[i] - fit;
        rest += e * e;
    }
    double signal = (c * c + s * s) / 2.0 * count;
    return 10.0 * log10(signal / (rest + 1e-30));
}

static void TestSine(double hertz, float semitones)
{
    maudPitchShifter* shifter = Make(maud_layoutMono);
    if (shifter == nullptr)
    {
        return;
    }
    Sine(s_in, FRAMES, hertz, 0.5);
    Shift(shifter, semitones, s_in, s_out, FRAMES);
    double expected = hertz * pow(2.0, (double)semitones / 12.0);
    // A second after the latency and the first hops.
    const float* steady = s_out + RATE / 2u;
    uint32_t count = 2u * RATE;
    double got = Frequency(steady, count);
    double level = 20.0 * log10(Rms(steady, count) / (0.5 / sqrt(2.0)));
    double purity = Purity(steady, count, got);
    printf("%7.1f Hz %+5.1f semitones: %8.2f Hz (expected %8.2f), level %+.2f dB, rest %.1f dB "
           "below\n",
           hertz, (double)semitones, got, expected, level, purity);
    CHECK(fabs(got / expected - 1.0) < 0.001, "the shifted frequency");
    CHECK(fabs(level) < 1.0, "the level kept");
    CHECK(purity > 30.0, "a clean sine");
    maudDestroyPitchShifter(shifter);
}

// Six channels at 44.1 kHz through a window of 1,024, a sine of its own
// in each: each sine moved, nothing of the others leaking in.
static void TestLayout(void)
{
    const uint32_t rate = 44100u;
    const uint32_t channels = 6u;
    const uint32_t frames = rate * 2u / 3u;
    maudPitchShifterDef def = maudDefaultPitchShifterDef();
    def.sampleRate = rate;
    def.layout = maud_layout5Point1;
    def.windowSize = 1024;
    maudPitchShifter* shifter = nullptr;
    CHECK(maudCreatePitchShifter(&def, &shifter) == maud_success, "a 5.1 pitch shifter");
    if (shifter == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < frames; ++i)
    {
        for (uint32_t c = 0; c < channels; ++c)
        {
            double hertz = 300.0 * (c + 1);
            s_in[(size_t)i * channels + c] = (float)(0.3 * sin(2.0 * PI * hertz * i / rate));
        }
    }
    Shift(shifter, 4.0f, s_in, s_out, frames);
    bool all = true;
    for (uint32_t c = 0; c < channels; ++c)
    {
        uint32_t count = frames - rate / 4u;
        for (uint32_t i = 0; i < count; ++i)
        {
            s_other[i] = s_out[(size_t)(i + rate / 4u) * channels + c];
        }
        // Frequency counts crossings at 48 kHz; scale to this rate.
        double got = Frequency(s_other, count) * rate / RATE;
        double expected = 300.0 * (c + 1) * pow(2.0, 4.0 / 12.0);
        double purity = Purity(s_other, count, got * RATE / rate);
        printf("5.1 channel %u: %.2f Hz (expected %.2f), rest %.1f dB below\n", c, got, expected,
               purity);
        all = all && fabs(got / expected - 1.0) < 0.001 && purity > 30.0;
    }
    CHECK(all, "each channel's sine moved alone");
    maudDestroyPitchShifter(shifter);
}

static void TestIdentity(void)
{
    maudPitchShifter* shifter = Make(maud_layoutStereo);
    if (shifter == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < RATE * 2u; ++i)
    {
        s_in[i] = 0.5f * Noise();
    }
    Shift(shifter, 0.0f, s_in, s_out, RATE);
    uint32_t latency = 0;
    CHECK(maudPitchShifter_GetLatency(shifter, &latency) == maud_success && latency == WINDOW,
          "the latency is the window");
    double worst = 0.0;
    for (uint32_t i = 0; i < RATE * 2u; ++i)
    {
        float expected = i >= latency * 2u ? s_in[i - latency * 2u] : 0.0f;
        worst = fmax(worst, fabs((double)(s_out[i] - expected)));
    }
    printf("0 semitones: frames back within %.2e\n", worst);
    CHECK(worst < 1e-5, "0 semitones gives the frames back after the latency");
    maudDestroyPitchShifter(shifter);
}

static void TestClick(void)
{
    maudPitchShifter* shifter = Make(maud_layoutMono);
    if (shifter == nullptr)
    {
        return;
    }
    memset(s_in, 0, RATE * sizeof(float));
    uint32_t at = 10000u;
    s_in[at] = 1.0f;
    Shift(shifter, 5.0f, s_in, s_out, RATE);
    uint32_t loudest = 0;
    double inside = 0.0;
    double total = 0.0;
    for (uint32_t i = 0; i < RATE; ++i)
    {
        double e = (double)s_out[i] * (double)s_out[i];
        total += e;
        bool near = i + WINDOW / 2u >= at + WINDOW && i <= at + WINDOW + WINDOW / 2u;
        inside += near ? e : 0.0;
        loudest = fabsf(s_out[i]) > fabsf(s_out[loudest]) ? i : loudest;
    }
    printf("click at %u: loudest out at %u, %.1f%% of its energy within half a window of %u\n", at,
           loudest, 100.0 * inside / total, at + WINDOW);
    CHECK(loudest + WINDOW / 8u >= at + WINDOW && loudest <= at + WINDOW + WINDOW / 8u,
          "the click out at the latency");
    CHECK(inside > 0.99 * total, "the click kept short");
    maudDestroyPitchShifter(shifter);
}

static void TestChannels(void)
{
    maudPitchShifter* shifter = Make(maud_layoutStereo);
    if (shifter == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < RATE; ++i)
    {
        float x = 0.3f * Noise() + 0.4f * (float)sin(2.0 * PI * 330.0 * i / RATE);
        s_in[2u * i] = x;
        s_in[2u * i + 1u] = -0.5f * x;
    }
    Shift(shifter, -3.0f, s_in, s_out, RATE);
    double worst = 0.0;
    double peak = 0.0;
    for (uint32_t i = 0; i < RATE; ++i)
    {
        worst = fmax(worst, fabs((double)s_out[2u * i + 1u] + 0.5 * (double)s_out[2u * i]));
        peak = fmax(peak, fabs((double)s_out[2u * i]));
    }
    printf("a channel at -0.5 times the other: off by %.2e of a peak %.2f\n", worst, peak);
    CHECK(peak > 0.1 && worst < 1e-5 * peak, "a channel's relation to the other kept");
    maudDestroyPitchShifter(shifter);

    shifter = Make(maud_layoutStereo);
    if (shifter == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < RATE; ++i)
    {
        s_in[2u * i + 1u] = s_in[2u * i];
    }
    Shift(shifter, 7.0f, s_in, s_out, RATE);
    bool same = true;
    for (uint32_t i = 0; i < RATE; ++i)
    {
        same = same && memcmp(&s_out[2u * i], &s_out[2u * i + 1u], sizeof(float)) == 0;
    }
    CHECK(same, "equal channels stay equal");
    maudDestroyPitchShifter(shifter);
}

static void TestCuts(void)
{
    maudPitchShifter* shifter = Make(maud_layoutStereo);
    if (shifter == nullptr)
    {
        return;
    }
    for (uint32_t i = 0; i < RATE * 2u; ++i)
    {
        s_in[i] = 0.5f * Noise();
    }
    Shift(shifter, 4.0f, s_in, s_out, RATE);
    CHECK(maudPitchShifter_Reset(shifter) == maud_success, "reset");
    // In place, in cuts of 1 to 700 frames.
    memcpy(s_other, s_in, RATE * 2u * sizeof(float));
    for (uint32_t done = 0, cut = 1; done < RATE; cut = cut % 700u + 37u)
    {
        uint32_t run = RATE - done < cut ? RATE - done : cut;
        Shift(shifter, 4.0f, s_other + 2u * done, s_other + 2u * done, run);
        done += run;
    }
    CHECK(memcmp(s_out, s_other, RATE * 2u * sizeof(float)) == 0,
          "the same bits whole and in cuts, in place");
    maudDestroyPitchShifter(shifter);
}

static void TestRamp(void)
{
    maudPitchShifter* shifter = Make(maud_layoutMono);
    if (shifter == nullptr)
    {
        return;
    }
    Sine(s_in, FRAMES, 440.0, 0.5);
    Shift(shifter, 0.0f, s_in, s_out, RATE);
    Shift(shifter, 12.0f, s_in + RATE, s_out + RATE, RATE);
    Shift(shifter, 12.0f, s_in + 2u * RATE, s_out + 2u * RATE, RATE);
    // The ramp's middle tenth of a second, half way to an octave, comes
    // out a latency later.
    uint32_t tenth = RATE / 10u;
    double middle = Frequency(s_out + RATE + RATE / 2u - tenth / 2u + WINDOW, tenth);
    double after = Frequency(s_out + 2u * RATE + RATE / 2u, RATE / 2u);
    printf("ramp to an octave: %.1f Hz half way (expected %.1f), %.2f Hz after\n", middle,
           440.0 * sqrt(2.0), after);
    CHECK(fabs(middle / (440.0 * sqrt(2.0)) - 1.0) < 0.03, "half way, half an octave");
    CHECK(fabs(after / 880.0 - 1.0) < 0.001, "an octave after the ramp");
    maudDestroyPitchShifter(shifter);
}

// A tone of ten harmonics falling by 1/h from fundamental hertz.
static void Harmonics(float* out, uint32_t frames, double hertz)
{
    for (uint32_t i = 0; i < frames; ++i)
    {
        double x = 0.0;
        for (uint32_t h = 1; h <= 10; ++h)
        {
            x += sin(2.0 * PI * hertz * h * i / RATE + h) / h;
        }
        out[i] = (float)(0.2 * x);
    }
}

// Thirds of an octave from 100 Hz to 10 kHz of count frames, in dB.
static void Bands(const float* x, uint32_t count, float* levels)
{
    maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();
    def.fftSize = 8192;
    def.hop = 8192;
    def.bandCount = 20;
    def.release = 10.0f;
    def.attack = 10.0f;
    CHECK(maudGetSpectrumBandEdges(maud_bandSpacingLogarithmic, 20, 100.0f, 10000.0f,
                                   def.bandEdges) == maud_success,
          "band edges");
    maudSpectrumAnalyzer* analyzer = nullptr;
    CHECK(maudCreateSpectrumAnalyzer(&def, &analyzer) == maud_success, "a spectrum analyzer");
    CHECK(maudSpectrumAnalyzer_Analyze(analyzer, x, count, nullptr) == maud_success &&
              maudSpectrumAnalyzer_GetBands(analyzer, nullptr, levels, 20) == maud_success,
          "bands read");
    maudDestroySpectrumAnalyzer(analyzer);
}

static void TestTone(float semitones)
{
    maudPitchShifter* shifter = Make(maud_layoutMono);
    if (shifter == nullptr)
    {
        return;
    }
    Harmonics(s_in, FRAMES, 220.0);
    Shift(shifter, semitones, s_in, s_out, FRAMES);
    Harmonics(s_other, FRAMES, 220.0 * pow(2.0, (double)semitones / 12.0));
    float shifted[20];
    float ideal[20];
    Bands(s_out + RATE / 2u, 2u * RATE, shifted);
    Bands(s_other + RATE / 2u, 2u * RATE, ideal);
    double sum = 0.0;
    uint32_t counted = 0;
    for (uint32_t b = 0; b < 20; ++b)
    {
        if (ideal[b] > -50.0f)
        {
            double d = (double)(shifted[b] - ideal[b]);
            sum += d * d;
            counted++;
        }
    }
    double distance = counted > 0 ? sqrt(sum / counted) : 0.0;
    printf("harmonic tone %+.0f semitones: %.2f dB from the tone made at that pitch over %u "
           "bands\n",
           (double)semitones, distance, counted);
    CHECK(counted >= 6 && distance < 1.0, "the shifted tone's spectrum near the ideal");
    maudDestroyPitchShifter(shifter);
}

static void TestDefRefusals(void)
{
    maudPitchShifterDef good = maudDefaultPitchShifterDef();
    maudPitchShifterDef bad[6];
    for (uint32_t i = 0; i < 6; ++i)
    {
        bad[i] = good;
    }
    bad[0].cookie = 0;
    bad[1].sampleRate = 7999;
    bad[2].layout = maud_layoutNone;
    bad[3].windowSize = 3000;
    bad[4].windowSize = MAUD_MIN_PITCH_WINDOW / 2u;
    bad[5].windowSize = MAUD_MAX_PITCH_WINDOW * 2u;
    bool all = true;
    for (uint32_t i = 0; i < 6; ++i)
    {
        maudPitchShifter* shifter = (maudPitchShifter*)&good;
        all = all && maudCreatePitchShifter(&bad[i], &shifter) == maud_errorInvalid &&
              shifter == nullptr;
    }
    CHECK(all, "every def out of range refused, nothing made");
    maudPitchShifter* shifter = nullptr;
    CHECK(maudCreatePitchShifter(nullptr, &shifter) == maud_errorInvalid &&
              maudCreatePitchShifter(&good, nullptr) == maud_errorInvalid,
          "NULL pointers refused");
}

static void TestCalls(void)
{
    maudPitchShifterDef def = maudDefaultPitchShifterDef();
    def.allocator.alloc = Counted;
    def.allocator.free = Release;
    maudPitchShifter* shifter = nullptr;
    CHECK(maudCreatePitchShifter(&def, &shifter) == maud_success, "a counted pitch shifter");
    if (shifter == nullptr)
    {
        return;
    }
    int made = s_allocations;
    float frames[64] = {0};
    float out[64];
    memset(out, 0x7F, sizeof(out));
    maudPitchShiftParams params = {.semitones = 0.0f};
    maudPitchShiftParams wrong[3] = {{.semitones = NAN},
                                     {.semitones = MAUD_MAX_PITCH_SEMITONES + 0.5f},
                                     {.semitones = -MAUD_MAX_PITCH_SEMITONES - 0.5f}};
    bool all = true;
    for (uint32_t i = 0; i < 3; ++i)
    {
        all = all &&
              maudPitchShifter_Process(shifter, &wrong[i], frames, out, 32) == maud_errorInvalid;
    }
    CHECK(all && out[0] != 0.0f, "a shift out of range refused, nothing written");
    CHECK(maudPitchShifter_Process(nullptr, &params, frames, out, 32) == maud_errorInvalid &&
              maudPitchShifter_Process(shifter, nullptr, frames, out, 32) == maud_errorInvalid &&
              maudPitchShifter_Process(shifter, &params, nullptr, out, 32) == maud_errorInvalid &&
              maudPitchShifter_Process(shifter, &params, frames, nullptr, 32) ==
                  maud_errorInvalid &&
              maudPitchShifter_Process(shifter, &params, nullptr, nullptr, 0) == maud_success,
          "NULL pointers refused, none needed for no frames");
    uint32_t latency = 0;
    CHECK(maudPitchShifter_GetLatency(nullptr, &latency) == maud_errorInvalid &&
              maudPitchShifter_GetLatency(shifter, nullptr) == maud_errorInvalid &&
              maudPitchShifter_Reset(nullptr) == maud_errorInvalid,
          "NULL pointers refused");
    params.semitones = MAUD_MAX_PITCH_SEMITONES;
    for (uint32_t i = 0; i < 200; ++i)
    {
        Shift(shifter, params.semitones, frames, out, 32);
    }
    CHECK(maudPitchShifter_GetLatency(shifter, &latency) == maud_success &&
              maudPitchShifter_Reset(shifter) == maud_success,
          "latency read and reset");
    CHECK(s_allocations == made, "no allocation after creation");
    maudDestroyPitchShifter(shifter);
    maudDestroyPitchShifter(nullptr);
}

int main(void)
{
    TestSine(440.0, 12.0f);
    TestSine(440.0, -12.0f);
    TestSine(440.0, 7.0f);
    TestSine(440.0, -5.0f);
    TestSine(1000.0, 24.0f);
    TestSine(1000.0, -24.0f);
    TestSine(100.0, 3.0f);
    TestLayout();
    TestIdentity();
    TestClick();
    TestChannels();
    TestCuts();
    TestRamp();
    TestTone(5.0f);
    TestTone(-7.0f);
    TestDefRefusals();
    TestCalls();
    return s_failures == 0 ? 0 : 1;
}
