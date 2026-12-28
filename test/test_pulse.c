// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The PulseAudio backend against a running server: its sinks and
// sources as devices, the server's defaults (a context made while a
// later sink is the default takes it), a sink added, made the default
// and removed with pactl, a source added and removed, a stream that
// follows the default reopened at a new default's rate, a context of
// one device (refusing scripted devices) and one whose allocator
// refuses, and the server restarted where the sound-server fixture runs
// (test_daemon.h). The tests that change the server's default run as
// pulse_defaults ("test_pulse defaults"), and a default that never
// arrives prints the context's and the server's view of it. Without a
// server the test is skipped, unless MAUD_REQUIRE_PULSE is set.

#include "test_clock.h"
#include "test_daemon.h"
#include "test_harness.h"
#include "test_names.h"
#include "test_wait.h"

#include "maul-audio/device.h"
#include "maul-audio/notification.h"
#include "maul-audio/offline.h"
#include "maul-audio/stream.h"

#include <dirent.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

// How long one test may take, in seconds: the longest takes about 12,
// and ctest would stop the whole suite only at 300, saying nothing of
// where it stood. It also bounds the daemon's stops and starts that
// TestRestart and TestHostSuspended make, before DAEMON_SECONDS would.
#define TEST_SECONDS 60

static bool SameDevice(maudDeviceId a, maudDeviceId b)
{
    return a.index1 == b.index1 && a.generation == b.generation;
}

// The device of direction whose key is key, or the null id.
static maudDeviceId FindByKey(const maudContext* context, maudDirection direction, const char* key)
{
    maudDeviceId ids[32];
    uint32_t count = 0;
    CHECK(maudContext_GetDevices(context, direction, ids, 32, &count) == maud_success, "list");
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        // Room for the longest key a test lists, 300 bytes.
        char bytes[512];
        size_t length = 0;
        if (maudDevice_GetKey(context, ids[i], bytes, sizeof(bytes), &length) == maud_success &&
            length == strlen(key) && memcmp(bytes, key, length) == 0)
        {
            return ids[i];
        }
    }
    return (maudDeviceId){0, 0};
}

// Whether any input device's key ends in ".monitor".
static bool HasMonitor(const maudContext* context)
{
    maudDeviceId ids[32];
    uint32_t count = 0;
    CHECK(maudContext_GetDevices(context, maud_directionInput, ids, 32, &count) == maud_success,
          "inputs");
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        char bytes[256];
        size_t length = 0;
        if (maudDevice_GetKey(context, ids[i], bytes, sizeof(bytes), &length) == maud_success &&
            length >= 8 && memcmp(bytes + length - 8, ".monitor", 8) == 0)
        {
            return true;
        }
    }
    return false;
}

static void Drain(maudContext* context)
{
    maudNotification ignored;
    while (maudContext_NextNotification(context, &ignored) == maud_success)
    {
    }
}

// Drains notifications until one of kind arrives; with a device given,
// only one about that device. Whether one did.
static bool DrainTo(maudContext* context, maudNotificationKind kind, maudDeviceId device,
                    maudNotification* recordOut)
{
    while (maudContext_NextNotification(context, recordOut) == maud_success)
    {
        if (recordOut->kind == kind &&
            (device.index1 == 0 || SameDevice(recordOut->device, device)))
        {
            return true;
        }
    }
    return false;
}

// Drains notifications for up to milliseconds until one of kind
// arrives; with a device given, only one about that device.
static bool WaitForWithin(maudContext* context, maudNotificationKind kind, maudDeviceId device,
                          maudNotification* recordOut, int milliseconds)
{
    bool arrived = false;
    POLL_UNTIL(milliseconds, "a notification of the kind asked for",
               arrived = DrainTo(context, kind, device, recordOut), arrived);
    return arrived;
}

// Drains notifications for up to five seconds until one of kind
// arrives; with a device given, only one about that device.
static bool WaitFor(maudContext* context, maudNotificationKind kind, maudDeviceId device,
                    maudNotification* recordOut)
{
    return WaitForWithin(context, kind, device, recordOut, 5000);
}

// Set once a default the server was told to change has not reached the
// context in a full wait: every later wait for a default fails at once,
// since the first one printed why and waiting again tells nothing more.
static bool s_defaultsLost;

// Prints what the context and the server say the outputs and the
// default are, when a default never arrives: the server's own answer,
// the default metadata the session manager keeps behind it, and whether
// the session manager is still the process the fixture started. Which
// of them missed the change shows in which disagrees with pactl's.
static void PrintDefaults(const maudContext* context)
{
    maudDeviceId ids[32];
    uint32_t count = 0;
    maudDeviceId general = {0, 0};
    (void)maudContext_GetDefaultDevice(context, maud_directionOutput, maud_roleGeneral, &general);
    if (maudContext_GetDevices(context, maud_directionOutput, ids, 32, &count) == maud_success)
    {
        for (uint32_t i = 0; i < count && i < 32; ++i)
        {
            char key[64];
            size_t length = 0;
            if (maudDevice_GetKey(context, ids[i], key, sizeof(key), &length) != maud_success)
            {
                length = 0;
            }
            printf("the context's output %u: %.*s%s\n", ids[i].index1, (int)length, key,
                   ids[i].index1 == general.index1 ? " (its default)" : "");
        }
    }
    fflush(stdout);
    const char* view = "echo \"the server's default sink: $(pactl get-default-sink)\";"
                       " echo \"the server's sinks:\"; pactl list short sinks;"
                       " echo \"the daemon's default metadata:\"; pw-metadata -n default 0;"
                       " echo \"the daemon's metadata objects:\";"
                       " pw-cli ls Metadata | grep -E '^[[:space:]]*id |metadata.name'";
    int status = RunBounded(view, COMMAND_SECONDS);
    if (status != 0)
    {
        printf("the server's view could not be read (status %d)\n", status);
    }
    if (HaveDaemon())
    {
        printf("the fixture's session manager is %s\n",
               DriveDaemon("signal", "wireplumber 0") ? "still the process it started"
                                                      : "gone: it exited or was started again");
    }
    fflush(stdout);
}

// After a wait for a default ran out: prints why, once.
static void DefaultLost(const maudContext* context)
{
    if (!s_defaultsLost)
    {
        printf("a default the server was told to change never reached the context in %d s\n",
               SESSION_MANAGER_MS / 1000);
        PrintDefaults(context);
        s_defaultsLost = true;
    }
}

// The same for a notification that follows a default the server
// changed, which waits on the session manager (SESSION_MANAGER_MS).
static bool WaitAfterDefault(maudContext* context, maudNotificationKind kind, maudDeviceId device,
                             maudNotification* recordOut)
{
    if (s_defaultsLost)
    {
        return false;
    }
    bool arrived = WaitForWithin(context, kind, device, recordOut, SESSION_MANAGER_MS);
    if (!arrived)
    {
        DefaultLost(context);
    }
    return arrived;
}

// Drains notifications until a stream is suspended for reason (with a
// stream given, that one), stopping at that record. Whether one was.
static bool DrainToSuspended(maudContext* context, maudSuspendReason reason, maudStreamId stream)
{
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        if (record.kind == maud_notifyStreamSuspended && record.reason == reason &&
            (stream.index1 == 0 || record.stream.index1 == stream.index1))
        {
            return true;
        }
    }
    return false;
}

// Drains every notification; whether a stream was suspended for reason
// among them.
static bool SuspensionAmong(maudContext* context, maudSuspendReason reason)
{
    bool suspended = false;
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        suspended =
            suspended || (record.kind == maud_notifyStreamSuspended && record.reason == reason);
    }
    return suspended;
}

// Whether both roles' output default is device.
static bool DefaultsAre(const maudContext* context, maudDeviceId device)
{
    maudDeviceId general = {0, 0};
    maudDeviceId communications = {0, 0};
    maudResult first =
        maudContext_GetDefaultDevice(context, maud_directionOutput, maud_roleGeneral, &general);
    maudResult second = maudContext_GetDefaultDevice(context, maud_directionOutput,
                                                     maud_roleCommunications, &communications);
    return first == maud_success && second == maud_success && SameDevice(general, device) &&
           SameDevice(communications, device);
}

// Drains notifications until both roles' output default is device, for
// as long as the session manager takes to make it the default
// (SESSION_MANAGER_MS).
static bool WaitForDefaults(maudContext* context, maudDeviceId device)
{
    if (s_defaultsLost)
    {
        return false;
    }
    POLL_UNTIL(SESSION_MANAGER_MS, "both roles' output default to be the device", Drain(context),
               DefaultsAre(context, device));
    bool arrived = DefaultsAre(context, device);
    if (!arrived)
    {
        DefaultLost(context);
    }
    return arrived;
}

// The thread that runs the test, which no callback may run on.
static pthread_t s_control;

