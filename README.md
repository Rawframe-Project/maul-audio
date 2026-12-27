# Maul Audio

Audio devices and spatial sound in C, for games, tools and voice applications, with no dependencies beyond each platform's own audio API.

[![CI](https://github.com/Rawframe-Project/maul-audio/actions/workflows/ci.yml/badge.svg)](https://github.com/Rawframe-Project/maul-audio/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/github/license/Rawframe-Project/maul-audio)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Rawframe-Project/maul-audio)](https://github.com/Rawframe-Project/maul-audio/releases)

A program that makes sound has to find the output, play to it without dropouts, follow the user when they plug in headphones, and survive the sound server restarting. A game also wants its sources placed around the listener, muffled behind walls, and ringing in the room they are in. Maul Audio does both, in two parts a program can use apart:

- **Device**: playback, capture, duplex and loopback streams on Linux (PipeWire, PulseAudio, ALSA), Windows, macOS, iOS, Android and the web; device lists and hotplug, following the default device, typed device loss, a stream clock for synchronization, the platform's voice processing and the library's own (voice detection, gain control, noise suppression, echo cancellation), and an offline backend for tests and rendering to memory.
- **Spatial**: binaural rendering through HRTF sets, a third-order ambisonic bed, speaker panning and decoding, air absorption, directivity, occlusion and transmission, a parametric reverb, geometric reflections, paths around corners, and probe sets baked offline to the same bytes on every platform.

Both parts share two analyzers and an effect: a spectrum analyzer, for meters and anything else that follows a signal's bands; an offline analysis of a signal's loudness, onsets, tempo and beats, saved to the same bytes on every platform; and a pitch shifter that keeps duration and the stereo image.

It owns no mixer, voices or decoders: the program mixes, and the library moves its frames to and from the device or renders the sources it is given. Nothing on the audio thread allocates, locks or waits.

| Work | Time | One core in real time |
|---|---|---|
| A binaural source, moving | 8.9 us | about 1,100 sources |
| A binaural source, still (with the near field) | 4.0 (6.6) us | about 2,500 (1,500) sources |
| A source's direct effects (air absorption, a wall's transmission), moving | 3.6 us | about 2,800 sources |
| A source into the third-order bed | 0.3 us | about 31,000 sources |
| The bed decoded binaurally | 43 us | once per listener |
| A reverb | 29 us | about 350 reverbs |
| Noise suppression, mono (16 kHz, 48 kHz) | 4.9, 11.7 us | |
| Echo cancellation, mono (16 kHz, 48 kHz) | 19.2, 60 us | |

Per 10 ms of 48 kHz audio on one core of an AMD Ryzen 9 5900X (Linux, Clang 20, Release).

## Quick start

It builds with CMake 3.25 or newer and GCC 14 or newer, Clang 19 or newer, or Apple Clang. Ubuntu 24.04's default compiler is GCC 13, which the build refuses, so there install GCC 14, with Git and CMake, and tell CMake to use it:

```sh
sudo apt install git cmake gcc-14 pkg-config libpipewire-0.3-dev libasound2-dev libpulse-dev
export CC=gcc-14
```

Then, on Linux and macOS:

```sh
git clone https://github.com/Rawframe-Project/maul-audio.git
cd maul-audio
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/sample_binaural data/hrtf/sadie2-ku100-48k.maudhrtf circle.wav
./build/sample_devices 10
```

`sample_binaural` renders a source circling the listener to a WAV file; `sample_devices` lists the devices and plays a tone for ten seconds. On a machine without a sound device, `sample_devices` exits 1 and names the cause, such as `no stream: maud_errorPlatform`. On Linux the build also needs pkg-config and the development headers of PipeWire, ALSA and PulseAudio, which the apt line above installs.

A `build/` that GCC 13 already configured keeps that compiler and fails again ("GCC 14 or newer is required"). Remove it and configure again, with `CC` exported as above, then carry on with the rest of the block from `cmake --build build`:

```sh
rm -rf build && cmake -B build -DCMAKE_BUILD_TYPE=Release
```

On Windows the library builds with `clang-cl`, and on the web with Emscripten; [Platforms](docs/user/platforms.md) lists what each needs.

Install with `cmake --install build --prefix <prefix>` and use it from CMake:

```cmake
find_package(maul-audio REQUIRED CONFIG)
target_link_libraries(app PRIVATE maul-audio::maul-audio)
```

or through pkg-config as `maul-audio`. [Getting started](docs/user/getting-started.md) covers the build options and the model the API follows.

## Platforms

Linux, Windows 10 and later, macOS, iOS, Android 11 and later, and browsers through Emscripten, with GCC 14 or Clang 19 and newer (`clang-cl` on Windows). The public headers are C17 and C++17, so any C or C++ program can include them. CI builds and tests every platform; [Platforms](docs/user/platforms.md) lists what each one needs.

## Documentation

- [The documentation site](https://rawframe-project.github.io/maul-audio/), with the API reference generated from the headers.
- [User documentation](docs/README.md): one page per part of the library.
- [How it works](docs/internals/overview.md) and [how to develop it](docs/operations/development.md).
- [Changelog](CHANGELOG.md).

Maul Audio belongs to the Maul family of standalone C libraries, which share one set of conventions.

## Contributing

Issues are welcome. Pull requests are accepted for issues a maintainer has approved; see [CONTRIBUTING.md](https://github.com/Rawframe-Project/.github/blob/main/CONTRIBUTING.md). The project is developed with AI coding agents, directed and reviewed by its maintainers; outside contributions follow the [AI policy](https://github.com/Rawframe-Project/.github/blob/main/AI_POLICY.md).

## License

Maul Audio is under the [MIT license](LICENSE). Some of its source files are altered versions of other projects' code and stay under those projects' licenses too. Each says at its top what is theirs and what is ours; [overview.md](docs/internals/overview.md#where-the-code-comes-from) lists them.

- The echo canceller follows [SpeexDSP](https://gitlab.xiph.org/xiph/speexdsp), copyright Jean-Marc Valin and Epic Games, under the BSD 3-Clause license.
- The gain control and the voice detector follow [WebRTC](https://webrtc.googlesource.com/src), copyright the WebRTC project authors, under the BSD 3-Clause license, with a patent grant beside it.
- Volumetric occlusion, the direct effect's gains and equalizer bands, diffraction and the reflections off a surface follow [Steam Audio](https://github.com/ValveSoftware/steam-audio), copyright Valve Corporation, under the Apache License 2.0.
- The rotation of an ambisonic bed follows Google's [Spherical Harmonics](https://github.com/google/spherical-harmonics) and [Resonance Audio](https://github.com/resonance-audio/resonance-audio), copyright Google Inc., under the Apache License 2.0.
- The loudness filter follows [libebur128](https://github.com/jiixyj/libebur128), copyright Jan Kokemüller, under the MIT license; the search for beats follows [librosa](https://github.com/librosa/librosa), copyright the librosa development team, under the ISC license.
- A few constants of the math functions are those of Stephen L. Moshier's [Cephes](https://www.netlib.org/cephes/) and Sun Microsystems' [fdlibm](https://www.netlib.org/fdlibm/).

If you pass the library on, as source or inside a program, pass on `LICENSE` and the texts in [LICENSES/](LICENSES) with it. An installed package has them all in `share/licenses/maul-audio/`.

The default HRTF set in `data/hrtf/` is made from the SADIE II database (University of York) under the Apache License 2.0; `data/hrtf/sadie2-ku100.notice.txt` carries its notice. `tools/sofa_to_maudhrtf.py` and `tools/near_field_table.py` use numpy and h5py (BSD 3-Clause); nothing outside the platform's own libraries is linked into the library.
