// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Streams on PulseAudio. Each stream has its own pa_mainloop, pa_context
// and pa_stream. The control thread connects them corked as the stream is
// made, and a thread of its own rebuilds them later (opening.h); while the
// stream runs, one library thread iterates the loop, and the write and
// read callbacks move whatever size the server asks for through the
// stream's fixed-period adapter. Stopping joins the thread and corks.

#include "pulse_stream.h"

#include "clock.h"
#include "context.h"
#include "follow.h"
#include "invariant.h"
#include "opening.h"
#include "period.h"
#include "pulse_core.h"
#include "retry.h"
#include "thread.h"
#include "xrun.h"

#include <string.h>

// Loop iterations that send a cork after the thread has stopped.
#define FLUSH_ITERATIONS 8

// The longest a connection waits before it looks whether it was given up,
// in microseconds: destroying or moving a stream waits that long for a
// rebuild under way.
#define WAIT_SLICE_US 20000

static maudPulseStream* EntryOf(maudContext* context, const maudStreamSlot* slot)
{
    maudPulse* pulse = context->native;
    return &pulse->streams[slot - context->streams.slots];
}

// The PulseAudio channel position of each speaker.
static pa_channel_position_t PositionOf(maudSpeaker speaker)
{
    static const pa_channel_position_t positions[] = {
        [maud_speakerNone] = PA_CHANNEL_POSITION_INVALID,
        [maud_speakerFrontLeft] = PA_CHANNEL_POSITION_FRONT_LEFT,
        [maud_speakerFrontRight] = PA_CHANNEL_POSITION_FRONT_RIGHT,
        [maud_speakerFrontCenter] = PA_CHANNEL_POSITION_FRONT_CENTER,
        [maud_speakerLowFrequency] = PA_CHANNEL_POSITION_LFE,
        [maud_speakerBackLeft] = PA_CHANNEL_POSITION_REAR_LEFT,
        [maud_speakerBackRight] = PA_CHANNEL_POSITION_REAR_RIGHT,
        [maud_speakerSideLeft] = PA_CHANNEL_POSITION_SIDE_LEFT,
        [maud_speakerSideRight] = PA_CHANNEL_POSITION_SIDE_RIGHT,
        [maud_speakerTopFrontLeft] = PA_CHANNEL_POSITION_TOP_FRONT_LEFT,
        [maud_speakerTopFrontRight] = PA_CHANNEL_POSITION_TOP_FRONT_RIGHT,
        [maud_speakerTopBackLeft] = PA_CHANNEL_POSITION_TOP_REAR_LEFT,
        [maud_speakerTopBackRight] = PA_CHANNEL_POSITION_TOP_REAR_RIGHT,
    };
    return positions[speaker];
}

// What a playback stream's latency leaves out: PipeWire's server takes
// a frame as read about the stream's target length before the graph
// plays it, and reports no more than the graph's delay after that. At
// the rate the render loaded: the control thread writes the format's.
static int64_t ReadAhead(const maudPulseStream* entry)
{
    const pa_buffer_attr* attr =
        entry->readsAhead ? entry->api->streamGetBufferAttr(entry->stream) : nullptr;
    if (attr == nullptr || attr->tlength == UINT32_MAX)
    {
        return 0;
    }
    const maudStreamCore* core = entry->core;
    uint64_t stride = (uint64_t)core->period.channelCount * sizeof(float);
    uint64_t frames = attr->tlength / stride;
    return (int64_t)(frames * 1000000000 / core->period.sampleRate);
}

