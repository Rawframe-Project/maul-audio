# Maul Audio

Maul Audio is a C library of audio device I/O and spatial sound for games, tools and voice applications: streams, devices and voice processing on Linux, Windows, macOS, iOS, Android and the web (the Device part), and binaural, ambisonic and speaker rendering driven by geometry (the Spatial part). It is part of the Maul family; the family rules are in [docs/internals/maul-conventions.md](docs/internals/maul-conventions.md), and [docs/internals/overview.md](docs/internals/overview.md) explains how the parts fit.

It never compromises on:

1. **The audio thread.** Nothing the library runs there allocates, locks, waits or logs, and host code that calls back in is refused and counted, never trusted.
2. **Nothing changes silently.** A stream never resamples behind the host's back; every device change, suspension and dropped notification reaches the host as a typed record; a platform that cannot do something answers `maud_errorUnsupported`.
3. **Fixed memory.** Every object allocates when it is made, sized by named limits; going past a limit is `maud_errorCapacity`, never unbounded work.
4. **Hostile files.** HRTF sets and bakes are checked whole, every count against a limit, before anything is allocated, in every build.
5. **Bakes are content.** A bake is the same bytes on every platform, compiler and task split.

## Commands

```sh
tools/check.sh quick            # before every push: rules and format, no build (< 30 s); CI is the full check
tools/check.sh changed          # adds tidy on changed sources and the suites the changes reach (< 2 min)
tools/check.sh pr               # what the pull request check runs on Linux (< 10 min)
tools/check.sh full             # adds TSan, shared, each part alone, the private backend, Clang Release, longer fuzzing (< 20 min)
cmake --preset linux-clang-20-asan && cmake --build --preset linux-clang-20-asan   # one CI cell
ctest --preset linux-clang-20-asan -L reverb                  # one suite, by label: test/test_<label>.c
ctest --preset linux-clang-20-asan -L integration             # the suites that drive a real platform
python3 ../../.github/maul/family_sync.py --check maul-audio   # shared files
```

Run the `pr` and `full` tiers through the workspace's heavy-job wrapper (`$RAWFRAME_ROOT/tools/heavy.sh`) (on Windows, in the workspace's WSL distribution through its `tools/linux.sh`). Use gcc-14 or clang-20; Ubuntu 24.04's default gcc is too old for C23. Every CI cell is a preset in `CMakePresets.json` (configure, build and test of one name, built in `out/<preset>`); add a cell there, never as commands in a workflow. The macOS, iOS, Android, Windows and web cells cannot run on Linux: [docs/operations/test-environments.md](docs/operations/test-environments.md) says how they run.

## Ways to hurt yourself

