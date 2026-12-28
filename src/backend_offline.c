// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The offline backend: no hardware and no thread. Its devices are
// scripted by the host and run at any rate, so a required rate is
// always native; it has no converter. The caller's thread renders its
// streams, so only pull mode exists. A device the host makes refuse
// streams refuses them here, as a platform's open would.

#include "backend_offline.h"

#include "backend.h"
#include "clock.h"
#include "context.h"
#include "device.h"
#include "follow.h"

#define OFFLINE_MIN_RATE 8000u
#define OFFLINE_MAX_RATE 384000u

// Adds one of the devices a context starts with, its name cut to the
// text limit; one whose key does not fit is left out, never refusing the
// context, since a key is never cut.
static maudResult AddStartingDevice(maudContext* context, maudDirection direction, const char* name,
                                    const char* key)
{
    if (!maudKeyFits(context, __builtin_strlen(key)))
    {
        return maud_success;
    }
    maudDeviceSpec spec = {
        .info = {.direction = direction,
                 .nativeLayout = maud_layoutStereo,
                 .nativeSampleRate = context->def.offlineSampleRate,
                 .minSampleRate = OFFLINE_MIN_RATE,
                 .maxSampleRate = OFFLINE_MAX_RATE,
                 // No platform renders between the backend and its caller.
                 .spatializer = direction == maud_directionOutput ? maud_spatializerNone
                                                                  : maud_spatializerUnknown},
        .name = name,
        .nameLength = maudCutUtf8(name, context->def.limits.deviceTextBytes),
        .key = key,
        .keyLength = __builtin_strlen(key),
    };
    maudDeviceId id;
    return maudAddDevice(context, &spec, &id);
}

static maudResult OpenContext(maudContext* context)
{
    maudResult result =
        AddStartingDevice(context, maud_directionOutput, "Offline output", "offline-output");
    if (result != maud_success)
    {
        return result;
    }
    return AddStartingDevice(context, maud_directionInput, "Offline input", "offline-input");
}

// What the device a stream is on refuses it with.
static maudResult RefusalOf(const maudContext* context, const maudStreamSlot* slot)
{
    const maudDeviceSlot* device = maudFindDevice(context, slot->core.binding.current);
    return device != nullptr ? device->refusal : maud_success;
}

static maudResult AttachStream(maudContext* context, maudStreamSlot* slot)
{
    return RefusalOf(context, slot);
}

// Holds each stream on a refusing device as a failed reopen does and, with
// release, lets go one held so whose device takes it again.
static void Apply(maudContext* context, bool release)
{
    int64_t now = maudNowNanoseconds();
    for (uint32_t i = 0; i < context->streams.capacity; ++i)
    {
        maudStreamSlot* slot = &context->streams.slots[i];
        const maudStreamBinding* binding = &slot->core.binding;
        if (!slot->live || binding->current.index1 == 0)
        {
            continue;
        }
        bool refused = RefusalOf(context, slot) != maud_success;
        if (refused && binding->suspension == maud_suspendNone)
        {
            maudReportReopen(context, slot, false, now);
        }
        else if (!refused && release && binding->suspension == maud_suspendPlatform)
        {
            maudReportReopen(context, slot, true, now);
        }
    }
}

void maudApplyRefusals(maudContext* context)
{
    Apply(context, true);
}

// Holds a stream the host let go on a refusing device, as a native
// backend's drain finds one it cannot open.
static void Pump(maudContext* context)
{
    Apply(context, false);
}

static maudResult OpenStream(const maudContext* context, const maudStreamDef* def,
                             const maudDeviceInfo* device, maudStreamFormat* formatOut)
{
    if (def->mode != maud_modePull || def->ratePolicy == maud_ratePlatformConverted)
    {
        return maud_errorUnsupported;
    }
    uint32_t native = device != nullptr ? device->nativeSampleRate : context->def.offlineSampleRate;
    uint32_t rate = def->ratePolicy == maud_rateNative ? native : def->sampleRate;
    *formatOut = (maudStreamFormat){
        .sampleRate = rate,
        .periodFrames = def->periodFrames != 0 ? def->periodFrames : rate / 100,
        .layout = def->layout,
        .ratePolicy = def->ratePolicy,
    };
    return maud_success;
}

// No platform stands between the offline backend and its caller: a
// marked stream is left as it is.
static maudSpatialMark MarkStream(const maudStreamDef* def, const maudStreamFormat* format)
{
    (void)def;
    (void)format;
    return maud_markHonored;
}

static const maudBackend s_offline = {
    .markStream = MarkStream,
    .rendersObjects = true,
    .kind = maud_backendOffline,
    .openContext = OpenContext,
    .closeContext = nullptr,
    .pump = Pump,
    .openStream = OpenStream,
    .attachStream = AttachStream,
    .detachStream = nullptr,
    .setStreamActive = nullptr,
    .retargetStream = nullptr,
    .rendersOnCaller = true,
    .loopback = true,
    .hasNoVoice = true,
};

const maudBackend* maudGetOfflineBackend(void)
{
    return &s_offline;
}
