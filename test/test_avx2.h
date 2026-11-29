// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// For the whitebox tests of kernels built twice (cpu_avx2.h): on a
// machine that runs AVX2, the library must have chosen its AVX2 kernels.
// The machine is asked by the library's own test of the CPU and the
// operating system, apart from whether the build has the kernels, so a
// build that left them out, or never chose them, fails there; elsewhere
// the baseline is the right choice and the check holds.

#ifndef MAUL_AUDIO_TEST_TEST_AVX2_H
#define MAUL_AUDIO_TEST_TEST_AVX2_H

#include "cpu_avx2.h"
#include "test_harness.h"

#include <stdio.h>
#include <string.h>

// Prints the kernels a library entry chose ("baseline" or "avx2") and
// checks that they are the AVX2 ones on a machine that runs AVX2.
static inline void CheckAvx2Chosen(const char* backend)
{
    printf("kernels chosen: %s\n", backend);
    CHECK(!maudCpuRunsAvx2() || strcmp(backend, "avx2") == 0,
          "the AVX2 kernels chosen on a machine that runs AVX2");
}

#endif // MAUL_AUDIO_TEST_TEST_AVX2_H
