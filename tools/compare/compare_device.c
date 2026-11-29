// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The device path against miniaudio: a stereo 48 kHz float output on the
// default device, 480-frame periods, whose callback only writes silence,
// through PulseAudio for both (miniaudio has no PipeWire backend), and
// through PipeWire for maul-audio alone. The cost is the audio thread's
// CPU time between one callback's return and the next one's entry: the
// library's period loop and the platform client's work for it, without
// the host's callback. Run against a private server (run.sh starts one
// with tools/pipewire_daemon.sh).
//
//     compare_device maul-pulse|maul-pipewire|miniaudio-pulse [seconds]
//
// Prints the case, the mean CPU time per period in microseconds, and its
// share of one core at the period's 10 ms.

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "miniaudio.h"

#include "maul-audio/context.h"
#include "maul-audio/notification.h"
#include "maul-audio/stream.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RATE   48000
#define PERIOD 480

static int64_t ThreadNanoseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

// The audio thread's time outside the callback, summed over the periods
// after the first second (the stream's start and the server's first
// adjustments left out).
static int64_t s_lastExit;
static int64_t s_outside;
static _Atomic(int64_t) s_periods;
static int64_t s_counted;
static int64_t s_countedFrames;

// A callback of frames frames begins: the time since the last one left
// counts toward those frames.
static void Enter(uint32_t frames)
{
    int64_t now = ThreadNanoseconds();
    int64_t periods = atomic_load(&s_periods);
    if (periods > 100 && s_lastExit != 0)
    {
        s_outside += now - s_lastExit;
        s_countedFrames += frames;
        ++s_counted;
    }
}

static void Leave(void)
{
    atomic_fetch_add(&s_periods, 1);
    s_lastExit = ThreadNanoseconds();
}

static void MaulCallback(const maudStreamBlock* block, void* user)
{
    (void)user;
    Enter(block->frameCount);
    memset(block->output, 0, (size_t)block->frameCount * 2 * sizeof(float));
    Leave();
}

static void MiniaudioCallback(ma_device* device, void* output, const void* input, ma_uint32 frames)
{
    (void)device;
    (void)input;
    Enter(frames);
    memset(output, 0, (size_t)frames * 2 * sizeof(float));
    Leave();
}

static void Sleep10(void)
{
    struct timespec span = {0, 10000000};
    nanosleep(&span, NULL);
}

static int RunMaul(maudBackendKind backend, int seconds)
{
    maudContextDef def = maudDefaultContextDef();
    def.backend = backend;
    maudContext* context = NULL;
    if (maudCreateContext(&def, &context) != maud_success)
    {
        return 1;
    }
    maudStreamDef stream = maudDefaultStreamDef();
    stream.sampleRate = RATE;
    stream.ratePolicy = maud_ratePlatformConverted;
    stream.layout = maud_layoutStereo;
    stream.periodFrames = PERIOD;
    stream.callback = MaulCallback;
    maudStreamId id = {0, 0};
    if (maudCreateStream(context, &stream, &id) != maud_success ||
        maudStream_Start(context, id) != maud_success)
    {
        return 1;
    }
    for (int step = 0; step < seconds * 100; ++step)
    {
        maudNotification ignored;
        while (maudContext_NextNotification(context, &ignored) == maud_success)
        {
        }
        Sleep10();
    }
    (void)maudDestroyStream(context, id);
    (void)maudDestroyContext(context);
    return 0;
}

static int RunMiniaudio(int seconds)
{
    ma_backend backends[1] = {ma_backend_pulseaudio};
    ma_context context;
    if (ma_context_init(backends, 1, NULL, &context) != MA_SUCCESS)
    {
        return 1;
    }
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = RATE;
    config.periodSizeInFrames = PERIOD;
    config.dataCallback = MiniaudioCallback;
    ma_device device;
    if (ma_device_init(&context, &config, &device) != MA_SUCCESS ||
        ma_device_start(&device) != MA_SUCCESS)
    {
        return 1;
    }
    for (int step = 0; step < seconds * 100; ++step)
    {
        Sleep10();
    }
    ma_device_uninit(&device);
    ma_context_uninit(&context);
    return 0;
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "usage: %s maul-pulse|maul-pipewire|miniaudio-pulse [seconds]\n", argv[0]);
        return 2;
    }
    int seconds = argc > 2 ? atoi(argv[2]) : 10;
    int failed = strcmp(argv[1], "maul-pulse") == 0        ? RunMaul(maud_backendPulse, seconds)
                 : strcmp(argv[1], "maul-pipewire") == 0   ? RunMaul(maud_backendPipewire, seconds)
                 : strcmp(argv[1], "miniaudio-pulse") == 0 ? RunMiniaudio(seconds)
                                                           : 2;
    if (failed != 0 || s_counted == 0)
    {
        printf("%s refused\n", argv[1]);
        return 1;
    }
    // Per 480 frames, 10 ms, whatever size the callbacks came in.
    double micro = (double)s_outside / ((double)s_countedFrames / PERIOD) / 1000.0;
    printf("%s us %.3f share %.4f callbacks %lld frames %lld\n", argv[1], micro,
           micro / 10000.0 * 100.0, (long long)s_counted, (long long)s_countedFrames);
    return 0;
}
