// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Binaural effects. On a small crafted set with whole-sample delays: an
// impulse from a measured direction comes out as that direction's
// responses at their delays; between two directions, as their blend; a
// change of direction crossfades sample by sample, without a click,
// into exactly what an effect started there renders, the latest of
// several changes waiting for the fade under way, and a fade writes
// nothing past a call's last frame; only the direction counts, from
// subnormal positions to FLT_MAX, and with the near field a position
// counts as no nearer than 0.1 m and no farther than 10^9 m; the gain
// ramps, and a held gain scales every frame by itself exactly; one call or many give the same
// samples, and the input held in an ear's channel the same as apart; a reset forgets, a sample that
// is not finite too; a head radius at either end of its bounds is taken; with the near field, a
// source exactly at an ear renders as one just outside it. On the shipped SADIE II set: a source on
// the right reaches the right ear first and louder, and the left one the left. Bad calls write
// nothing, and processing never allocates.

// fopen reads the shipped set; the C runtime's warning that it is unsafe
// is about the Annex K alternative, which the family does not use.
#define _CRT_SECURE_NO_WARNINGS

#include "binaural_dsp.h"
#include "hrtf_core.h"
#include "near_field.h"
#include "test_harness.h"
#include "test_lengths.h"

#include "maul-audio/binaural.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// An allocator that counts its calls.
static long s_allocations;
static long s_failAfter = -1;

static void* CountedAlloc(size_t size, size_t alignment, void* context)
{
    (void)alignment;
    (void)context;
    if (s_failAfter == 0)
    {
        return nullptr;
    }
    s_failAfter -= s_failAfter > 0 ? 1 : 0;
    s_allocations += 1;
    return malloc(size);
}

static void CountedFree(void* memory, size_t size, size_t alignment, void* context)
{
    (void)size;
    (void)alignment;
    (void)context;
    free(memory);
}

// The crafted set: rings at -90 (one azimuth), 0 (four: ahead, left,
// behind, right) and 90 (one); 8 taps at 48 kHz; direction d delays the
// left ear 2 + d samples and the right 3; its ear e responds with tap
// d + e at (1 + d + 8 e) / 64.
enum
{
    DIRECTIONS = 6,
    TAPS = 8,
    // The header, then the head, name, license, rings, delays and taps,
    // each field framed in 8 bytes and padded to a multiple of 8.
    CRAFTED_BYTES = 16 + (8 + 24) + (8 + 8) + (8 + 8) + (8 + 3 * 8) + (8 + DIRECTIONS * 4) +
                    (8 + DIRECTIONS * 2 * TAPS * 2)
};

static unsigned char s_crafted[CRAFTED_BYTES];

static uint32_t Crc32(const unsigned char* bytes, size_t count)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < count; ++i)
    {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static void Put(unsigned char* at, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
    {
        at[i] = (unsigned char)(value >> (8 * i));
    }
}

static void PutFloat(unsigned char* at, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    Put(at, bits, 4);
}

static float Expected(int direction, int ear)
{
    return (float)(1 + direction + 8 * ear) / 64.0f;
}

// Frames a field of length bytes at *at, zeroes its padding to a
// multiple of 8, and moves *at past it; where its payload starts.
static unsigned char* Field(unsigned char** at, const char* tag, uint32_t length)
{
    unsigned char* payload = *at + 8;
    memcpy(*at, tag, 4);
    Put(*at + 4, length, 4);
    uint32_t padded = (length + 7u) / 8u * 8u;
    memset(payload, 0, padded);
    *at = payload + padded;
    return payload;
}

static void Craft(void)
{
    unsigned char* b = s_crafted;
    memcpy(b, "MAUDHRTF", 8);
    Put(b + 8, 3, 4);
    unsigned char* at = b + 16;
    unsigned char* head = Field(&at, "head", 24);
    Put(head, 48000, 4);
    Put(head + 4, TAPS, 4);
    Put(head + 8, 3, 4);
    Put(head + 12, DIRECTIONS, 4);
    PutFloat(head + 16, 1.0f / 2048.0f);
    PutFloat(head + 20, 1.5f);
    memcpy(Field(&at, "name", 4), "Test", 4);
    memcpy(Field(&at, "lics", 8), "License.", 8);
    float elevations[3] = {-90.0f, 0.0f, 90.0f};
    uint32_t azimuths[3] = {1, 4, 1};
    unsigned char* rings = Field(&at, "ring", 3 * 8);
    for (int ring = 0; ring < 3; ++ring)
    {
        PutFloat(rings + 8 * ring, elevations[ring]);
        Put(rings + 8 * ring + 4, azimuths[ring], 4);
    }
    unsigned char* delays = Field(&at, "dlay", DIRECTIONS * 4);
    for (int d = 0; d < DIRECTIONS; ++d)
    {
        Put(delays + 4 * d, (uint32_t)(2 + d) * 256u, 2);
        Put(delays + 4 * d + 2, 3 * 256, 2);
    }
    unsigned char* taps = Field(&at, "taps", DIRECTIONS * 2 * TAPS * 2);
    for (int d = 0; d < DIRECTIONS; ++d)
    {
        for (int ear = 0; ear < 2; ++ear)
        {
            // The tap's value over the scale, 1 / 2048: (1 + d + 8e) * 32.
            unsigned char* response = taps + 2 * TAPS * (2 * d + ear);
            Put(response + 2 * (d + ear), (uint32_t)(1 + d + 8 * ear) * 32u, 2);
        }
    }
    Put(b + 12, Crc32(b + 16, CRAFTED_BYTES - 16), 4);
}

static maudHrtf* LoadCrafted(void)
{
    Craft();
    maudHrtfDef def = maudDefaultHrtfDef();
    def.bytes = s_crafted;
    def.byteCount = CRAFTED_BYTES;
    maudHrtf* hrtf = nullptr;
    CHECK(maudLoadHrtf(&def, &hrtf) == maud_success, "the crafted set loads");
    return hrtf;
}

static maudBinaural* CreateWith(const maudHrtf* hrtf, uint32_t maxFrames, bool nearField)
{
    maudBinauralDef def = maudDefaultBinauralDef();
    def.hrtf = hrtf;
    def.maxFrames = maxFrames;
    def.enableNearField = nearField;
    def.allocator = (maudAllocator){CountedAlloc, CountedFree, nullptr};
    maudBinaural* effect = nullptr;
    CHECK(maudCreateBinaural(&def, &effect) == maud_success, "an effect");
    return effect;
}

// Without the near field, the crafted set's responses come out exactly.
static maudBinaural* Create(const maudHrtf* hrtf, uint32_t maxFrames)
{
    return CreateWith(hrtf, maxFrames, false);
}

static maudBinauralParams At(float x, float y, float z)
{
    return (maudBinauralParams){.position = {x, y, z}, .gain = 1.0f};
}

enum
{
    FRAMES = 64
};

static float s_left[4096];
static float s_right[4096];
static float s_left2[4096];
static float s_right2[4096];
static float s_in[4096];

static maudResult Process(maudBinaural* effect, maudBinauralParams params, const float* in,
                          float* left, float* right, uint32_t frames)
{
    float* out[2] = {left, right};
    return maudBinaural_Process(effect, &params, in, out, frames);
}

static void Noise(float* samples, uint32_t count, uint32_t seed)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        samples[i] = (float)(int32_t)(seed >> 8) / 8388608.0f - 1.0f;
    }
}

