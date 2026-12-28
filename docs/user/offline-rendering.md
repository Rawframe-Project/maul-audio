# Offline rendering

The offline backend plays to no hardware. The program renders each stream on its own thread at a clock it drives, and scripts the devices: it adds and removes them, moves defaults and changes their formats, and the context reacts as it would to the platform. It is how a program tests its audio code without a sound card, renders to a file faster than real time, or runs on a server.

The same inputs give the same samples on one platform and build. The offline backend is in every build.

## Rendering

An offline context starts with one stereo output and one stereo input at the def's `offlineSampleRate` (48,000 by default), each the default of its direction. Streams on it run in pull mode: `maudStream_Render` calls the callback once per period, on the calling thread, until it has filled the frames asked for.

```c
maudContextDef def = maudDefaultContextDef();
def.backend = maud_backendOffline;
maudContext* context = NULL;
maudResult result = maudCreateContext(&def, &context);
maudDeviceId speakers = {0, 0};
maudOfflineDeviceDef deviceDef = maudDefaultOfflineDeviceDef();   // stereo, 48 kHz
deviceDef.name = "Speakers";
deviceDef.nameLength = 8;
if (result == maud_success)
{
    result = maudCreateOfflineDevice(context, &deviceDef, &speakers);
}
maudStreamDef streamDef = maudDefaultStreamDef();
streamDef.mode = maud_modePull;   // the host's thread renders
streamDef.callback = Play;
streamDef.user = &synth;
maudStreamId stream = {0, 0};
if (result == maud_success)
{
    result = maudCreateStream(context, &streamDef, &stream);
}
if (result == maud_success)
{
    result = maudStream_Start(context, stream);
}
float frames[2 * 480];
if (result == maud_success)
{
    result = maudStream_Render(context, stream, frames, 480);   // 10 ms
}
```

The frame count of a call need not be a multiple of the period: the stream keeps what is left of a period for the next call. Its position and clock advance by exactly the frames rendered.

A refused render writes silence over the frames, so a program that misses a status writes nothing stale. A stopped stream or a call of the wrong kind is refused this way. Two refusals leave the frames as they were. One is a call back in: `maud_errorBusy` for a render from the stream's own callback while the same thread renders it, or from the context's allocator, since the outer call may be filling those frames. A render another thread holds is not one, and its frames are silenced. The other is a NULL context or a stale stream id, when no stream says how many frames the buffer holds. `maudStream_RenderObjects` silences the bed the same way, and on any refusal but a call back in clears each object's record and its frames, keeping its `samples` pointer.

## Capture and loopback

`maudStream_Feed` hands frames to an input stream, and a loopback stream takes what its device played the same way:

```c
maudStreamDef loopbackDef = maudDefaultStreamDef();
loopbackDef.direction = maud_directionLoopback;   // what the speakers play
loopbackDef.device = speakers;
loopbackDef.mode = maud_modePull;
loopbackDef.callback = Reference;
loopbackDef.user = &reference;
maudStreamId loopback = {0, 0};
if (result == maud_success)
{
    result = maudCreateStream(context, &loopbackDef, &loopback);
}
if (result == maud_success)
{
    result = maudStream_Start(context, loopback);
}
if (result == maud_success)
{
    result = maudStream_Feed(context, loopback, frames, 480);   // what they played
}
```

An object stream renders with `maudStream_RenderObjects`, the caller standing in for the platform's renderer: it gets the bed and each object's frames with the position and gain the callback gave it.

## Scripting devices

| Call | What the platform would have done |
|---|---|
| `maudCreateOfflineDevice` | A device was plugged in. It becomes the default if its direction had none, and streams waiting for one move to it. |
| `maudDestroyOfflineDevice` | A device was unplugged. Streams following the default move; streams made on it are suspended. |
| `maudOfflineDevice_SetDefault` | The user picked another default. |
| `maudOfflineDevice_SetForm` | Headphones were plugged into the device's jack. |
| `maudOfflineDevice_SetFormat` | The user picked another format in the system's settings. |
| `maudOfflineDevice_SetSpatializer` | The user turned a platform spatializer on. |
| `maudOfflineDevice_SetRefusal` | Another program took the device, or it stopped taking the stream's format. New streams on it are refused with `maud_errorPlatform` or `maud_errorUnsupported`, or, for the first, made and held where the def asks for it (`holdOnRefusal`); streams on it wait with `maud_suspendPlatform` until the refusal is cleared or they move off it. |

Each posts the notifications a real change would, in the same order, so a program's handling of device churn can be tested on every platform. An offline device runs at any rate from 8,000 to 384,000 without conversion; there is no platform converter, so `maud_ratePlatformConverted` is refused.

## Threads

Rendering and feeding are real-time safe: they allocate, lock and wait for nothing. A stream renders on one thread at a time, and a stream's own callback may render or feed another offline stream but not itself. Control calls (creating, starting, scripting devices) go on the thread that uses the context, as on every backend.
