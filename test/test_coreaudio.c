// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The CoreAudio backend against the BlackHole virtual device, with the
// macOS runners' null device as the other output the default moves to.
// Without both the test is skipped, unless MAUD_REQUIRE_COREAUDIO is set
// (the macOS CI cell, which installs BlackHole). Only with that variable
// set does it change the system's default output: it makes BlackHole the
// default, moves the default to the null device and back, and gives the
// default back at its end; and only then does it open inputs other than
// BlackHole's, which on a developer's Mac are its real microphones. (Any
// capture, BlackHole's too, asks once for microphone access for the
// program that runs the suite.) A run that does not finish (a crash, a
// timeout, an interrupt) leaves BlackHole the default; System Settings >
// Sound > Output restores it. Without the variable it leaves the default
// alone, plays on BlackHole by its key, opens no other input, and leaves
// out the checks of the default, its moves and the inputs apart, saying
// so. A 7.1 stream plays into BlackHole's 16-channel device, whose
// channels are not in WAV's order, where it is installed, as in CI.

#include "test_clock.h"
#include "test_harness.h"
#include "test_wait.h"

#include "maul-audio/context.h"
#include "maul-audio/device.h"
#include "maul-audio/notification.h"
#include "maul-audio/objects.h"
#include "maul-audio/stream.h"

#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define BLACKHOLE_UID "BlackHole2ch_UID"
// BlackHole's 16-channel device, which labels its channels in Core
// Audio's label order from Left: L R C LFE Ls Rs Lc Rc Cs Lsd Rsd and on.
#define BLACKHOLE16_UID "BlackHole16ch_UID"
// The macOS runners' own virtual device, at 44.1 kHz where BlackHole
// runs at 48 kHz.
#define NULL_DEVICE_UID "NullAudioDevice_UID"
// The aggregate device the test makes and destroys, over BlackHole.
#define AGGREGATE_UID "maud-test-aggregate"

typedef struct Blocks
{
    atomic_uint count;
    atomic_uint wrongSize;
    atomic_uint onControl;
    uint32_t periodFrames;
    // Output: the level each sample plays at. Input: the loudest sample
    // captured, in thousandths.
    float level;
    atomic_uint loudest;
    // The block at which the callback stalls for 300 ms, or 0.
    uint32_t stallAt;
} Blocks;

static pthread_t s_control;

static void Drain(maudContext* context)
{
    maudNotification ignored;
    while (maudContext_NextNotification(context, &ignored) == maud_success)
    {
    }
}

static double Now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

// The device whose UID is uid, or kAudioObjectUnknown.
static AudioObjectID DeviceOfUid(const char* uid)
{
    CFStringRef text = CFStringCreateWithCString(kCFAllocatorDefault, uid, kCFStringEncodingUTF8);
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
                                          kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    OSStatus found = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(text),
                                                (const void*)&text, &size, &device);
    CFRelease(text);
    return found == noErr ? device : kAudioObjectUnknown;
}

// Makes the device whose UID is uid the system's default output; false
// when it is not there.
static bool MakeDefaultOutput(const char* uid)
{
    AudioObjectID device = DeviceOfUid(uid);
    if (device == kAudioObjectUnknown)
    {
        return false;
    }
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyDefaultOutputDevice,
                                          kAudioObjectPropertyScopeGlobal, 0};
    return AudioObjectSetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr,
                                      sizeof(device), &device) == noErr;
}

// Whether this run may change the system's default output and open
// inputs other than BlackHole's: only where MAUD_REQUIRE_COREAUDIO is set.
static bool s_required;

// The UID of the system's default output into uid, or an empty string
// when there is none. A UID, not the device's id, since the audio
// server's restart gives its devices new ids.
static void DefaultOutputUid(char* uid, size_t size)
{
    uid[0] = '\0';
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyDefaultOutputDevice,
                                          kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 bytes = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &bytes,
                                   &device) != noErr ||
        device == kAudioObjectUnknown)
    {
        return;
    }
    address.mSelector = kAudioDevicePropertyDeviceUID;
    CFStringRef text = nullptr;
    bytes = sizeof(text);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &bytes, &text) != noErr ||
        text == nullptr)
    {
        return;
    }
    if (!CFStringGetCString(text, uid, (CFIndex)size, kCFStringEncodingUTF8))
    {
        uid[0] = '\0';
    }
    CFRelease(text);
}

static void CountBlocks(const maudStreamBlock* block, void* user)
{
    Blocks* blocks = user;
    if (pthread_equal(pthread_self(), s_control))
    {
        atomic_fetch_add(&blocks->onControl, 1);
    }
    if (block->frameCount != blocks->periodFrames)
    {
        atomic_fetch_add(&blocks->wrongSize, 1);
    }
    uint32_t samples = block->frameCount * 2;
    for (uint32_t i = 0; block->output != nullptr && i < samples; ++i)
    {
        block->output[i] = blocks->level;
    }
    for (uint32_t i = 0; block->input != nullptr && i < samples; ++i)
    {
        float sample = block->input[i] < 0.0f ? -block->input[i] : block->input[i];
        unsigned level = (unsigned)(sample * 1000.0f);
        if (level > atomic_load(&blocks->loudest))
        {
            atomic_store(&blocks->loudest, level);
        }
    }
    if (blocks->stallAt != 0 && atomic_load(&blocks->count) == blocks->stallAt)
    {
        // hygiene: stalls the callback past the buffer so the device underruns
        Pause(300);
    }
    atomic_fetch_add(&blocks->count, 1);
}

static bool WaitForBlocks(maudContext* context, const Blocks* blocks, uint32_t count)
{
    POLL_UNTIL(5000, "the stream's blocks", Drain(context), atomic_load(&blocks->count) >= count);
    return atomic_load(&blocks->count) >= count;
}

// At most 2% above the expected rate and 6% below.
static bool Within(double rate, double expected)
{
    return rate > expected * 0.94 && rate < expected * 1.02;
}

// The stream's rate against the expected one: the best of up to five
// windows of a second, since a loaded machine's stalls only lower a
// window's count, up to the first at the expected rate.
static double MeasureRate(const maudContext* context, maudStreamId stream, double expected)
{
    double best = 0.0;
    for (int window = 0; window < 5 && !Within(best, expected); ++window)
    {
        uint64_t first = 0;
        uint64_t last = 0;
        double start = Now();
        CHECK(maudStream_GetPosition(context, stream, &first) == maud_success, "position");
        // hygiene: a second's window of the stream's frames against the wall clock
        Pause(1000);
        CHECK(maudStream_GetPosition(context, stream, &last) == maud_success, "position");
        double rate = (double)(last - first) / (Now() - start);
        best = rate > best ? rate : best;
    }
    return best;
}

// Whether the stream runs at the expected rate; the rate printed when not.
static bool RunsAt(const maudContext* context, maudStreamId stream, double expected)
{
    double rate = MeasureRate(context, stream, expected);
    bool within = Within(rate, expected);
    if (!within)
    {
        fprintf(stderr, "measured %.0f frames/s, expected %.0f\n", rate, expected);
    }
    return within;
}

// Destroys a stream, naming the result when it fails.
static bool Destroy(maudContext* context, maudStreamId stream)
{
    maudResult result = maudDestroyStream(context, stream);
    if (result != maud_success)
    {
        fprintf(stderr, "maudDestroyStream: %s\n", maudGetResultName(result));
    }
    return result == maud_success;
}