// An impulse from three measured directions comes out as their
// responses at their delays (the base sample, the delay, the tap); from
// 30 degrees left of ahead, as two thirds of ahead and a third of left
// (shown on the right ear, whose delays are all alike).
static void TestExact(const maudHrtf* hrtf)
{
    memset(s_in, 0, sizeof(s_in));
    s_in[0] = 1.0f;
    maudBinauralParams where[3] = {At(-1.0f, 0.0f, 0.0f), At(1.0f, 0.0f, 0.0f),
                                   At(0.0f, 1.0f, 0.0f)};
    int directions[3] = {2, 4, 5};
    for (int i = 0; i < 3; ++i)
    {
        maudBinaural* effect = Create(hrtf, FRAMES);
        CHECK(Process(effect, where[i], s_in, s_left, s_right, FRAMES) == maud_success, "process");
        int d = directions[i];
        bool exact = true;
        for (int n = 0; n < FRAMES; ++n)
        {
            float left = n == 1 + (2 + d) + d ? Expected(d, 0) : 0.0f;
            float right = n == 1 + 3 + d + 1 ? Expected(d, 1) : 0.0f;
            exact = exact && fabsf(s_left[n] - left) < 1e-5f && fabsf(s_right[n] - right) < 1e-5f;
        }
        CHECK(exact, "a measured direction's responses at their delays");
        maudDestroyBinaural(effect);
    }
    maudBinaural* effect = Create(hrtf, FRAMES);
    CHECK(Process(effect, At(-0.5f, 0.0f, -sqrtf(0.75f)), s_in, s_left, s_right, FRAMES) ==
              maud_success,
          "process");
    bool blended = true;
    for (int n = 0; n < FRAMES; ++n)
    {
        float right = n == 6 ? Expected(1, 1) * 2.0f / 3.0f : n == 7 ? Expected(2, 1) / 3.0f : 0.0f;
        blended = blended && fabsf(s_right[n] - right) < 1e-5f;
    }
    CHECK(blended, "two thirds of one direction and a third of the next");
    maudDestroyBinaural(effect);
    // 30 degrees up from ahead: two thirds of the horizontal ring's ahead
    // (direction 1), a third of the top (direction 5).
    effect = Create(hrtf, FRAMES);
    CHECK(Process(effect, At(0.0f, 0.5f, -sqrtf(0.75f)), s_in, s_left, s_right, FRAMES) ==
              maud_success,
          "process");
    bool rings = true;
    for (int n = 0; n < FRAMES; ++n)
    {
        float right = n == 6    ? Expected(1, 1) * 2.0f / 3.0f
                      : n == 10 ? Expected(5, 1) / 3.0f
                                : 0.0f;
        rings = rings && fabsf(s_right[n] - right) < 1e-5f;
    }
    CHECK(rings, "between two rings, in proportion");
    maudDestroyBinaural(effect);
}

// The sample loops alone. Cubic Lagrange interpolation is exact for a
// cubic: reading n^3 (scaled) at a delay gives (n - delay)^3, still or
// ramping. The FIR matches a plain sum, its last tap included.
static void TestKernels(void)
{
    static float x[64 + 16];
    float* now = x + 16;
    for (int n = -16; n < 64; ++n)
    {
        float t = (float)n / 16.0f;
        now[n] = t * t * t;
    }
    float out[64];
    maudReadDelayed(now, 2.375f, 0.0f, out, 64);
    bool still = true;
    for (int n = 0; n < 64; ++n)
    {
        float t = ((float)n - 2.375f) / 16.0f;
        still = still && fabsf(out[n] - t * t * t) < 1e-5f;
    }
    CHECK(still, "a still fractional delay, exact for a cubic");
    maudReadDelayed(now, 1.5f, 0.125f, out, 64);
    bool ramped = true;
    for (int n = 0; n < 64; ++n)
    {
        float t = ((float)n - (1.5f + 0.125f * (float)n)) / 16.0f;
        ramped = ramped && fabsf(out[n] - t * t * t) < 1e-5f;
    }
    CHECK(ramped, "a ramping delay, exact for a cubic");
    float h[9];
    Noise(h, 9, 23);
    Noise(x, 64 + 16, 29);
    maudFir(now, h, 9, out, 64);
    bool sums = true;
    for (int n = 0; n < 64; ++n)
    {
        double sum = 0.0;
        for (int k = 0; k < 9; ++k)
        {
            sum += (double)h[k] * (double)now[n - k];
        }
        sums = sums && fabs((double)out[n] - sum) < 1e-5;
    }
    CHECK(sums, "the FIR, every tap");
}

// Renders 1,024 frames in calls of blocks frames, the direction moving to
// change for the calls from the one holding frame at.
static void RenderMoving(maudBinaural* effect, uint32_t blocks, maudBinauralParams before,
                         maudBinauralParams after, uint32_t at, float* left, float* right)
{
    for (uint32_t done = 0; done < 1024; done += blocks)
    {
        maudBinauralParams params = done + blocks > at ? after : before;
        CHECK(Process(effect, params, s_in + done, left + done, right + done, blocks) ==
                  maud_success,
              "process");
    }
}

// After a change, once the fade (128 frames) and the filters' memory
// (8 taps) have passed, a moving effect renders exactly what one that
// was there all along renders.
static void TestFade(const maudHrtf* hrtf)
{
    Noise(s_in, 1024, 7);
    maudBinaural* moving = Create(hrtf, 1024);
    maudBinaural* settled = Create(hrtf, 1024);
    RenderMoving(moving, 64, At(0.0f, 0.0f, -1.0f), At(1.0f, 0.0f, 0.0f), 256, s_left, s_right);
    RenderMoving(settled, 64, At(1.0f, 0.0f, 0.0f), At(1.0f, 0.0f, 0.0f), 0, s_left2, s_right2);
    bool same = true;
    for (int n = 256 + 128 + TAPS; n < 1024; ++n)
    {
        same = same && s_left[n] == s_left2[n] && s_right[n] == s_right2[n];
    }
    CHECK(same, "a faded effect renders as one that started there");
    // Past the first samples, silent in both while the delays fill.
    bool before = true;
    for (int n = 16; n < 256; ++n)
    {
        before = before && s_left[n] != s_left2[n];
    }
    CHECK(before, "and differed before the change");
    // Changes during a fade: the last one wins.
    CHECK(maudBinaural_Reset(moving) == maud_success && maudBinaural_Reset(settled) == maud_success,
          "reset");
    for (uint32_t done = 0; done < 1024; done += 32)
    {
        maudBinauralParams params = done < 256   ? At(0.0f, 0.0f, -1.0f)
                                    : done < 288 ? At(-1.0f, 0.0f, 0.0f)
                                    : done < 320 ? At(0.0f, 0.0f, 1.0f)
                                                 : At(0.0f, 1.0f, 0.0f);
        CHECK(Process(moving, params, s_in + done, s_left + done, s_right + done, 32) ==
                  maud_success,
              "process");
    }
    // The fade to the left runs to its end at 384; only then does the
    // latest direction, up, start: as for an effect told up at 384.
    for (uint32_t done = 0; done < 1024; done += 32)
    {
        maudBinauralParams params = done < 256   ? At(0.0f, 0.0f, -1.0f)
                                    : done < 384 ? At(-1.0f, 0.0f, 0.0f)
                                                 : At(0.0f, 1.0f, 0.0f);
        CHECK(Process(settled, params, s_in + done, s_left2 + done, s_right2 + done, 32) ==
                  maud_success,
              "process");
    }
    CHECK(memcmp(s_left, s_left2, 1024 * sizeof(float)) == 0 &&
              memcmp(s_right, s_right2, 1024 * sizeof(float)) == 0,
          "the latest change waits for the fade under way, the ones between dropped");
    maudDestroyBinaural(moving);
    maudDestroyBinaural(settled);
}

