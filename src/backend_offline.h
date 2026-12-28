// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// What the offline backend and its scripting share.

#ifndef MAUL_AUDIO_SRC_BACKEND_OFFLINE_H
#define MAUL_AUDIO_SRC_BACKEND_OFFLINE_H

#include "context_core.h"

// Holds each stream on a refusing device as a failed reopen does, and
// lets go one held so whose device takes it again: on another device, a
// move has already resumed it. The scripting calls it after each change.
void maudApplyRefusals(maudContext* context);

#endif // MAUL_AUDIO_SRC_BACKEND_OFFLINE_H
