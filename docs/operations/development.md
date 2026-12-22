# Development

How to build and test the library while working on it, regenerate its data, and measure it.

## Contents

- [Toolchain](#toolchain)
- [Building and testing](#building-and-testing)
- [Shared family files](#shared-family-files)
- [Generated sources and data](#generated-sources-and-data)
- [Benchmarks](#benchmarks)
- [Fuzzing](#fuzzing)

## Toolchain

GCC 14 or Clang 19 and newer (the family refuses older compilers, since the library is C23), CMake 3.25, Ninja, and the development headers of PipeWire, PulseAudio and ALSA on Linux. The checks also need `clang-format` at the version CI pins (22.1.5, from pip), `clang-tidy-20` and Python 3. The organization's CI image (`ghcr.io/rawframe-project/ci-cpp`) has all of them, and runs locally with Docker.

On Ubuntu 24.04, the workspace's WSL distribution included, the default `gcc` is 13: pass `-DCMAKE_C_COMPILER=gcc-14` or `clang-20`. Run large builds and full test runs through the workspace's heavy-job wrapper (`$RAWFRAME_ROOT/tools/heavy.sh`).

## Building and testing

Every CI cell is a CMake preset (`CMakePresets.json`) built in `out/<preset>`:

```sh
cmake --preset linux-clang-20-asan
cmake --build --preset linux-clang-20-asan
ctest --preset linux-clang-20-asan -L reverb        # one suite, by its label
```

Each suite is `test/test_<name>.c`, registered as `<name>` with the label `<name>`. Debug presets turn the library's internal assertions on (`MAUD_ASSERT`, [invariant.h](../../src/invariant.h)); the `-asan` presets add AddressSanitizer and UBSan, `-tsan` ThreadSanitizer. [Checks](checks.md) lists the tiers of `tools/check.sh` and what CI runs. The `changed` tier runs before every push once `git config core.hooksPath tools/hooks` installs `tools/hooks/pre-push`; inside the Rawframe workspace on Windows the hook runs it in the workspace's WSL distribution.

The backend suites need a platform; [Test environments](test-environments.md) says how each one runs. A backend suite whose platform is absent exits 77, which CTest reports as skipped and CI as a failure.

## Shared family files

The family's shared files (the conventions page, formatting and analysis settings, CMake modules, the test harness and the checks in `tools/`) are written by the organization's sync tool and must not be edited here:

```sh
python3 ../../.github/maul/family_sync.py --check maul-audio
python3 ../../.github/maul/family_sync.py --write maul-audio
```

A change to one is made in the canonical copy first, through the manager. They are the files under `maul/files/` in that repository and the renamed ones its `maul/libraries.txt` names for this library.

## Generated sources and data

| Path | Generator | When to run it |
|---|---|---|
| `src/near_field_table.c` | `python3 tools/near_field_table.py src/near_field_table.c` (numpy), with `--reference test/near_field_reference.h` for the test's exact values | Never, unless the near-field model changes. The output depends only on the script and numpy's arithmetic. |
| `data/hrtf/sadie2-ku100-48k.maudhrtf` | `tools/sofa_to_maudhrtf.py` (numpy, h5py), see below | When the HRTF format or its conversion changes. |
| `data/golden/*.wav` | `MAUD_WRITE_GOLDEN=1 ctest -R '^golden$'` | When rendering changes on purpose. |
| `data/bake/office.maudbake` | `MAUD_WRITE_GOLDEN=1 ctest -R '^spatializer_bake$'` | When baking changes on purpose. `data/bake/office-frozen.maudbake` is not rewritten when results change: it pins the format's reading while the golden bake follows the bake's results. Only a new format version converts it, its values kept (version 3, tagged fields, was the last). |
| `README.md`'s cost table | `python3 tools/cost_table.py` from `bench/baseline.txt` | When the baseline is recorded again. |

A pull request that rewrites a golden file says which change in results caused it.

### The default HRTF set

`data/hrtf/sadie2-ku100-48k.maudhrtf` is generated, never edited, from the SADIE II database's subject D1 (a Neumann KU100 dummy head, University of York, Apache License 2.0):

- **Source:** `D1_HRIR_SOFA.zip` from <https://zenodo.org/records/12092466> (SADIE II v2-2), SHA-256 `366321fa78f211bacc0ec6bea96701625b196a5db54ec16748b0eab0b9705f75`; its member `D1_HRIR_SOFA/D1_48K_24bit_256tap_FIR_SOFA.sofa`, SHA-256 `9af7cb19531e52fb7ae8ec92621e6ab62b1d5fe584b3742be36699a0ddb0ccd4`.
- **Command,** with numpy 2.5.3 and h5py 3.16.0:

  ```sh
  tools/sofa_to_maudhrtf.py D1_48K_24bit_256tap_FIR_SOFA.sofa \
      data/hrtf/sadie2-ku100-48k.maudhrtf \
      --name "SADIE II D1 (KU100), 48 kHz" \
      --license-file data/hrtf/sadie2-ku100.notice.txt
  ```

- **Result:** 1,652 directions on 37 rings, 128 taps at 48 kHz, measured at 1.2 m, 853,944 bytes, SHA-256 `078fa52db8d39fd5bff5875ce888f9d3dcd24b06f9ecf3beaf6b7e7325784d41`.

`data/hrtf/sadie2-ku100.notice.txt` carries the copyright, the license notice, the reference the authors ask for and the changes made; the same text is inside the file. `data/hrtf/apache-2.0/` holds the license text exactly as published, with its SHA-256.

### Golden renders and bakes

The golden renders are four scenes rendered through the offline backend at 48 kHz in 10 ms blocks on the shipped HRTF set, stored as 16-bit stereo WAV so anyone can listen to them: noise through the binaural effect circling and rising past the listener (`hrtf-sweep.wav`), a third-order bed turned a full turn (`ambisonic-rotation.wav`), a source walking behind a wall with the spatializer's occlusion and transmission feeding the direct effect (`occlusion-walk.wav`), and a burst of noise through the reverb (`reverb-tail.wav`). A render passes when each 10 ms block's error is at least 50 dB below the reference block's level.

`data/bake/office.maudbake` is the office scene of `test/test_spatializer_bake.c` (5 x 3 x 4 m, a material per wall, 20 probes on a 1 m grid, 1,024 rays, reflections of order 1 over 0.05 s), baked by the library. The test bakes it again and requires the same bytes on every platform.

## Benchmarks

`bench/` holds plain C benchmarks with fixed inputs, built with the library (`MAUL_AUDIO_BUILD_BENCH`): `maul-audio_bench_binaural`, `_bench_scene`, `_bench_speakers`, `_bench_control`, `_bench_voice`, `_bench_stream` and the family's `_bench`. Each times its runs with a monotonic clock ([bench_clock.h](../../bench/bench_clock.h)), never the wall clock, which can step during a run, and prints the best of several runs beside its row in `bench/baseline.txt`, which records the figures and a budget per row on one machine. Timings are never a CI gate: wall time is not repeatable on shared runners. `tools/compare/` measures the library against its rivals on the same work ([Performance](performance.md)).

Measure in a Release build on a quiet machine, alternating the old and new code, and quote both in the pull request. When a change means to move a figure, record the row again in `bench/baseline.txt` and run `tools/cost_table.py` so the README's table follows; `tools/cost_table.py --check` fails when the two differ.

On the web, `bench/size_web.c` links one feature at a time, so the web cell reports what each costs a page.

## Fuzzing

`test/fuzz_hrtf.c`, `test/fuzz_bake.c` and `test/fuzz_analysis.c` fuzz the three loaders with libFuzzer (`-DMAUL_AUDIO_FUZZ=ON`, Clang), and `test/fuzz_scene.c` the geometry a host hands over: an acoustic scene's mesh, the rays it answers, the instances it makes, moves and destroys, and a probe set's points or generation box, each held to what its header promises, a set also saved and read back. `test/fuzz_spatializer.c` fuzzes the spatializer's calls (sources, poses, materials, direct steps, reverberation estimates and rendered reflections) against a host whose ray queries answer anything, and holds each result to the ranges its header gives. `test/fuzz_voice.c` fuzzes the voice processors' defs and frames: each processor runs the same frames whole and in cuts the input chooses, and is held to its header's promises, among them that the two agree bit for bit. A target's first byte chooses what the rest is (CMakeLists.txt says how), so `tools/fuzz_seeds.sh` seeds each target with the minimized corpus in `test/corpus/<target>/`, the shipped HRTF set behind a `0x01`, the shipped bakes behind a `0x03` and the stored analysis behind a `0x00`. `fuzz_scene` has no committed corpus: `tools/fuzz_scene_seeds.py` builds its seeds, scenes made by hand, since fuzz inputs are never committed. CI carries a larger corpus per target from night to night, each in an Actions cache of its own. AddressSanitizer and UBSan watch both the target and the library, and undefined behavior stops a run as a crash does, leaving the input that caused it. Always pass `-max_total_time`:

```sh
cmake -B out/fuzz -G Ninja -DCMAKE_C_COMPILER=clang-20 -DMAUL_AUDIO_FUZZ=ON -DMAUL_AUDIO_BUILD_TESTS=OFF
cmake --build out/fuzz
tools/fuzz_seeds.sh out/corpus
./out/fuzz/fuzz_bake -max_total_time=60 out/corpus/fuzz_bake
```

To grow a corpus, run a target on a copy of its directory, then merge back what reaches new code: `fuzz_bake -set_cover_merge=1 test/corpus/fuzz_bake grown/`. A crash becomes a test in its module's suite with the minimized input. A finding in CI is uploaded only sealed, as the artifact `fuzz-sealed-<target>`; a maintainer opens it with the private key, `age -d -i KEY NAME.tar.age | tar -xf -`, and replays the input it holds.