// The right ear's delays are all alike, so across a change from ahead
// (direction 1) to the right (direction 4) at frame 256 it hears
// (1 - s) of the old response and s of the new, s rising by 1 / 128 a
// frame from 1 / 128.
static void TestCrossfade(const maudHrtf* hrtf)
{
    Noise(s_in, 1024, 13);
    maudBinaural* effect = Create(hrtf, 1024);
    RenderMoving(effect, 64, At(0.0f, 0.0f, -1.0f), At(1.0f, 0.0f, 0.0f), 256, s_left, s_right);
    bool exact = true;
    for (int n = 200; n < 500; ++n)
    {
        float share = n < 256 ? 0.0f : n >= 256 + 127 ? 1.0f : (float)(n - 256 + 1) / 128.0f;
        float old = Expected(1, 1) * s_in[n - 4 - 2];
        float now = Expected(4, 1) * s_in[n - 4 - 5];
        exact = exact && fabsf(s_right[n] - (old + share * (now - old))) < 1e-5f;
    }
    CHECK(exact, "the crossfade, sample by sample");
    maudDestroyBinaural(effect);
}

// A slow sine through a change from ahead to the right: the left ear's
// delay grows by 3 samples and its response moves by 3 taps, yet no
// step between samples outgrows the steady signal's by more than 60%
// (measured: none outgrows it; a jump of 3 samples doubles it at the
// worst of the phases).
static void TestNoClick(const maudHrtf* hrtf)
{
    // At eight starting phases, so that a jump cannot hide where the
    // sine is flat.
    float worst = 0.0f;
    for (int phase = 0; phase < 8; ++phase)
    {
        for (int n = 0; n < 1024; ++n)
        {
            s_in[n] = sinf(2.0f * 3.14159265f * 300.0f * (float)n / 48000.0f +
                           0.39269908f * (float)phase);
        }
        maudBinaural* effect = Create(hrtf, 1024);
        RenderMoving(effect, 64, At(0.0f, 0.0f, -1.0f), At(1.0f, 0.0f, 0.0f), 256, s_left, s_right);
        maudDestroyBinaural(effect);
        float steady = 0.0f;
        float moving = 0.0f;
        for (int n = 100; n < 1024; ++n)
        {
            float step = fabsf(s_left[n] - s_left[n - 1]);
            if (n >= 600)
            {
                steady = step > steady ? step : steady;
            }
            moving = step > moving ? step : moving;
        }
        worst = moving / steady > worst ? moving / steady : worst;
    }
    printf("largest step %.2f times the steady one\n", (double)worst);
    CHECK(worst < 1.6f, "no click on a change");
}

// With the near field, only the distance changing: from 0.15 m to the
// set's 1.5 m on the right, the right ear's near-field filter moves
// across the fade rather than jumping, at eight phases of a slow sine;
// no step outgrows the larger of the steady ones before and after.
static void TestNearFieldNoClick(const maudHrtf* hrtf)
{
    float worst = 0.0f;
    for (int phase = 0; phase < 8; ++phase)
    {
        for (int n = 0; n < 1024; ++n)
        {
            s_in[n] = sinf(2.0f * 3.14159265f * 300.0f * (float)n / 48000.0f +
                           0.39269908f * (float)phase);
        }
        maudBinaural* effect = CreateWith(hrtf, 1024, true);
        RenderMoving(effect, 64, At(0.15f, 0.0f, 0.0f), At(1.5f, 0.0f, 0.0f), 256, s_left, s_right);
        maudDestroyBinaural(effect);
        float steady = 0.0f;
        float moving = 0.0f;
        for (int n = 100; n < 1024; ++n)
        {
            float step = fabsf(s_right[n] - s_right[n - 1]);
            if (n < 256 || n >= 600)
            {
                steady = step > steady ? step : steady;
            }
            moving = step > moving ? step : moving;
        }
        worst = moving / steady > worst ? moving / steady : worst;
    }
    printf("near field: largest step %.2f times the steady one\n", (double)worst);
    CHECK(worst < 1.6f, "no click when only the distance changes");
    // And the filter moves during the fade, not after it: over the fade's
    // second half the level is already most of the way down (measured
    // 0.18 against 0.39 before and 0.15 after; a filter held to the end
    // stays at 0.32).
    maudBinaural* effect = CreateWith(hrtf, 1024, true);
    RenderMoving(effect, 64, At(0.15f, 0.0f, 0.0f), At(1.5f, 0.0f, 0.0f), 256, s_left, s_right);
    maudDestroyBinaural(effect);
    double before = 0.0;
    double middle = 0.0;
    for (int n = 128; n < 256; ++n)
    {
        before += fabs((double)s_right[n]) / 128.0;
    }
    for (int n = 320; n < 384; ++n)
    {
        middle += fabs((double)s_right[n]) / 64.0;
    }
    CHECK(middle < 0.6 * before, "the near field moves during the fade");
}

// Only the direction counts, not the vector's length.
static void TestDirectionOnly(const maudHrtf* hrtf)
{
    Noise(s_in, 256, 17);
    maudBinaural* near = Create(hrtf, 256);
    maudBinaural* far = Create(hrtf, 256);
    CHECK(Process(near, At(0.0f, 0.5f, -0.5f), s_in, s_left, s_right, 256) == maud_success,
          "process");
    CHECK(Process(far, At(0.0f, 5.0f, -5.0f), s_in, s_left2, s_right2, 256) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 256 * sizeof(float)) == 0, "a direction of any length");
    maudDestroyBinaural(near);
    maudDestroyBinaural(far);
}

// Renders noise from two positions, each on an effect of its own, and
// says whether both ears came out the same to the bit.
static bool SameFrom(const maudHrtf* hrtf, bool nearField, maudVector3 a, maudVector3 b)
{
    maudBinaural* first = CreateWith(hrtf, 256, nearField);
    maudBinaural* second = CreateWith(hrtf, 256, nearField);
    CHECK(Process(first, At(a.x, a.y, a.z), s_in, s_left, s_right, 256) == maud_success &&
              Process(second, At(b.x, b.y, b.z), s_in, s_left2, s_right2, 256) == maud_success,
          "process");
    maudDestroyBinaural(first);
    maudDestroyBinaural(second);
    return memcmp(s_left, s_left2, 256 * sizeof(float)) == 0 &&
           memcmp(s_right, s_right2, 256 * sizeof(float)) == 0;
}