typedef struct Blocks
{
    _Atomic(uint32_t) count;
    _Atomic(uint32_t) wrongSize;
    _Atomic(uint32_t) withInput;
    _Atomic(uint32_t) onControl;
    uint32_t periodFrames;
    // The block at which the callback stalls for 300 ms, or 0.
    uint32_t stallAt;
    // Whether an output plays a 1 kHz tone at 0.5, and the loudest input
    // sample since peak was last cleared, in thousandths.
    bool tone;
    float phase;
    _Atomic(uint32_t) peak;
} Blocks;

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
    if (block->input != nullptr)
    {
        atomic_fetch_add(&blocks->withInput, 1);
        uint32_t channels = maudGetLayoutChannelCount(block->layout);
        uint32_t peak = atomic_load(&blocks->peak);
        for (uint32_t i = 0; i < block->frameCount * channels; ++i)
        {
            float level = fabsf(block->input[i]) * 1000.0f;
            peak = level > (float)peak ? (uint32_t)level : peak;
        }
        atomic_store(&blocks->peak, peak);
    }
    if (blocks->tone && block->output != nullptr)
    {
        uint32_t channels = maudGetLayoutChannelCount(block->layout);
        for (uint32_t i = 0; i < block->frameCount; ++i)
        {
            float sample = 0.5f * sinf(blocks->phase);
            blocks->phase =
                fmodf(blocks->phase + 6.2831853f * 1000.0f / block->sampleRate, 6.2831853f);
            for (uint32_t c = 0; c < channels; ++c)
            {
                block->output[i * channels + c] = sample;
            }
        }
    }
    if (blocks->stallAt != 0 && atomic_load(&blocks->count) == blocks->stallAt)
    {
        // hygiene: stalls the callback past the buffer so the server underruns
        Pause(300);
    }
    atomic_fetch_add(&blocks->count, 1);
}

static bool WaitForBlocks(maudContext* context, const Blocks* blocks, uint32_t count)
{
    POLL_UNTIL(5000, "the stream's blocks", Drain(context), atomic_load(&blocks->count) >= count);
    return atomic_load(&blocks->count) >= count;
}

// The library's PulseAudio stream threads, by their name in /proc.
static int ThreadCount(void)
{
    int count = 0;
    DIR* tasks = opendir("/proc/self/task");
    if (tasks == nullptr)
    {
        return -1;
    }
    for (struct dirent* entry = readdir(tasks); entry != nullptr; entry = readdir(tasks))
    {
        char path[300];
        char name[32] = {0};
        snprintf(path, sizeof(path), "/proc/self/task/%s/comm", entry->d_name);
        FILE* comm = entry->d_name[0] != '.' ? fopen(path, "r") : nullptr;
        if (comm != nullptr)
        {
            count +=
                fgets(name, sizeof(name), comm) != nullptr && strncmp(name, "maud-pulse", 10) == 0;
            fclose(comm);
        }
    }
    closedir(tasks);
    return count;
}

// The stream threads still listed after a join, waiting up to a second
// for them to leave: pthread_join returns once a thread has cleared its
// id, before the kernel drops it from /proc/self/task. A thread never
// joined stays listed.
static int ThreadsAfterJoin(void)
{
    int count = 0;
    POLL_UNTIL(1000, "the joined stream threads to leave /proc", count = ThreadCount(), count == 0);
    return count;
}

// The stream's rate by its own clock (test_clock.h), in windows of a
// second judged by the graph's and the stream's xruns, the machine's
// promptness (test_daemon.h) and the server's latency holding, the
// context drained meanwhile.
static ClockRate MeasureRate(maudContext* context, maudStreamId stream)
{
    GraphWatch watch = {.context = context, .stream = stream, .milliseconds = 1000};
    return StreamClockRate(context, stream, GraphWindow, &watch, RATE_SETTLE_SHARE);
}

static maudStreamId OpenStream(maudContext* context, maudDirection direction, maudDeviceId device,
                               Blocks* blocks)
{
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = direction;
    def.device = device;
    def.periodFrames = 256;
    def.callback = CountBlocks;
    def.user = blocks;
    blocks->periodFrames = 256;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success, "create");
    return stream;
}

static bool Run(const char* command)
{
    return RunBounded(command, COMMAND_SECONDS) == 0;
}

// Whether the one sink input is corked: 1 yes, 0 no, -1 none.
static int Corked(void)
{
    const char* command = "pactl list sink-inputs | grep 'Corked:'";
    FILE* listing = OpenBounded(command, COMMAND_SECONDS);
    char line[64] = {0};
    bool read = listing != nullptr && fgets(line, sizeof(line), listing) != nullptr;
    if (listing != nullptr)
    {
        (void)CloseBounded(listing, command, COMMAND_SECONDS);
    }
    return !read ? -1 : strstr(line, "yes") != nullptr ? 1 : 0;
}

// Drains notifications until the device with key appears, up to five
// seconds.
static maudDeviceId WaitForKey(maudContext* context, maudDirection direction, const char* key)
{
    maudDeviceId device = {0, 0};
    POLL_UNTIL(5000, key, (Drain(context), device = FindByKey(context, direction, key)),
               device.index1 != 0);
    return device;
}

// Drains notifications; whether an addition among them names the device
// with key.
static bool AdditionNames(maudContext* context, maudDirection direction, const char* key)
{
    bool named = false;
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        named = named || (record.kind == maud_notifyDeviceAdded &&
                          SameDevice(record.device, FindByKey(context, direction, key)));
    }
    return named;
}

// Drains notifications for up to five seconds until an addition names
// the device with key; announced says whether one did.
static maudDeviceId WaitForAdded(maudContext* context, maudDirection direction, const char* key,
                                 bool* announced)
{
    *announced = false;
    POLL_UNTIL(5000, key, *announced = *announced || AdditionNames(context, direction, key),
               *announced);
    return FindByKey(context, direction, key);
}

static void TestDevices(const maudContext* context)
{
    CHECK(maudContext_GetBackend(context) == maud_backendPulse, "PulseAudio");
    maudDeviceId sink = FindByKey(context, maud_directionOutput, "maud-test-sink");
    CHECK(sink.index1 != 0, "the test sink is a device");
    char name[64];
    size_t length = 0;
    CHECK(maudDevice_GetName(context, sink, name, sizeof(name), &length) == maud_success, "name");
    CHECK(length == 14 && memcmp(name, "Maud test sink", 14) == 0, "its description");
    maudDeviceId source = FindByKey(context, maud_directionInput, "maud-test-source");
    char longName[512];
    CHECK(source.index1 != 0 &&
              maudDevice_GetName(context, source, longName, sizeof(longName), &length) ==
                  maud_success &&
              IsCutSourceName(longName, length),
          "a description past the limit is cut after a whole character");
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, sink, &info) == maud_success, "info");
    CHECK(info.nativeSampleRate == 48000 && info.nativeLayout == maud_layoutStereo, "48k stereo");
    CHECK(source.index1 != 0, "the test source is a device");
    CHECK(!HasMonitor(context), "no monitor source is a device");
    maudDeviceId current = {0, 0};
    for (uint32_t role = 0; role < 2; ++role)
    {
        CHECK(maudContext_GetDefaultDevice(context, maud_directionOutput, (maudDeviceRole)role,
                                           &current) == maud_success &&
                  SameDevice(current, sink),
              "the server's default sink");
        CHECK(maudContext_GetDefaultDevice(context, maud_directionInput, (maudDeviceRole)role,
                                           &current) == maud_success &&
                  SameDevice(current, source),
              "the server's default source");
    }
}

static void TestHotplug(maudContext* context)
{
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-hotplug "
              "sink_properties='device.description=Hotplug device.form_factor=headphone' "
              "> /dev/null"),
          "load a sink");
    bool announced = false;
    maudDeviceId plugged =
        WaitForAdded(context, maud_directionOutput, "maud-pulse-hotplug", &announced);
    CHECK(plugged.index1 != 0, "it is added");
    CHECK(announced, "by its name");
    maudNotification record;
    maudDeviceInfo info = {0};
    CHECK(maudDevice_GetInfo(context, plugged, &info) == maud_success &&
              info.form == maud_formHeadphones,
          "its form factor read as headphones");
    CHECK(Run("pactl set-default-sink maud-pulse-hotplug"), "make it the default");
    CHECK(WaitAfterDefault(context, maud_notifyDefaultChanged, plugged, &record),
          "the default follows");
    CHECK(WaitForDefaults(context, plugged), "for both roles");
    CHECK(Run("pactl set-default-sink maud-test-sink"), "restore the default");
    bool back =
        WaitForDefaults(context, FindByKey(context, maud_directionOutput, "maud-test-sink"));
    if (!back)
    {
        // Whether the server or the library was late: the server's own
        // answer beside the library's.
        (void)Run("printf 'the server says: ' >&2; pactl get-default-sink >&2");
    }
    CHECK(back, "and back");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, plugged, &record), "it is removed");
    CHECK(FindByKey(context, maud_directionOutput, "maud-pulse-hotplug").index1 == 0, "gone");
}

// A context made while the server's default is a sink listed after
// another takes that default from the server's own answer, not from the
// order of the listing. The other context is made only once the server
// has announced the sink and then the default to the first: a module's
// load and a default's change return before a server such as
// pipewire-pulse has made them its answer.
static void TestListedDefault(maudContext* context)
{
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-default > /dev/null"),
          "load a sink");
    maudDeviceId announced = WaitForKey(context, maud_directionOutput, "maud-pulse-default");
    CHECK(announced.index1 != 0, "the server announces the sink");
    CHECK(Run("pactl set-default-sink maud-pulse-default"), "make it the default");
    CHECK(WaitForDefaults(context, announced), "the server announces it as the default");
    maudContextDef def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    maudContext* other = nullptr;
    CHECK(maudCreateContext(&def, &other) == maud_success, "another context");
    if (other != nullptr)
    {
        maudDeviceId sink = FindByKey(other, maud_directionOutput, "maud-pulse-default");
        maudDeviceId current = {0, 0};
        CHECK(sink.index1 != 0, "the other context lists the sink");
        CHECK(maudContext_GetDefaultDevice(other, maud_directionOutput, maud_roleGeneral,
                                           &current) == maud_success &&
                  sink.index1 != 0 && SameDevice(current, sink),
              "the server's default from its answer");
        CHECK(maudDestroyContext(other) == maud_success, "destroy it");
    }
    CHECK(Run("pactl set-default-sink maud-test-sink"), "restore the default");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    CHECK(WaitForDefaults(context, FindByKey(context, maud_directionOutput, "maud-test-sink")),
          "the first context's default back");
}

