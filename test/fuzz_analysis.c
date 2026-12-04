// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Fuzzes the signal analysis reader with the bytes a host hands over.
// The first byte chooses whether the checksum is sealed afresh, so inputs
// reach the checks past it; the rest is the analysis. A refusal must name
// the bytes' fault (their format or their version), and an analysis the
// reader takes must hold what its checks promise: counts within the
// limits, curve points in range, onsets and beats rising within the
// signal.
//
// A broken promise prints one line, "test/fuzz_analysis.c:LINE:
// expectation failed: " with the promise and the values that broke it,
// never the input's bytes: the line a finding's report keeps
// (tools/fuzz_target.sh).

#include "crc32.h"

#include "maul-audio/analysis.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

// Prints the promise a line broke and the values that broke it, flushed
// before the abort, and aborts.
[[noreturn]] [[gnu::format(printf, 2, 3)]] static void Broken(int line, const char* format, ...)
{
    fprintf(stderr, "test/fuzz_analysis.c:%d: expectation failed: ", line);
    va_list values;
    va_start(values, format);
    vfprintf(stderr, format, values);
    va_end(values);
    fputc('\n', stderr);
    fflush(stderr);
    abort();
}

#define EXPECT(condition, ...) ((condition) ? (void)0 : Broken(__LINE__, __VA_ARGS__))

static bool LevelValid(float x)
{
    return x >= MAUD_ANALYSIS_SILENT_DB && x <= 200.0f;
}

static void Read(const maudSignalAnalysis* analysis)
{
    maudSignalAnalysisInfo info;
    EXPECT(maudSignalAnalysis_GetInfo(analysis, &info) == maud_success, "the info reads");
    EXPECT(info.sampleRate >= 8000 && info.sampleRate <= 384000 && info.channelCount >= 1 &&
               info.channelCount <= MAUD_MAX_ANALYSIS_CHANNELS &&
               info.frameCount <= MAUD_MAX_ANALYSIS_FRAMES,
           "the shape within the limits: rate %u, %u channels, %u frames", info.sampleRate,
           info.channelCount, info.frameCount);
    EXPECT(LevelValid(info.integratedLoudness) && LevelValid(info.samplePeak) &&
               LevelValid(info.truePeak) && info.loudnessRange >= 0.0f &&
               info.tempoConfidence >= 0.0f && info.tempoConfidence <= 1.0f,
           "the levels in range");
    for (uint32_t c = 0; c < 2; ++c)
    {
        for (uint32_t i = 0; i < info.curvePointCount; ++i)
        {
            float point = 0.0f;
            EXPECT(maudSignalAnalysis_GetLoudnessCurve(analysis, (maudLoudnessCurve)c, i, 1,
                                                       &point) == maud_success &&
                       LevelValid(point),
                   "curve %u point %u in range", c, i);
        }
    }
    uint32_t previous = 0;
    for (uint32_t i = 0; i < info.onsetCount; ++i)
    {
        maudOnset onset;
        EXPECT(maudSignalAnalysis_GetOnsets(analysis, i, 1, &onset) == maud_success &&
                   onset.frame < info.frameCount && (i == 0 || onset.frame > previous) &&
                   onset.strength >= 0.0f,
               "onset %u rises within the signal", i);
        previous = onset.frame;
    }
    for (uint32_t i = 0; i < info.beatCount; ++i)
    {
        uint32_t beat = 0;
        EXPECT(maudSignalAnalysis_GetBeats(analysis, i, 1, &beat) == maud_success &&
                   beat < info.frameCount && (i == 0 || beat > previous),
               "beat %u rises within the signal", i);
        previous = beat;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 1)
    {
        return 0;
    }
    size_t count = size - 1;
    uint8_t* bytes = malloc(count > 0 ? count : 1);
    EXPECT(bytes != nullptr, "the input's copy is allocated, %zu bytes", count);
    memcpy(bytes, data + 1, count);
    if ((data[0] & 1) != 0 && count >= 16)
    {
        uint32_t crc = maudCrc32(bytes + 16, count - 16);
        for (int k = 0; k < 4; ++k)
        {
            bytes[12 + k] = (uint8_t)(crc >> (8 * k));
        }
    }
    maudSignalAnalysisDef def = maudDefaultSignalAnalysisDef();
    def.bytes = bytes;
    def.byteCount = count;
    maudSignalAnalysis* analysis = nullptr;
    maudResult result = maudLoadSignalAnalysis(&def, &analysis);
    EXPECT(result == maud_success || result == maud_errorFormat || result == maud_errorVersion ||
               (result == maud_errorInvalid && count == 0),
           "a refusal names the bytes' fault: %d", (int)result);
    EXPECT((result == maud_success) == (analysis != nullptr), "made only on success");
    if (analysis != nullptr)
    {
        Read(analysis);
        maudDestroySignalAnalysis(analysis);
    }
    free(bytes);
    return 0;
}