// A position at any length renders as the same direction at an ordinary
// length. With the near field, one nearer than 0.1 m renders as the same
// direction at 2^-6 times (4, -2, 3), also nearer, and one past 10^9 m
// as the same direction past it too.
static void TestAnyLength(const maudHrtf* hrtf)
{
    Noise(s_in, 256, 23);
    for (int k = 0; k < LENGTH_PAIRS; ++k)
    {
        bool same = SameFrom(hrtf, false, s_lengths[k].ordinary, s_lengths[k].scaled);
        PrintLength("position", s_lengths[k].scaled, same);
        CHECK(same, "the direction alone counts");
    }
    const maudVector3 near = {4.0f * 0x1p-6f, -2.0f * 0x1p-6f, 3.0f * 0x1p-6f};
    const maudVector3 far = {4.0f * 0x1p29f, -2.0f * 0x1p29f, 3.0f * 0x1p29f};
    const LengthPair nearField[] = {
        {near, s_lengths[0].scaled},
        {near, s_lengths[1].scaled},
        {near, s_lengths[2].scaled},
        {far, s_lengths[3].scaled},
        {far, s_lengths[4].scaled},
        {{FLT_MAX * 0x1p-98f, 0.0f, -FLT_MAX * 0x1p-98f}, s_lengths[5].scaled},
        {{0x1p30f, 0.0f, -0x1p30f}, s_lengths[6].scaled},
    };
    for (size_t k = 0; k < sizeof(nearField) / sizeof(nearField[0]); ++k)
    {
        bool same = SameFrom(hrtf, true, nearField[k].ordinary, nearField[k].scaled);
        PrintLength("near field, position", nearField[k].scaled, same);
        CHECK(same, "nearer than 0.1 m or past 10^9 m, as there");
    }
}

// The near-field filter of one ear, applied by the definition, in double.
static void Shelve(float* samples, int count, maudNearFieldFilter filter)
{
    double x1 = 0.0;
    double y1 = 0.0;
    for (int n = 0; n < count; ++n)
    {
        double x = (double)samples[n];
        double y = (double)filter.b0 * x + (double)filter.b1 * x1 - (double)filter.a1 * y1;
        samples[n] = (float)y;
        x1 = x;
        y1 = y;
    }
}

static bool Near(const float* a, const float* b, int count)
{
    for (int n = 0; n < count; ++n)
    {
        if (fabsf(a[n] - b[n]) > 1e-5f)
        {
            return false;
        }
    }
    return true;
}

// Where the ray from an ear at earX through a source meets the sphere of
// radius r, by bisection in double: a check on the closed form.
static maudVector3 Bisected(maudVector3 source, double earX, double r)
{
    double ux = (double)source.x - earX, uy = (double)source.y, uz = (double)source.z;
    double length = sqrt(ux * ux + uy * uy + uz * uz);
    ux /= length;
    uy /= length;
    uz /= length;
    double low = 0.0, high = 4.0 * r;
    for (int i = 0; i < 200; ++i)
    {
        double t = 0.5 * (low + high);
        double x = earX + t * ux, y = t * uy, z = t * uz;
        if (x * x + y * y + z * z < r * r)
        {
            low = t;
        }
        else
        {
            high = t;
        }
    }
    double x = earX + low * ux, y = low * uy, z = low * uz;
    double norm = sqrt(x * x + y * y + z * z);
    return (maudVector3){(float)(x / norm), (float)(y / norm), (float)(z / norm)};
}

// The near field on the crafted set (measured at 1.5 m, a head of
// 8.75 cm): nothing changes at the set's distance; a close source on the
// x axis is each ear's response through its near-field filter; off the
// axis, each ear's response is also looked up where that ear sees the
// source on the measurement sphere.
static void TestNearField(const maudHrtf* hrtf)
{
    memset(s_in, 0, 256 * sizeof(float));
    s_in[0] = 1.0f;
    maudVector3 places[3] = {{-1.5f, 0.0f, 0.0f}, {0.9f, 0.6f, -1.0392305f}, {0.0f, 0.0f, 1.5f}};
    bool unchanged = true;
    for (int i = 0; i < 3; ++i)
    {
        maudBinaural* on = CreateWith(hrtf, 256, true);
        maudBinaural* off = Create(hrtf, 256);
        maudBinauralParams params = {places[i], 1.0f};
        CHECK(Process(on, params, s_in, s_left, s_right, 256) == maud_success, "process");
        CHECK(Process(off, params, s_in, s_left2, s_right2, 256) == maud_success, "process");
        unchanged = unchanged && Near(s_left, s_left2, 256) && Near(s_right, s_right2, 256);
        maudDestroyBinaural(on);
        maudDestroyBinaural(off);
    }
    CHECK(unchanged, "at the set's distance, the near field changes nothing");

    const float head = 0.0875f;
    maudBinaural* on = CreateWith(hrtf, 256, true);
    maudBinaural* off = Create(hrtf, 256);
    CHECK(Process(on, At(0.2f, 0.0f, 0.0f), s_in, s_left, s_right, 256) == maud_success, "process");
    CHECK(Process(off, At(1.0f, 0.0f, 0.0f), s_in, s_left2, s_right2, 256) == maud_success,
          "process");
    Shelve(s_right2, 256, maudNearField(0.0f, head / 0.2f, head / 1.5f, head, 48000.0f));
    Shelve(s_left2, 256, maudNearField(180.0f, head / 0.2f, head / 1.5f, head, 48000.0f));
    CHECK(Near(s_right, s_right2, 256) && Near(s_left, s_left2, 256),
          "on the axis: each ear through its near-field filter");
    maudDestroyBinaural(on);
    maudDestroyBinaural(off);

    // 0.2 m ahead and to the left: each ear looks its response up where
    // it sees the source on the 1.5 m sphere.
    maudVector3 source = {-0.12f, 0.0f, -0.16f};
    float facing[2] = {0.6f, -0.6f};
    for (int ear = 0; ear < 2; ++ear)
    {
        maudVector3 look = Bisected(source, ear == 0 ? -0.0875 : 0.0875, 1.5);
        on = CreateWith(hrtf, 256, true);
        off = Create(hrtf, 256);
        CHECK(Process(on, (maudBinauralParams){source, 1.0f}, s_in, s_left, s_right, 256) ==
                  maud_success,
              "process");
        CHECK(Process(off, (maudBinauralParams){look, 1.0f}, s_in, s_left2, s_right2, 256) ==
                  maud_success,
              "process");
        float* mine = ear == 0 ? s_left : s_right;
        float* expected = ear == 0 ? s_left2 : s_right2;
        Shelve(expected, 256,
               maudNearField(acosf(facing[ear]) * 57.29577951f, head / 0.2f, head / 1.5f, head,
                             48000.0f));
        CHECK(Near(mine, expected, 256), "off the axis: each ear's own direction (parallax)");
        maudDestroyBinaural(on);
        maudDestroyBinaural(off);
    }

    // Without the near field a change of distance alone changes nothing;
    // a zero position under it is 0.1 m ahead.
    Noise(s_in, 512, 19);
    off = Create(hrtf, 512);
    maudBinaural* still = Create(hrtf, 512);
    CHECK(Process(off, At(0.3f, 0.0f, -0.4f), s_in, s_left, s_right, 256) == maud_success,
          "process");
    CHECK(Process(off, At(3.0f, 0.0f, -4.0f), s_in + 256, s_left + 256, s_right + 256, 256) ==
              maud_success,
          "process");
    CHECK(Process(still, At(0.3f, 0.0f, -0.4f), s_in, s_left2, s_right2, 512) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 512 * sizeof(float)) == 0,
          "without the near field, distance alone changes nothing");
    maudDestroyBinaural(off);
    maudDestroyBinaural(still);
    on = CreateWith(hrtf, 256, true);
    maudBinaural* ahead = CreateWith(hrtf, 256, true);
    CHECK(Process(on, At(0.0f, 0.0f, 0.0f), s_in, s_left, s_right, 256) == maud_success, "process");
    CHECK(Process(ahead, At(0.0f, 0.0f, -0.1f), s_in, s_left2, s_right2, 256) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 256 * sizeof(float)) == 0, "a zero position is 0.1 m ahead");
    // A reset forgets the near-field filters' memory too.
    CHECK(maudBinaural_Reset(on) == maud_success, "reset");
    maudBinaural* fresh = CreateWith(hrtf, 256, true);
    CHECK(Process(on, At(0.2f, 0.0f, -0.1f), s_in, s_left, s_right, 256) == maud_success,
          "process");
    CHECK(Process(fresh, At(0.2f, 0.0f, -0.1f), s_in, s_left2, s_right2, 256) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 256 * sizeof(float)) == 0 &&
              memcmp(s_right, s_right2, 256 * sizeof(float)) == 0,
          "a reset forgets the near field's memory");
    maudDestroyBinaural(fresh);
    maudDestroyBinaural(on);
    maudDestroyBinaural(ahead);
}

