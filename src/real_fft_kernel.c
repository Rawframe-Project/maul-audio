// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The real FFT's stages for the build's baseline (four lanes), and the
// choice of kernels (real_fft_kernel.h). The CPU test runs on any x86-64
// CPU: this file is built without AVX2's flags.

#include "real_fft_kernel.h"

#include "real_fft_stages.h"

#include "maul-audio/base.h"

#include <stdbool.h>

#if defined(MAUD_FFT_HAS_AVX2) && defined(_MSC_VER)
#include <intrin.h>
#endif

static void Time(float* re, float* im, const float* wr, const float* wi, uint32_t m)
{
    for (uint32_t half = 4; half < m; half *= 2)
    {
        maudFftTimeStage(re, im, wr + half - 4, wi + half - 4, m, half, false);
    }
}

static void Frequency(float* re, float* im, const float* wr, const float* wi, uint32_t m)
{
    for (uint32_t half = m / 2; half >= 4; half /= 2)
    {
        maudFftFrequencyStage(re, im, wr + half - 4, wi + half - 4, m, half, false);
    }
}

const maudFftKernels maudFftKernelsBaseline = {"baseline", Time, Frequency};

#if defined(MAUD_FFT_HAS_AVX2)
// Whether the CPU has AVX2 and FMA3 and the operating system saves their
// registers, as cpu.c's AVX2 check: GCC and Clang check it all with one
// builtin; MSVC and clang-cl spell out cpuid and xgetbv.
MAUD_NODISCARD static bool HasAvx2(void)
{
#if defined(_MSC_VER)
    int regs[4];
    __cpuid(regs, 0);
    if (regs[0] < 7)
    {
        return false;
    }
    __cpuidex(regs, 1, 0);
    bool osxsave = ((regs[2] >> 27) & 1) != 0;
    bool fma = ((regs[2] >> 12) & 1) != 0;
    bool avx = ((regs[2] >> 28) & 1) != 0;
    if (!(osxsave && avx && fma) || (_xgetbv(0) & 0x6) != 0x6)
    {
        return false;
    }
    __cpuidex(regs, 7, 0);
    return ((regs[1] >> 5) & 1) != 0;
#else
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
}
#endif

const maudFftKernels* maudChooseFftKernels(void)
{
#if defined(MAUD_FFT_HAS_AVX2) && !defined(MAUL_AUDIO_SIMD_FORCE_SCALAR)
    if (HasAvx2())
    {
        return &maudFftKernelsAvx2;
    }
#endif
    return &maudFftKernelsBaseline;
}
