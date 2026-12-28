// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Streams on CoreAudio: an AUHAL output unit per stream.

#ifndef MAUL_AUDIO_SRC_COREAUDIO_STREAM_H
#define MAUL_AUDIO_SRC_COREAUDIO_STREAM_H

#include "context_core.h"

// Opens the stream's unit on its device, if it has one.
maudResult maudCoreAudioAttachStream(maudContext* context, maudStreamSlot* slot);

// Stops and disposes of the stream's unit; afterwards the IO thread no
// longer touches the stream.
void maudCoreAudioDetachStream(maudContext* context, maudStreamSlot* slot);

// Ends an opening under way and releases what it had opened.
void maudCoreAudioGiveUpOpening(maudContext* context, maudStreamSlot* slot);

// Gives back the stream's buffers, once detached.
void maudCoreAudioReleaseStream(maudContext* context, maudStreamSlot* slot);

// Starts or stops the stream's unit.
void maudCoreAudioSetStreamActive(maudContext* context, maudStreamSlot* slot, bool active);

// Begins to open the stream's unit again on its current device, on a
// thread of its own (opening.h); a later drain runs it if the stream runs.
// The unit of an object stream, or of a duplex stream that asks for voice
// processing, opens before this returns.
void maudCoreAudioRetargetStream(maudContext* context, maudStreamSlot* slot);

// Takes in the openings that ended, and begins one for every running
// stream that has no unit.
void maudCoreAudioResumeStreams(maudContext* context);

// Opens again every stream's unit, after the audio server restarted.
void maudCoreAudioReopenStreams(maudContext* context);

#endif // MAUL_AUDIO_SRC_COREAUDIO_STREAM_H