// Moves frames between the device's buffer and the adapter: into out
// for playback, from in for capture. Only the stream's thread renders:
// a callback the control thread's waits run gives silence and takes
// nothing.
static void Render(maudPulseStream* entry, float* out, const float* in, uint32_t frames)
{
    bool output = out != nullptr;
    maudStreamCore* core = entry->core;
    bool running = entry->threadRunning &&
                   atomic_load_explicit(&core->state, memory_order_acquire) == maud_streamRunning;
    atomic_store_explicit(&core->renderingThread, maudCurrentThread(), memory_order_release);
    core->period.sampleRate = atomic_load_explicit(&core->blockRate, memory_order_acquire);
    if (output && running)
    {
        maudPullPeriod(&core->period, out, frames);
    }
    else if (output)
    {
        memset(out, 0, (size_t)frames * core->period.channelCount * sizeof(float));
    }
    else if (running)
    {
        maudPushPeriod(&core->period, in, frames);
    }
    atomic_store_explicit(&core->renderingThread, 0, memory_order_release);
    // The server's latency: until data written now is heard, or since
    // the data read now was captured. Until its first timing update it
    // has none.
    pa_usec_t latency = 0;
    int negative = 0;
    if (entry->api->streamGetLatency(entry->stream, &latency, &negative) != 0)
    {
        latency = 0;
    }
    int64_t nanoseconds = (int64_t)latency * (negative != 0 ? -1000 : 1000);
    bool loopback = core->def.direction == maud_directionLoopback;
    if (output)
    {
        maudStampOutputClock(core, (nanoseconds > 0 ? nanoseconds : 0) + ReadAhead(entry));
    }
    else if (loopback)
    {
        // A loopback's latency runs to when the device plays the frames,
        // and is negative where the server hands them over first.
        maudStampInputClock(core, nanoseconds);
    }
    else
    {
        // A captured block's first frame came at least the block's length
        // ago, which PipeWire's PulseAudio server, interpolating its
        // timing, can report below and even negative.
        int64_t own = (int64_t)frames * 1000000000 / (int64_t)core->period.sampleRate;
        maudStampInputClock(core, nanoseconds > own ? nanoseconds : own);
    }
    atomic_fetch_add_explicit(&core->position, frames, memory_order_release);
}

// Fills what the server asks for in buffers it lends: no allocation,
// lock or wait.
static void OnWrite(pa_stream* stream, size_t bytes, void* user)
{
    maudPulseStream* entry = user;
    size_t stride = entry->core->period.channelCount * sizeof(float);
    while (bytes >= stride)
    {
        void* data = nullptr;
        size_t size = bytes;
        if (entry->api->streamBeginWrite(stream, &data, &size) < 0 || data == nullptr)
        {
            return;
        }
        uint32_t frames = (uint32_t)((size < bytes ? size : bytes) / stride);
        if (frames == 0)
        {
            entry->api->streamCancelWrite(stream);
            return;
        }
        Render(entry, data, nullptr, frames);
        entry->api->streamWrite(stream, data, frames * stride, nullptr, 0, PA_SEEK_RELATIVE);
        bytes -= frames * stride;
    }
}

// Takes every fragment the server has; a hole carries no samples.
// The server's buffer ran dry (playback) or overflowed (capture).
static void OnXrun(pa_stream* stream, void* user)
{
    (void)stream;
    maudPulseStream* entry = user;
    maudCountXrun(entry->core);
}

static void OnRead(pa_stream* stream, size_t bytes, void* user)
{
    (void)bytes;
    maudPulseStream* entry = user;
    size_t stride = entry->core->period.channelCount * sizeof(float);
    const void* data = nullptr;
    size_t size = 0;
    while (entry->api->streamPeek(stream, &data, &size) == 0 && size != 0)
    {
        if (data != nullptr)
        {
            Render(entry, nullptr, data, (uint32_t)(size / stride));
        }
        entry->api->streamDrop(stream);
    }
}

// 1 once state is ready, -1 once it failed, 0 while pending.
static int ContextProgress(const maudPulseStream* entry)
{
    pa_context_state_t state = entry->api->contextGetState(entry->context);
    return state == PA_CONTEXT_READY ? 1 : !PA_CONTEXT_IS_GOOD(state) ? -1 : 0;
}

static int StreamProgress(const maudPulseStream* entry)
{
    pa_stream_state_t state = entry->api->streamGetState(entry->stream);
    return state == PA_STREAM_READY ? 1 : !PA_STREAM_IS_GOOD(state) ? -1 : 0;
}

// Runs the stream's loop on the calling thread until progress settles,
// the deadline passes or the opening is given up.
MAUD_NODISCARD static bool WaitFor(maudPulseStream* entry, int (*progress)(const maudPulseStream*),
                                   int64_t deadline)
{
    const maudPulseApi* api = entry->api;
    for (int settled = progress(entry); settled == 0; settled = progress(entry))
    {
        int64_t remaining = deadline - maudPulseNow();
        int64_t wait = remaining / 1000 + 1;
        wait = wait < WAIT_SLICE_US ? wait : WAIT_SLICE_US;
        if (remaining <= 0 || atomic_load_explicit(&entry->opening.givenUp, memory_order_acquire) ||
            api->mainloopPrepare(entry->loop, (int)wait) < 0 ||
            api->mainloopPoll(entry->loop) < 0 || api->mainloopDispatch(entry->loop) < 0)
        {
            return false;
        }
    }
    return progress(entry) == 1;
}

