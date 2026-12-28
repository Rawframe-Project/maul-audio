// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Opening a platform stream away from the control thread. A platform may
// take long to open a stream, or wait for a server that does not answer,
// and the drain that tries again runs on the host's thread, which in a
// game draws the picture. So a backend's drain begins the opening on a
// thread of its own, and a later drain ends it and takes the result.
//
// While an opening is under way its thread owns the backend's entry of
// the stream, and only reads the stream's def and format: the control
// thread leaves the entry alone, and gives the opening up before it
// changes the format or destroys the stream. What needs the context (its
// device table, its allocator) is done before it begins or once it has
// ended.

#ifndef MAUL_AUDIO_SRC_OPENING_H
#define MAUL_AUDIO_SRC_OPENING_H

#include "worker.h"

#include <stdatomic.h>

typedef struct maudOpening
{
    maudWorker worker;
    maudResult (*open)(void* entry);
    void* entry;
    // Written by the thread before it raises done.
    maudResult result;
    atomic_bool done;
    // Raised by the control thread: an open that waits looks at it and
    // returns early.
    atomic_bool givenUp;
    // The control thread's alone: between maudBeginOpening and
    // maudEndOpening.
    bool underWay;
} maudOpening;

// Runs open(entry) on a thread of its own. Where no thread can start it
// runs before this returns. The opening must not be under way.
void maudBeginOpening(maudOpening* opening, maudResult (*open)(void* entry), void* entry);

// Whether an opening under way has its result, so that ending it does
// not wait.
MAUD_NODISCARD bool maudOpeningDone(const maudOpening* opening);

// Waits for the opening under way and returns what it came to. A failed
// open leaves what it had made in the entry, for the caller to close.
MAUD_NODISCARD maudResult maudEndOpening(maudOpening* opening);

// Ends the opening early where it waits; the caller closes what it had
// opened. Nothing when none is under way.
void maudGiveUpOpening(maudOpening* opening);

#endif // MAUL_AUDIO_SRC_OPENING_H
