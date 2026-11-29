// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The real FFT's vector stages per backend (real_fft_stages.h), chosen
// once per plan: AVX2 where an x86-64 CPU and its operating system run
// AVX2 and FMA3, the build's baseline (SSE2, NEON, wasm simd128 or
// scalar) otherwise. Every backend gives the same bits, so the choice
// changes only the speed.

#ifndef MAUL_AUDIO_SRC_REAL_FFT_KERNEL_H
#define MAUL_AUDIO_SRC_REAL_FFT_KERNEL_H

#include <stdint.h>

typedef struct maudFftKernels
{
    // "baseline" or "avx2".
    const char* name;
    // The stages of m complex values from groups of 8 up, decimation in
    // time; the stages' twiddles from groups of 8, their real and
    // imaginary parts each a table of m - 4.
    void (*time)(float* re, float* im, const float* wr, const float* wi, uint32_t m);
    // The same stages, decimation in frequency, from the largest down.
    void (*frequency)(float* re, float* im, const float* wr, const float* wi, uint32_t m);
} maudFftKernels;

extern const maudFftKernels maudFftKernelsBaseline;

// MAUD_FFT_AVX2 comes from the build (CMakeLists.txt), only to the
// kernel files and only where the AVX2 file gets AVX2's flags.
#if defined(MAUD_FFT_AVX2) && (defined(__x86_64__) || defined(_M_X64))
#define MAUD_FFT_HAS_AVX2 1
extern const maudFftKernels maudFftKernelsAvx2;
#endif

// The kernels this CPU runs fastest: the same for every call.
const maudFftKernels* maudChooseFftKernels(void);

#endif // MAUL_AUDIO_SRC_REAL_FFT_KERNEL_H