// The monotonic clock, in nanoseconds.
static int64_t NowNs(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

// Writes the configured default output, which the session manager
// makes the default once a sink of that name is there.
static bool ConfigureSink(const char* name)
{
    char command[256];
    int length = snprintf(command, sizeof(command),
                          "pw-metadata -n default 0 default.configured.audio.sink"
                          " '{ \"name\": \"%s\" }' > /dev/null",
                          name);
    return length > 0 && length < (int)sizeof(command) && Run(command);
}

// A context to destroy on a thread of its own, and what came of it.
typedef struct Destroying
{
    maudContext* context;
    maudResult result;
} Destroying;

static void* DestroyOnThread(void* data)
{
    Destroying* destroying = data;
    destroying->result = maudDestroyContext(destroying->context);
    return nullptr;
}

// A context destroyed while its check of the defaults waits on the
// session manager leaves the default metadata to the other clients as it
// was: the server binds the metadata for each client that connects, and
// before PipeWire 1.6.9 a client that went before the session manager
// answered froze it for every client. Both contexts check a second after
// a sink is plugged in, while the session manager is stopped; the other
// context is destroyed, and only then does the session manager go on.
// The first context still hears the default change that follows, with
// no device change to make it check.
static void TestDestroyWhileChecking(maudContext* context)
{
    if (!HaveDaemon())
    {
        return;
    }
    maudDeviceId sink = FindByKey(context, maud_directionOutput, "maud-test-sink");
    CHECK(sink.index1 != 0, "the test sink");
    maudContextDef def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    Destroying destroying = {nullptr, maud_success};
    CHECK(maudCreateContext(&def, &destroying.context) == maud_success, "another context");
    if (destroying.context == nullptr)
    {
        return;
    }
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-checked > /dev/null"),
          "plug a sink in");
    maudDeviceId plugged = WaitForKey(context, maud_directionOutput, "maud-pulse-checked");
    CHECK(plugged.index1 != 0, "it is listed");
    CHECK(WaitForKey(destroying.context, maud_directionOutput, "maud-pulse-checked").index1 != 0,
          "by the other context too");
    CHECK(DriveDaemon("signal", "wireplumber STOP"), "the session manager stops");
    // Past the second after the sink came: both have connected their
    // check, and nothing answers it.
    STEP_FOR(1300, (Drain(context), Drain(destroying.context)));
    pthread_t thread;
    bool started = pthread_create(&thread, nullptr, DestroyOnThread, &destroying) == 0;
    CHECK(started, "the other context is destroyed on a thread");
    CHECK(DriveDaemon("signal", "wireplumber CONT"), "the session manager goes on");
    if (started)
    {
        CHECK(pthread_join(thread, nullptr) == 0 && destroying.result == maud_success,
              "it is destroyed");
    }
    else
    {
        CHECK(maudDestroyContext(destroying.context) == maud_success, "it is destroyed");
    }
    CHECK(ConfigureSink("maud-pulse-checked"), "configure it as the default");
    CHECK(WaitForDefaults(context, plugged), "the first context hears the default change");
    CHECK(ConfigureSink("maud-test-sink"), "configure the test sink again");
    CHECK(WaitForDefaults(context, sink), "the first context's default back");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    maudNotification record;
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, plugged, &record), "it is removed");
}

// Freezes the default metadata as PipeWire before 1.6.9 does when a
// client that bound it goes before the session manager answered the
// binding: the session manager is stopped, a pw-metadata binds and is
// killed, and the session manager goes on. From then on, the server's
// connection for each PulseAudio client already connected hears no
// change of it (docs/internals/backends.md); with a later PipeWire they
// hear every change, and the checks that follow hold just the same.
static void FreezeDefaults(void)
{
    CHECK(DriveDaemon("signal", "wireplumber STOP"), "the session manager stops");
    // The binder is killed while the session manager cannot answer it.
    (void)RunBounded("timeout 2 pw-metadata -n default 0 > /dev/null 2>&1", COMMAND_SECONDS);
    CHECK(DriveDaemon("signal", "wireplumber CONT"), "the session manager goes on");
}

// Plugs a null sink in, or the one it plugged out again: module is its
// module's index, 0 with none.
static void ToggleChurnSink(unsigned* module)
{
    char command[128];
    if (*module != 0)
    {
        snprintf(command, sizeof(command), "pactl unload-module %u", *module);
        CHECK(Run(command), "unplug the churning sink");
        *module = 0;
        return;
    }
    const char* load = "pactl load-module module-null-sink sink_name=maud-pulse-churn";
    FILE* loading = OpenBounded(load, COMMAND_SECONDS);
    bool read = loading != nullptr && fscanf(loading, "%u", module) == 1;
    if (loading != nullptr)
    {
        read = CloseBounded(loading, load, COMMAND_SECONDS) == 0 && read;
    }
    CHECK(read, "plug the churning sink in");
}

// The bound on following a default the context never heard while the
// devices keep changing: the backend checks 5 s after the first change
// at most, and the margin covers a loaded machine.
#define UNHEARD_DEFAULT_MS 9000

// A change of the default the context never heard is read again once the
// devices change: the session manager makes a sink plugged in the
// default, and the context follows it after the devices stay unchanged
// for a second. Then the default goes back while a sink is plugged in
// and out every quarter second, so the devices never stay unchanged that
// long: the context follows within the bound all the same. The
// metadata stays frozen for the server's connections of the clients
// connected now, so the suite's server is started again after it.
static void TestUnheardDefault(maudContext* context)
{
    if (!HaveDaemon())
    {
        return;
    }
    maudDeviceId sink = FindByKey(context, maud_directionOutput, "maud-test-sink");
    CHECK(sink.index1 != 0, "the test sink");
    FreezeDefaults();
    CHECK(ConfigureSink("maud-pulse-unheard"), "configure a sink not plugged in as the default");
    int64_t start = NowNs();
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-unheard > /dev/null"),
          "plug it in");
    maudDeviceId plugged = WaitForKey(context, maud_directionOutput, "maud-pulse-unheard");
    CHECK(plugged.index1 != 0, "it is listed");
    POLL_UNTIL(UNHEARD_DEFAULT_MS, "the plugged sink as the default", Drain(context),
               DefaultsAre(context, plugged));
    CHECK(DefaultsAre(context, plugged), "the context follows the default it never heard");
    printf("followed the plugged sink after %lld ms\n", (long long)((NowNs() - start) / 1000000));
    CHECK(ConfigureSink("maud-test-sink"), "configure the test sink again");
    unsigned churn = 0;
    int polls = 0;
    start = NowNs();
    POLL_UNTIL(UNHEARD_DEFAULT_MS, "the default while the devices keep changing",
               (Drain(context), ++polls % 25 == 1 ? ToggleChurnSink(&churn) : (void)0),
               DefaultsAre(context, sink));
    CHECK(DefaultsAre(context, sink), "and follows it back while the devices keep changing");
    printf("followed it back after %lld ms, the devices changing all along\n",
           (long long)((NowNs() - start) / 1000000));
    if (churn != 0)
    {
        ToggleChurnSink(&churn);
    }
    CHECK(Run("pactl unload-module module-null-sink"), "unplug it");
    maudNotification record;
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, plugged, &record), "it is removed");
}

// A callback that stalls past the server's buffer leaves the sink dry:
// an underrun, counted.
static void TestUnderrun(maudContext* context)
{
    Blocks blocks = {.stallAt = 30};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 80), "past the stall");
    maudStreamStatus status = {0};
    CHECK(maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.underrunCount >= 1,
          "the stall counted as an underrun");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// PulseAudio cannot say whether it spatializes a stream: a stream marked
// contentSpatialized reports the mark's fate as unknown, an unmarked one
// as no mark.
static void TestMark(maudContext* context)
{
    maudStreamDef def = maudDefaultStreamDef();
    def.callback = CountBlocks;
    def.contentSpatialized = true;
    maudStreamId stream = {0, 0};
    maudStreamStatus status = {0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success &&
              maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.spatialMark == maud_markUnknown,
          "a marked stream's fate is unknown");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy it");
    def.contentSpatialized = false;
    CHECK(maudCreateStream(context, &def, &stream) == maud_success &&
              maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.spatialMark == maud_markNone &&
              maudDestroyStream(context, stream) == maud_success,
          "an unmarked one has no mark");
}

// Its rate by its own clock, checked in a run of its own, pulse_rate
// (#73).
static void TestOutputRate(maudContext* context)
{
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 20), "blocks arrive");
    CHECK(RateHolds(MeasureRate(context, stream), 48000.0), "at the sink's rate");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