static maudStreamId OpenStream(maudContext* context, maudStreamDef* def, Blocks* blocks)
{
    def->periodFrames = 256;
    def->callback = CountBlocks;
    def->user = blocks;
    blocks->periodFrames = 256;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, def, &stream) == maud_success, "create");
    return stream;
}

// Prints every device, so a failing run shows what the machine has, and
// checks each is listed once a direction.
static void ListDevices(const maudContext* context, maudDirection direction)
{
    maudDeviceId ids[32];
    uint32_t count = 0;
    char keys[32][128] = {{0}};
    CHECK(maudContext_GetDevices(context, direction, ids, 32, &count) == maud_success, "list");
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        char name[128] = {0};
        char* key = keys[i];
        size_t length = 0;
        maudDeviceInfo info = {0};
        CHECK(maudDevice_GetName(context, ids[i], name, sizeof(name) - 1, &length) ==
                      maud_success &&
                  maudDevice_GetKey(context, ids[i], key, sizeof(keys[i]) - 1, &length) ==
                      maud_success &&
                  maudDevice_GetInfo(context, ids[i], &info) == maud_success,
              "describe");
        for (uint32_t j = 0; j < i; ++j)
        {
            CHECK(strcmp(keys[j], key) != 0, "listed once");
        }
        printf("%s: %s [%s] %u Hz (%u to %u), layout %u, form %u\n",
               direction == maud_directionOutput ? "output" : "input", name, key,
               info.nativeSampleRate, info.minSampleRate, info.maxSampleRate,
               (unsigned)info.nativeLayout, (unsigned)info.form);
        CHECK(info.form <= maud_formDigital, "a known form");
    }
}

static maudDeviceId FindByKey(const maudContext* context, maudDirection direction, const char* uid)
{
    maudDeviceId ids[32];
    uint32_t count = 0;
    CHECK(maudContext_GetDevices(context, direction, ids, 32, &count) == maud_success, "list");
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        char key[128] = {0};
        size_t length = 0;
        if (maudDevice_GetKey(context, ids[i], key, sizeof(key) - 1, &length) == maud_success &&
            strcmp(key, uid) == 0)
        {
            return ids[i];
        }
    }
    return (maudDeviceId){0, 0};
}

// What a stream that follows the default plays on: the default, made
// BlackHole, where the run may change it; BlackHole by its key otherwise.
static maudDeviceId PlainOutput(const maudContext* context)
{
    return s_required ? (maudDeviceId){0, 0}
                      : FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
}

static void TestDevices(maudContext* context)
{
    ListDevices(context, maud_directionOutput);
    ListDevices(context, maud_directionInput);
    maudDeviceId output = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceId input = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    CHECK(output.index1 != 0 && input.index1 != 0, "BlackHole both ways, keyed by its UID");
    maudDeviceInfo info = {0};
    char name[128] = {0};
    size_t length = 0;
    CHECK(maudDevice_GetInfo(context, output, &info) == maud_success &&
              info.nativeLayout == maud_layoutStereo && info.nativeSampleRate >= 8000 &&
              info.minSampleRate < info.nativeSampleRate &&
              info.maxSampleRate > info.nativeSampleRate,
          "stereo, its nominal rate inside the wider range it runs at");
    CHECK(info.form == maud_formUnknown, "a virtual device leads nowhere known");
    CHECK(maudDevice_GetName(context, output, name, sizeof(name) - 1, &length) == maud_success &&
              strcmp(name, "BlackHole 2ch") == 0,
          "its name, not its UID");
    for (maudDeviceRole role = maud_roleGeneral; s_required && role <= maud_roleCommunications;
         ++role)
    {
        maudDeviceId current = {0, 0};
        CHECK(maudContext_GetDefaultDevice(context, maud_directionOutput, role, &current) ==
                      maud_success &&
                  current.index1 == output.index1 && current.generation == output.generation,
              "the default output for both roles");
    }
}

static void TestOutputStream(maudContext* context)
{
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, FindByKey(context, maud_directionOutput, BLACKHOLE_UID),
                             &info) == maud_success,
          "BlackHole");
    double nominal = (double)info.nativeSampleRate;
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = PlainOutput(context);
    maudStreamId stream = OpenStream(context, &def, &blocks);
    maudStreamFormat format;
    CHECK(maudStream_GetFormat(context, stream, &format) == maud_success &&
              format.sampleRate == info.nativeSampleRate,
          "native at the nominal rate");
    // hygiene: gives a callback before the start 100 ms to show
    Pause(100);
    CHECK(atomic_load(&blocks.count) == 0, "nothing before start");
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 20), "blocks arrive");
    CHECK(atomic_load(&blocks.wrongSize) == 0, "in whole periods");
    CHECK(atomic_load(&blocks.onControl) == 0, "on the IO thread");
    CHECK(RunsAt(context, stream, nominal), "at its rate");
    CHECK(StreamClockIsSound(context, stream, true, true, Pause),
          "its clock maps frames to host time");
    CHECK(maudStream_Stop(context, stream) == maud_success, "stop");
    uint32_t stopped = atomic_load(&blocks.count);
    uint64_t before = 0;
    uint64_t after = 0;
    CHECK(maudStream_GetPosition(context, stream, &before) == maud_success, "position");
    // hygiene: gives a stopped device 100 ms in which its position would move
    Pause(100);
    CHECK(maudStream_GetPosition(context, stream, &after) == maud_success, "position");
    CHECK(atomic_load(&blocks.count) == stopped, "no callbacks once stopped");
    CHECK(after == before, "the device stops with the stream");
    CHECK(maudStream_Start(context, stream) == maud_success, "start again");
    CHECK(WaitForBlocks(context, &blocks, stopped + 20), "it runs again");
    CHECK(Destroy(context, stream), "destroy while running");
    double other = info.nativeSampleRate == 44100 ? 48000.0 : 44100.0;
    def = maudDefaultStreamDef();
    def.device = PlainOutput(context);
    def.ratePolicy = maud_rateRequired;
    def.sampleRate = (uint32_t)other;
    def.callback = CountBlocks;
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported,
          "a required rate the device does not run at");
    Blocks converted = {0};
    def.ratePolicy = maud_ratePlatformConverted;
    stream = OpenStream(context, &def, &converted);
    CHECK(maudStream_Start(context, stream) == maud_success, "start converted");
    CHECK(WaitForBlocks(context, &converted, 10), "it runs");
    CHECK(RunsAt(context, stream, other), "at its own rate");
    CHECK(Destroy(context, stream), "destroy");
    def = maudDefaultStreamDef();
    def.callback = CountBlocks;
    def.mode = maud_modePull;
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported, "no pull mode");
}

// What the library told of a move to device: the default, the stream's
// move and its new rate.
typedef struct Move
{
    bool defaulted;
    bool moved;
    bool reformatted;
} Move;

static void NoteMove(maudContext* context, maudStreamId stream, maudDeviceId device, Move* move)
{
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        bool here =
            record.device.index1 == device.index1 && record.device.generation == device.generation;
        move->defaulted = move->defaulted || (record.kind == maud_notifyDefaultChanged && here &&
                                              record.direction == maud_directionOutput);
        move->moved = move->moved || (record.kind == maud_notifyStreamMoved && here &&
                                      record.stream.index1 == stream.index1);
        move->reformatted = move->reformatted || (record.kind == maud_notifyStreamFormatChanged &&
                                                  record.stream.index1 == stream.index1);
    }
}

