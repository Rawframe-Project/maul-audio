# Performance

How fast maul-audio does its work next to the libraries a program would otherwise use for the same work, and the targets it holds itself to. `bench/` measures the library against its own baseline; `tools/compare/` measures it against its rivals.

- [What is compared](#what-is-compared)
- [Running the comparison](#running-the-comparison)
- [Results](#results)
- [Targets](#targets)

## What is compared

maul-audio owns no mixer, voices, resampler or decoders (a stream never resamples behind the host's back), so it is not compared with miniaudio on mixing, resampling or decoding. It is compared where a rival does the same work:

| Work | maul-audio | Rivals |
|---|---|---|
| The device path: a stereo 48 kHz output whose callback only writes silence | the Pulse and PipeWire backends | miniaudio 0.11.26, through PulseAudio (it has no PipeWire backend) |
| A binaural source, still and moving | `maudBinaural` on the shipped SADIE II set (128 taps) | Steam Audio 4.8.1's binaural effect on its default HRTF, nearest and bilinear |
| A source into a third-order bed, and the bed decoded for both ears | `maudEncodeAmbisonic`, `maudBinauralDecoder` | Steam Audio's ambisonic encode and binaural effects; Resonance Audio, which renders every source through its bed |
| A parametric reverb | `maudReverb` into a first-order bed | Steam Audio's parametric reflection effect into four channels; Resonance Audio's room effects |
| Noise suppression and echo cancellation, mono, 16 and 48 kHz | `maudNoiseSuppressor`, `maudEchoCanceller` (0.2 s path) | WebRTC's audio processing module v2.1 (the freedesktop.org build PulseAudio and PipeWire use), each part alone; SpeexDSP 1.2.1 |

Every rival is fetched at a fixed commit, or as a release archive checked by its SHA-256, in `tools/compare/CMakeLists.txt` and `tools/compare/run.sh`. Steam Audio is Valve's release binary, built with Intel IPP and choosing AVX2 or AVX-512 at run time, as programs ship it; the others are built from source in Release. maul-audio is built as it ships, for the x86-64 baseline (SSE2), with floating-point contraction off.

Each DSP case runs 10 ms blocks on the same input: the best of five runs of 2,000 blocks after a warm-up, as time per block and its share of one core in real time, and its instructions per frame, counted by callgrind on 200 blocks. The device case measures the audio thread's CPU time between one callback's return and the next one's entry, over 20 s against a private PipeWire daemon and its PulseAudio server: the library's period loop and the platform client's work for it, without the host's callback.

## Running the comparison

```sh
tools/compare/run.sh              # every case; writes out/compare/results.txt
tools/compare/run.sh 'binaural'   # the cases whose name matches
```

It runs on Linux (on Windows, in the workspace's WSL distribution through its `tools/linux.sh`), needs `valgrind`, and builds WebRTC with Meson from a virtual environment of its own. Run it on a quiet machine, through the workspace's heavy-job wrapper. Timings are never a CI gate, and CI does not build `tools/compare/`.

Echo cancellation's quality at 48 kHz, below and above 8 kHz, is measured on the same build:

```sh
tools/compare/aec_quality.sh synthetic   # formant-synthesized speech; writes out/compare/aec-quality-synthetic.txt
tools/compare/aec_quality.sh vctk        # VCTK 0.92's recordings, fetched once (11.7 GB) and checked by hash
```

Each scene (`tools/compare/aec_quality.cpp`) plays 40 s of far end, near end alone, double talk and an echo path change through 48 kHz paths whose highs decay faster. For the full-band canceller, a band-split prototype (`aec_split.h`) and WebRTC's AEC3, it gives the echo removed (ERLE), the time to reach 10 and 20 dB, the near end's gain while both speak, and the echo removed while both speak. The two corpora are reported apart.

## Results

Recorded on an AMD Ryzen 9 9950X, Ubuntu 24.04 under WSL 2, clang 20, Release. Times are per 10 ms block at the case's rate. Times moved by 10 to 30 % between two runs on this shared machine; instruction counts did not move. A ratio is maul-audio's time over the rival's from the same run, so above 1 means maul-audio is slower.

| Work | maul-audio | Rival | Ratio |
|---|---|---|---|
| Device path, PulseAudio | 94.8 us (0.95 %) | miniaudio 170.2 us (1.70 %) | 0.56 |
| Device path, PipeWire | 93.0 us (0.93 %) | none | |
| Binaural source, still | 1.70 us, 96 instr/frame | Steam Audio, nearest: 1.90 us, 114 | 0.90 |
| Binaural source, moving | 2.78 us, 142 | Steam Audio, bilinear: 4.04 us, 238 | 0.69 |
| Binaural source, moving, with the near field | 4.58 us, 173 | (Steam Audio has none) | |
| A source into the third-order bed | 0.459 us, 30 | Steam Audio: 0.593 us, 35; Resonance Audio, a source's share: 1.75 us, 82 | 0.77; 0.26 |
| The third-order bed decoded binaurally | 29.7 us, 1,054 | Steam Audio: 36.3 us, 1,840; Resonance Audio, its bed's share: 75.4 us, 4,229 | 0.82; 0.39 |
| A reverb | 19.3 us, 771 | Steam Audio, parametric: 25.4 us, 907; Resonance Audio's room effects: 41.5 us, 1,890 | 0.76; 0.47 |
| Noise suppression, 16 kHz | 3.79 us, 359 | WebRTC: 4.38 us, 464; SpeexDSP: 5.93 us, 473 | 0.87 |
| Noise suppression, 48 kHz | 8.21 us, 255 | WebRTC: 8.57 us, 293; SpeexDSP: 20.0 us, 487 | 0.96 |
| Echo cancellation, 16 kHz | 16.4 us, 2,356 | WebRTC AEC3: 23.8 us, 2,361; SpeexDSP: 10.6 us, 1,637 | 0.69 |
| Echo cancellation, 48 kHz | 44.5 us, 2,014 | WebRTC AEC3: 30.1 us, 1,005; SpeexDSP: 42.8 us, 2,030 | 1.48 |

Resonance Audio's shares come from its pipeline with 1 and 16 moving sources: a source's share is the difference over 15 sources, its bed's the rest. Its room effects are the difference its reverb and early reflections make to one source. SpeexDSP's echo canceller is a single adaptive filter without WebRTC's or maul-audio's delay estimation and residual suppression, so it is listed but not a target.

Instruction counts are not cycles: Steam Audio's AVX-512 instructions each do sixteen floats' work where maul-audio's SSE2 ones do four (eight in its FFT, ramp mixes, FIR and reverb on an AVX2 CPU, sixteen in its FIR on an AVX-512 CPU), and the 9950X runs both at about the same rate. Part of every gap to Steam Audio is that width. Callgrind runs no AVX-512, so the binaural rows' counts are those of the AVX2 FIR, while their times are the AVX-512 one's.

## Targets

maul-audio aims to be no slower than the fastest rival doing the same work on the same machine. SpeexDSP is not a target where it does less work (its echo canceller), nor Steam Audio's nearest-neighbour binaural for a moving source, which switches responses without crossfading.

| Target | Met | Issue |
|---|---|---|
| The device path no slower than miniaudio's on the same server | Yes (0.56) | |
| A binaural source no slower than Steam Audio's (still: nearest, moving: bilinear) | Yes (0.90, 0.69) | #411 |
| A source into the bed no slower than Steam Audio's | Yes (0.77) | #412 |
| The bed decoded no slower than Steam Audio's | Yes (0.82) | #413 |
| A reverb no slower than Steam Audio's parametric one | Yes (0.76) | #414 |
| Noise suppression no slower than WebRTC's | Yes (0.87, 0.96) | #415 |
| Echo cancellation no slower than WebRTC's AEC3 | 16 kHz yes (0.69); 48 kHz no (1.48), a chosen quality trade | #416 |

When a change moves a row, run `tools/compare/run.sh` for its cases, quote both runs in the pull request, and record the row here.

At 48 kHz the echo canceller stays full band, at about 1.5 times AEC3's cost, by choice. AEC3 adapts its filter below 8 kHz only and gives the band above one gain from the band below; a prototype that does the same (`aec_split.h`, with a power model of the high band's echo of its own) costs 0.88 of AEC3's, but above 8 kHz it removes less echo than AEC3 on both corpora, and less than the full band on real speech. Means over six scenes each, above 8 kHz:

| Above 8 kHz | Full band | Split prototype | AEC3 |
|---|---|---|---|
| Echo removed, far end alone (VCTK; synthetic) | 29.1; 52.3 dB | 26.0; 28.1 dB | 38.7; 29.9 dB |
| Echo removed while both speak | 11.5; 24.3 dB | 8.4; 16.3 dB | 14.6; 8.0 dB |
| The near end's gain while both speak | -9.1; -1.5 dB | -20.1; -11.2 dB | -35.4; -29.0 dB |

AEC3 buys its echo removal above 8 kHz by taking the near end's highs out while both speak, 35 dB on real speech; the full band keeps them within 9 dB.