static void TestOutputStream(maudContext* context)
{
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(ThreadCount() == 0, "no stream thread before start");
    CHECK(Corked() == 1, "connected corked");
    // hygiene: gives a callback before the start 100 ms to show
    Pause(100);
    CHECK(atomic_load(&blocks.count) == 0, "nothing before start");
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(ThreadCount() == 1, "one thread while it runs");
    POLL_UNTIL(2000, "the stream's uncorking", (void)0, Corked() == 0);
    CHECK(Corked() == 0, "uncorked while it runs");
    CHECK(Run("pactl list sink-inputs | grep -q 'node.latency = \"256/48000\"'"),
          "a period of latency asked for");
    CHECK(Run("pactl list sink-inputs | grep -q 'Channel Map: front-left,front-right'"),
          "stereo's positions");
    CHECK(WaitForBlocks(context, &blocks, 20), "blocks arrive");
    CHECK(atomic_load(&blocks.wrongSize) == 0, "in whole periods");
    CHECK(StreamClockIsSound(context, stream, true, true, Pause),
          "its clock maps frames to host time");
    CHECK(maudStream_Stop(context, stream) == maud_success, "stop");
    CHECK(ThreadsAfterJoin() == 0, "joined when it stops");
    POLL_UNTIL(2000, "the stream's corking", (void)0, Corked() == 1);
    CHECK(Corked() == 1, "corked once stopped");
    uint32_t stopped = atomic_load(&blocks.count);
    // hygiene: gives a callback after the stop 100 ms to show
    Pause(100);
    CHECK(atomic_load(&blocks.count) == stopped, "no callbacks once stopped");
    CHECK(maudStream_Start(context, stream) == maud_success, "start again");
    CHECK(WaitForBlocks(context, &blocks, stopped + 20), "it runs again");
    CHECK(atomic_load(&blocks.onControl) == 0, "no callback on the control thread");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy while running");
    CHECK(ThreadsAfterJoin() == 0, "and joined");
    maudStreamDef def = maudDefaultStreamDef();
    def.callback = CountBlocks;
    def.user = &blocks;
    def.ratePolicy = maud_rateRequired;
    def.sampleRate = 44100;
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported,
          "a required rate the sink does not run at");
    def.sampleRate = 48000;
    CHECK(maudCreateStream(context, &def, &stream) == maud_success, "and one it does");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
    def = maudDefaultStreamDef();
    def.callback = CountBlocks;
    def.mode = maud_modePull;
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported, "no pull mode");
}

static void TestInputStream(maudContext* context)
{
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionInput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start capture");
    CHECK(WaitForBlocks(context, &blocks, 20), "captured blocks arrive");
    CHECK(atomic_load(&blocks.withInput) == atomic_load(&blocks.count), "each with input");
    CHECK(atomic_load(&blocks.wrongSize) == 0, "in whole periods");
    CHECK(StreamClockIsSound(context, stream, false, true, Pause),
          "its clock maps frames to host time");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// A duplex stream whose input device runs at 44.1 kHz, its output at
// 48 kHz: the input half cannot be required at the output's rate, so
// the server converts it, and both arrive in each callback.
// A mono stream says so to the server: MONO, not a front channel.
static void TestMono(maudContext* context)
{
    Blocks blocks = {.periodFrames = 256};
    maudStreamDef def = maudDefaultStreamDef();
    def.layout = maud_layoutMono;
    def.periodFrames = 256;
    def.callback = CountBlocks;
    def.user = &blocks;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success &&
              maudStream_Start(context, stream) == maud_success,
          "a mono stream");
    CHECK(WaitForBlocks(context, &blocks, 5), "it plays");
    CHECK(Run("pactl list sink-inputs | grep -q 'Channel Map: mono'"), "as mono");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

static void TestDuplexConverted(maudContext* context)
{
    CHECK(Run("pactl load-module module-null-sink media.class=Audio/Source/Virtual "
              "sink_name=maud-pulse-slow rate=44100 channels=2 > /dev/null"),
          "load a 44.1 kHz source");
    maudDeviceId slow = WaitForKey(context, maud_directionInput, "maud-pulse-slow");
    CHECK(slow.index1 != 0, "a capture device");
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionDuplex;
    def.inputDevice = slow;
    def.periodFrames = 256;
    def.callback = CountBlocks;
    def.user = &blocks;
    blocks.periodFrames = 256;
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success, "a duplex across rates");
    maudStreamFormat format = {0};
    CHECK(maudStream_GetFormat(context, stream, &format) == maud_success &&
              format.sampleRate == 48000,
          "at the output's rate");
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 40), "duplex blocks arrive");
    CHECK(atomic_load(&blocks.withInput) == atomic_load(&blocks.count), "each with input");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    maudNotification record;
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, slow, &record), "the source removed");
}

// A stream opened on a device stays on it and is lost with it.
static void TestPinnedStream(maudContext* context)
{
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-pinned rate=44100 "
              "sink_properties=device.description=Pinned > /dev/null"),
          "load a 44.1 kHz sink");
    maudDeviceId pinned = WaitForKey(context, maud_directionOutput, "maud-pulse-pinned");
    Blocks blocks = {0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, pinned, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 20), "it plays");
    char command[160];
    snprintf(command, sizeof(command),
             "pactl list sink-inputs | grep -q \"Sink: $(pactl list short sinks | "
             "awk '$2==\"maud-pulse-pinned\"{print $1}')\"");
    CHECK(Run(command), "on the device it was opened on");
    maudStreamFormat format;
    CHECK(maudStream_GetFormat(context, stream, &format) == maud_success, "format");
    CHECK(format.sampleRate == 44100, "a native stream at its sink's rate");
    CHECK(!Run("pactl move-sink-input $(pactl list short sink-inputs | awk '{print $1}') "
               "maud-test-sink 2> /dev/null"),
          "the server may not move it");
    CHECK(Run("pactl unload-module module-null-sink"), "unplug it");
    bool lost = false;
    POLL_UNTIL(5000, "the stream's loss",
               lost = DrainToSuspended(context, maud_suspendDeviceLost, (maudStreamId){0, 0}),
               lost);
    CHECK(lost, "the stream is lost with it");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// A sink name of 300 bytes, past 255, and its first 255 bytes.
#define LONG_NAME_BYTES  300
#define SHORT_NAME_BYTES 255

static void LongName(char* name, size_t length)
{
    memcpy(name, "maud-pulse-long-", 16);
    memset(name + 16, 'l', length - 16);
    name[length] = '\0';
}

// A context whose text limit has room for a 300-byte key.
static maudContext* WideContext(void)
{
    maudContextDef def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    def.limits.deviceTextBytes = 512;
    maudContext* wide = nullptr;
    CHECK(maudCreateContext(&def, &wide) == maud_success, "a context with a 512-byte text limit");
    return wide;
}

// A stream opened on a sink whose name is past 255 bytes plays on that
// sink, not on the server's default.
static void TestLongNamePinned(void)
{
    maudContext* wide = WideContext();
    if (wide == nullptr)
    {
        return;
    }
    char name[LONG_NAME_BYTES + 1];
    LongName(name, LONG_NAME_BYTES);
    char command[LONG_NAME_BYTES + 200];
    snprintf(command, sizeof(command),
             "pactl load-module module-null-sink sink_name=%s > /dev/null", name);
    CHECK(Run(command), "load a sink with a 300-byte name");
    maudDeviceId pinned = WaitForKey(wide, maud_directionOutput, name);
    CHECK(pinned.index1 != 0, "it is listed");
    Blocks blocks = {0};
    maudStreamId stream = OpenStream(wide, maud_directionOutput, pinned, &blocks);
    CHECK(maudStream_Start(wide, stream) == maud_success, "start");
    CHECK(WaitForBlocks(wide, &blocks, 20), "it plays");
    snprintf(command, sizeof(command),
             "pactl list sink-inputs | grep -q \"Sink: $(pactl list short sinks | "
             "awk '$2==\"%s\"{print $1}')$\"",
             name);
    CHECK(Run(command), "on the sink it was opened on");
    CHECK(maudDestroyStream(wide, stream) == maud_success, "destroy");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    CHECK(maudDestroyContext(wide) == maud_success, "destroy the context");
}

// The server's default, a sink whose name is past 255 bytes, is that
// sink, not one named its first 255 bytes.
static void TestLongNameDefault(maudContext* context)
{
    maudContext* wide = WideContext();
    if (wide == nullptr)
    {
        return;
    }
    char name[LONG_NAME_BYTES + 1];
    char shorter[SHORT_NAME_BYTES + 1];
    LongName(name, LONG_NAME_BYTES);
    LongName(shorter, SHORT_NAME_BYTES);
    char command[LONG_NAME_BYTES + 200];
    snprintf(command, sizeof(command),
             "pactl load-module module-null-sink sink_name=%s > /dev/null", name);
    CHECK(Run(command), "load a sink with a 300-byte name");
    snprintf(command, sizeof(command),
             "pactl load-module module-null-sink sink_name=%s > /dev/null", shorter);
    CHECK(Run(command), "load a sink named its first 255 bytes");
    maudDeviceId longer = WaitForKey(wide, maud_directionOutput, name);
    CHECK(longer.index1 != 0, "the first is listed");
    CHECK(WaitForKey(wide, maud_directionOutput, shorter).index1 != 0, "the second is listed");
    snprintf(command, sizeof(command), "pactl set-default-sink %s", name);
    CHECK(Run(command), "make the first the default");
    CHECK(WaitForDefaults(wide, longer), "the default is the first, whole name");
    CHECK(Run("pactl set-default-sink maud-test-sink"), "restore the default");
    CHECK(Run("pactl unload-module module-null-sink"), "unload them");
    CHECK(maudDestroyContext(wide) == maud_success, "destroy the context");
    CHECK(WaitForDefaults(context, FindByKey(context, maud_directionOutput, "maud-test-sink")),
          "the first context's default back");
}