// Waits up to three seconds for the system's default output to reach
// the library: the default, the stream's move and, when the rate
// differs, its new rate.
static bool WaitForMove(maudContext* context, maudStreamId stream, maudDeviceId device,
                        bool rateChanges)
{
    Move move = {.reformatted = !rateChanges};
    POLL_UNTIL(3000, "the default, the stream's move and its new rate",
               NoteMove(context, stream, device, &move),
               move.defaulted && move.moved && move.reformatted);
    bool defaulted = move.defaulted;
    bool moved = move.moved;
    bool reformatted = move.reformatted;
    if (!(defaulted && moved && reformatted))
    {
        fprintf(stderr, "default %d, moved %d, new rate %d\n", defaulted, moved, reformatted);
    }
    return defaulted && moved && reformatted;
}

// A stream on the default follows the system's default output to a
// device at another rate, and back.
static void TestDefaultMoves(maudContext* context)
{
    maudDeviceId blackhole = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceId other = FindByKey(context, maud_directionOutput, NULL_DEVICE_UID);
    maudDeviceInfo info = {0};
    CHECK(other.index1 != 0 && maudDevice_GetInfo(context, other, &info) == maud_success,
          "the runner's null device");
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    maudStreamId stream = OpenStream(context, &def, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 10), "it plays");
    CHECK(MakeDefaultOutput(NULL_DEVICE_UID), "the null device made the default");
    CHECK(WaitForMove(context, stream, other, true), "the stream follows the default");
    maudStreamFormat format;
    CHECK(maudStream_GetFormat(context, stream, &format) == maud_success &&
              format.sampleRate == info.nativeSampleRate,
          "at the new device's rate");
    CHECK(WaitForBlocks(context, &blocks, atomic_load(&blocks.count) + 20), "it plays there");
    CHECK(RunsAt(context, stream, (double)info.nativeSampleRate), "at that rate");
    CHECK(MakeDefaultOutput(BLACKHOLE_UID), "BlackHole the default again");
    CHECK(WaitForMove(context, stream, blackhole, true), "and back");
    CHECK(WaitForBlocks(context, &blocks, atomic_load(&blocks.count) + 20), "it plays again");
    CHECK(atomic_load(&blocks.wrongSize) == 0, "in whole periods throughout");
    CHECK(Destroy(context, stream), "destroy");
}

// Makes a private aggregate device over BlackHole named name, seen by
// this process only; returns its object, or kAudioObjectUnknown.
static AudioObjectID MakeAggregate(CFStringRef name)
{
    CFMutableDictionaryRef sub = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(sub, CFSTR(kAudioSubDeviceUIDKey), CFSTR(BLACKHOLE_UID));
    const void* subs[1] = {sub};
    CFArrayRef list = CFArrayCreate(kCFAllocatorDefault, subs, 1, &kCFTypeArrayCallBacks);
    int one = 1;
    CFNumberRef isPrivate = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &one);
    CFMutableDictionaryRef description = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(description, CFSTR(kAudioAggregateDeviceUIDKey), CFSTR(AGGREGATE_UID));
    CFDictionarySetValue(description, CFSTR(kAudioAggregateDeviceNameKey), name);
    CFDictionarySetValue(description, CFSTR(kAudioAggregateDeviceSubDeviceListKey), list);
    CFDictionarySetValue(description, CFSTR(kAudioAggregateDeviceIsPrivateKey), isPrivate);
    AudioObjectID aggregate = kAudioObjectUnknown;
    OSStatus status = AudioHardwareCreateAggregateDevice(description, &aggregate);
    CFRelease(description);
    CFRelease(isPrivate);
    CFRelease(list);
    CFRelease(sub);
    if (status != noErr)
    {
        fprintf(stderr, "AudioHardwareCreateAggregateDevice: %d\n", (int)status);
    }
    return status == noErr ? aggregate : kAudioObjectUnknown;
}

// Drains notifications until one of kind about device (by key, when
// added) or stream arrives, stopping at it; returns its device id, or
// the null id.
static maudDeviceId DrainToKind(maudContext* context, maudNotificationKind kind,
                                maudStreamId stream)
{
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        bool aggregate = false;
        char key[128] = {0};
        size_t length = 0;
        if (record.kind == maud_notifyDeviceAdded)
        {
            aggregate = maudDevice_GetKey(context, record.device, key, sizeof(key) - 1, &length) ==
                            maud_success &&
                        strcmp(key, AGGREGATE_UID) == 0 && record.direction == maud_directionOutput;
        }
        bool streamMatches = record.stream.index1 == stream.index1 && stream.index1 != 0;
        if (record.kind == kind && (aggregate || streamMatches || kind == maud_notifyDeviceRemoved))
        {
            return record.device.index1 != 0 ? record.device : (maudDeviceId){1, 0};
        }
    }
    return (maudDeviceId){0, 0};
}

// Drains notifications for up to three seconds until one of kind about
// device (by key, when added) or stream arrives; returns its device id.
static maudDeviceId WaitFor(maudContext* context, maudNotificationKind kind, maudStreamId stream)
{
    maudDeviceId found = {0, 0};
    POLL_UNTIL(3000, "a notification of the kind asked for",
               found = DrainToKind(context, kind, stream), found.index1 != 0);
    if (found.index1 == 0)
    {
        fprintf(stderr, "no notification of kind %u\n", (unsigned)kind);
    }
    return found;
}

static maudSuspendReason Suspension(const maudContext* context, maudStreamId stream)
{
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success, "status");
    return status.suspension;
}

// A stream bound to a device that goes away is suspended and silent.
// The device comes back under the same UID as a new id, and the stream
// stays where it was opened, lost.
static void TestHotplug(maudContext* context)
{
    AudioObjectID aggregate = MakeAggregate(CFSTR("Maud test aggregate"));
    CHECK(aggregate != kAudioObjectUnknown, "an aggregate device made");
    maudStreamId none = {0, 0};
    maudDeviceId device = WaitFor(context, maud_notifyDeviceAdded, none);
    CHECK(device.index1 != 0, "it appears, keyed by its UID");
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = device;
    maudStreamId stream = OpenStream(context, &def, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start on it");
    CHECK(WaitForBlocks(context, &blocks, 20), "it plays");
    CHECK(AudioHardwareDestroyAggregateDevice(aggregate) == noErr, "the device destroyed");
    CHECK(WaitFor(context, maud_notifyStreamSuspended, stream).index1 != 0, "the stream suspends");
    CHECK(Suspension(context, stream) == maud_suspendDeviceLost, "for the lost device");
    uint32_t lost = atomic_load(&blocks.count);
    // hygiene: gives a lost stream 200 ms in which a callback would show
    Pause(200);
    CHECK(atomic_load(&blocks.count) == lost, "silent while lost");
    aggregate = MakeAggregate(CFSTR("Maud test aggregate"));
    CHECK(aggregate != kAudioObjectUnknown, "the device made again");
    maudDeviceId again = WaitFor(context, maud_notifyDeviceAdded, none);
    CHECK(again.index1 != 0 &&
              (again.index1 != device.index1 || again.generation != device.generation),
          "it comes back as a new id");
    // hygiene: gives the lost stream 200 ms in which a wrong resume would show
    Pause(200);
    CHECK(Suspension(context, stream) == maud_suspendDeviceLost, "the stream stays lost");
    CHECK(atomic_load(&blocks.count) == lost, "and silent");
    CHECK(Destroy(context, stream), "destroy");
    CHECK(AudioHardwareDestroyAggregateDevice(aggregate) == noErr, "the device destroyed again");
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, none).index1 != 0, "it disappears");
}