- **Killing by pattern.** Never `pkill -f`, `pgrep | kill` or `kill` a PID found by matching a name or path: other sessions run sound servers, Wine, emulators, browsers and fuzzers on the same machine with the same names. Kill only a PID you started; `tools/pipewire_daemon.sh stop <dir>` stops only the daemons it started in `<dir>`.
- **Touching a real sound server.** CTest's `sound-server` fixture starts a private PipeWire daemon in the build tree for the suites that need one, and gives every other test an empty runtime directory. Never run a test binary by hand without that environment, and never point `pactl` or `pw-cli` at the session's own server, and never restart `pipewire`, `pipewire-pulse` or `coreaudiod` on a shared machine: the device checklist's restarts are for a developer's own hardware.
- **Sharing Wine.** Give Wine a prefix of your own (`WINEPREFIX`), hold one `wineserver -p` for a run and stop it after; another session's wineserver may exit under you.
- **Leaving emulators, simulators and browsers running.** Stop the Android emulator, iOS simulator, headless Chrome or test daemon you started when the run that needed it ends.
- **Endless fuzzing.** A libFuzzer target runs until it finds something. Always pass `-max_total_time`.
- **Rewriting golden data.** `MAUD_WRITE_GOLDEN` rewrites `data/golden/*.wav` and `data/bake/office.maudbake`. Set it only for a deliberate change of results, and say which change in the pull request. From 1.0.0 such a change is titled `feat`, since a patch release never changes results (`docs/operations/release.md`).
- **Editing generated or vendored files.** `src/near_field_table.c` is written by `tools/near_field_table.py`, `data/hrtf/sadie2-ku100-48k.maudhrtf` by `tools/sofa_to_maudhrtf.py` ([development.md](docs/operations/development.md#generated-sources-and-data) has the commands and sources); `data/hrtf/apache-2.0/` is the license exactly as published.
- **Editing shared family files.** These are synced from the canonical copies in the organization's `.github` repository (`maul/`) and fail CI when they differ: `docs/internals/maul-conventions.md`; `.clang-format`, `.clang-tidy`, `.editorconfig`, `.gitattributes`, `.gitignore`; `cmake/CompilerFlags.cmake`, `cmake/Install.cmake`, `cmake/Library.cmake`, `cmake/ReadVersion.cmake`, `cmake/Testing.cmake`, `cmake/Config.cmake.in`, `cmake/pkg-config.pc.in`, `cmake/HeaderCheck/CMakeLists.txt`; `bench/CMakeLists.txt`, `bench/bench_clock.h`; `test/test_harness.h`; and `tools/build_docs.py`, `check_docs.py`, `check_guide.py`, `check_lengths.py`, `check_modules.py`, `check_source.py`, `check_test_hygiene.py` with its fixtures in `tools/test_hygiene/`, `fuzz_target.sh`, `gen_api.py`, `run_quarantine.sh`, `tidy_filter.sh`, `hooks/pre-push`. Change the canonical copy first, through the manager.
- **Reaching Java by name without a keep rule.** `src/aaudio_java.c` finds `java/maul/audio` classes and members through JNI. A new one needs a rule in `java/proguard-rules.pro`; the Android tests are built by R8 and fail without it.

## Invariants

- **Two parts.** No Device source calls a Spatial one or the reverse; the `MAUL_AUDIO_DEVICE=OFF` and `MAUL_AUDIO_SPATIAL=OFF` builds link only while that holds. Shared code is the base (`MAUL_AUDIO_BASE_SOURCES` in `CMakeLists.txt`).
- **The audio thread.** Code reachable from a platform's audio callback, a stream's period loop, an effect's `Process` call or the spatializer's rendering side never allocates, locks, waits or calls the C library's I/O. State crosses threads through atomics and the published buffers [realtime.md](docs/internals/realtime.md) describes.
- **Core and backends.** Backends implement `src/backend.h`, report devices only through `src/device.h`, and never move streams: `src/follow.c` does. Platform callbacks only raise flags or queue records; the device table changes on the drain, on the host's thread.
- **Linux libraries are opened at run time** into tables (`*_api.c`); never call libpipewire, libpulse or libasound by name.
- **Web JavaScript** exists once, as `EM_JS` functions in the backend's C files.
- **Determinism.** Simulation results do not depend on the task split: rays in fixed order, batches of 64, sums in batch order, randomness hashed from indices. Code whose output is stored or compared across platforms calls `src/portable_math.h`, never `<math.h>`'s transcendental functions.
- **Library version:** `MAUD_VERSION_*` in `include/maul-audio/base.h`; CMake reads it there and `MAUD_ABI_VERSION` follows. Every root def (one whose creation takes no other library object) carries it second after its cookie, stamped by an inline default; its creation checks the cookie, then the version, and refuses another with `maud_errorVersion`. Before 1.0 the stamp includes the minor and the patch, since any release may break the interface.
- **Public headers** are the common subset of C17 and C++17 and declare only the API; every public function has a `///` block with `@param`, `@return` and a thread safety paragraph (`tools/check_docs.py`). No engine concept is named in them (`tools/check_litmus.py`).
- **Modules:** `tools/modules.txt` lists which module may include which. A new include needs a line there.
- **Assertions:** `MAUD_ASSERT` (`src/invariant.h`) checks internal invariants only, on in builds without `NDEBUG`, compiled out of Release, where audio-thread loops must not pay for it. Never assert on an argument, a platform report or a file's bytes: validate and return a status. Library code never calls `assert` or `abort`.
- **Limits:** every bound on memory or work is a field of a def or a named `MAUD_*` constant in a public header.
- **The README's cost table** is written from `bench/baseline.txt` by `tools/cost_table.py`; change the baseline, then run the tool.

## Testing

Follow the [repository standard's Tests section](https://github.com/Rawframe-Project/.github/blob/main/docs/repository-standard.md#tests); in this repository:

- Test the Device part's contract on the offline backend, which scripts device changes; test a backend against what its platform reports, never against the backend's private state.
- A suite that drives a real platform carries the `integration` label (the list in `CMakeLists.txt`) and is kept to end-to-end scenarios. It exits 77 only when its platform is absent; where the fixture or CI provides the platform, `MAUD_REQUIRE_<BACKEND>` is set and a platform that is present but failing fails the suite. CI fails on any skipped test.
- No unbounded wait: a wait on a platform is bounded well above its measured worst case and fails with a message that names what it waited for.
- A check that fails intermittently gets the `quarantine` label and an issue; it runs only at night until fixed, never retried.
- Spatial results are compared against the golden renders in `data/golden/` within -50 dB per block, and bakes against `data/bake/office.maudbake` byte for byte. Keep golden scenes few.
- Every C snippet of `docs/user/` appears unchanged in `test/test_guide.c`; `tools/check_guide.py` enforces it.
- A fuzz finding becomes a test in its module's suite with the minimized input.

## Documentation

Follow the [repository standard's Documentation section](https://github.com/Rawframe-Project/.github/blob/main/docs/repository-standard.md#documentation). A change in what a caller must do or can rely on updates its page of `docs/user/`; a change in how a backend or effect works, or why, updates its `docs/internals/` page; a change to a file format updates `docs/internals/file-formats.md` and the format's version. The API reference is generated from the headers into the documentation site; never commit it.

## Pull requests

Titles are conventional commits. Scopes: `context`, `device`, `stream`, `offline`, `voice`, `pipewire`, `pulse`, `alsa`, `wasapi`, `coreaudio`, `ios`, `aaudio`, `web`, `hrtf`, `binaural`, `ambisonics`, `speakers`, `direct`, `reverb`, `scene`, `spatializer`, `bake`, `build`, `bench`, `family`. Example: `fix(pulse): keep a pinned stream across a server restart`.

A pull request that changes results (a golden render, a bake, a stream's timing) says what changed and who hears it.
