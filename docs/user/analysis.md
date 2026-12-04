# Analysis

Two analyzers measure signals: the spectrum analyzer follows a signal as it plays, for meters and visuals, and the signal analyzer measures a whole signal ahead of time, for results a program stores. Both belong to neither part, so a build with only the Device part or only the Spatial part has them.

## The spectrum analyzer

A meter, a visual that moves with the sound, or anything else that follows a signal wants its level in frequency bands. The spectrum analyzer gives it: the power of the frames it is given in bands the program chooses, smoothed for display, and the transform's own frequencies for a program that draws its own spectrum. It stands alone, as the voice processors do: no context, no stream, its own def and allocator. It takes interleaved float frames in any count, in a stream's callback or anywhere else, and analyzes every `hop` frames the last `fftSize` frames of each channel under a Hann window. What it reads after a run of frames does not depend on how the frames were cut. Analyzing and reading are real-time safe; it is used by one thread at a time.

```c
maudSpectrumAnalyzerDef def = maudDefaultSpectrumAnalyzerDef();   // 48 kHz, mono, ten octaves
def.bandCount = 30;   // thirds of an octave from 20 Hz
maudResult result = maudGetSpectrumBandEdges(maud_bandSpacingLogarithmic, 30, 20.0f, 20480.0f,
                                             def.bandEdges);
maudSpectrumAnalyzer* analyzer = NULL;
if (result == maud_success)
{
    result = maudCreateSpectrumAnalyzer(&def, &analyzer);
}
float levels[30];
if (result == maud_success)
{
    result = maudSpectrumAnalyzer_Analyze(analyzer, frames, frameCount, NULL);
}
if (result == maud_success)
{
    result = maudSpectrumAnalyzer_GetBands(analyzer, NULL, levels, 30);   // in dB
}
maudDestroySpectrumAnalyzer(analyzer);
```

- **Bands.** Up to `MAUD_MAX_SPECTRUM_BANDS` (64), each from one edge to the next in hertz, anywhere from 0 to half the rate; they need not touch. `maudGetSpectrumBandEdges` spaces them evenly in hertz or in ratio (octaves, thirds of an octave).
- **Levels.** A band reads the mean square of what each channel holds in it, added over the channels: a sine of peak amplitude `a` reads `a^2 / 2`, so a full-scale sine reads -3.01 dB, and the same sine in both channels of a pair 0 dB. Silence reads -200 dB.
- **Resolution.** The transform's frequencies are `sampleRate / fftSize` apart: 23.4 Hz for the default 2,048 frames at 48 kHz. A band narrower than that still reads the power around it times its width, so low thirds of an octave read sensibly but cannot tell two tones in one frequency apart; a larger `fftSize`, up to `MAUD_MAX_SPECTRUM_SIZE` (16,384), resolves them at the cost of following changes more slowly.
- **Timing.** A band follows the signal every `hop` frames, 21 ms by default. `attack` and `release` smooth it: the time to rise or fall by 1 - 1/e of a step, 0 and 0.3 s by default, a meter's usual fast rise and slow fall. `maudSpectrumAnalyzer_GetBins` reads the last hop's frequencies unsmoothed.
- **Hops.** The first hop comes `hop` frames after creation or `maudSpectrumAnalyzer_Reset`, the frames before them taken as silence; `Analyze` reports how many hops a call completed.

Samples must be finite: a NaN or an infinity spoils the bands until a reset. A power too large for a float reads `FLT_MAX`.

## Offline analysis

A program that drives events from a track's beats or levels its sounds by their loudness wants those measured once, ahead of time, and stored. The signal analyzer measures a whole signal and saves the result as bytes: the loudness, the onsets, the tempo and the beats. The same frames give the same bytes on every platform, compiler and build, so a result computed on one machine can be shipped and read on every other one, and two machines that compute it agree. It runs on the program's threads, never on an audio thread.

```c
maudSignalAnalyzerDef def = maudDefaultSignalAnalyzerDef();   // 48 kHz, stereo, up to ten minutes
maudSignalAnalyzer* analyzer = NULL;
maudResult result = maudCreateSignalAnalyzer(&def, &analyzer);
if (result == maud_success)
{
    result = maudSignalAnalyzer_Feed(analyzer, frames, frameCount);   // as often as needed
}
size_t size = 0;
if (result == maud_success)
{
    result = maudSignalAnalyzer_Save(analyzer, stored, capacity, &size);
}
maudDestroySignalAnalyzer(analyzer);
```

`maudSignalAnalyzer_Save` with no bytes answers `maud_errorCapacity` and the size it needs. Frames may be fed in any count, and the bytes do not depend on how they were cut. The def's `maxFrames` sizes the analyzer's memory, up to `MAUD_MAX_ANALYSIS_FRAMES`; frames past it are refused with `maud_errorCapacity`.

The bytes load back into an analysis, checked whole first, as an HRTF set or a bake is:

```c
maudSignalAnalysisDef def = maudDefaultSignalAnalysisDef();
def.bytes = stored;
def.byteCount = size;
maudSignalAnalysis* analysis = NULL;
maudSignalAnalysisInfo info = {0};
maudResult result = maudLoadSignalAnalysis(&def, &analysis);
if (result == maud_success)
{
    result = maudSignalAnalysis_GetInfo(analysis, &info);   // the loudness, the tempo, the counts
}
uint32_t beats[16];
if (result == maud_success && info.beatCount >= 16)
{
    result = maudSignalAnalysis_GetBeats(analysis, 0, 16, beats);   // frames from the start
}
maudDestroySignalAnalysis(analysis);
```

- **Loudness.** The integrated loudness in LUFS, gated as ITU-R BS.1770-4 gates it, and the loudness range in LU, as EBU Tech 3342 measures it; a momentary (400 ms) and a short-term (3 s) curve, a point every 100 ms; the sample peak in dBFS and the true peak in dBTP. The channels are weighed by their speakers' positions as the recommendation weighs them: the low-frequency channel not at all, side speakers by 1.41. Silence, or a signal too short to measure, reads -200.
- **Onsets.** Where sounds start, as frames, and how strongly: the rise of the spectrum's levels in quarter-octave bands every 10 ms, above its mean over the surrounding second, in multiples of its mean over the whole signal. The def's `onsetThreshold` keeps the stronger ones; 2 keeps clear attacks and leaves most of a sustained sound's wavering.
- **Tempo and beats.** The tempo in beats per minute, within the def's range, and how sure it is, from 0 to 1; then the beats, as frames, found by following the onsets at about that period. A signal without a pulse still gets a tempo, with a low confidence: read the confidence before trusting the beats. Bars and downbeats are not found.

Onsets and beats are placed on 10 ms steps: an onset lies within about 5 ms of a sharp attack, and later in a sound that swells.