// A device whose name runs past the 255 bytes the backend reads is named
// that name cut after the last whole character, not by its UID. A name
// holding a surrogate without its pair cannot be made this way:
// coreaudiod cuts an aggregate's name at it. test_utf8 covers the U+FFFD
// that ReadName's encoding gives it.
static void TestLongName(maudContext* context)
{
    // "Maud", then U+00E9, two bytes each: 316 bytes, of which "Maud"
    // and 125 accents fit 255.
    UniChar units[160];
    CFIndex count = 0;
    for (const char* head = "Maud"; *head != '\0'; ++head)
    {
        units[count++] = (UniChar)*head;
    }
    while (count < 160)
    {
        units[count++] = 0x00E9;
    }
    CFStringRef name = CFStringCreateWithCharacters(kCFAllocatorDefault, units, count);
    AudioObjectID aggregate = MakeAggregate(name);
    CFRelease(name);
    CHECK(aggregate != kAudioObjectUnknown, "an aggregate device with a long name");
    maudStreamId none = {0, 0};
    maudDeviceId device = WaitFor(context, maud_notifyDeviceAdded, none);
    char bytes[512] = {0};
    size_t length = 0;
    CHECK(device.index1 != 0 &&
              maudDevice_GetName(context, device, bytes, sizeof(bytes), &length) == maud_success,
          "it appears with a name");
    bool cut = length == 4 + 2 * 125 && memcmp(bytes, "Maud", 4) == 0;
    for (size_t i = 4; cut && i < length; i += 2)
    {
        cut = bytes[i] == '\xC3' && bytes[i + 1] == '\xA9';
    }
    CHECK(cut, "a long name cut after the last whole character, not the UID");
    if (!cut)
    {
        printf("the name listed, %zu bytes: %.*s\n", length, (int)length, bytes);
    }
    if (aggregate != kAudioObjectUnknown)
    {
        CHECK(AudioHardwareDestroyAggregateDevice(aggregate) == noErr, "the device destroyed");
        CHECK(WaitFor(context, maud_notifyDeviceRemoved, none).index1 != 0, "it disappears");
    }
}

// Drains and prints the notifications the restart brings.
static void PrintNotifications(maudContext* context)
{
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        printf("after the restart: notification %u, stream %u, device %u\n", (unsigned)record.kind,
               record.stream.index1, record.device.index1);
    }
}

// The audio server restarted under a running stream on the default
// (MAUD_TEST_COREAUDIO_RESTART names the command, as the macOS CI cell's
// `sudo killall coreaudiod`): the stream keeps playing and is not
// suspended; the hotplug test after it shows the context still hears
// the HAL. On the CI's BlackHole a lone stream then runs three to five
// times fast until another client starts the device, whether or not
// its unit is opened again, so the check is that it plays, not its
// rate.
static void TestServiceRestart(maudContext* context)
{
    const char* command = getenv("MAUD_TEST_COREAUDIO_RESTART");
    if (command == nullptr)
    {
        return;
    }
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    maudStreamId stream = OpenStream(context, &def, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 20), "it plays");
    CHECK(system(command) == 0, "the audio server restarted");
    // Each second for twenty, the blocks it played: again means more
    // than 100 in a second after the first (a 256-frame period at 48 kHz
    // makes about 188), not a few played before the server went.
    bool again = false;
    uint32_t last = atomic_load(&blocks.count);
    for (int second = 1; second <= 20 && !again; ++second)
    {
        STEP_FOR(1000, PrintNotifications(context));
        uint32_t now = atomic_load(&blocks.count);
        printf("second %d after the restart: %u blocks\n", second, now - last);
        again = second > 1 && now - last > 100;
        last = now;
    }
    CHECK(again, "the stream plays again");
    CHECK(Suspension(context, stream) == maud_suspendNone, "not suspended");
    CHECK(Destroy(context, stream), "destroy");
}

// BlackHole's input hears its output: a stream captures what another
// plays into it, at the device's rate, with a sound clock. A converted
// input at another rate is refused.
static void TestCapture(maudContext* context)
{
    maudDeviceId output = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceId input = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, input, &info) == maud_success, "BlackHole's input");
    Blocks played = {.level = 0.25f};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = output;
    maudStreamId player = OpenStream(context, &def, &played);
    Blocks heard = {0};
    def = maudDefaultStreamDef();
    def.direction = maud_directionInput;
    def.device = input;
    maudStreamId recorder = OpenStream(context, &def, &heard);
    maudStreamFormat format;
    CHECK(maudStream_GetFormat(context, recorder, &format) == maud_success &&
              format.sampleRate == info.nativeSampleRate,
          "capture at the device's rate");
    CHECK(maudStream_Start(context, player) == maud_success, "play");
    CHECK(maudStream_Start(context, recorder) == maud_success, "capture");
    CHECK(WaitForBlocks(context, &heard, 40), "captured blocks arrive");
    CHECK(atomic_load(&heard.wrongSize) == 0, "in whole periods");
    CHECK(atomic_load(&heard.onControl) == 0, "on the IO thread");
    CHECK(RunsAt(context, recorder, (double)info.nativeSampleRate), "at its rate");
    unsigned loudest = atomic_load(&heard.loudest);
    if (loudest < 200)
    {
        fprintf(stderr, "loudest captured sample %u thousandths\n", loudest);
    }
    CHECK(loudest >= 200, "it hears what plays into BlackHole");
    CHECK(StreamClockIsSound(context, recorder, false, true, Pause),
          "its clock maps frames to host time");
    CHECK(Destroy(context, recorder), "destroy the capture");
    CHECK(Destroy(context, player), "destroy the player");
    def.ratePolicy = maud_ratePlatformConverted;
    def.sampleRate = info.nativeSampleRate == 44100 ? 48000 : 44100;
    def.callback = CountBlocks;
    CHECK(maudCreateStream(context, &def, &recorder) == maud_errorUnsupported,
          "no converted capture at another rate");
}

// The most channels a channel test hears.
#define HEARD_CHANNELS 12u

// Output: each channel plays its own level, (c + 1) / 16. Input: the
// level of each channel in the last frame captured, in thousandths.
typedef struct Channels
{
    atomic_uint count;
    atomic_uint heard[HEARD_CHANNELS];
} Channels;

static void PlayChannels(const maudStreamBlock* block, void* user)
{
    Channels* channels = user;
    uint32_t count = maudGetLayoutChannelCount(block->layout);
    for (uint32_t f = 0; block->output != nullptr && f < block->frameCount; ++f)
    {
        for (uint32_t c = 0; c < count; ++c)
        {
            block->output[(size_t)f * count + c] = (float)(c + 1) / 16.0f;
        }
    }
    if (block->input != nullptr && block->frameCount > 0)
    {
        const float* last = block->input + (size_t)(block->frameCount - 1) * count;
        for (uint32_t c = 0; c < count && c < HEARD_CHANNELS; ++c)
        {
            atomic_store(&channels->heard[c], (unsigned)(fabsf(last[c]) * 1000.0f + 0.5f));
        }
    }
    atomic_fetch_add(&channels->count, 1);
}

// Whether a channel was heard at the level of the stream channel
// played, or silent for -1.
static bool HeardAs(const Channels* channels, uint32_t channel, int played)
{
    unsigned expected = played < 0 ? 0u : (unsigned)((float)(played + 1) / 16.0f * 1000.0f + 0.5f);
    unsigned heard = atomic_load(&channels->heard[channel]);
    return heard + 5u >= expected && heard <= expected + 5u;
}

