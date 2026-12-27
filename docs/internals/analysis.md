# Analysis

## The spectrum analyzer

The spectrum analyzer ([spectrum.c](../../src/spectrum.c)) is base code: it needs the real FFT and the allocator, both already in the base, and nothing of either part. A meter belongs as much beside a spatial mix as beside a capture stream, so in one part it would be missing from builds of the other alone, and the other part could not use it without calling across.

### One hop

Each channel keeps its last `fftSize` samples in a ring, written in runs that stop at the ring's end and at the next hop, so a call's frames are copied once whatever their count. At a hop each ring is unrolled oldest first under a periodic Hann window, `0.5 - 0.5 cos(2 pi n / N)`, and transformed by the real FFT the noise suppressor uses ([real_fft.h](../../src/real_fft.h)). The channels' squared magnitudes add in double.

Each frequency is scaled by `2 / (N sum w^2)`, and 0 Hz and half the rate, which have no mirror, by half that. By Parseval's theorem the scaled powers then add to the windowed frame's mean square over the window's mean square, which for a stationary signal is its mean square: a sine of amplitude `a` adds to `a^2 / 2`, however the window spreads it over neighbouring frequencies.

### Bands

Frequency `k` stands for the interval `k +- 1/2` of the resolution, clipped to 0 and half the rate. A band adds its frequencies, each weighted by the share of its interval between the band's edges: only the first and the last can be partial, so the band keeps its first and last frequency and their two weights, worked out once at creation, and the hop adds the frequencies between at weight 1. Bands that tile a range share every frequency in it out whole, so their sum is the frequencies' sum; a band narrower than one frequency reads that frequency's power times its share, the density there times the band's width.

### Smoothing

A band's power moves toward the hop's by `1 - keep` per hop, with `keep = exp(-hop / rate / time)` for the attack when it rises and the release when it falls, 0 when the time is 0. The smoothed powers are kept in double and flushed below the normal range, so a band that falls toward silence never runs on subnormals. A power too large for a float is held at `FLT_MAX` where it is read; the decibels come from the double.

## The signal analyzer

The signal analyzer ([analysis.c](../../src/analysis.c)) is base code for the same reason as the spectrum analyzer, and it needs no part's code either: the real FFT through a spectrum analyzer of its own, the portable functions, the CRC-32 and the tagged fields, all of which are base code. Its results are content, as a bake is, so it follows the bake's rules for bits: double or float arithmetic in a fixed order, the transcendental functions of [portable_math.h](../../src/portable_math.h), and the library's floating-point environment for every call that computes. The real FFT's tables come from the same portable functions, so a transform gives the same bits on every platform, not only on every CPU.

### Feeding

Each frame goes through three measurements:

- **Loudness.** Each channel through the K filter of BS.1770-4, a high shelf then a high pass in double, their coefficients worked out for the rate by the bilinear transform of the analog prototypes whose transforms at 48 kHz are the recommendation's (libebur128's design). The weighted squares add into 100 ms segments, which end at `floor((k + 1) * rate / 10)` frames, so a rate that is not a multiple of 10 still steps exactly. Every segment's energy is kept.
- **Peaks.** The highest sample, and the highest value of a Hann-windowed sinc interpolator of 16 taps a phase at four times the rate (twice from 96 kHz, none from 192 kHz), each phase scaled to unit gain at 0 Hz.
- **Onsets.** A spectrum analyzer with a transform of the largest power of two within a sixteenth of a second, a hop of a hundredth of a second rounded to frames, and quarter-octave bands from 62.5 Hz to 16 kHz or half the rate. At each hop each band's level is taken in dB above a -100 dB floor, and the rises over the last hop's add into the hop's flux.

### Saving

Saving works from what feeding kept, and leaves it as it was, so frames may follow a save.

- **Curves.** A momentary point is the mean square of the 4 segments ending with it, a short-term one of 30, the time before the start counted as silence, as -0.691 + 10 log10 of it.
- **Integrated loudness.** Over the momentary windows wholly inside the signal: those above -70 LUFS, then those above both -70 and 10 LU under their mean, averaged as energies.
- **Range.** Over the short-term windows wholly inside: those above -70 LUFS and 20 LU under their energy mean, sorted, the value at the 95th percentile less the one at the 10th, each the nearest rank (`floor(p (n - 1) + 1/2)`).
- **Novelty.** Each hop's flux less the mean flux of the hops within half a second, held at 0 from below, divided by its mean over the signal.
- **Onsets.** A hop whose novelty reaches the threshold, is above the 3 hops before it and at least the 3 after.
- **Tempo.** The autocorrelation of the novelty, less its mean and divided by the pairs it sums, at each whole lag the tempo range allows, weighed by a preference for 120 beats a minute that halves at about 1.2 octaves either side (Ellis, 2007); the best lag, moved by a parabola through it and its neighbours. The confidence is its autocorrelation over the novelty's variance, held between 0 and 1.
- **Beats.** Ellis's dynamic programming, with librosa's constants and trimming: each hop scores its novelty, over its standard deviation, plus the best score of a hop half a period to two periods back, less 100 times the square of the log of the step over the period; the last beat is the best score in the last period, and the links back give the others. Beats at either end weaker than half the beats' root mean square novelty are dropped.

A hop's onset or beat is placed at the middle of its newest hop of frames: on log levels, the rise of a sharp attack is greatest at the first hop whose window holds it, however little of the window's weight lies there.

### Cost

Feeding costs, by count rather than by measurement, 64 multiply-adds a sample a channel for the true peak below 96 kHz (four phases of 16 taps), 10 for the K filter's two biquads, and a transform every 10 ms; saving is linear in the hops times the lags of the tempo range. The memory is sized by `maxFrames`: 8 bytes a segment and about 40 a hop.
