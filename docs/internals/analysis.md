# Analysis

The spectrum analyzer ([spectrum.c](../../src/spectrum.c)) is base code: it needs the real FFT and the allocator, both already in the base, and nothing of either part. A meter belongs as much beside a spatial mix as beside a capture stream, so in one part it would be missing from builds of the other alone, and the other part could not use it without calling across.

## One hop

Each channel keeps its last `fftSize` samples in a ring, written in runs that stop at the ring's end and at the next hop, so a call's frames are copied once whatever their count. At a hop each ring is unrolled oldest first under a periodic Hann window, `0.5 - 0.5 cos(2 pi n / N)`, and transformed by the real FFT the noise suppressor uses ([real_fft.h](../../src/real_fft.h)). The channels' squared magnitudes add in double.

Each frequency is scaled by `2 / (N sum w^2)`, and 0 Hz and half the rate, which have no mirror, by half that. By Parseval's theorem the scaled powers then add to the windowed frame's mean square over the window's mean square, which for a stationary signal is its mean square: a sine of amplitude `a` adds to `a^2 / 2`, however the window spreads it over neighbouring frequencies.

## Bands

Frequency `k` stands for the interval `k +- 1/2` of the resolution, clipped to 0 and half the rate. A band adds its frequencies, each weighted by the share of its interval between the band's edges: only the first and the last can be partial, so the band keeps its first and last frequency and their two weights, worked out once at creation, and the hop adds the frequencies between at weight 1. Bands that tile a range share every frequency in it out whole, so their sum is the frequencies' sum; a band narrower than one frequency reads that frequency's power times its share, the density there times the band's width.

## Smoothing

A band's power moves toward the hop's by `1 - keep` per hop, with `keep = exp(-hop / rate / time)` for the attack when it rises and the release when it falls, 0 when the time is 0. The smoothed powers are kept in double and flushed below the normal range, so a band that falls toward silence never runs on subnormals. A power too large for a float is held at `FLT_MAX` where it is read; the decibels come from the double.