// Each channel of a 7.1 stream reaches the device channel whose label
// names its speaker. BlackHole's 16-channel device has Ls and Rs on its
// channels 5 and 6 and the side directs Lsd and Rsd on 10 and 11, and no
// rear surrounds: so the stream's backs play on the surrounds and its
// sides on the side directs, where in order they would play on 7 and 8,
// left center and right center. A 7.1.4 capture hears the device's
// first 12 channels in order, since BlackHole has no top back right.
static void TestChannelLabels(maudContext* context)
{
    maudDeviceId output = FindByKey(context, maud_directionOutput, BLACKHOLE16_UID);
    maudDeviceId input = FindByKey(context, maud_directionInput, BLACKHOLE16_UID);
    if (output.index1 == 0 || input.index1 == 0)
    {
        CHECK(!s_required, "BlackHole 16ch, as MAUD_REQUIRE_COREAUDIO says");
        printf("no BlackHole 16ch: the channel labels are not checked\n");
        return;
    }
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, output, &info) == maud_success &&
              info.nativeLayout == maud_layout7Point1,
          "BlackHole 16ch's native layout: the 7.1 its labels name, not its count's none");
    Channels played = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = output;
    def.layout = maud_layout7Point1;
    def.periodFrames = 256;
    def.callback = PlayChannels;
    def.user = &played;
    maudStreamId player = {0, 0};
    CHECK(maudCreateStream(context, &def, &player) == maud_success, "a 7.1 stream on 16 channels");
    Channels heard = {0};
    def.direction = maud_directionInput;
    def.device = input;
    def.layout = maud_layout7Point1Point4;
    def.user = &heard;
    maudStreamId recorder = {0, 0};
    CHECK(maudCreateStream(context, &def, &recorder) == maud_success,
          "a 7.1.4 capture of the first 12");
    CHECK(maudStream_Start(context, player) == maud_success, "play");
    CHECK(maudStream_Start(context, recorder) == maud_success, "capture");
    POLL_UNTIL(5000, "40 captured blocks", Drain(context), atomic_load(&heard.count) >= 40);
    // Device channel d carries stream channel route[d].
    static const int route[HEARD_CHANNELS] = {0, 1, 2, 3, 4, 5, -1, -1, -1, 6, 7, -1};
    bool routed = true;
    for (uint32_t d = 0; d < HEARD_CHANNELS; ++d)
    {
        routed = routed && HeardAs(&heard, d, route[d]);
        printf("BlackHole 16ch channel %u: %u thousandths\n", d + 1, atomic_load(&heard.heard[d]));
    }
    CHECK(atomic_load(&heard.count) >= 40, "captured blocks arrive");
    CHECK(routed, "each 7.1 channel on the device channel its label names");
    CHECK(Destroy(context, recorder), "destroy the capture");
    CHECK(Destroy(context, player), "destroy the player");
}

// The other inputs: one at BlackHole's rate runs a duplex with the
// slip; one at another rate is refused, since CoreAudio's input side
// cannot convert and the library never changes a device's rate.
static void TestDuplexApart(maudContext* context, maudDeviceId output, maudDeviceId blackhole)
{
    maudDeviceInfo played = {0};
    CHECK(maudDevice_GetInfo(context, output, &played) == maud_success, "BlackHole's output");
    maudDeviceId inputs[32];
    uint32_t count = 0;
    CHECK(maudContext_GetDevices(context, maud_directionInput, inputs, 32, &count) == maud_success,
          "the inputs");
    uint32_t checked = 0;
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        maudDeviceInfo info = {0};
        if (inputs[i].index1 == blackhole.index1 ||
            maudDevice_GetInfo(context, inputs[i], &info) != maud_success)
        {
            continue;
        }
        Blocks apart = {.level = 0.0f};
        maudStreamDef def = maudDefaultStreamDef();
        def.direction = maud_directionDuplex;
        def.device = output;
        def.inputDevice = inputs[i];
        def.periodFrames = 256;
        def.callback = CountBlocks;
        def.user = &apart;
        apart.periodFrames = 256;
        maudStreamId stream = {0, 0};
        maudResult result = maudCreateStream(context, &def, &stream);
        if (info.nativeSampleRate != played.nativeSampleRate)
        {
            CHECK(result == maud_errorUnsupported, "an input at another rate is refused");
            checked++;
            continue;
        }
        CHECK(result == maud_success, "a duplex on two devices");
        maudStreamStatus status = {0};
        CHECK(maudStream_GetStatus(context, stream, &status) == maud_success &&
                  status.drift == maud_driftSlip,
              "two devices slip");
        CHECK(Destroy(context, stream), "destroy it");
        checked++;
    }
    if (checked == 0)
    {
        fprintf(stderr, "no second input device; the two-device duplex is not checked\n");
    }
}

// A duplex stream on BlackHole, whose output loops into its input: one
// device, one clock, and what the callback plays it hears back. On
// BlackHole's output and another device's input, two clocks: the slip.
static void TestDuplex(maudContext* context)
{
    Blocks both = {.level = 0.25f};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionDuplex;
    def.device = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    def.inputDevice = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    maudStreamId stream = OpenStream(context, &def, &both);
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.drift == maud_driftNone,
          "one device, one clock");
    CHECK(maudStream_Start(context, stream) == maud_success, "start the duplex");
    CHECK(WaitForBlocks(context, &both, 80), "duplex blocks arrive");
    CHECK(atomic_load(&both.wrongSize) == 0, "in whole periods");
    unsigned loudest = atomic_load(&both.loudest);
    if (loudest < 200)
    {
        fprintf(stderr, "loudest duplex input %u thousandths\n", loudest);
    }
    CHECK(loudest >= 200, "it hears what it plays");
    CHECK(Destroy(context, stream), "destroy the duplex");
    if (s_required)
    {
        TestDuplexApart(context, def.device, def.inputDevice);
    }
}

// A callback that stalls makes the device skip its cycles: an underrun
// for an output, an overrun for an input, each counted.
static void TestXruns(maudContext* context)
{
    for (int input = 0; input < 2; ++input)
    {
        Blocks blocks = {.stallAt = 30};
        maudStreamDef def = maudDefaultStreamDef();
        def.direction = input ? maud_directionInput : maud_directionOutput;
        def.device = FindByKey(context, def.direction, BLACKHOLE_UID);
        maudStreamId stream = OpenStream(context, &def, &blocks);
        CHECK(maudStream_Start(context, stream) == maud_success, "start");
        CHECK(WaitForBlocks(context, &blocks, 80), "past the stall");
        maudStreamStatus status = {0};
        CHECK(maudStream_GetStatus(context, stream, &status) == maud_success, "status");
        if (input ? status.overrunCount == 0 : status.underrunCount == 0)
        {
            fprintf(stderr, "xruns after a stall: %llu under, %llu over\n",
                    (unsigned long long)status.underrunCount,
                    (unsigned long long)status.overrunCount);
        }
        CHECK(input ? status.overrunCount >= 1 && status.underrunCount == 0
                    : status.underrunCount >= 1 && status.overrunCount == 0,
              "the stall counted by the stream's direction");
        CHECK(Destroy(context, stream), "destroy");
    }
}

// The process holding a device in hog mode, or -1.
static pid_t HogOwner(AudioObjectID device)
{
    AudioObjectPropertyAddress address = {kAudioDevicePropertyHogMode,
                                          kAudioObjectPropertyScopeGlobal, 0};
    pid_t owner = -2;
    UInt32 size = sizeof(owner);
    OSStatus status = AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &owner);
    return status == noErr ? owner : -2;
}

static bool Waits(const maudContext* context, maudStreamId stream)
{
    maudStreamStatus status = {0};
    return maudStream_GetStatus(context, stream, &status) == maud_success &&
           status.suspension == maud_suspendPlatform;
}

