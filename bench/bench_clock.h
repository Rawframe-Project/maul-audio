// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The benchmarks' clock: monotonic, so a run's time is never moved by a
// step of the wall clock (NTP's corrections, WSL's resynchronisation
// with its host), which can make a run's time wrong or even negative.
// QueryPerformanceCounter on Windows, CLOCK_MONOTONIC elsewhere;
// bench/Local.cmake asks for POSIX's declarations.

#ifndef MAUL_AUDIO_BENCH_CLOCK_H
#define MAUL_AUDIO_BENCH_CLOCK_H

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

// Seconds since an arbitrary start, for differences only.
static double Seconds(void)
{
#if defined(_WIN32)
    LARGE_INTEGER count;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return (double)count.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
#endif
}

#endif // MAUL_AUDIO_BENCH_CLOCK_H
