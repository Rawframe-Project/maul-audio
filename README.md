<h1 align="center">Maul Audio</h1>

<p align="center"><b>Spatial sound and audio devices in C.</b><br>
Hear where a sound is, through walls and around corners, on any output that is plugged in.<br>
No dependencies beyond the platform's own audio API. MIT.</p>

<p align="center">
<a href="https://github.com/Rawframe-Project/maul-audio/actions/workflows/ci.yml"><img src="https://github.com/Rawframe-Project/maul-audio/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
<a href="https://github.com/Rawframe-Project/maul-audio/releases"><img src="https://img.shields.io/github/v/release/Rawframe-Project/maul-audio?color=ff7a1a" alt="Release"></a>
<a href="LICENSE"><img src="https://img.shields.io/github/license/Rawframe-Project/maul-audio?color=565d65" alt="License: MIT"></a>
</p>

<p align="center"><img src="docs/media/ears.webp" width="100%" alt="A loudspeaker circles a dummy head. Beside them, two lines show what each ear gets: the click reaches the near ear earlier and louder, and the lines trade places as the loudspeaker passes to the other side. A number gives the lead of the near ear, up to 831 millionths of a second."></p>

<p align="center"><a href="docs/user/getting-started.md">Get started</a> · <a href="docs/user/spatial-audio.md">Spatial audio</a> · <a href="docs/user/devices-and-streams.md">Devices and streams</a> · <a href="https://rawframe-project.github.io/maul-audio/">Documentation</a></p>

A click from a loudspeaker, as each ear hears it. The far ear gets it later and quieter, and that is how a listener with headphones knows where a sound is. Maul Audio computes both signals; the lines are what it gave for every place the loudspeaker stands. Blender drew the head and the loudspeaker.

## What a wall takes away

<img src="docs/media/wall.webp" width="100%" alt="A concrete slab rolls between a loudspeaker and a dummy head. While the path is clear, both ears get a strong click. With the concrete between them, both lines go almost flat and the numbers read 16 dB less, and 24 dB less above 4 kHz. Then the slab rolls back and the click returns.">

The library traces the slab in its own scene and finds that it hides the loudspeaker, then the same click goes through with what the slab lets pass. It gets quieter, and the highs go first, so it sounds dull as well as far. How much a material lets through is the program's choice: here 30 % of the lows, 10 % of the mids and 2 % of the highs. The library can trace your level with its own ray tracer, or ask yours. Blender drew this scene too; the lines and the numbers come from the library's output.

## See it move

<table>
<tr>
<td width="50%"><img src="docs/media/room.webp" width="100%" alt="One clap in three rooms, drawn as bars that shrink as the sound dies away. In a closet it is gone after 0.2 seconds, in a living room after 0.5, and in a church it rings for 3.6 seconds."><br><b>Rooms.</b> Rays through the room's shape and materials find how long it rings, and the reverb plays it.</td>
<td width="50%"><img src="docs/media/plug.webp" width="100%" alt="A list of three outputs. A stream plays on the laptop speakers. Headphones are plugged in and the stream moves to them. They are pulled out and it moves back."><br><b>Devices.</b> A stream follows the user to the headphones they plug in, and back.</td>
</tr>
<tr>
<td width="50%"><img src="docs/media/voice.webp" width="100%" alt="A microphone signal of a voice in steady noise, and below it the same signal after the noise suppressor. In the pauses the level drops from 29 to 46 dB below full scale, and the words stay."><br><b>Voice.</b> Noise goes down and the words stay. Echo cancellation and gain control are there too.</td>
<td width="50%"><img src="docs/media/beats.webp" width="100%" alt="A drum loop scrolls past a line. A mark stands on every beat the library found, and a square lights up with each one. The tempo reads 111.8 beats per minute."><br><b>Beats.</b> Tempo, beats and loudness of a whole track, measured ahead of time.</td>
</tr>
</table>

Maul Audio computed what these four and the curves below show, and small scripts drew it. The outputs in the second one are made up, on the library's offline backend.

## How a direction sounds

<img src="docs/media/direction.svg" width="100%" alt="Two curves by direction, once around the head. The right ear gets the sound up to 831 microseconds before the left when it comes from the right, and as much after when it comes from the left. It is up to 14 dB louder on its own side.">

Measured from the rendered signals, once around the head at 0.6 m: the far ear is up to 0.8 milliseconds behind and up to 14 dB quieter. The set of ear responses that ships with the library is a Neumann KU 100 dummy head from the SADIE II database, and `tools/sofa_to_maudhrtf.py` makes one from any SOFA file.

```c
maudBinauralDef def = maudDefaultBinauralDef();
def.hrtf = hrtf;                                           // the ear responses, loaded once
maudBinaural* effect = NULL;
maudResult result = maudCreateBinaural(&def, &effect);

maudBinauralParams params = {{2.0f, 0.0f, -1.0f}, 0.5f};   // 2 m right, 1 m ahead; its gain
float* ears[2] = {left, right};
if (result == maud_success)
{
    result = maudBinaural_Process(effect, &params, mono, ears, 480);   // 10 ms at 48 kHz
}
```

## Two parts, used apart

**Spatial** places sounds for headphones or speakers:

- Binaural rendering, a third-order ambisonic bed for many sources, speaker panning and decoding.
- Walls that muffle, air that absorbs, sources that point somewhere, and a parametric reverb.
- Reflections and paths around corners from the program's own geometry, or from the library's ray tracer.
- Probe sets baked ahead of time, the same bytes on every platform.

**Device** talks to the hardware:

