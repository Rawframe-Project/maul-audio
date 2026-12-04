// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Shifts a WAV file's pitch and keeps its duration:
// `sample_pitch <in.wav> <out.wav> <semitones> [window]`. The input is
// 16-bit PCM, mono or stereo, at any rate from 8 kHz to 384 kHz; the
// output is the same format and length, the shifter's latency taken off
// the start. No device is opened; it uses the base alone.

#define _CRT_SECURE_NO_WARNINGS

#include "maul-audio/pitch.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK 480

// The whole file into memory; nullptr when it cannot be read.
static uint8_t* ReadFile(const char* path, size_t* sizeOut)
{
    FILE* file = fopen(path, "rb");
    if (file == nullptr || fseek(file, 0, SEEK_END) != 0)
    {
        if (file != nullptr)
        {
            fclose(file);
        }
        return nullptr;
    }
    long size = ftell(file);
    uint8_t* bytes = size > 0 ? malloc((size_t)size) : nullptr;
    bool read = bytes != nullptr && fseek(file, 0, SEEK_SET) == 0 &&
                fread(bytes, 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    if (!read)
    {
        free(bytes);
        return nullptr;
    }
    *sizeOut = (size_t)size;
    return bytes;
}

static uint32_t Get16(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t Get32(const uint8_t* p)
{
    return Get16(p) | Get16(p + 2) << 16;
}

typedef struct Wav
{
    uint32_t rate;
    uint32_t channels;
    uint32_t frames;
    const uint8_t* samples;
} Wav;

// A 16-bit PCM WAV's format and samples, its chunks walked in turn.
static bool ParseWav(const uint8_t* bytes, size_t size, Wav* wav)
{
    if (size < 12 || memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WAVE", 4) != 0)
    {
        return false;
    }
    bool format = false;
    for (size_t at = 12; at + 8 <= size;)
    {
        uint32_t length = Get32(bytes + at + 4);
        const uint8_t* body = bytes + at + 8;
        if (length > size - at - 8)
        {
            return false;
        }
        if (memcmp(bytes + at, "fmt ", 4) == 0 && length >= 16)
        {
            format = Get16(body) == 1 && Get16(body + 14) == 16;
            wav->channels = Get16(body + 2);
            wav->rate = Get32(body + 4);
        }
        else if (memcmp(bytes + at, "data", 4) == 0 && format && wav->channels > 0)
        {
            wav->frames = length / (2 * wav->channels);
            wav->samples = body;
            return wav->channels <= 2;
        }
        at += 8 + (size_t)length + (length & 1);
    }
    return false;
}

static void Put16(FILE* file, uint32_t value)
{
    fputc((int)(value & 0xFF), file);
    fputc((int)((value >> 8) & 0xFF), file);
}

static void Put32(FILE* file, uint32_t value)
{
    Put16(file, value & 0xFFFF);
    Put16(file, value >> 16);
}

// A canonical WAV header for frames of 16-bit PCM.
static void WriteHeader(FILE* file, const Wav* wav)
{
    uint32_t block = 2 * wav->channels;
    uint32_t data = wav->frames * block;
    fwrite("RIFF", 1, 4, file);
    Put32(file, 36 + data);
    fwrite("WAVEfmt ", 1, 8, file);
    Put32(file, 16);
    Put16(file, 1);
    Put16(file, wav->channels);
    Put32(file, wav->rate);
    Put32(file, wav->rate * block);
    Put16(file, block);
    Put16(file, 16);
    fwrite("data", 1, 4, file);
    Put32(file, data);
}

static int16_t ToPcm(float value)
{
    float clipped = value > 1.0f ? 1.0f : (value < -1.0f ? -1.0f : value);
    return (int16_t)lrintf(clipped * 32767.0f);
}

// Shifts the input a block at a time, the input followed by the latency
// in silence, and writes all but the first latency frames out.
static bool Shift(maudPitchShifter* shifter, float semitones, const Wav* wav, FILE* out)
{
    uint32_t latency = 0;
    if (maudPitchShifter_GetLatency(shifter, &latency) != maud_success)
    {
        return false;
    }
    maudPitchShiftParams params = {.semitones = semitones};
    float block[BLOCK * 2];
    uint64_t total = (uint64_t)wav->frames + latency;
    for (uint64_t done = 0; done < total;)
    {
        uint32_t run = total - done < BLOCK ? (uint32_t)(total - done) : BLOCK;
        for (uint32_t i = 0; i < run * wav->channels; ++i)
        {
            uint64_t sample = done * wav->channels + i;
            bool inside = sample < (uint64_t)wav->frames * wav->channels;
            int16_t pcm = inside ? (int16_t)Get16(wav->samples + 2 * sample) : 0;
            block[i] = (float)pcm / 32768.0f;
        }
        if (maudPitchShifter_Process(shifter, &params, block, block, run) != maud_success)
        {
            return false;
        }
        for (uint32_t i = 0; i < run; ++i)
        {
            for (uint32_t c = 0; c < wav->channels && done + i >= latency; ++c)
            {
                Put16(out, (uint16_t)ToPcm(block[i * wav->channels + c]));
            }
        }
        done += run;
    }
    return true;
}

int main(int argc, char** argv)
{
    if (argc != 4 && argc != 5)
    {
        fprintf(stderr, "usage: %s <in.wav> <out.wav> <semitones> [window]\n", argv[0]);
        return 2;
    }
    size_t size = 0;
    uint8_t* bytes = ReadFile(argv[1], &size);
    Wav wav = {0};
    if (bytes == nullptr || !ParseWav(bytes, size, &wav))
    {
        fprintf(stderr, "%s is not a 16-bit PCM WAV of one or two channels\n", argv[1]);
        free(bytes);
        return 1;
    }
    maudPitchShifterDef def = maudDefaultPitchShifterDef();
    def.sampleRate = wav.rate;
    def.layout = wav.channels == 1 ? maud_layoutMono : maud_layoutStereo;
    def.windowSize = argc == 5 ? (uint32_t)strtoul(argv[4], nullptr, 10) : 2048;
    maudPitchShifter* shifter = nullptr;
    maudResult result = maudCreatePitchShifter(&def, &shifter);
    FILE* out = result == maud_success ? fopen(argv[2], "wb") : nullptr;
    if (out == nullptr)
    {
        fprintf(stderr, "cannot start: %s\n", maudGetResultName(result));
        maudDestroyPitchShifter(shifter);
        free(bytes);
        return 1;
    }
    WriteHeader(out, &wav);
    bool shifted = Shift(shifter, strtof(argv[3], nullptr), &wav, out);
    bool closed = fclose(out) == 0;
    maudDestroyPitchShifter(shifter);
    free(bytes);
    if (!shifted || !closed)
    {
        fprintf(stderr, "the shift failed: check the semitones (-24 to 24) and the window\n");
        return 1;
    }
    return 0;
}
