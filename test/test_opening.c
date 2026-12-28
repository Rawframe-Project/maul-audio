// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Opening away from the control thread (whitebox): beginning one does not
// wait for it, it is done only once it has its result, ending it returns
// that, and one given up is asked to return early. An opening is used
// again after it ended. Built where a backend uses it.

#include "opening.h"
#include "test_harness.h"

#include <string.h>

typedef struct Entry
{
    maudOpening opening;
    atomic_bool entered;
    atomic_bool leave;
    maudResult result;
    int opened;
} Entry;

// Opens once it is let go, or returns early once it is given up.
static maudResult Open(void* user)
{
    Entry* entry = user;
    atomic_store(&entry->entered, true);
    while (!atomic_load(&entry->leave))
    {
        if (atomic_load(&entry->opening.givenUp))
        {
            return maud_errorPlatform;
        }
    }
    ++entry->opened;
    return entry->result;
}

int main(void)
{
    Entry entry;
    memset(&entry, 0, sizeof(entry));
    CHECK(!maudOpeningDone(&entry.opening), "none under way is not done");
    maudGiveUpOpening(&entry.opening);
    CHECK(!entry.opening.underWay, "nor given up");

    maudBeginOpening(&entry.opening, Open, &entry);
    CHECK(entry.opening.underWay && !maudOpeningDone(&entry.opening),
          "begun, it returns before the opening ends");
    atomic_store(&entry.leave, true);
    while (!maudOpeningDone(&entry.opening))
    {
    }
    CHECK(maudEndOpening(&entry.opening) == maud_success && !entry.opening.underWay &&
              entry.opened == 1,
          "done, its result is taken");
    CHECK(!maudOpeningDone(&entry.opening), "ended, it is not done again");

    entry.result = maud_errorUnsupported;
    maudBeginOpening(&entry.opening, Open, &entry);
    CHECK(maudEndOpening(&entry.opening) == maud_errorUnsupported && entry.opened == 2,
          "ending one waits for it, and a failure is its result");

    atomic_store(&entry.leave, false);
    atomic_store(&entry.entered, false);
    maudBeginOpening(&entry.opening, Open, &entry);
    while (!atomic_load(&entry.entered))
    {
    }
    maudGiveUpOpening(&entry.opening);
    CHECK(!entry.opening.underWay && entry.opened == 2, "given up, it returned early");
    return s_failures == 0 ? 0 : 1;
}