- Playback, capture, duplex and loopback streams on Linux (PipeWire, PulseAudio, ALSA), Windows, macOS, iOS, Android and the web.
- Device lists and hotplug: a stream follows the user to the headphones they plug in, and a lost device is reported with its reason.
- Voice: echo cancellation, noise suppression, gain control and voice detection, the platform's or the library's own.
- An offline backend that plays to memory, for tests, servers and files.

Both share a spectrum analyzer, an offline analysis of loudness, onsets, tempo and beats, and a pitch shifter that keeps the duration.

## What it costs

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

Per 10 ms of 48 kHz audio on one core of an AMD Ryzen 9 5900X (Linux, Clang 20, Release), measured by the project.

## Quick start

You need CMake 3.25 and a C23 compiler: GCC 14, Clang 19 or newer, Apple Clang, or `clang-cl` on Windows. Your own code can be C17 or C++17. Linux also needs pkg-config and the headers of the three sound systems; each is opened only when the program runs, so a machine may lack any of them:

```sh
sudo apt install pkg-config libpipewire-0.3-dev libasound2-dev libpulse-dev
```

```sh
git clone https://github.com/Rawframe-Project/maul-audio.git
cd maul-audio
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/sample_binaural data/hrtf/sadie2-ku100-48k.maudhrtf circle.wav
cmake --install build --prefix /path/to/prefix
```

`circle.wav` is a source going around the listener: put headphones on. `./build/sample_devices 10` lists the devices and plays a quiet tone for ten seconds.

On Windows, add `-T ClangCL` to the first `cmake` line and `--config Release` to the other two. Visual Studio needs its component "C++ Clang tools for Windows" for that.

On Ubuntu 24.04, whose default compiler is older, install `gcc-14` and add `-DCMAKE_C_COMPILER=gcc-14` to the first `cmake` line, in a fresh build directory. Then, in your project:

```cmake
find_package(maul-audio REQUIRED CONFIG)
target_link_libraries(app PRIVATE maul-audio::maul-audio)
```

`pkg-config maul-audio` works too. [Platforms](docs/user/platforms.md) lists what each platform needs.

## What to know first

- **Below 1.0.** A minor release may change the API; the [changelog](CHANGELOG.md) says which.
- **It has no mixer, voices or decoders.** The program mixes. The library moves its frames to and from the device, or renders the sources it is given.
- **The audio thread stays free.** Nothing on it allocates, locks or waits.
- **Repeatable, with a limit.** The same inputs give the same samples on one platform and build. Across platforms, rendered sound agrees within a small tolerance, while baked data and offline analysis are the same bytes everywhere.

## Learn more

[Spatial audio](docs/user/spatial-audio.md) · [Environments](docs/user/environments.md) · [Devices and streams](docs/user/devices-and-streams.md) · [Voice processing](docs/user/voice-processing.md) · [Analysis](docs/user/analysis.md) · [Pitch shifting](docs/user/pitch-shifting.md) · [Offline rendering](docs/user/offline-rendering.md) · [All pages](docs/README.md)

Maul Audio is one of the Maul libraries, standalone C libraries that share one set of conventions.

## Contributing

Bug reports and questions are welcome. Pull requests are accepted for issues a maintainer has approved; see [CONTRIBUTING.md](https://github.com/Rawframe-Project/.github/blob/main/CONTRIBUTING.md). Maul Audio is developed with AI coding agents, directed and reviewed by its maintainers; outside contributions follow the [AI policy](https://github.com/Rawframe-Project/.github/blob/main/AI_POLICY.md).

## License

Maul Audio is under the [MIT license](LICENSE). Some of its source files are altered versions of other projects' code and stay under those projects' licenses too. Each says at its top what is theirs and what is ours; [overview.md](docs/internals/overview.md#where-the-code-comes-from) lists them.

- The echo canceller follows [SpeexDSP](https://gitlab.xiph.org/xiph/speexdsp), copyright Jean-Marc Valin and Epic Games, under the BSD 3-Clause license.
- The gain control and the voice detector follow [WebRTC](https://webrtc.googlesource.com/src), copyright the WebRTC project authors, under the BSD 3-Clause license, with a patent grant beside it.
- Volumetric occlusion, the direct effect's gains and equalizer bands, diffraction and the reflections off a surface follow [Steam Audio](https://github.com/ValveSoftware/steam-audio), copyright Valve Corporation, under the Apache License 2.0.
- The rotation of an ambisonic bed follows Google's [Spherical Harmonics](https://github.com/google/spherical-harmonics) and [Resonance Audio](https://github.com/resonance-audio/resonance-audio), copyright Google Inc., under the Apache License 2.0.
- The loudness filter follows [libebur128](https://github.com/jiixyj/libebur128), copyright Jan Kokemüller, under the MIT license; the search for beats follows [librosa](https://github.com/librosa/librosa), copyright the librosa development team, under the ISC license.
- A few constants of the math functions are those of Stephen L. Moshier's [Cephes](https://www.netlib.org/cephes/) and Sun Microsystems' [fdlibm](https://www.netlib.org/fdlibm/).

If you pass the library on, as source or inside a program, pass on `LICENSE` and the texts in [LICENSES/](LICENSES) with it. An installed package has them all in `share/licenses/maul-audio/`.

The default set of ear responses in `data/hrtf/` is made from the SADIE II database (University of York) under the Apache License 2.0; `data/hrtf/sadie2-ku100.notice.txt` carries its notice. `tools/sofa_to_maudhrtf.py` and `tools/near_field_table.py` use numpy and h5py (BSD 3-Clause); nothing outside the platform's own libraries is linked into the library.