// A native stream on the default follows it to a sink of another rate:
// the server moves it, and the library reopens it at the new rate and
// says so; it plays there, and goes back with the default.
static void TestFollowRate(maudContext* context)
{
    maudDeviceId home = FindByKey(context, maud_directionOutput, "maud-test-sink");
    Blocks blocks = {0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, (maudDeviceId){0, 0}, &blocks);
    maudStreamFormat before;
    CHECK(maudStream_GetFormat(context, stream, &before) == maud_success &&
              before.sampleRate != 44100,
          "a native stream at the default's rate");
    CHECK(maudStream_Start(context, stream) == maud_success, "start");
    CHECK(WaitForBlocks(context, &blocks, 20), "it plays");
    float frames[2];
    CHECK(maudStream_Render(context, stream, frames, 1) == maud_errorUnsupported,
          "the server's thread renders it, not the host");
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-follow rate=44100 "
              "sink_properties=device.description=Follow > /dev/null"),
          "load a 44.1 kHz sink");
    maudDeviceId other = WaitForKey(context, maud_directionOutput, "maud-pulse-follow");
    maudNotification record;
    CHECK(Run("pactl set-default-sink maud-pulse-follow"), "make it the default");
    CHECK(WaitAfterDefault(context, maud_notifyStreamMoved, other, &record), "the stream moves");
    CHECK(WaitFor(context, maud_notifyStreamFormatChanged, (maudDeviceId){0, 0}, &record) &&
              record.sampleRate == 44100,
          "at the new default's rate");
    maudStreamFormat after;
    CHECK(maudStream_GetFormat(context, stream, &after) == maud_success &&
              after.sampleRate == 44100,
          "its format says so");
    uint32_t played = atomic_load(&blocks.count);
    CHECK(WaitForBlocks(context, &blocks, played + 20), "it plays on");
    CHECK(Run("pactl list sink-inputs | grep -q 'Sample Specification: float32le 2ch 44100Hz'"),
          "reopened at 44.1 kHz");
    CHECK(Run("pactl set-default-sink maud-test-sink"), "restore the default");
    CHECK(WaitAfterDefault(context, maud_notifyStreamMoved, home, &record), "it moves back");
    CHECK(WaitFor(context, maud_notifyStreamFormatChanged, (maudDeviceId){0, 0}, &record) &&
              record.sampleRate == before.sampleRate,
          "at its first rate");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
    CHECK(Run("pactl unload-module module-null-sink"), "unload it");
    CHECK(WaitFor(context, maud_notifyDeviceRemoved, other, &record), "it is removed");
}

// Ends the newest sink input at the server, as a PipeWire policy or an
// administrator can, by destroying its node.
static bool EndNewestSinkInput(void)
{
    return Run("pw-cli destroy \"$(pactl list sink-inputs | "
               "awk -F'\\\"' '/object.id/{id=$2} END{print id}')\" >/dev/null 2>&1");
}

// The server ends a stream: a playing one is rebuilt by the drains and
// plays on, and a stopped one is rebuilt when it starts.
static void TestServerEnded(maudContext* context)
{
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success && WaitForBlocks(context, &blocks, 20),
          "it plays");
    CHECK(EndNewestSinkInput(), "the server ends it");
    // hygiene: lets the server's end reach the stream before its count is taken
    Pause(200);
    uint32_t ended = atomic_load(&blocks.count);
    CHECK(WaitForBlocks(context, &blocks, ended + 20), "it plays on, rebuilt");
    Blocks idle = {0};
    maudStreamId stopped = OpenStream(context, maud_directionOutput, none, &idle);
    CHECK(maudStream_Start(context, stopped) == maud_success && WaitForBlocks(context, &idle, 5) &&
              maudStream_Stop(context, stopped) == maud_success,
          "a second plays and stops");
    CHECK(EndNewestSinkInput(), "the server ends the stopped one");
    // hygiene: lets the server's end reach the stopped stream before its count is taken
    Pause(200);
    uint32_t before = atomic_load(&idle.count);
    CHECK(maudStream_Start(context, stopped) == maud_success &&
              WaitForBlocks(context, &idle, before + 20),
          "it starts, rebuilt");
    CHECK(maudDestroyStream(context, stopped) == maud_success, "destroy it");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// Sends a signal to the test daemon's PulseAudio server.
static bool SignalPulseServer(const char* signal)
{
    char more[64];
    snprintf(more, sizeof(more), "pipewire-pulse %s", signal);
    return DriveDaemon("signal", more);
}

// The longest one drain may take while a stream is rebuilt, against a
// server that does not answer: well under the two seconds a rebuild
// waits for it, and well over what a loaded machine takes.
#define DRAIN_NANOSECONDS 500000000LL

// DrainToSuspended for any stream suspended for the platform, keeping
// the longest call in longest.
static bool TimedDrain(maudContext* context, int64_t* longest)
{
    int64_t before = maudGetHostNanoseconds();
    bool suspended = DrainToSuspended(context, maud_suspendPlatform, (maudStreamId){0, 0});
    int64_t taken = maudGetHostNanoseconds() - before;
    *longest = taken > *longest ? taken : *longest;
    return suspended;
}

// A rebuild that fails: the server ends a playing stream, then stops
// answering. The stream is suspended for the platform while its rebuild
// fails, and resumes, playing, once the server answers again. No drain
// waits for the server meanwhile.
static void TestRebuildFails(maudContext* context)
{
    if (!HaveDaemon())
    {
        return;
    }
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success && WaitForBlocks(context, &blocks, 20),
          "it plays");
    CHECK(EndNewestSinkInput(), "the server ends it");
    // Undrained, so the stream's thread marks it lost before the drain
    // that tries to rebuild it, which the stopped server leaves waiting.
    // hygiene: lets the stream's thread mark it lost before the next drain
    Pause(300);
    CHECK(SignalPulseServer("STOP"), "the server stops answering");
    maudNotification record;
    bool suspended = false;
    int64_t longest = 0;
    POLL_UNTIL(5000, "the stream's suspension for the platform",
               suspended = TimedDrain(context, &longest), suspended);
    CHECK(SignalPulseServer("CONT"), "the server answers again");
    CHECK(longest < DRAIN_NANOSECONDS, "no drain waited for the server");
    if (longest >= DRAIN_NANOSECONDS)
    {
        printf("the longest drain took %lld ms\n", (long long)(longest / 1000000));
    }
    CHECK(suspended, "suspended for the platform while the rebuild fails");
    CHECK(WaitFor(context, maud_notifyStreamResumed, none, &record), "resumed once it works");
    uint32_t resumed = atomic_load(&blocks.count);
    CHECK(WaitForBlocks(context, &blocks, resumed + 20), "and plays");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// What the notifications across a server restart said, for a stream on
// the default (0), one pinned to the test sink (1) and one created while
// the server was away (2).
typedef struct Restart
{
    maudStreamId streams[3];
    maudDeviceId sink;
    maudDeviceId gone;
    maudSuspendReason reason[3];
    bool resumed[3];
    bool sinkRemoved;
    bool goneRemoved;
} Restart;

static bool SameStream(maudStreamId a, maudStreamId b)
{
    return a.index1 == b.index1 && a.generation == b.generation;
}

// Drains the notifications there are into seen.
static void Note(maudContext* context, Restart* seen)
{
    maudNotification record;
    while (maudContext_NextNotification(context, &record) == maud_success)
    {
        for (int i = 0; i < 3; ++i)
        {
            bool mine = seen->streams[i].index1 != 0 && SameStream(record.stream, seen->streams[i]);
            if (mine && record.kind == maud_notifyStreamSuspended)
            {
                seen->reason[i] = record.reason;
            }
            seen->resumed[i] =
                seen->resumed[i] || (mine && record.kind == maud_notifyStreamResumed);
        }
        bool removed = record.kind == maud_notifyDeviceRemoved;
        seen->sinkRemoved = seen->sinkRemoved || (removed && SameDevice(record.device, seen->sink));
        seen->goneRemoved = seen->goneRemoved || (removed && SameDevice(record.device, seen->gone));
    }
}

// A socket of the test's own that takes each connection and closes it
// at once, counting them: a PulseAudio context sent there fails fast.
typedef struct Refuser
{
    int socket;
    atomic_int taken;
    atomic_bool quit;
    pthread_t thread;
    char path[64];
} Refuser;

static void* TakeConnections(void* user)
{
    Refuser* refuser = user;
    while (!atomic_load(&refuser->quit))
    {
        struct pollfd ready = {.fd = refuser->socket, .events = POLLIN};
        if (poll(&ready, 1, 20) == 1)
        {
            int taken = accept(refuser->socket, nullptr, nullptr);
            if (taken >= 0)
            {
                close(taken);
                atomic_fetch_add(&refuser->taken, 1);
            }
        }
    }
    return nullptr;
}

