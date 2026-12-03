# Analysis

A meter, a visual that moves with the sound, or anything else that follows a signal wants its level in frequency bands. The spectrum analyzer gives it: the power of the frames it is given in bands the program chooses, smoothed for display, and the transform's own frequencies for a program that draws its own spectrum. It belongs to neither part, so a build with only the Device part or only the Spatial part has it.

## The spectrum analyzer

It stands alone, as the voice processors do: no context, no stream, its own def and allocator. It takes interleaved float frames in any count, in a stream's callback or anywhere else, and analyzes every `hop` frames the last `fftSize` frames of each channel under a Hann window. What it reads after a run of frames does not depend on how the frames were cut. Analyzing and reading are real-time safe; it is used by one thread at a time.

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