// One call of 1,000 frames and calls of 1, 7, 100 and 892 give the same
// samples while nothing changes.
static void TestBlocks(const maudHrtf* hrtf)
{
    Noise(s_in, 1000, 11);
    maudBinaural* whole = Create(hrtf, 1024);
    maudBinaural* parts = Create(hrtf, 1024);
    maudBinauralParams params = At(0.3f, 0.2f, -0.9f);
    CHECK(Process(whole, params, s_in, s_left, s_right, 1000) == maud_success, "process");
    uint32_t sizes[4] = {1, 7, 100, 892};
    uint32_t done = 0;
    for (int i = 0; i < 4; ++i)
    {
        CHECK(Process(parts, params, s_in + done, s_left2 + done, s_right2 + done, sizes[i]) ==
                  maud_success,
              "process");
        done += sizes[i];
    }
    CHECK(memcmp(s_left, s_left2, 1000 * sizeof(float)) == 0 &&
              memcmp(s_right, s_right2, 1000 * sizeof(float)) == 0,
          "one call or many");
    // A reset forgets: the parts effect now renders as a fresh one.
    CHECK(maudBinaural_Reset(parts) == maud_success, "reset");
    CHECK(Process(parts, params, s_in, s_left2, s_right2, 1000) == maud_success, "process");
    CHECK(memcmp(s_left, s_left2, 1000 * sizeof(float)) == 0, "a reset effect starts afresh");
    // Even at another direction: no fade from the one before the reset.
    maudBinaural* fresh = Create(hrtf, 1024);
    CHECK(maudBinaural_Reset(parts) == maud_success, "reset");
    CHECK(Process(parts, At(1.0f, 0.0f, 0.0f), s_in, s_left, s_right, 1000) == maud_success,
          "process");
    CHECK(Process(fresh, At(1.0f, 0.0f, 0.0f), s_in, s_left2, s_right2, 1000) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 1000 * sizeof(float)) == 0,
          "a reset starts at the new direction");
    maudDestroyBinaural(fresh);
    maudDestroyBinaural(whole);
    maudDestroyBinaural(parts);
}

// The gain moves from the last call's to this one's: from 1 to 0 over a
// call, against the same effect at 1.
static void TestGain(const maudHrtf* hrtf)
{
    Noise(s_in, 256, 3);
    maudBinaural* ramped = Create(hrtf, 256);
    maudBinaural* steady = Create(hrtf, 256);
    maudBinauralParams params = At(0.0f, 0.0f, -1.0f);
    CHECK(Process(ramped, params, s_in, s_left, s_right, 128) == maud_success, "process");
    CHECK(Process(steady, params, s_in, s_left2, s_right2, 128) == maud_success, "process");
    maudBinauralParams fading = params;
    fading.gain = 0.0f;
    CHECK(Process(ramped, fading, s_in + 128, s_left, s_right, 128) == maud_success, "process");
    CHECK(Process(steady, params, s_in + 128, s_left2, s_right2, 128) == maud_success, "process");
    bool linear = true;
    for (int n = 0; n < 128; ++n)
    {
        float share = 1.0f - (float)(n + 1) / 128.0f;
        linear = linear && fabsf(s_left[n] - share * s_left2[n]) < 1e-6f;
    }
    CHECK(linear && s_left[127] == 0.0f, "the gain ramps across the call");
    maudDestroyBinaural(ramped);
    maudDestroyBinaural(steady);
}

// A gain held across calls scales every frame by itself exactly, from
// the first call on: 0.5 gives half of 1's frames bit for bit, and a
// held -3 three times their negation.
static void TestHeldGain(const maudHrtf* hrtf)
{
    Noise(s_in, 512, 9);
    const float gains[2] = {0.5f, -3.0f};
    for (int g = 0; g < 2; ++g)
    {
        maudBinaural* unit = Create(hrtf, 256);
        maudBinaural* held = Create(hrtf, 256);
        maudBinauralParams params = At(0.3f, 0.1f, -1.0f);
        maudBinauralParams scaled = params;
        scaled.gain = gains[g];
        bool exact = unit != nullptr && held != nullptr;
        for (int call = 0; call < 2 && exact; ++call)
        {
            CHECK(Process(unit, params, s_in + 256 * call, s_left, s_right, 256) == maud_success &&
                      Process(held, scaled, s_in + 256 * call, s_left2, s_right2, 256) ==
                          maud_success,
                  "process");
            for (int n = 0; n < 256; ++n)
            {
                float left = s_left[n] * gains[g];
                float right = s_right[n] * gains[g];
                exact = exact && memcmp(&left, &s_left2[n], sizeof(float)) == 0 &&
                        memcmp(&right, &s_right2[n], sizeof(float)) == 0;
            }
        }
        CHECK(exact, "a held gain scales every frame by itself");
        maudDestroyBinaural(unit);
        maudDestroyBinaural(held);
    }
}

