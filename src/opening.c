// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// One opening: a worker that runs once, its result published by done.

#include "opening.h"

static void Run(void* user)
{
    maudOpening* opening = user;
    opening->result = opening->open(opening->entry);
    atomic_store_explicit(&opening->done, true, memory_order_release);
}

void maudBeginOpening(maudOpening* opening, maudResult (*open)(void* entry), void* entry)
{
    opening->open = open;
    opening->entry = entry;
    atomic_store_explicit(&opening->done, false, memory_order_relaxed);
    atomic_store_explicit(&opening->givenUp, false, memory_order_relaxed);
    opening->underWay = true;
    if (!maudStartHelper(&opening->worker, Run, opening, "maud-open"))
    {
        Run(opening);
    }
}

bool maudOpeningDone(const maudOpening* opening)
{
    return opening->underWay && atomic_load_explicit(&opening->done, memory_order_acquire);
}

maudResult maudEndOpening(maudOpening* opening)
{
    maudJoinWorker(&opening->worker);
    opening->underWay = false;
    return opening->result;
}

void maudGiveUpOpening(maudOpening* opening)
{
    if (opening->underWay)
    {
        atomic_store_explicit(&opening->givenUp, true, memory_order_release);
        maudResult result = maudEndOpening(opening);
        (void)result;
    }
}
