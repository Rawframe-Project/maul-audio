# Maul Audio

A C library of audio device I/O (the Device part: streams, devices and voice processing on Linux, Windows, macOS, iOS, Android and the web) and spatial sound driven by geometry (the Spatial part: binaural, ambisonic and speaker rendering). [overview.md](docs/internals/overview.md) explains how the parts fit, and [maul-conventions.md](docs/internals/maul-conventions.md) has the Maul family's rules. Tests, documentation and pull requests follow the [repository standard](https://github.com/Rawframe-Project/.github/blob/main/docs/repository-standard.md).

It never compromises on:

1. **The audio thread.** Nothing the library runs there allocates, locks, waits or logs; host code that calls back in is refused and counted.
2. **Nothing changes silently.** No hidden resampling; every device change, suspension and dropped notification reaches the host as a typed record.
3. **Fixed memory.** Every object allocates when it is made, within named limits.
4. **Hostile files.** HRTF sets and bakes are checked whole before anything is allocated, in every build.
5. **Bakes are content:** the same bytes on every platform, compiler and task split.

## Commands

```sh
tools/check.sh quick            # what the pre-push hook runs; builds nothing
tools/check.sh changed          # adds tidy and the suites the changes reach
tools/check.sh pr               # what the pull request check runs on Linux; full goes further
cmake --preset linux-clang-20-asan && cmake --build --preset linux-clang-20-asan
ctest --preset linux-clang-20-asan -L reverb                  # one suite: test/test_<label>.c
ctest --preset linux-clang-20-asan -L integration             # the suites that drive a real platform
```

CI is the full check: before a push, run the tests the change reaches, not a whole tier. [test-environments.md](docs/operations/test-environments.md) says how the other platforms' cells run.

## What to know before a change

- **Never touch a real sound server.** CTest's `sound-server` fixture starts a private PipeWire. Never run a test binary without that environment, point `pactl` or `pw-cli` at the session's own server, or restart `pipewire`, `pipewire-pulse` or `coreaudiod` on a shared machine.
- **Wine** gets a prefix of your own and one `wineserver -p` for the run; another session's may exit under you.
- **Golden data.** Set `MAUD_WRITE_GOLDEN` only for a deliberate change of results, and name it; [release.md](docs/operations/release.md) says which release may carry one.
- **Two parts.** No Device source calls a Spatial one or the reverse; what they share is `MAUL_AUDIO_BASE_SOURCES`.
- **What the audio thread reaches** (a platform callback, a period loop, an effect's `Process`, the rendering side) never allocates, locks, waits or does I/O. State crosses threads as [realtime.md](docs/internals/realtime.md) describes.
- **Backends** never move streams: `src/follow.c` does. Platform callbacks only raise flags or queue records; the device table changes on the drain, on the host's thread.
- **Linux libraries are opened at run time** into tables. Never call libpipewire, libpulse or libasound by name.
- **Determinism.** Rays go in fixed order, in batches of 64 summed in batch order, with randomness hashed from indices. Output that is stored or compared uses `src/portable_math.h`, not `<math.h>`.
- **Android.** A Java member reached through JNI needs a rule in `java/proguard-rules.pro`.
- **The README's cost table** is written from `bench/baseline.txt` by `tools/cost_table.py`; other generated data is in [development.md](docs/operations/development.md#generated-sources-and-data).
- **Shared family files.** A file that also exists under `maul/files/` in the organization's `.github` repository, or that `maul/libraries.txt` there names for this library, is synced from it. Change it there first.

## Testing

- Test the Device contract on the offline backend, and a backend against what its platform reports, never its private state.
- A platform that is present but failing fails the suite; only an absent one skips. A wait on a platform is bounded, and its failure names what it waited for.
- A flaky check gets the `quarantine` label and an issue, never a retry.
- Keep golden renders few. They compare within -50 dB per block, bakes byte for byte.

## Pull requests

Scopes: `context`, `device`, `stream`, `offline`, `voice`, `pipewire`, `pulse`, `alsa`, `wasapi`, `coreaudio`, `ios`, `aaudio`, `web`, `hrtf`, `binaural`, `ambisonics`, `speakers`, `direct`, `reverb`, `scene`, `spatializer`, `bake`, `build`, `bench`, `family`.

A change of results (a golden render, a bake, a stream's timing) says what changed and who hears it.
