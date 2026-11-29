// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The run-time AVX2 test (cpu_avx2.h). Built without AVX2's flags, so it
// runs on any x86-64 CPU. It keeps nothing: each answer is read from
// what the runtime or the operating system recorded at start, so a call
// costs a load or two, cheap enough for every block on the audio thread.

#include "cpu_avx2.h"

#if defined(MAUD_HAS_AVX2) && defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// Older SDKs lack the name; Windows versions that predate the flag
// answer false, and the baseline runs.
#ifndef PF_AVX2_INSTRUCTIONS_AVAILABLE
#define PF_AVX2_INSTRUCTIONS_AVAILABLE 40
#endif
#endif

bool maudCpuHasAvx2(void)
{
#if defined(MAUD_HAS_AVX2) && !defined(MAUL_AUDIO_SIMD_FORCE_SCALAR)
#if defined(_WIN32)
    // Read from the shared page the kernel fills at boot, and set only
    // where the kernel saves AVX's registers. FMA3 is not asked: the
    // kernels use no fused multiply-add (no MulAdd, contraction off),
    // and every CPU that reports AVX2 to Windows has it.
    return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != 0;
#else
    // The runtime's record of cpuid and xgetbv, made once at start: the
    // CPU has the instructions and the operating system saves their
    // registers.
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
#else
    return false;
#endif
}