// Two exclusive streams that wait for the device of a third, which this
// destroys: they are tried side by side, and one takes the device while
// the other goes on waiting, until the first goes too. Hog mode is a
// toggle, so a second taker could give back what the first took.
static void TestExclusiveRivals(maudContext* context, maudStreamDef def, maudStreamId holder)
{
    AudioObjectID blackhole = DeviceOfUid(BLACKHOLE_UID);
    Blocks blocks[2] = {0};
    maudStreamId rivals[2];
    for (int i = 0; i < 2; ++i)
    {
        rivals[i] = OpenStream(context, &def, &blocks[i]);
        CHECK(maudStream_Start(context, rivals[i]) == maud_success && Waits(context, rivals[i]),
              "a rival waits for the device");
    }
    CHECK(Destroy(context, holder), "the holder goes");
    POLL_UNTIL(6000, "a rival to take the device", Drain(context),
               !Waits(context, rivals[0]) || !Waits(context, rivals[1]));
    // The other is tried again beside it, half a second after its last try.
    STEP_FOR(1000, Drain(context));
    int taker = Waits(context, rivals[0]) ? 1 : 0;
    CHECK(!Waits(context, rivals[taker]) && Waits(context, rivals[1 - taker]),
          "one takes it, the other goes on waiting");
    CHECK(HogOwner(blackhole) == getpid(), "and the device is held");
    CHECK(WaitForBlocks(context, &blocks[taker], 20), "the one that took it plays");
    CHECK(Destroy(context, rivals[taker]), "it goes");
    POLL_UNTIL(6000, "the other rival to take the device", Drain(context),
               !Waits(context, rivals[1 - taker]));
    CHECK(!Waits(context, rivals[1 - taker]) && HogOwner(blackhole) == getpid() &&
              WaitForBlocks(context, &blocks[1 - taker], 20),
          "the other takes it and plays");
    CHECK(Destroy(context, rivals[1 - taker]), "destroy it");
}

// An exclusive stream holds BlackHole in hog mode while it lives and
// plays through it; a second exclusive stream on it, even of this
// process, waits for it; a converted rate is refused outright.
static void TestExclusive(maudContext* context)
{
    AudioObjectID blackhole = DeviceOfUid(BLACKHOLE_UID);
    CHECK(HogOwner(blackhole) == -1, "BlackHole starts free");
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    def.share = maud_shareExclusive;
    maudStreamId stream = OpenStream(context, &def, &blocks);
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success && status.exclusive,
          "an exclusive stream says so");
    CHECK(HogOwner(blackhole) == getpid(), "and holds the device in hog mode");
    CHECK(maudStream_Start(context, stream) == maud_success && WaitForBlocks(context, &blocks, 20),
          "it plays");
    Blocks other = {0};
    maudStreamDef second = maudDefaultStreamDef();
    second.direction = maud_directionInput;
    second.device = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    second.share = maud_shareExclusive;
    second.callback = CountBlocks;
    second.user = &other;
    maudStreamId waiting = {0, 0};
    CHECK(maudCreateStream(context, &second, &waiting) == maud_success &&
              maudStream_GetStatus(context, waiting, &status) == maud_success &&
              status.suspension == maud_suspendPlatform,
          "a second exclusive stream on the held device waits");
    CHECK(HogOwner(blackhole) == getpid(), "which stays held");
    CHECK(Destroy(context, waiting) && HogOwner(blackhole) == getpid(),
          "also once the waiting one goes");
    TestExclusiveRivals(context, def, stream);
    maudStreamId refused = {0, 0};
    CHECK(HogOwner(blackhole) == -1, "the device is given back");
    second.ratePolicy = maud_ratePlatformConverted;
    second.direction = maud_directionOutput;
    second.device = def.device;
    second.sampleRate = 44100;
    CHECK(maudCreateStream(context, &second, &refused) == maud_errorUnsupported,
          "an exclusive stream does not convert");
}

// A duplex stream's callback on the IO thread: plays a 440 Hz tone at
// 0.25 and sums the square of what it hears from frame `from` on, for
// `span` frames.
typedef struct Tone
{
    atomic_uint count;
    double phase;
    uint64_t heard;
    uint64_t from;
    uint64_t span;
    double energy;
    uint64_t summed;
    // Input samples that are not finite or pass full scale, and frames
    // whose two channels differ.
    uint64_t wild;
    uint64_t uneven;
} Tone;

static void PlayTone(const maudStreamBlock* block, void* user)
{
    Tone* tone = user;
    double step = 2.0 * 3.141592653589793 * 440.0 / (double)block->sampleRate;
    for (uint32_t i = 0; i < block->frameCount; ++i)
    {
        float value = (float)(0.25 * sin(tone->phase));
        tone->phase = fmod(tone->phase + step, 2.0 * 3.141592653589793);
        block->output[2 * i] = value;
        block->output[2 * i + 1] = value;
        float left = block->input[2 * i];
        float right = block->input[2 * i + 1];
        tone->wild +=
            !isfinite(left) || fabsf(left) > 1.0f || !isfinite(right) || fabsf(right) > 1.0f;
        tone->uneven += left != right;
        if (tone->heard >= tone->from && tone->heard < tone->from + tone->span)
        {
            double sample = (double)block->input[2 * i];
            tone->energy += sample * sample;
            tone->summed++;
        }
        tone->heard++;
    }
    atomic_fetch_add(&tone->count, 1);
}

// What the UID of the device a voice-processing unit makes for itself
// begins with.
#define VOICE_UNIT_UID "VPAUAggregateAudioDevice"

// Whether the HAL has a device of a voice-processing unit's.
static bool HalHasVoiceUnitDevice(void)
{
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyDevices,
                                          kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID objects[64];
    UInt32 size = sizeof(objects);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                   objects) != noErr)
    {
        return false;
    }
    bool found = false;
    for (UInt32 i = 0; i < size / sizeof(objects[0]); ++i)
    {
        AudioObjectPropertyAddress key = {kAudioDevicePropertyDeviceUID,
                                          kAudioObjectPropertyScopeGlobal, 0};
        CFStringRef uid = nullptr;
        UInt32 bytes = sizeof(uid);
        if (AudioObjectGetPropertyData(objects[i], &key, 0, nullptr, &bytes, (void*)&uid) ==
                noErr &&
            uid != nullptr)
        {
            found = found || CFStringHasPrefix(uid, CFSTR(VOICE_UNIT_UID));
            CFRelease(uid);
        }
    }
    return found;
}

// Whether the context lists such a device, in either direction.
static bool ListsVoiceUnitDevice(const maudContext* context)
{
    bool listed = false;
    for (int input = 0; input < 2; ++input)
    {
        maudDeviceId ids[32];
        uint32_t count = 0;
        CHECK(maudContext_GetDevices(context, input ? maud_directionInput : maud_directionOutput,
                                     ids, 32, &count) == maud_success,
              "list");
        for (uint32_t i = 0; i < count && i < 32; ++i)
        {
            char key[128] = {0};
            size_t length = 0;
            listed = listed || (maudDevice_GetKey(context, ids[i], key, sizeof(key) - 1, &length) ==
                                    maud_success &&
                                strncmp(key, VOICE_UNIT_UID, strlen(VOICE_UNIT_UID)) == 0);
        }
    }
    return listed;
}

// The inputs the context lists.
static uint32_t InputCount(const maudContext* context)
{
    uint32_t count = 0;
    maudDeviceId ids[32];
    CHECK(maudContext_GetDevices(context, maud_directionInput, ids, 32, &count) == maud_success,
          "the inputs");
    return count;
}