// The gain moving between two finite gains of opposite sign near the
// float range, whose change does not fit a float: every frame's gain
// still lies on the ramp.
static void TestWideGain(const maudHrtf* hrtf)
{
    for (int n = 0; n < 256; ++n)
    {
        s_in[n] = 1e-30f;
    }
    maudBinaural* ramped = Create(hrtf, 256);
    maudBinaural* steady = Create(hrtf, 256);
    maudBinauralParams loud = At(0.0f, 0.0f, -1.0f);
    loud.gain = 3.0e38f;
    maudBinauralParams flipped = loud;
    flipped.gain = -3.0e38f;
    maudBinauralParams unit = loud;
    unit.gain = 1.0f;
    CHECK(Process(ramped, loud, s_in, s_left, s_right, 128) == maud_success &&
              Process(steady, unit, s_in, s_left2, s_right2, 128) == maud_success &&
              Process(ramped, flipped, s_in + 128, s_left, s_right, 128) == maud_success &&
              Process(steady, unit, s_in + 128, s_left2, s_right2, 128) == maud_success,
          "process");
    bool onRamp = true;
    for (int n = 0; n < 128; ++n)
    {
        double gain = 3.0e38 - 6.0e38 * (double)(n + 1) / 128.0;
        double want = gain * (double)s_left2[n];
        onRamp = onRamp && isfinite(s_left[n]) && isfinite(s_right[n]) &&
                 fabs((double)s_left[n] - want) <= 1e-5 * fabs(3.0e38 * (double)s_left2[n]);
    }
    CHECK(onRamp, "a gain ramp between gains near the float range");
    maudDestroyBinaural(ramped);
    maudDestroyBinaural(steady);
}

// The gain moving from FLT_MAX / 2 to FLT_MAX over 25, 31, 98 and 127
// frames, lengths whose last frame the step's rounding carried past
// FLT_MAX in float: every frame is finite and at most FLT_MAX times what
// a unit gain gives.
static void TestGainToTheTop(const maudHrtf* hrtf)
{
    static const uint32_t lengths[] = {25, 31, 98, 127};
    for (int n = 0; n < 256; ++n)
    {
        s_in[n] = 1e-30f;
    }
    bool between = true;
    for (size_t k = 0; k < sizeof(lengths) / sizeof(lengths[0]); ++k)
    {
        uint32_t frames = lengths[k];
        maudBinaural* ramped = Create(hrtf, 256);
        maudBinaural* steady = Create(hrtf, 256);
        maudBinauralParams half = At(0.0f, 0.0f, -1.0f);
        half.gain = FLT_MAX / 2.0f;
        maudBinauralParams top = half;
        top.gain = FLT_MAX;
        maudBinauralParams unit = half;
        unit.gain = 1.0f;
        CHECK(Process(ramped, half, s_in, s_left, s_right, frames) == maud_success &&
                  Process(steady, unit, s_in, s_left2, s_right2, frames) == maud_success &&
                  Process(ramped, top, s_in, s_left, s_right, frames) == maud_success &&
                  Process(steady, unit, s_in, s_left2, s_right2, frames) == maud_success,
              "process");
        for (uint32_t n = 0; n < frames; ++n)
        {
            double most = (double)FLT_MAX * (1.0 + 1e-6);
            between = between && isfinite(s_left[n]) && isfinite(s_right[n]) &&
                      fabs((double)s_left[n]) <= most * fabs((double)s_left2[n]) &&
                      fabs((double)s_right[n]) <= most * fabs((double)s_right2[n]);
        }
        maudDestroyBinaural(ramped);
        maudDestroyBinaural(steady);
    }
    CHECK(between, "a gain ramp to FLT_MAX stays between its ends");
}

// The input in either ear's channel gives what it gives apart, to the
// bit, across a fade.
static void TestInPlace(const maudHrtf* hrtf)
{
    Noise(s_in, 256, 11);
    for (uint32_t ear = 0; ear < 2; ++ear)
    {
        maudBinaural* apart = Create(hrtf, 256);
        maudBinaural* inPlace = Create(hrtf, 256);
        float* shared = ear == 0 ? s_left2 : s_right2;
        bool same = true;
        for (uint32_t at = 0; at < 256; at += 128)
        {
            maudBinauralParams params = at == 0 ? At(0.0f, 0.0f, -1.0f) : At(-1.0f, 0.0f, 0.0f);
            memcpy(shared, s_in + at, 128 * sizeof(float));
            CHECK(Process(apart, params, s_in + at, s_left, s_right, 128) == maud_success &&
                      Process(inPlace, params, shared, s_left2, s_right2, 128) == maud_success,
                  "process");
            same = same && memcmp(s_left, s_left2, 128 * sizeof(float)) == 0 &&
                   memcmp(s_right, s_right2, 128 * sizeof(float)) == 0;
        }
        CHECK(same, ear == 0 ? "the input in the left ear" : "the input in the right ear");
        maudDestroyBinaural(apart);
        maudDestroyBinaural(inPlace);
    }
}

// A fade written into heap buffers exactly a call long: every call
// turns the direction, so each ends mid-fade, and nothing is written
// past the call's last frame.
static void TestExactBuffers(const maudHrtf* hrtf)
{
    maudBinaural* effect = Create(hrtf, FRAMES);
    float* left = malloc(FRAMES * sizeof(float));
    float* right = malloc(FRAMES * sizeof(float));
    bool done = left != nullptr && right != nullptr;
    for (int call = 0; call < 6 && done; ++call)
    {
        maudBinauralParams params = call % 2 == 0 ? At(1.0f, 0.0f, 0.0f) : At(0.0f, 1.0f, 0.0f);
        done = Process(effect, params, s_in, left, right, FRAMES) == maud_success;
    }
    CHECK(done, "six calls, each turning");
    free(left);
    free(right);
    maudDestroyBinaural(effect);
}

static void SetAll(float* samples, uint32_t count, float value)
{
    for (uint32_t n = 0; n < count; ++n)
    {
        samples[n] = value;
    }
}

static bool AllAre(const float* samples, uint32_t count, float value)
{
    bool same = true;
    for (uint32_t n = 0; n < count; ++n)
    {
        same = same && samples[n] == value;
    }
    return same;
}

