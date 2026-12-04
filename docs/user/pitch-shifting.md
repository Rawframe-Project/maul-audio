# Pitch shifting

The pitch shifter (`maul-audio/pitch.h`) moves a signal's frequencies up or down and keeps its duration: as many frames come out as go in, a fixed latency later. It is base code, in builds of either part alone, and needs no context, device or thread; a program runs it on its audio thread or anywhere else.

## Contents

- [Shifting a signal](#shifting-a-signal)
- [Latency and the window](#latency-and-the-window)
- [What it sounds like](#what-it-sounds-like)

## Shifting a signal

```c
maudPitchShifterDef def = maudDefaultPitchShifterDef();   // 48 kHz, stereo, a window of 2,048
maudPitchShifter* shifter = NULL;
maudResult result = maudCreatePitchShifter(&def, &shifter);
if (result == maud_success)
{
    maudPitchShiftParams params = {.semitones = 5.0f};   // a fourth up
    result = maudPitchShifter_Process(shifter, &params, frames, frames, frameCount);
}
maudDestroyPitchShifter(shifter);
```

- Frames are interleaved in the def's layout, in any count per call, and may be processed in place.
- The shift is in semitones, up to `MAUD_MAX_PITCH_SEMITONES` (two octaves) each way; frequencies are multiplied by 2^(semitones / 12). A program with a ratio passes 12 log2(ratio).
- A new shift moves from the previous call's across the call, a step every quarter window, so a shift that changes every block glides. The first call after creation or `maudPitchShifter_Reset` starts at its own.
- Every channel moves alike, so the differences between channels hold and a stereo image stays where it was.
- At 0 semitones from creation or a reset the frames come out as they went in, delayed by the latency.
- `Process` allocates, locks and waits for nothing. A sample that is not finite spoils the shifter until it is reset.

## Latency and the window

A frame comes out `windowSize` frames after it goes in, and `maudPitchShifter_GetLatency` reads that number. The def's `windowSize`, a power of two from 256 to 8,192, trades latency for resolution: the default 2,048 at 48 kHz holds 43 ms and tells apart frequencies 23 Hz apart, enough for a low voice or a bass line. A window of 1,024 halves the latency and suits voices and higher instruments; 4,096 suits low, dense music where latency does not matter. At other rates, scale the window with the rate to keep the same times.

A 10 ms block of 48 kHz stereo costs about 30 microseconds on a desktop core (an AMD Ryzen 9 9950X, Release), mono about 23, with little change between windows of 1,024 and 4,096: about 300 stereo shifters on one core in real time.

## What it sounds like

The shifter finds the peaks of the spectrum every quarter window and moves each with the frequencies around it, keeping the moved partials' phases running at their new rate. Steady tones, voices and chords come out clean: a sine shifted by up to two octaves stays within 0.1% of its new frequency with the rest over 40 dB below it, and a harmonic tone lands within half a decibel per third of an octave of the same tone played at the new pitch. A sharp attack spreads over one window at most and is not repeated or smeared further.

Formants move with the pitch, as they do on a tape played faster: a voice shifted up sounds smaller. Frequencies shifted past half the rate are dropped.

To hear it on a recording, `sample_pitch <in.wav> <out.wav> <semitones> [window]` shifts a 16-bit WAV file and keeps its length.