static void Disconnect(maudPulseStream* entry)
{
    const maudPulseApi* api = entry->api;
    if (entry->stream != nullptr)
    {
        api->streamSetWriteCallback(entry->stream, nullptr, nullptr);
        api->streamSetReadCallback(entry->stream, nullptr, nullptr);
        api->streamSetUnderflowCallback(entry->stream, nullptr, nullptr);
        api->streamSetOverflowCallback(entry->stream, nullptr, nullptr);
        api->streamDisconnect(entry->stream);
        api->streamUnref(entry->stream);
    }
    if (entry->context != nullptr)
    {
        api->contextDisconnect(entry->context);
        api->contextUnref(entry->context);
    }
    if (entry->loop != nullptr)
    {
        api->mainloopFree(entry->loop);
    }
    *entry = (maudPulseStream){0};
}

// The stream's sample spec and channel map: interleaved 32-bit float
// at its rate, with its layout's positions; a mono stream is MONO.
static void DescribeFormat(const maudStreamCore* core, pa_sample_spec* spec, pa_channel_map* map)
{
    uint32_t channels = maudGetLayoutChannelCount(core->format.layout);
    *spec = (pa_sample_spec){
        .format = PA_SAMPLE_FLOAT32NE,
        .rate = core->format.sampleRate,
        .channels = (uint8_t)channels,
    };
    *map = (pa_channel_map){.channels = (uint8_t)channels};
    for (uint32_t c = 0; c < channels; ++c)
    {
        map->map[c] = channels == 1 ? PA_CHANNEL_POSITION_MONO
                                    : PositionOf(maudGetLayoutSpeaker(core->format.layout, c));
    }
}

// Names what the stream connects to: the device it was opened on and no
// other, or the server's default, which the server moves it with. A
// loopback stream records the monitor of the sink it is on now, which the
// server names after the sink, and the library moves it. False for a
// loopback stream without a sink.
MAUD_NODISCARD static bool ChooseTarget(maudContext* context, const maudStreamSlot* slot)
{
    maudPulse* pulse = context->native;
    maudPulseStream* entry = EntryOf(context, slot);
    const maudStreamCore* core = &slot->core;
    bool loopback = core->def.direction == maud_directionLoopback;
    const maudDeviceSlot* device =
        maudFindDevice(context, loopback ? core->binding.current : core->binding.requested);
    if (device == nullptr)
    {
        return !loopback;
    }
    // A key is at most the text limit, which the target has room for with
    // the monitor's suffix.
    size_t suffix = loopback ? sizeof(MAUD_PULSE_MONITOR) - 1 : 0;
    MAUD_ASSERT(device->key.length + suffix < pulse->targetBytes);
    char* target = pulse->targets + (size_t)(slot - context->streams.slots) * pulse->targetBytes;
    memcpy(target, device->key.bytes, device->key.length);
    memcpy(target + device->key.length, MAUD_PULSE_MONITOR, suffix);
    target[device->key.length + suffix] = '\0';
    entry->target = target;
    return true;
}

// Creates the pa_stream and connects it, corked, to its target: a period
// of latency at the server, two queued.
MAUD_NODISCARD static bool ConnectStream(maudPulseStream* entry, int64_t deadline)
{
    const maudPulseApi* api = entry->api;
    maudStreamCore* core = entry->core;
    pa_sample_spec spec;
    pa_channel_map map;
    DescribeFormat(core, &spec, &map);
    entry->stream = api->streamNew(entry->context, "Maul Audio", &spec, &map);
    if (entry->stream == nullptr)
    {
        return false;
    }
    bool output = core->def.direction == maud_directionOutput;
    api->streamSetWriteCallback(entry->stream, output ? OnWrite : nullptr, entry);
    api->streamSetReadCallback(entry->stream, output ? nullptr : OnRead, entry);
    api->streamSetUnderflowCallback(entry->stream, output ? OnXrun : nullptr, entry);
    api->streamSetOverflowCallback(entry->stream, output ? nullptr : OnXrun, entry);
    uint32_t period = core->format.periodFrames * spec.channels * (uint32_t)sizeof(float);
    pa_buffer_attr attr = {
        .maxlength = UINT32_MAX,
        .tlength = period * 2,
        .prebuf = UINT32_MAX,
        .minreq = period,
        .fragsize = period,
    };
    // Timing updates keep pa_stream_get_latency current for the clock.
    pa_stream_flags_t flags = PA_STREAM_START_CORKED | PA_STREAM_ADJUST_LATENCY |
                              PA_STREAM_AUTO_TIMING_UPDATE | PA_STREAM_INTERPOLATE_TIMING;
    if (entry->target != nullptr)
    {
        flags |= PA_STREAM_DONT_MOVE;
    }
    const char* target = entry->target;
    int connected =
        output ? api->streamConnectPlayback(entry->stream, target, &attr, flags, nullptr, nullptr)
               : api->streamConnectRecord(entry->stream, target, &attr, flags);
    return connected >= 0 && WaitFor(entry, StreamProgress, deadline);
}