// Runs a duplex stream on BlackHole and returns the level of what it heard
// over a second (the root mean square), or -1: from half a second in, or,
// voiced, from two, once the unit has learned the echo.
static double HeardLevel(maudContext* context, maudVoiceProcessing voice,
                         maudStreamStatus* statusOut)
{
    Tone tone = {.from = voice != maud_voiceNone ? 2 * 48000 : 48000 / 2, .span = 48000};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionDuplex;
    def.device = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    def.inputDevice = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    def.voice = voice;
    def.periodFrames = 256;
    def.callback = PlayTone;
    def.user = &tone;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success, "create a duplex");
    CHECK(maudStream_Start(context, stream) == maud_success, "start it");
    unsigned enough = (unsigned)((tone.from + tone.span) / def.periodFrames) + 1;
    POLL_UNTIL(10000, "the duplex to hear its second", Drain(context),
               atomic_load(&tone.count) >= enough);
    if (voice != maud_voiceNone)
    {
        CHECK(HalHasVoiceUnitDevice(), "the voice unit made a device of its own");
        CHECK(!ListsVoiceUnitDevice(context), "which is in no list");
    }
    CHECK(maudStream_GetStatus(context, stream, statusOut) == maud_success, "its status");
    CHECK(Destroy(context, stream), "destroy it");
    CHECK(tone.wild == 0, "every input sample is a sample");
    CHECK(tone.uneven == 0, "and both channels carry the same, as played or spread");
    if (tone.summed == 0)
    {
        fprintf(stderr, "no input heard in the window (%u blocks)\n", atomic_load(&tone.count));
        return -1.0;
    }
    return sqrt(tone.energy / (double)tone.summed);
}

// A voiced duplex stream on two devices, BlackHole's output and another
// input at its rate: the unit pairs them on its one clock, where the
// same stream unvoiced would slip.
static void TestVoiceApart(maudContext* context)
{
    maudDeviceId output = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceId blackhole = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    maudDeviceId inputs[32];
    uint32_t count = 0;
    CHECK(maudContext_GetDevices(context, maud_directionInput, inputs, 32, &count) == maud_success,
          "the inputs");
    maudDeviceId other = {0, 0};
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        maudDeviceInfo info = {0};
        if (inputs[i].index1 != blackhole.index1 &&
            maudDevice_GetInfo(context, inputs[i], &info) == maud_success &&
            info.nativeSampleRate == 48000)
        {
            other = inputs[i];
        }
    }
    if (other.index1 == 0)
    {
        fprintf(stderr, "no second input at 48 kHz; the two-device voice unit is not checked\n");
        return;
    }
    Tone tone = {.from = 0, .span = 0};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionDuplex;
    def.device = output;
    def.inputDevice = other;
    def.voice = maud_voiceEchoCancellation;
    def.periodFrames = 256;
    def.callback = PlayTone;
    def.user = &tone;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success, "a voiced duplex apart");
    CHECK(maudStream_Start(context, stream) == maud_success, "start it");
    POLL_UNTIL(3000, "the duplex's blocks", (void)0, atomic_load(&tone.count) >= 40);
    CHECK(atomic_load(&tone.count) >= 40, "its blocks arrive");
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.drift == maud_driftNone && status.voiceReported,
          "on the unit's one clock, two devices");
    CHECK(Destroy(context, stream), "destroy it");
}

// A voiced duplex stream follows the default output: its unit, which
// both halves share, is rebuilt on the new device. The voice unit takes
// one rate both ways, and a duplex stream keeps the rate it opened at,
// so on the null device at 44.1 kHz it runs on at 48 kHz, converted,
// with no format change, and back on BlackHole as well.
static void TestVoicedMoves(maudContext* context)
{
    maudDeviceId blackhole = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceId other = FindByKey(context, maud_directionOutput, NULL_DEVICE_UID);
    Tone tone = {.from = 0, .span = 0};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionDuplex;
    def.voice = maud_voiceEchoCancellation;
    def.periodFrames = 256;
    def.callback = PlayTone;
    def.user = &tone;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success &&
              maudStream_Start(context, stream) == maud_success,
          "a voiced duplex stream runs");
    maudStreamFormat before = {0};
    CHECK(maudStream_GetFormat(context, stream, &before) == maud_success, "its format");
    POLL_UNTIL(3000, "the duplex's blocks", (void)0, atomic_load(&tone.count) >= 20);
    CHECK(MakeDefaultOutput(NULL_DEVICE_UID), "the null device made the default");
    CHECK(WaitForMove(context, stream, other, false), "the voiced stream follows the default");
    maudStreamFormat after = {0};
    CHECK(maudStream_GetFormat(context, stream, &after) == maud_success &&
              after.sampleRate == before.sampleRate &&
              after.ratePolicy == maud_ratePlatformConverted,
          "at its own rate, converted");
    uint32_t moved = atomic_load(&tone.count);
    POLL_UNTIL(5000, "the stream's blocks on the null device", Drain(context),
               atomic_load(&tone.count) >= moved + 20);
    CHECK(atomic_load(&tone.count) >= moved + 20, "it runs there");
    CHECK(MakeDefaultOutput(BLACKHOLE_UID), "BlackHole the default again");
    CHECK(WaitForMove(context, stream, blackhole, false), "and back");
    uint32_t back = atomic_load(&tone.count);
    POLL_UNTIL(5000, "the stream's blocks on BlackHole", Drain(context),
               atomic_load(&tone.count) >= back + 20);
    CHECK(atomic_load(&tone.count) >= back + 20, "it runs again there");
    CHECK(Destroy(context, stream), "destroy it");
}

// Voice processing on CoreAudio: a voiced duplex stream runs on the
// voice-processing unit, which takes the tone it plays out of what it
// hears through BlackHole's loopback; unvoiced, the tone comes back
// whole. An input alone gets no processing and says so.
static void TestVoice(maudContext* context)
{
    maudStreamStatus plain = {0};
    maudStreamStatus voiced = {0};
    Drain(context);
    uint32_t inputs = InputCount(context);
    double open = HeardLevel(context, maud_voiceNone, &plain);
    double processed = HeardLevel(
        context, maud_voiceEchoCancellation | maud_voiceNoiseSuppression | maud_voiceGainControl,
        &voiced);
    fprintf(stderr, "heard %.4f unvoiced, %.4f voiced\n", open, processed);
    CHECK(open > 0.1, "unvoiced, the tone comes back");
    CHECK(processed >= 0.0 && processed < 0.5 * open, "voiced, the unit takes most of it out");
    CHECK(plain.voiceReported && plain.voiceActive == maud_voiceNone,
          "the unvoiced input reports none");
    CHECK(voiced.voiceReported &&
              (voiced.voiceActive & (maud_voiceEchoCancellation | maud_voiceNoiseSuppression)) ==
                  (maud_voiceEchoCancellation | maud_voiceNoiseSuppression),
          "the voiced one reports echo cancellation and noise suppression");
    CHECK((voiced.voiceActive & maud_voiceGainControl) != 0, "and the gain control it asked for");
    CHECK(voiced.drift == maud_driftNone, "on the unit's one clock");
    // On a virtual machine the unit brings a second input of the machine's
    // along, which goes with it.
    POLL_UNTIL(5000, "the inputs there were", Drain(context), InputCount(context) == inputs);
    CHECK(InputCount(context) == inputs, "the inputs are as before the voiced stream");
    if (s_required)
    {
        TestVoiceApart(context);
    }
    Blocks heard = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionInput;
    def.device = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    def.voice = maud_voiceEchoCancellation;
    maudStreamId stream = OpenStream(context, &def, &heard);
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success && status.voiceReported &&
              status.voiceActive == maud_voiceNone,
          "an input alone reports no processing");
    CHECK(Destroy(context, stream), "destroy the input");
}