// A refused call leaves silence where it would have written, never what
// the buffers held, and never more than a successful call would write.
static void TestFailureSilence(const maudHrtf* hrtf)
{
    maudBinaural* effect = Create(hrtf, 64);
    maudBinauralParams params = At(0.0f, 0.0f, -1.0f);
    maudBinauralParams bad = At(NAN, 0.0f, 0.0f);
    float* out[2] = {s_left, s_right};
    SetAll(s_left, 64, 7.0f);
    SetAll(s_right, 64, 7.0f);
    CHECK(maudBinaural_Process(effect, &bad, s_in, out, 64) == maud_errorInvalid &&
              AllAre(s_left, 64, 0.0f) && AllAre(s_right, 64, 0.0f),
          "a refused parameter silences both ears");
    SetAll(s_left, 64, 7.0f);
    SetAll(s_right, 64, 7.0f);
    CHECK(maudBinaural_Process(nullptr, &params, s_in, out, 64) == maud_errorInvalid &&
              AllAre(s_left, 64, 0.0f) && AllAre(s_right, 64, 0.0f),
          "no effect silences both ears");
    SetAll(s_left, 64, 7.0f);
    float* half[2] = {s_left, nullptr};
    CHECK(maudBinaural_Process(effect, &params, s_in, half, 64) == maud_errorInvalid &&
              AllAre(s_left, 64, 0.0f),
          "a missing ear silences the other");
    // One frame past maxFrames into buffers exactly maxFrames long: ASan
    // fails the suite on a write past them.
    float* left = malloc(64 * sizeof(float));
    float* right = malloc(64 * sizeof(float));
    bool made = left != nullptr && right != nullptr;
    if (made)
    {
        SetAll(left, 64, 7.0f);
        SetAll(right, 64, 7.0f);
        float* exact[2] = {left, right};
        CHECK(maudBinaural_Process(effect, &params, s_in, exact, 65) == maud_errorCapacity &&
                  AllAre(left, 64, 0.0f) && AllAre(right, 64, 0.0f),
              "one frame past maxFrames silences maxFrames, no more");
    }
    CHECK(made, "buffers exactly maxFrames long");
    free(left);
    free(right);
    maudDestroyBinaural(effect);
}

static void TestMisuse(const maudHrtf* hrtf)
{
    maudBinaural* effect = Create(hrtf, 64);
    for (int n = 0; n < 64; ++n)
    {
        s_left[n] = 7.0f;
    }
    float* out[2] = {s_left, s_right};
    maudBinauralParams bad = At(NAN, 0.0f, 0.0f);
    CHECK(maudBinaural_Process(effect, &bad, s_in, out, 64) == maud_errorInvalid, "NaN");
    bad = At(0.0f, 0.0f, -1.0f);
    bad.gain = INFINITY;
    CHECK(maudBinaural_Process(effect, &bad, s_in, out, 64) == maud_errorInvalid, "infinite gain");
    maudBinauralParams params = At(0.0f, 0.0f, -1.0f);
    CHECK(maudBinaural_Process(effect, &params, s_in, out, 65) == maud_errorCapacity,
          "more frames than the def allows");
    CHECK(maudBinaural_Process(effect, &params, nullptr, out, 64) == maud_errorInvalid, "no input");
    float* half[2] = {s_left, nullptr};
    CHECK(maudBinaural_Process(effect, &params, s_in, half, 64) == maud_errorInvalid,
          "one channel missing");
    CHECK(maudBinaural_Process(nullptr, &params, s_in, out, 64) == maud_errorInvalid, "no effect");
    CHECK(maudBinaural_Process(effect, &params, nullptr, out, 0) == maud_success, "no frames");
    // A zero direction is straight ahead.
    maudBinaural* ahead = Create(hrtf, 64);
    memset(s_in, 0, 64 * sizeof(float));
    s_in[0] = 1.0f;
    CHECK(Process(effect, At(0.0f, 0.0f, 0.0f), s_in, s_left, s_right, 64) == maud_success,
          "process");
    CHECK(Process(ahead, At(0.0f, 0.0f, -2.0f), s_in, s_left2, s_right2, 64) == maud_success,
          "process");
    CHECK(memcmp(s_left, s_left2, 64 * sizeof(float)) == 0, "a zero direction is ahead");
    maudDestroyBinaural(effect);
    maudDestroyBinaural(ahead);

    maudBinauralDef def = maudDefaultBinauralDef();
    maudBinaural* none = (maudBinaural*)&def;
    CHECK(maudCreateBinaural(&def, &none) == maud_errorInvalid && none == nullptr, "no set");
    def.hrtf = hrtf;
    def.maxFrames = 0;
    CHECK(maudCreateBinaural(&def, &none) == maud_errorInvalid, "no frames");
    def.maxFrames = 16385;
    CHECK(maudCreateBinaural(&def, &none) == maud_errorLimit, "too many frames");
    def.maxFrames = 16384;
    CHECK(maudCreateBinaural(&def, &none) == maud_success, "the most frames");
    maudDestroyBinaural(none);
    def.maxFrames = 64;
    float radii[3] = {0.049f, 0.151f, NAN};
    for (int i = 0; i < 3; ++i)
    {
        def.headRadius = radii[i];
        CHECK(maudCreateBinaural(&def, &none) == maud_errorInvalid, "a head out of bounds");
    }
    float ends[2] = {0.05f, 0.15f};
    for (int i = 0; i < 2; ++i)
    {
        def.headRadius = ends[i];
        CHECK(maudCreateBinaural(&def, &none) == maud_success, "a head at either end");
        maudDestroyBinaural(none);
    }
    def.headRadius = 0.0875f;
    def.cookie = 0;
    CHECK(maudCreateBinaural(&def, &none) == maud_errorInvalid, "no cookie");
    def = maudDefaultBinauralDef();
    def.hrtf = hrtf;
    def.allocator = (maudAllocator){CountedAlloc, CountedFree, nullptr};
    s_failAfter = 0;
    CHECK(maudCreateBinaural(&def, &none) == maud_errorCapacity && none == nullptr,
          "an allocator that fails");
    s_failAfter = -1;
    CHECK(maudBinaural_Reset(nullptr) == maud_errorInvalid, "reset nothing");
    maudDestroyBinaural(nullptr);
}

// Creating allocates once; processing, fading and resetting never do.
static void TestNoAllocation(const maudHrtf* hrtf)
{
    long before = s_allocations;
    maudBinaural* effect = CreateWith(hrtf, 512, true);
    CHECK(s_allocations == before + 1, "one block");
    Noise(s_in, 4096, 5);
    for (uint32_t done = 0; done < 4096; done += 512)
    {
        maudBinauralParams params = At(sinf((float)done), 0.1f, cosf((float)done));
        CHECK(Process(effect, params, s_in + done, s_left, s_right, 512) == maud_success,
              "process");
    }
    CHECK(maudBinaural_Reset(effect) == maud_success, "reset");
    CHECK(s_allocations == before + 1, "processing allocates nothing");
    maudDestroyBinaural(effect);
}

#ifndef __EMSCRIPTEN__
static double Energy(const float* samples, int count)
{
    double sum = 0.0;
    for (int i = 0; i < count; ++i)
    {
        sum += (double)samples[i] * (double)samples[i];
    }
    return sum;
}

// The sample at which a signal first reaches a tenth of its peak.
static int Onset(const float* samples, int count)
{
    float peak = 0.0f;
    for (int i = 0; i < count; ++i)
    {
        peak = fabsf(samples[i]) > peak ? fabsf(samples[i]) : peak;
    }
    for (int i = 0; i < count; ++i)
    {
        if (fabsf(samples[i]) >= 0.1f * peak)
        {
            return i;
        }
    }
    return count;
}

#endif