static bool StartRefuser(Refuser* refuser)
{
    *refuser = (Refuser){.socket = socket(AF_UNIX, SOCK_STREAM, 0)};
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(refuser->path, sizeof(refuser->path), "/tmp/maud-refuser-%d.sock", (int)getpid());
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", refuser->path);
    unlink(refuser->path);
    if (refuser->socket < 0 ||
        bind(refuser->socket, (const struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(refuser->socket, 16) != 0)
    {
        return false;
    }
    return pthread_create(&refuser->thread, nullptr, TakeConnections, refuser) == 0;
}

static void StopRefuser(Refuser* refuser)
{
    atomic_store(&refuser->quit, true);
    pthread_join(refuser->thread, nullptr);
    close(refuser->socket);
    unlink(refuser->path);
}

// A rebuild the server refuses at once is tried again after waits that
// grow (250 ms, then 500 ms, then 1 s), not on every drain: the
// stream's own connection is sent to a socket that closes it.
static void TestRebuildPacing(maudContext* context)
{
    Refuser refuser;
    if (!StartRefuser(&refuser))
    {
        CHECK(false, "a socket of the test's own");
        return;
    }
    Blocks blocks = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    CHECK(maudStream_Start(context, stream) == maud_success && WaitForBlocks(context, &blocks, 20),
          "it plays");
    CHECK(EndNewestSinkInput(), "the server ends it");
    // Undrained, so the stream is lost before the drains that rebuild it.
    // hygiene: lets the stream's thread mark it lost before the next drain
    Pause(300);
    char server[80];
    snprintf(server, sizeof(server), "unix:%s", refuser.path);
    setenv("PULSE_SERVER", server, 1);
    maudNotification record;
    bool suspended = false;
    STEP_FOR(2000, suspended = SuspensionAmong(context, maud_suspendPlatform) || suspended);
    int taken = atomic_load(&refuser.taken);
    unsetenv("PULSE_SERVER");
    // Tries at 0, 0.25, 0.75 and 1.75 s in two seconds of drains every
    // 10 ms, and some time for each.
    CHECK(suspended && taken >= 2 && taken <= 6, "refused, the rebuilds wait longer each time");
    if (taken < 2 || taken > 6)
    {
        fprintf(stderr, "refused rebuilds: %d in two seconds\n", taken);
    }
    CHECK(WaitFor(context, maud_notifyStreamResumed, none, &record), "resumed once it works");
    uint32_t resumed = atomic_load(&blocks.count);
    CHECK(WaitForBlocks(context, &blocks, resumed + 20), "and plays");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
    StopRefuser(&refuser);
}

// A stream made while the server refuses its connection: nothing is made
// without the hold; with it, it waits for the platform and plays once the
// server takes it. Destroyed while an opening waits for a frozen server,
// it does not wait with it.
static void TestHeldStream(maudContext* context)
{
    Refuser refuser;
    if (!StartRefuser(&refuser))
    {
        CHECK(false, "a socket of the test's own");
        return;
    }
    char server[80];
    snprintf(server, sizeof(server), "unix:%s", refuser.path);
    setenv("PULSE_SERVER", server, 1);
    Blocks blocks = {0};
    maudStreamDef def = maudDefaultStreamDef();
    def.periodFrames = 256;
    def.callback = CountBlocks;
    def.user = &blocks;
    blocks.periodFrames = 256;
    maudStreamId stream = {7, 7};
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorPlatform && stream.index1 == 0,
          "refused without the hold");
    def.holdOnRefusal = true;
    maudStreamStatus status = {0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_success &&
              maudStream_GetStatus(context, stream, &status) == maud_success &&
              status.suspension == maud_suspendPlatform,
          "held with it");
    unsetenv("PULSE_SERVER");
    CHECK(maudStream_Start(context, stream) == maud_success, "started while it waits");
    maudNotification record;
    CHECK(WaitFor(context, maud_notifyStreamResumed, (maudDeviceId){0, 0}, &record),
          "resumed once the server takes it");
    CHECK(WaitForBlocks(context, &blocks, 20), "and plays");
    StopRefuser(&refuser);
    if (HaveDaemon())
    {
        CHECK(EndNewestSinkInput(), "the server ends it");
        // hygiene: lets the stream's thread mark it lost before the next drain
        Pause(300);
        CHECK(SignalPulseServer("STOP"), "the server stops answering");
        int64_t before = maudGetHostNanoseconds();
        // The first drain begins the rebuild.
        CHECK(maudContext_NextNotification(context, &record) != maud_errorBusy, "a drain");
        CHECK(maudDestroyStream(context, stream) == maud_success, "destroyed while it opens");
        int64_t taken = maudGetHostNanoseconds() - before;
        CHECK(SignalPulseServer("CONT"), "the server answers again");
        CHECK(taken < DRAIN_NANOSECONDS, "without waiting for the server");
        return;
    }
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// The server restarted: its devices keep their ids, a playing stream on
// the default and one on a device are suspended for the platform while
// it is away and play on the new one, one created meanwhile waits and
// plays too, and one stopped across the restart starts on it. A device the new server does not list
// goes once it has listed the rest. Away longer than the backend keeps them, the devices go, the
// pinned stream with its device.
static void TestRestart(maudContext* context)
{
    if (!HaveDaemon())
    {
        return;
    }
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-test-gone >/dev/null"),
          "a sink the restart will not bring back");
    Restart seen = {0};
    POLL_UNTIL(3000, "maud-test-gone",
               (Note(context, &seen),
                seen.gone = FindByKey(context, maud_directionOutput, "maud-test-gone")),
               seen.gone.index1 != 0);
    seen.sink = FindByKey(context, maud_directionOutput, "maud-test-sink");
    CHECK(seen.gone.index1 != 0 && seen.sink.index1 != 0, "both sinks listed");
    Blocks blocks = {0};
    Blocks pinned = {0};
    maudDeviceId none = {0, 0};
    maudStreamId stream = OpenStream(context, maud_directionOutput, none, &blocks);
    maudStreamId held = OpenStream(context, maud_directionOutput, seen.sink, &pinned);
    seen.streams[0] = stream;
    seen.streams[1] = held;
    CHECK(maudStream_Start(context, stream) == maud_success &&
              maudStream_Start(context, held) == maud_success,
          "start");
    CHECK(WaitForBlocks(context, &blocks, 20) && WaitForBlocks(context, &pinned, 20), "they play");
    // A third stream, stopped while the server goes away.
    Blocks idle = {0};
    maudStreamId stopped = OpenStream(context, maud_directionOutput, none, &idle);
    CHECK(maudStream_Start(context, stopped) == maud_success && WaitForBlocks(context, &idle, 5) &&
              maudStream_Stop(context, stopped) == maud_success,
          "a third plays and stops");
    Note(context, &seen);
    CHECK(DriveDaemon("stop", ""), "the server stops");
    int64_t away = maudGetHostNanoseconds();
    POLL_UNTIL(3000, "both streams' suspension", Note(context, &seen),
               seen.reason[0] != 0 && seen.reason[1] != 0);
    CHECK(seen.reason[0] == maud_suspendPlatform && seen.reason[1] == maud_suspendPlatform,
          "both wait for the platform while it is away");
    CHECK(!seen.sinkRemoved && !seen.goneRemoved, "its devices are kept");
    Blocks during = {0};
    seen.streams[2] = OpenStream(context, maud_directionOutput, none, &during);
    CHECK(seen.streams[2].index1 != 0 && maudStream_Start(context, seen.streams[2]) == maud_success,
          "one created and started while away");
    POLL_UNTIL(1000, "the late stream's suspension", Note(context, &seen), seen.reason[2] != 0);
    CHECK(seen.reason[2] == maud_suspendPlatform, "waits too");
    CHECK(DriveDaemon("start", ""), "the server starts again");
    POLL_UNTIL(5000, "the three streams' resumption and maud-test-gone's removal",
               Note(context, &seen),
               seen.resumed[0] && seen.resumed[1] && seen.resumed[2] && seen.goneRemoved);
    int64_t listed = maudGetHostNanoseconds() - away;
    CHECK(seen.resumed[0] && seen.resumed[1] && seen.resumed[2], "all three resume");
    CHECK(seen.goneRemoved && listed < 9000000000ll,
          "the sink it does not bring back goes once the rest are listed");
    maudDeviceId current = {0, 0};
    CHECK(!seen.sinkRemoved &&
              SameDevice(FindByKey(context, maud_directionOutput, "maud-test-sink"), seen.sink) &&
              maudContext_GetDefaultDevice(context, maud_directionOutput, maud_roleGeneral,
                                           &current) == maud_success &&
              SameDevice(current, seen.sink),
          "the sink keeps its id, and is the default");
    uint32_t resumed = atomic_load(&blocks.count);
    uint32_t resumedPinned = atomic_load(&pinned.count);
    CHECK(WaitForBlocks(context, &blocks, resumed + 20) &&
              WaitForBlocks(context, &pinned, resumedPinned + 20),
          "both play on the new server");
    CHECK(WaitForBlocks(context, &during, 20), "the late one plays too");
    CHECK(maudDestroyStream(context, seen.streams[2]) == maud_success, "destroy the late one");
    CHECK(atomic_load(&blocks.onControl) == 0, "rebuilt without a callback on this thread");
    uint32_t before = atomic_load(&idle.count);
    int64_t asked = maudGetHostNanoseconds();
    bool started = maudStream_Start(context, stopped) == maud_success &&
                   WaitForBlocks(context, &idle, before + 20);
    if (!started)
    {
        // What the next failure looked like, since none has been made to
        // happen again on purpose.
        maudStreamStatus status = {0};
        maudResult result = maudStream_GetStatus(context, stopped, &status);
        fprintf(stderr,
                "stopped stream: %u blocks after its start, %.0f ms; status %d, started %d, "
                "suspension %d, device %u, underruns %llu\n",
                atomic_load(&idle.count) - before, (double)(maudGetHostNanoseconds() - asked) / 1e6,
                (int)result, (int)status.started, (int)status.suspension, status.device.index1,
                (unsigned long long)status.underrunCount);
    }
    CHECK(started, "the stopped one starts on the new server");
    CHECK(maudDestroyStream(context, stopped) == maud_success, "destroy it");
    // Away for longer than the devices are kept.
    Note(context, &seen);
    seen.resumed[0] = false;
    CHECK(DriveDaemon("stop", ""), "the server stops for longer");
    POLL_UNTIL(13000, "the sink's removal and the pinned stream's loss", Note(context, &seen),
               seen.sinkRemoved && seen.reason[1] == maud_suspendDeviceLost);
    CHECK(seen.sinkRemoved && seen.reason[1] == maud_suspendDeviceLost,
          "its devices go, and the pinned stream with its device");
    CHECK(DriveDaemon("start", ""), "the server starts again");
    POLL_UNTIL(5000, "the stream on the default's resumption", Note(context, &seen),
               seen.resumed[0]);
    resumed = atomic_load(&blocks.count);
    CHECK(seen.resumed[0] && WaitForBlocks(context, &blocks, resumed + 20),
          "the stream on the default plays on the new sink");
    CHECK(maudDestroyStream(context, held) == maud_success, "destroy the pinned one");
    CHECK(maudDestroyStream(context, stream) == maud_success, "destroy");
}

// The host suspends the context: a stream on the default and one on a
// device are suspended for the host and give no callbacks, stay so
// across a server restart, and play again once the host resumes.
static void TestHostSuspended(maudContext* context)
{
    Restart seen = {.sink = FindByKey(context, maud_directionOutput, "maud-test-sink")};
    Blocks blocks[2] = {0};
    maudDeviceId none = {0, 0};
    seen.streams[0] = OpenStream(context, maud_directionOutput, none, &blocks[0]);
    seen.streams[1] = OpenStream(context, maud_directionOutput, seen.sink, &blocks[1]);
    CHECK(maudStream_Start(context, seen.streams[0]) == maud_success &&
              maudStream_Start(context, seen.streams[1]) == maud_success &&
              WaitForBlocks(context, &blocks[0], 20) && WaitForBlocks(context, &blocks[1], 20),
          "they play");
    Note(context, &seen);
    CHECK(maudContext_SetSuspended(context, true) == maud_success, "the host suspends");
    POLL_UNTIL(1000, "both streams' suspension for the host", Note(context, &seen),
               seen.reason[0] != 0 && seen.reason[1] != 0);
    CHECK(seen.reason[0] == maud_suspendHost && seen.reason[1] == maud_suspendHost,
          "both suspended for the host");
    // hygiene: lets callbacks in flight at the suspension end before counting
    Pause(100);
    uint32_t counts[2] = {atomic_load(&blocks[0].count), atomic_load(&blocks[1].count)};
    // hygiene: gives a callback while suspended 300 ms to show
    Pause(300);
    CHECK(atomic_load(&blocks[0].count) == counts[0] && atomic_load(&blocks[1].count) == counts[1],
          "no callbacks while suspended");
    if (HaveDaemon())
    {
        CHECK(DriveDaemon("stop", ""), "the server stops");
        STEP_FOR(300, Note(context, &seen));
        CHECK(DriveDaemon("start", ""), "the server starts again");
        maudDeviceId sink = {0, 0};
        POLL_UNTIL(5000, "maud-test-sink back with its id",
                   (Note(context, &seen),
                    sink = FindByKey(context, maud_directionOutput, "maud-test-sink")),
                   SameDevice(sink, seen.sink));
        Note(context, &seen);
        CHECK(SameDevice(sink, seen.sink) && seen.reason[0] == maud_suspendHost &&
                  seen.reason[1] == maud_suspendHost && !seen.resumed[0] && !seen.resumed[1],
              "across a restart they stay suspended for the host");
    }
    CHECK(maudContext_SetSuspended(context, false) == maud_success, "the host resumes");
    POLL_UNTIL(5000, "both streams' resumption", Note(context, &seen),
               seen.resumed[0] && seen.resumed[1]);
    counts[0] = atomic_load(&blocks[0].count);
    counts[1] = atomic_load(&blocks[1].count);
    CHECK(seen.resumed[0] && seen.resumed[1] &&
              WaitForBlocks(context, &blocks[0], counts[0] + 20) &&
              WaitForBlocks(context, &blocks[1], counts[1] + 20),
          "both resume and play");
    CHECK(maudDestroyStream(context, seen.streams[1]) == maud_success &&
              maudDestroyStream(context, seen.streams[0]) == maud_success,
          "destroy");
}

// With no PipeWire daemon to answer, native falls back to PulseAudio.
static void TestNativeFallback(void)
{
    setenv("PIPEWIRE_REMOTE", "maud-no-such-daemon", 1);
    maudContextDef def = maudDefaultContextDef();
    maudContext* context = nullptr;
    CHECK(maudCreateContext(&def, &context) == maud_success, "native without PipeWire");
    CHECK(maudContext_GetBackend(context) == maud_backendPulse, "is PulseAudio");
    CHECK(maudDestroyContext(context) == maud_success, "destroy");
    unsetenv("PIPEWIRE_REMOTE");
}

// An allocator that refuses its call numbered failAt, counting from 1,
// and counts the blocks still held.
typedef struct Refusing
{
    int calls;
    int failAt;
    int live;
} Refusing;

static void* RefusingAlloc(size_t size, size_t alignment, void* context)
{
    (void)alignment;
    Refusing* refusing = context;
    if (++refusing->calls == refusing->failAt)
    {
        return nullptr;
    }
    refusing->live++;
    return malloc(size);
}

static void RefusingFree(void* memory, size_t size, size_t alignment, void* context)
{
    (void)size;
    (void)alignment;
    Refusing* refusing = context;
    refusing->live--;
    free(memory);
}

// A context of one device keeps one of the server's sinks and sources
// and drops the rest; a context whose allocator refuses any of its
// creation's blocks is refused for capacity and holds nothing.
static void TestLimits(void)
{
    maudContextDef def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    def.limits.devices = 1;
    maudContext* context = nullptr;
    CHECK(maudCreateContext(&def, &context) == maud_success, "a context of one device");
    maudDeviceId ids[4];
    uint32_t outputs = 0;
    uint32_t inputs = 0;
    CHECK(maudContext_GetDevices(context, maud_directionOutput, ids, 4, &outputs) == maud_success &&
              maudContext_GetDevices(context, maud_directionInput, ids, 4, &inputs) ==
                  maud_success &&
              outputs + inputs == 1,
          "one device listed");
    maudOfflineDeviceDef scripted = maudDefaultOfflineDeviceDef();
    CHECK(maudCreateOfflineDevice(context, &scripted, &ids[0]) == maud_errorUnsupported,
          "no scripted devices on a server's context");
    CHECK(maudDestroyContext(context) == maud_success, "destroy");
    def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    bool created = false;
    for (int failAt = 1; failAt < 64 && !created; ++failAt)
    {
        Refusing refusing = {.failAt = failAt};
        def.allocator = (maudAllocator){RefusingAlloc, RefusingFree, &refusing};
        context = nullptr;
        maudResult result = maudCreateContext(&def, &context);
        created = result == maud_success;
        if (created)
        {
            CHECK(maudDestroyContext(context) == maud_success && refusing.live == 0,
                  "every block back");
        }
        else
        {
            CHECK(result == maud_errorCapacity && context == nullptr && refusing.live == 0,
                  "a refused block is a capacity error, and nothing is held");
        }
    }
    CHECK(created, "created once the allocator gives every block");
}

// The loudest input since the peak was cleared reaching at least
// thousandths within two seconds of drains, or staying below it for half a
// second.
static bool Hears(maudContext* context, const Blocks* blocks, uint32_t thousandths)
{
    POLL_UNTIL(2000, "the input to reach its level", Drain(context),
               atomic_load(&blocks->peak) >= thousandths);
    return atomic_load(&blocks->peak) >= thousandths;
}

static bool StaysBelow(const Blocks* blocks, uint32_t thousandths)
{
    // hygiene: half a second for sound above the level to show
    Pause(500);
    return atomic_load(&blocks->peak) < thousandths;
}

// A loopback's clock gives the time the device plays each frame, the
// time the output stream playing them gives: the start of a tone falls
// at the same moment by both. PipeWire's PulseAudio server leaves its
// graph's quantum, 5.3 ms at these streams' period, out of each
// direction's latency, so the two may part by twice that.
static void TestLoopbackClock(maudContext* context)
{
    static LoopbackOnset onset;
    maudStreamDef def = maudDefaultStreamDef();
    def.device = FindByKey(context, maud_directionOutput, "maud-test-sink");
    def.callback = LoopbackOnsetPlay;
    def.user = &onset;
    maudStreamId tone = {0, 0};
    CHECK(maudCreateStream(context, &def, &tone) == maud_success,
          "an output for the loopback's clock");
    // The tone starts half a second in, once both clocks run.
    maudStreamFormat format = {0};
    CHECK(maudStream_GetFormat(context, tone, &format) == maud_success, "its format");
    onset.toneFrom = format.sampleRate / 2;
    def.direction = maud_directionLoopback;
    def.callback = LoopbackOnsetHear;
    maudStreamId loop = {0, 0};
    CHECK(maudCreateStream(context, &def, &loop) == maud_success, "a loopback beside it");
    bool heard = false;
    int64_t offset = 0;
    CHECK(LoopbackClockOffset(context, tone, loop, &onset, Pause, &heard, &offset),
          "both clocks run");
    CHECK(heard, "the loopback hears the tone");
    CHECK(heard && offset > -15000000 && offset < 15000000,
          "the loopback's clock places the tone's start within 15 ms of the output's");
}

// A loopback stream records what a sink plays, from its monitor:
// silence while nothing plays there, the tone a stream plays once one
// does. One on the default follows the default sink, which the server
// does not do for a monitor: away to a silent sink and back.
static void TestLoopback(maudContext* context)
{
    maudDeviceId home = FindByKey(context, maud_directionOutput, "maud-test-sink");
    Blocks heard = {0};
    maudStreamId loop = OpenStream(context, maud_directionLoopback, home, &heard);
    CHECK(maudStream_Start(context, loop) == maud_success, "start a loopback on the test sink");
    CHECK(WaitForBlocks(context, &heard, 20), "its blocks arrive");
    CHECK(atomic_load(&heard.withInput) == atomic_load(&heard.count) &&
              atomic_load(&heard.wrongSize) == 0,
          "each with input, in whole periods");
    CHECK(StaysBelow(&heard, 10), "silence while nothing plays");
    Blocks played = {.tone = true};
    maudStreamId tone = OpenStream(context, maud_directionOutput, home, &played);
    CHECK(maudStream_Start(context, tone) == maud_success, "play a tone on the test sink");
    CHECK(Hears(context, &heard, 400) && atomic_load(&heard.peak) <= 600, "the tone it plays");
    CHECK(maudDestroyStream(context, loop) == maud_success, "destroy it");
    CHECK(Run("pactl load-module module-null-sink sink_name=maud-pulse-loop "
              "sink_properties=device.description=Loop > /dev/null"),
          "load a silent sink");
    maudDeviceId away = WaitForKey(context, maud_directionOutput, "maud-pulse-loop");
    Blocks following = {0};
    loop = OpenStream(context, maud_directionLoopback, (maudDeviceId){0, 0}, &following);
    CHECK(maudStream_Start(context, loop) == maud_success && Hears(context, &following, 400),
          "one on the default hears the tone");
    maudNotification record;
    CHECK(Run("pactl set-default-sink maud-pulse-loop") &&
              WaitAfterDefault(context, maud_notifyStreamMoved, away, &record),
          "it moves with the default");
    // It runs on the silent sink, opened again, before the peak is cleared.
    uint32_t moved = atomic_load(&following.count);
    CHECK(WaitForBlocks(context, &following, moved + 20), "and runs there");
    atomic_store(&following.peak, 0);
    CHECK(StaysBelow(&following, 10), "and hears the silent sink");
    CHECK(Run("pactl set-default-sink maud-test-sink") &&
              WaitAfterDefault(context, maud_notifyStreamMoved, home, &record),
          "back with the default");
    atomic_store(&following.peak, 0);
    CHECK(Hears(context, &following, 400), "and hears the tone again");
    CHECK(maudDestroyStream(context, loop) == maud_success &&
              maudDestroyStream(context, tone) == maud_success,
          "destroy both");
    Blocks pinnedHeard = {0};
    maudStreamId pinned = OpenStream(context, maud_directionLoopback, away, &pinnedHeard);
    CHECK(maudStream_Start(context, pinned) == maud_success &&
              WaitForBlocks(context, &pinnedHeard, 20),
          "one pinned to the silent sink runs");
    CHECK(Run("pactl unload-module module-null-sink"), "unplug the silent sink");
    bool lost = false;
    POLL_UNTIL(5000, "the pinned loopback's loss",
               lost = DrainToSuspended(context, maud_suspendDeviceLost, pinned), lost);
    CHECK(lost, "it is lost with its sink");
    CHECK(maudDestroyStream(context, pinned) == maud_success, "destroy it");
    maudStreamDef def = maudDefaultStreamDef();
    def.direction = maud_directionLoopback;
    def.callback = CountBlocks;
    def.loopbackExcludesSelf = true;
    CHECK(maudCreateStream(context, &def, &loop) == maud_errorUnsupported,
          "PulseAudio cannot leave the host out");
}

// PulseAudio has no exclusive mode: a stream asking for it on the default
// output device is refused, not shared.
static void TestExclusiveRefused(maudContext* context)
{
    maudStreamDef def = maudDefaultStreamDef();
    def.callback = CountBlocks;
    def.share = maud_shareExclusive;
    CHECK(maudContext_GetDefaultDevice(context, maud_directionOutput, maud_roleGeneral,
                                       &def.device) == maud_success,
          "the default output");
    maudStreamId stream = {0, 0};
    CHECK(maudCreateStream(context, &def, &stream) == maud_errorUnsupported,
          "exclusive use is refused");
}

// The test running now, or NULL, and the watchdog's 100 ms ticks since
// it began. Past TEST_SECONDS the watchdog ends the suite, naming the
// test, so a wait nothing else bounds fails in seconds and says where.
static _Atomic(const char*) s_running;
static atomic_int s_ticks;
static struct timespec s_began;

static void* Watch(void* unused)
{
    (void)unused;
    for (;;)
    {
        Pause(100);
        const char* name = atomic_load(&s_running);
        if (name != nullptr && atomic_fetch_add(&s_ticks, 1) + 1 > TEST_SECONDS * 10)
        {
            printf("FAIL: %s ran past its %d s bound\n", name, TEST_SECONDS);
            _exit(1);
        }
    }
    return nullptr;
}

static void Begin(const char* name)
{
    clock_gettime(CLOCK_MONOTONIC, &s_began);
    atomic_store(&s_ticks, 0);
    atomic_store(&s_running, name);
}

static void End(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double seconds =
        (double)(now.tv_sec - s_began.tv_sec) + (double)(now.tv_nsec - s_began.tv_nsec) * 1e-9;
    printf("%s: %.1f s\n", atomic_load(&s_running), seconds);
    atomic_store(&s_running, (const char*)nullptr);
}

// Runs one test under the watchdog's bound and says how long it took.
#define RUN(call)                                                                                  \
    do                                                                                             \
    {                                                                                              \
        Begin(#call);                                                                              \
        call;                                                                                      \
        End();                                                                                     \
    } while (0)

int main(int argc, char** argv)
{
    // What the suite printed before a hang reaches the log: ctest reads
    // a pipe, which would hold it in a buffer the watchdog's exit drops.
    setvbuf(stdout, nullptr, _IONBF, 0);
    pthread_t watchdog;
    if (pthread_create(&watchdog, nullptr, Watch, nullptr) == 0)
    {
        pthread_detach(watchdog);
    }
    // The runs of their own: pulse_rate ("test_pulse rate"), the output
    // stream's rate alone, and pulse_defaults ("test_pulse defaults"), the
    // tests that change the server's default.
    bool rateOnly = argc > 1 && strcmp(argv[1], "rate") == 0;
    bool defaultsOnly = argc > 1 && strcmp(argv[1], "defaults") == 0;
    s_control = pthread_self();
    maudContextDef def = maudDefaultContextDef();
    def.backend = maud_backendPulse;
    maudContext* context = nullptr;
    Begin("maudCreateContext");
    maudResult made = maudCreateContext(&def, &context);
    End();
    if (made != maud_success)
    {
        return getenv("MAUD_REQUIRE_PULSE") != nullptr ? 1 : PlatformAbsent("no PulseAudio server");
    }
    if (rateOnly)
    {
        RUN(TestOutputRate(context));
        RUN(CHECK(maudDestroyContext(context) == maud_success, "destroy"));
        return RateSuiteResult();
    }
    if (defaultsOnly)
    {
        RUN(TestHotplug(context));
        RUN(TestListedDefault(context));
        RUN(TestLongNameDefault(context));
        RUN(TestFollowRate(context));
        RUN(TestLoopback(context));
        // Last, and the one that freezes the metadata after the one that
        // must not.
        RUN(TestDestroyWhileChecking(context));
        RUN(TestUnheardDefault(context));
        RUN(CHECK(maudDestroyContext(context) == maud_success, "destroy"));
        // The suites after this one get a server whose metadata no
        // client froze.
        if (HaveDaemon())
        {
            RUN(CHECK(DriveDaemon("stop", "") && DriveDaemon("start", ""),
                      "a new server for the suites after"));
        }
        return RateSuiteResult();
    }
    RUN(TestDevices(context));
    RUN(TestMark(context));
    RUN(TestOutputStream(context));
    RUN(TestMono(context));
    RUN(TestUnderrun(context));
    RUN(TestExclusiveRefused(context));
    RUN(TestInputStream(context));
    RUN(TestLoopbackClock(context));
    RUN(TestDuplexConverted(context));
    RUN(TestPinnedStream(context));
    RUN(TestLongNamePinned());
    RUN(TestServerEnded(context));
    RUN(TestRebuildFails(context));
    RUN(TestRebuildPacing(context));
    RUN(TestHeldStream(context));
    RUN(TestRestart(context));
    RUN(TestHostSuspended(context));
    RUN(CHECK(maudDestroyContext(context) == maud_success, "destroy"));
    RUN(TestLimits());
    RUN(TestNativeFallback());
    return RateSuiteResult();
}