// One object playing a tone from x metres to the side, ahead of
// nothing else; the bed stays silent.
typedef struct Placed
{
    double phase;
    float x;
    atomic_uint blocks;
    atomic_uint offered;
} Placed;

static void PlaceTone(const maudStreamBlock* block, void* user)
{
    Placed* placed = user;
    maudStreamObject* object = &block->objects[0];
    object->active = true;
    object->position.x = placed->x;
    double step = 2.0 * 3.141592653589793 * 440.0 / (double)block->sampleRate;
    for (uint32_t i = 0; i < block->frameCount; ++i)
    {
        object->samples[i] = (float)(0.25 * sin(placed->phase));
        placed->phase = fmod(placed->phase + step, 2.0 * 3.141592653589793);
    }
    atomic_store(&placed->offered, block->availableObjectCount);
    atomic_fetch_add(&placed->blocks, 1);
}

// What BlackHole's input hears on each side, from a frame on.
typedef struct Sides
{
    // Blocks heard whole.
    atomic_uint blocks;
    uint64_t frames;
    uint64_t from;
    double left;
    double right;
} Sides;

static void HearSides(const maudStreamBlock* block, void* user)
{
    Sides* sides = user;
    for (uint32_t i = 0; i < block->frameCount; ++i, ++sides->frames)
    {
        if (sides->frames >= sides->from)
        {
            double left = (double)block->input[2 * i];
            double right = (double)block->input[2 * i + 1];
            sides->left += left * left;
            sides->right += right * right;
        }
    }
    atomic_fetch_add(&sides->blocks, 1);
}

// Plays the object x metres to the right (to the left when negative)
// through the spatial mixer into BlackHole and returns how much more the
// right side heard than the left over half a second, or -1.
static double RightOverLeft(maudContext* context, float x)
{
    Placed placed = {.x = x};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    def.objectCount = 2;
    def.periodFrames = 256;
    def.callback = PlaceTone;
    def.user = &placed;
    maudStreamId player = {0, 0};
    CHECK(maudCreateStream(context, &def, &player) == maud_success, "an object stream");
    Sides sides = {.from = 48000 / 2};
    maudStreamDef heard = maudDefaultStreamDef();
    heard.direction = maud_directionInput;
    heard.device = FindByKey(context, maud_directionInput, BLACKHOLE_UID);
    heard.callback = HearSides;
    heard.user = &sides;
    heard.periodFrames = 256;
    maudStreamId recorder = {0, 0};
    CHECK(maudCreateStream(context, &heard, &recorder) == maud_success, "a capture");
    CHECK(maudStream_Start(context, recorder) == maud_success &&
              maudStream_Start(context, player) == maud_success,
          "both run");
    POLL_UNTIL(10000, "the capture to hear the object", Drain(context),
               atomic_load(&sides.blocks) >= 48000 / 256);
    CHECK(Destroy(context, recorder) && Destroy(context, player), "destroy both");
    CHECK(atomic_load(&placed.blocks) > 100 && atomic_load(&placed.offered) == 2,
          "the callback ran, offered every object");
    printf("object at x %.1f: left %.3f, right %.3f\n", (double)x, sides.left, sides.right);
    return sides.left > 0.0 ? sides.right / sides.left : -1.0;
}

// The context's allocations not yet given back.
static int s_live;

static void* CountedAlloc(size_t size, size_t alignment, void* context)
{
    (void)context;
    void* memory = nullptr;
    if (posix_memalign(&memory, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0)
    {
        return nullptr;
    }
    s_live++;
    return memory;
}

static void CountedFree(void* memory, size_t size, size_t alignment, void* context)
{
    (void)size;
    (void)alignment;
    (void)context;
    s_live--;
    free(memory);
}

// An object stream renders through the system's spatial mixer: an
// object to the right is heard on the right, one to the left on the
// left. Outputs say the mixer takes objects; a bed wider than stereo is
// refused.
static void TestObjects(maudContext* context)
{
    maudDeviceId output = FindByKey(context, maud_directionOutput, BLACKHOLE_UID);
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, output, &info) == maud_success &&
              info.spatializer == maud_spatializerOn &&
              info.spatialObjectCount == MAUD_MAX_STREAM_OBJECTS,
          "outputs take objects");
    int live = s_live;
    double right = RightOverLeft(context, 2.0f);
    double left = RightOverLeft(context, -2.0f);
    CHECK(s_live == live, "object streams give their memory back");
    CHECK(right > 2.0, "an object to the right is heard on the right");
    CHECK(left >= 0.0 && left < 0.5, "and one to the left on the left");
    Placed placed = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.device = output;
    def.layout = maud_layoutQuad;
    def.objectCount = 1;
    def.callback = PlaceTone;
    def.user = &placed;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported,
          "a bed wider than stereo");
}

int main(void)
{
    bool present = DeviceOfUid(BLACKHOLE_UID) != kAudioObjectUnknown &&
                   DeviceOfUid(NULL_DEVICE_UID) != kAudioObjectUnknown;
    if (!present && getenv("MAUD_REQUIRE_COREAUDIO") == nullptr)
    {
        return PlatformAbsent("no BlackHole and null device to play on");
    }
    CHECK(present, "BlackHole and the null device, as MAUD_REQUIRE_COREAUDIO says");
    if (!present)
    {
        return 1;
    }
    s_control = pthread_self();
    s_required = getenv("MAUD_REQUIRE_COREAUDIO") != nullptr;
    char given[256] = {0};
    if (s_required)
    {
        DefaultOutputUid(given, sizeof(given));
        CHECK(MakeDefaultOutput(BLACKHOLE_UID), "BlackHole made the default output");
    }
    else
    {
        printf("the system's default output and inputs other than BlackHole's are left alone, "
               "so the default's checks, its moves, the service restart and the duplexes on "
               "two devices are left out: set MAUD_REQUIRE_COREAUDIO to run them, which makes "
               "BlackHole the default and opens the other inputs\n");
    }
    maudContextDef def = maudDefaultContextDef();
    def.allocator = (maudAllocator){CountedAlloc, CountedFree, nullptr};
    maudContext* context = nullptr;
    CHECK(maudCreateContext(&def, &context) == maud_success, "a native context");
    if (context == nullptr)
    {
        CHECK(given[0] == '\0' || MakeDefaultOutput(given), "the default given back");
        return 1;
    }
    CHECK(maudContext_GetBackend(context) == maud_backendCoreAudio, "CoreAudio chosen");
    TestDevices(context);
    TestOutputStream(context);
    TestObjects(context);
    TestCapture(context);
    TestChannelLabels(context);
    TestDuplex(context);
    TestVoice(context);
    TestXruns(context);
    TestExclusive(context);
    if (s_required)
    {
        TestDefaultMoves(context);
        TestVoicedMoves(context);
        TestServiceRestart(context);
    }
    TestHotplug(context);
    TestLongName(context);
    CHECK(maudDestroyContext(context) == maud_success, "destroy");
    CHECK(s_live == 0, "everything given back");
    CHECK(given[0] == '\0' || MakeDefaultOutput(given), "the default given back");
    return s_failures == 0 ? 0 : 1;
}