// The shipped set: a source on the right (+x) reaches the right ear
// first and louder, one on the left the left ear.
static void TestShippedSet(void)
{
#ifdef __EMSCRIPTEN__
    printf("skipped on the web: no file system\n");
#else
    FILE* file = fopen(MAUD_DATA_DIR "/hrtf/sadie2-ku100-48k.maudhrtf", "rb");
    CHECK(file != nullptr, "the shipped set");
    if (file == nullptr)
    {
        return;
    }
    static unsigned char bytes[900000];
    size_t count = fread(bytes, 1, sizeof(bytes), file);
    fclose(file);
    maudHrtfDef def = maudDefaultHrtfDef();
    def.bytes = bytes;
    def.byteCount = count;
    maudHrtf* hrtf = nullptr;
    CHECK(maudLoadHrtf(&def, &hrtf) == maud_success, "loads");
    memset(s_in, 0, 512 * sizeof(float));
    s_in[0] = 1.0f;
    float sides[2] = {1.0f, -1.0f};
    for (int side = 0; side < 2; ++side)
    {
        maudBinaural* effect = Create(hrtf, 512);
        CHECK(Process(effect, At(sides[side], 0.0f, 0.0f), s_in, s_left, s_right, 512) ==
                  maud_success,
              "process");
        const float* near = side == 0 ? s_right : s_left;
        const float* far = side == 0 ? s_left : s_right;
        CHECK(Onset(near, 512) + 20 < Onset(far, 512), "the near ear first, by over 20 samples");
        CHECK(Energy(near, 512) > 4.0 * Energy(far, 512), "and louder, by over 6 dB");
        maudDestroyBinaural(effect);
    }
    // A source 0.15 m to the right against one at the set's 1.2 m: the
    // near ear louder (the sphere gives +7 to +9 dB), the far ear quieter.
    maudBinaural* close = CreateWith(hrtf, 512, true);
    maudBinaural* measured = CreateWith(hrtf, 512, true);
    CHECK(Process(close, At(0.15f, 0.0f, 0.0f), s_in, s_left, s_right, 512) == maud_success,
          "process");
    CHECK(Process(measured, At(1.2f, 0.0f, 0.0f), s_in, s_left2, s_right2, 512) == maud_success,
          "process");
    CHECK(Energy(s_right, 512) > 3.0 * Energy(s_right2, 512),
          "a close source: the near ear louder");
    CHECK(Energy(s_left, 512) < Energy(s_left2, 512), "and the far ear quieter");
    maudDestroyBinaural(close);
    maudDestroyBinaural(measured);
    maudDestroyHrtf(hrtf);
#endif
}

// A sample that is not finite spoils the effect, the near field's
// filters included, until a reset, after which it renders as a new one.
static void TestBadSample(const maudHrtf* hrtf)
{
    static float bad[512];
    const float bads[2] = {NAN, INFINITY};
    Noise(s_in, 512, 5);
    for (int b = 0; b < 2; ++b)
    {
        maudBinaural* clean = CreateWith(hrtf, 512, true);
        maudBinaural* spoiled = CreateWith(hrtf, 512, true);
        memcpy(bad, s_in, sizeof(bad));
        bad[7] = bads[b];
        CHECK(Process(spoiled, At(1.0f, 0.2f, -2.0f), bad, s_left2, s_right2, 512) ==
                      maud_success &&
                  Process(spoiled, At(1.0f, 0.2f, -2.0f), s_in, s_left2, s_right2, 512) ==
                      maud_success,
              "a bad sample, then a good block");
        CHECK(!isfinite(s_left2[511]), "spoiled until a reset");
        CHECK(maudBinaural_Reset(spoiled) == maud_success, "reset");
        for (uint32_t at = 0; at < 4096; at += 512)
        {
            CHECK(Process(clean, At(1.0f, 0.2f, -2.0f), s_in, s_left + at, s_right + at, 512) ==
                          maud_success &&
                      Process(spoiled, At(1.0f, 0.2f, -2.0f), s_in, s_left2 + at, s_right2 + at,
                              512) == maud_success,
                  "process");
        }
        CHECK(memcmp(s_left, s_left2, sizeof(s_left)) == 0 &&
                  memcmp(s_right, s_right2, sizeof(s_right)) == 0,
              "after a reset, as a new effect");
        maudDestroyBinaural(clean);
        maudDestroyBinaural(spoiled);
    }
}

// With the near field, a source exactly at an ear leaves that ear no
// direction to see it from: it takes the source's direction from the
// head's centre, and so renders, finite, as a source just outside the
// ear on that line does. That the two agree within 1e-10 of the energy
// (they are in fact identical) also rests on the near-field table: it
// ends at an inverse distance of 1 / 1.15, so both sources' (1 and
// 0.993) take its last entry. A table reaching closer would give them
// different near-field filters, and the check's 1e-10 would need
// loosening to the difference those filters make.
static void TestAtEar(const maudHrtf* hrtf)
{
    maudBinauralDef def = maudDefaultBinauralDef();
    def.hrtf = hrtf;
    def.maxFrames = 512;
    def.headRadius = 0.15f;
    maudBinaural* at = nullptr;
    maudBinaural* outside = nullptr;
    CHECK(maudCreateBinaural(&def, &at) == maud_success &&
              maudCreateBinaural(&def, &outside) == maud_success,
          "two effects");
    Noise(s_in, 512, 23);
    CHECK(Process(at, At(0.15f, 0.0f, 0.0f), s_in, s_left, s_right, 512) == maud_success &&
              Process(outside, At(0.151f, 0.0f, 0.0f), s_in, s_left2, s_right2, 512) ==
                  maud_success,
          "process");
    bool finite = true;
    double energy = 0.0;
    double apart = 0.0;
    for (int i = 0; i < 512; ++i)
    {
        finite = finite && isfinite(s_left[i]) && isfinite(s_right[i]);
        energy += (double)s_left[i] * (double)s_left[i] + (double)s_right[i] * (double)s_right[i];
        double l = (double)s_left[i] - (double)s_left2[i];
        double r = (double)s_right[i] - (double)s_right2[i];
        apart += l * l + r * r;
    }
    printf("a source at the ear: %.1f dB from one 1 mm outside it\n",
           10.0 * log10(apart / energy + 1e-300));
    CHECK(finite && energy > 0.0, "finite, and heard");
    CHECK(apart <= 1e-10 * energy, "as a source just outside the ear on the line from the centre");
    maudDestroyBinaural(at);
    maudDestroyBinaural(outside);
}

int main(void)
{
    maudHrtf* hrtf = LoadCrafted();
    if (hrtf != nullptr)
    {
        TestExact(hrtf);
        TestFade(hrtf);
        TestCrossfade(hrtf);
        TestNoClick(hrtf);
        TestDirectionOnly(hrtf);
        TestNearFieldNoClick(hrtf);
        TestKernels();
        TestBlocks(hrtf);
        TestGain(hrtf);
        TestHeldGain(hrtf);
        TestWideGain(hrtf);
        TestGainToTheTop(hrtf);
        TestInPlace(hrtf);
        TestMisuse(hrtf);
        TestFailureSilence(hrtf);
        TestExactBuffers(hrtf);
        TestNoAllocation(hrtf);
        TestNearField(hrtf);
        TestAnyLength(hrtf);
        TestBadSample(hrtf);
        TestAtEar(hrtf);
        maudDestroyHrtf(hrtf);
    }
    TestShippedSet();
    return s_failures == 0 ? 0 : 1;
}