// Sets the entry up and begins the connection to the server, without
// waiting for it. Succeeds without one, the entry unused, while the server
// is away.
static maudResult Prepare(maudContext* context, maudStreamSlot* slot)
{
    maudPulse* pulse = context->native;
    maudPulseStream* entry = EntryOf(context, slot);
    *entry =
        (maudPulseStream){.api = &pulse->api, .core = &slot->core, .readsAhead = pulse->onPipewire};
    // An input that ran on another connection, before a move or the
    // server's restart, starts its next block afresh.
    if (slot->core.def.direction != maud_directionOutput)
    {
        maudRestartInputPeriod(&slot->core.period);
    }
    if (pulse->server.context == nullptr)
    {
        return maud_success;
    }
    entry->used = true;
    entry->loop = pulse->api.mainloopNew();
    entry->context =
        entry->loop != nullptr
            ? pulse->api.contextNew(pulse->api.mainloopGetApi(entry->loop), "Maul Audio stream")
            : nullptr;
    if (entry->context == nullptr || !ChooseTarget(context, slot) ||
        pulse->api.contextConnect(entry->context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
    {
        Disconnect(entry);
        return maud_errorPlatform;
    }
    return maud_success;
}

// Waits for the connection Prepare began and connects the stream, corked,
// up to the deadline; on a failure the entry keeps what it has.
static maudResult Open(void* user)
{
    maudPulseStream* entry = user;
    int64_t deadline = maudPulseNow() + MAUD_PULSE_DEADLINE_NS;
    return WaitFor(entry, ContextProgress, deadline) && ConnectStream(entry, deadline)
               ? maud_success
               : maud_errorPlatform;
}

// Begins to rebuild the stream's connection on a thread of its own; false
// when it could not begin, or the server is away.
MAUD_NODISCARD static bool BeginRebuild(maudContext* context, maudStreamSlot* slot)
{
    maudPulseStream* entry = EntryOf(context, slot);
    if (Prepare(context, slot) != maud_success || !entry->used)
    {
        return false;
    }
    maudBeginOpening(&entry->opening, Open, entry);
    return true;
}

static void Cork(maudPulseStream* entry, bool cork)
{
    pa_operation* operation = entry->api->streamCork(entry->stream, cork ? 1 : 0, nullptr, nullptr);
    if (operation != nullptr)
    {
        entry->api->operationUnref(operation);
    }
}

// The stream's thread: the loop until asked to return, or until the
// server ends the stream or the connection, which it marks as lost.
static void RunStream(void* user)
{
    maudPulseStream* entry = user;
    while (!atomic_load(&entry->quit))
    {
        if (entry->api->mainloopIterate(entry->loop, 1, nullptr) < 0 ||
            ContextProgress(entry) < 0 || StreamProgress(entry) < 0)
        {
            atomic_store(&entry->lost, true);
            break;
        }
    }
}

static void StartThread(maudPulseStream* entry)
{
    Cork(entry, false);
    atomic_store(&entry->quit, false);
    atomic_store(&entry->lost, false);
    // Set before the thread starts, which reads it.
    entry->threadRunning = true;
    if (!maudStartWorker(&entry->worker, RunStream, entry, "maud-pulse"))
    {
        entry->threadRunning = false;
    }
}

// Joins the thread, then corks the stream and sends the cork.
static void StopThread(maudPulseStream* entry)
{
    if (!entry->threadRunning)
    {
        return;
    }
    atomic_store(&entry->quit, true);
    entry->api->mainloopWakeup(entry->loop);
    maudJoinWorker(&entry->worker);
    entry->threadRunning = false;
    Cork(entry, true);
    for (int i = 0; i < FLUSH_ITERATIONS; ++i)
    {
        if (entry->api->mainloopIterate(entry->loop, 0, nullptr) <= 0)
        {
            break;
        }
    }
}

// Whether the stream's connection is up and its pa_stream ready.
MAUD_NODISCARD static bool Healthy(const maudPulseStream* entry)
{
    return entry->used && ContextProgress(entry) == 1 && StreamProgress(entry) == 1;
}

maudResult maudPulseAttachStream(maudContext* context, maudStreamSlot* slot)
{
    maudPulseStream* entry = EntryOf(context, slot);
    maudResult result = Prepare(context, slot);
    if (result == maud_success && entry->used)
    {
        result = Open(entry);
        if (result != maud_success)
        {
            Disconnect(entry);
        }
    }
    return result;
}

void maudPulseDetachStream(maudContext* context, maudStreamSlot* slot)
{
    maudPulseStream* entry = EntryOf(context, slot);
    maudGiveUpOpening(&entry->opening);
    StopThread(entry);
    Disconnect(entry);
}

void maudPulseGiveUpOpening(maudContext* context, maudStreamSlot* slot)
{
    if (EntryOf(context, slot)->opening.underWay)
    {
        maudPulseDetachStream(context, slot);
    }
}

void maudPulseSetStreamActive(maudContext* context, maudStreamSlot* slot, bool active)
{
    maudPulseStream* entry = EntryOf(context, slot);
    // The drain that takes a rebuild in starts it if it runs by then.
    if (entry->opening.underWay)
    {
        return;
    }
    if (!active)
    {
        StopThread(entry);
        return;
    }
    // A thread that returned on a lost connection is joined, and the
    // stream rebuilt below.
    if (entry->threadRunning && atomic_load(&entry->lost))
    {
        StopThread(entry);
    }
    if (entry->threadRunning)
    {
        return;
    }
    // A stopped stream's loop has not run: take in what the server said
    // meanwhile, a lost connection among it, so its health is current.
    for (int i = 0; entry->used && i < FLUSH_ITERATIONS; ++i)
    {
        if (entry->api->mainloopIterate(entry->loop, 0, nullptr) <= 0)
        {
            break;
        }
    }
    if (!Healthy(entry))
    {
        // One that cannot begin is begun again by the drain.
        Disconnect(entry);
        bool begun = BeginRebuild(context, slot);
        (void)begun;
        return;
    }
    StartThread(entry);
}

void maudPulseRetargetStream(maudContext* context, maudStreamSlot* slot)
{
    maudPulseDetachStream(context, slot);
    // One that cannot begin leaves the stream without a connection; the
    // next drain tries again if it runs.
    bool begun = BeginRebuild(context, slot);
    (void)begun;
}

void maudPulseSuspendStreams(maudContext* context)
{
    int64_t now = maudNowNanoseconds();
    for (uint32_t i = 0; i < context->streams.capacity; ++i)
    {
        maudStreamSlot* slot = &context->streams.slots[i];
        if (maudWantsReopen(slot) && slot->core.binding.suspension == maud_suspendNone)
        {
            maudReportReopen(context, slot, false, now);
        }
    }
}

MAUD_NODISCARD static bool Running(const maudStreamSlot* slot)
{
    return atomic_load_explicit(&slot->core.state, memory_order_acquire) == maud_streamRunning;
}

// Takes in a rebuild that ended. A failure is reported for a stream that
// waits for it; a stopped one is rebuilt as it starts.
static void EndRebuild(maudContext* context, maudStreamSlot* slot, int64_t now)
{
    maudPulseStream* entry = EntryOf(context, slot);
    bool opened = maudEndOpening(&entry->opening) == maud_success;
    if (!opened)
    {
        Disconnect(entry);
    }
    else if (Running(slot))
    {
        StartThread(entry);
    }
    if (opened || maudWantsReopen(slot))
    {
        maudReportReopen(context, slot, opened, now);
    }
}

// A rebuild waits for the server up to the connection's deadline, on a
// thread of its own. One that fails waits longer before the next (retry.h),
// and the stream is suspended with maud_suspendPlatform until one works.
void maudPulseResumeStreams(maudContext* context)
{
    int64_t now = maudNowNanoseconds();
    for (uint32_t i = 0; i < context->streams.capacity; ++i)
    {
        maudStreamSlot* slot = &context->streams.slots[i];
        maudPulseStream* entry = EntryOf(context, slot);
        if (entry->opening.underWay)
        {
            if (maudOpeningDone(&entry->opening))
            {
                EndRebuild(context, slot, now);
            }
            continue;
        }
        bool lost = entry->threadRunning && atomic_load(&entry->lost);
        bool needed = lost || !entry->used || (Running(slot) && !entry->threadRunning) ||
                      slot->core.binding.suspension == maud_suspendPlatform;
        if (!needed || !maudWantsReopen(slot) || !maudRetryDue(&slot->core.binding, now))
        {
            continue;
        }
        if (lost)
        {
            StopThread(entry);
        }
        Disconnect(entry);
        if (!BeginRebuild(context, slot))
        {
            maudReportReopen(context, slot, false, now);
        }
    }
}
