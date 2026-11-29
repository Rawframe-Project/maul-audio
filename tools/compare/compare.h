// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The comparison harnesses' shared driver. A case is one library doing
// one piece of work on 10 ms blocks; the driver times it on the host
// clock (the best of five runs, after a warm-up) or, under callgrind,
// runs it inside Measured() so that `--toggle-collect=Measured` counts
// only the blocks' instructions.
//
//     compare_spatial list
//     compare_spatial time <case>
//     valgrind --tool=callgrind --toggle-collect=Measured compare_spatial count <case>

#ifndef MAUL_AUDIO_COMPARE_H
#define MAUL_AUDIO_COMPARE_H

#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace compare
{

// One case: its name, the frames it moves per block (its block is 10 ms
// at its rate), and a factory that makes its state and returns the work
// of one block, or nothing when the library refuses the setup.
struct Case
{
    std::string name;
    int frames;
    std::function<std::function<void(int)>()> make;
};

inline std::vector<Case>& Cases()
{
    static std::vector<Case> cases;
    return cases;
}

inline void Add(std::string name, int frames, std::function<std::function<void(int)>()> make)
{
    Cases().push_back({std::move(name), frames, std::move(make)});
}

// The counted blocks, kept out of line so that callgrind can toggle on
// them by name.
extern "C" __attribute__((noinline)) inline void Measured(const std::function<void(int)>* block,
                                                          int first, int count)
{
    for (int i = first; i < first + count; ++i)
    {
        (*block)(i);
    }
}

inline int Main(int argc, char** argv)
{
    if (argc >= 2 && std::strcmp(argv[1], "list") == 0)
    {
        for (const Case& c : Cases())
        {
            std::printf("%s\n", c.name.c_str());
        }
        return 0;
    }
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s list | time <case> | count <case>\n", argv[0]);
        return 2;
    }
    bool timing = std::strcmp(argv[1], "time") == 0;
    for (const Case& c : Cases())
    {
        if (c.name != argv[2])
        {
            continue;
        }
        std::function<void(int)> block = c.make();
        if (!block)
        {
            std::printf("%s refused\n", c.name.c_str());
            return 1;
        }
        // A warm-up long enough for a reverb's or a canceller's state to
        // fill, then the measure.
        for (int i = 0; i < 300; ++i)
        {
            block(i);
        }
        if (!timing)
        {
            const int count = 200;
            Measured(&block, 300, count);
            std::printf("%s blocks %d frames %d\n", c.name.c_str(), count, c.frames);
            return 0;
        }
        const int count = 2000;
        double best = 1e30;
        for (int run = 0; run < 5; ++run)
        {
            auto start = std::chrono::steady_clock::now();
            Measured(&block, 300 + run * count, count);
            std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
            best = elapsed.count() < best ? elapsed.count() : best;
        }
        double micro = best / count * 1e6;
        // A block is 10 ms of audio, so its share of one core is its time
        // over 10 ms.
        std::printf("%s us %.3f share %.4f\n", c.name.c_str(), micro, micro / 10000.0 * 100.0);
        return 0;
    }
    std::fprintf(stderr, "no case %s\n", argv[2]);
    return 2;
}

} // namespace compare

#endif // MAUL_AUDIO_COMPARE_H
