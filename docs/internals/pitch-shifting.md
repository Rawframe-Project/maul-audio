# Pitch shifting

How the pitch shifter (`src/pitch.c`, `maul-audio/pitch.h`) moves frequencies and keeps duration, and why it works this way. What a caller relies on is in [the user guide](../user/pitch-shifting.md).

## Contents

- [The method](#the-method)
- [A peak's frequency and rotation](#a-peaks-frequency-and-rotation)
- [Channels](#channels)
- [Overlap, latency and cost](#overlap-latency-and-cost)
- [Why not another method](#why-not-another-method)

## The method

It moves peaks in the frequency domain, after Laroche and Dolson ("New phase-vocoder techniques for pitch-shifting, harmonizing and other exotic effects", 1999). The analysis hop and the synthesis hop are the same, a quarter of the window, so nothing is stretched in time and nothing is resampled: the duration holds by construction.

Every hop, each channel's last N frames go under a periodic Hann window through the real FFT (`src/real_fft.h`). The peaks of the channels' summed magnitudes are the bins above both neighbours and at least as high as the bins beyond them; with none, the loudest bin is the one peak. The peaks split the bins into regions: a region runs from the bin after the lowest point below the previous peak to the lowest point before the next. Each region moves by a whole number of bins and turns by a rotation, and the moved spectrum goes back through the inverse transform.

## A peak's frequency and rotation

A peak's frequency f, in bins and fractions of a bin, comes from how far its phase advanced over the hop. At a quarter-window hop, bin k advances by exactly 2 pi k / 4; the deviation from that, brought into -pi to pi, gives f = k + deviation 2 / pi, which tells frequencies apart within two bins of the peak.

The region moves by round((ratio - 1) f) bins, which puts the peak within half a bin of ratio f. Its pitch is set by the phase instead: the rotation advances (ratio - 1) f pi / 2 each hop, so the moved peak's phase advances ratio f pi / 2, the advance of a partial at ratio f. Overlapping frames then add into a partial at exactly the shifted frequency, and the half-bin misplacement shows only as a slight change in level. A peak takes the rotation its bin had the hop before, so a partial that drifts across bins keeps a continuous phase.

At ratio 1 every rotation stays 0 and no bin moves: from creation or a reset, the frames come back unchanged after the latency.

## Channels

The phase advance is summed over the channels as X(t) conj(X(t - 1)), weighting each channel by its power, so two channels in opposite phase do not cancel and one channel's phase offset does not shift the estimate. Every channel's bins then move and turn with the same plan. A channel that is a scaled copy of another stays exactly that scaled copy, and the phase and level differences between channels, which carry a stereo image, are kept.

## Overlap, latency and cost

The inverse frames go under the window again and overlap and add. A periodic Hann squared adds to 3/2 at a quarter-window hop, so each frame is scaled by 2/3. After a hop, the first quarter window of the sum has had every frame that touches it; it is moved out and played over the next hop. A frame therefore comes out N frames after it went in, whatever the cut of the calls.

A shift that changes between calls moves across the call in steps, one per hop at the hop's place in the call. With the params held, the frames out do not depend on how the frames in are cut.

Each hop of N / 4 frames costs, per channel, a forward and an inverse real FFT of N and a few passes over N / 2 + 1 bins. Per peak, the shared work is an arctangent, a cosine and a sine. The memory, all allocated at creation, is about 4.25 N floats per channel and 38 N bytes shared, besides the FFT's tables.

## Why not another method

- **Stretch, then resample.** A phase vocoder that stretches time and a resampler that shrinks it back moves pitch too, but it smears transients across the stretched hops, and a ratio that changes needs the resampler to follow it. Moving peaks keeps one hop and needs no resampler.
- **WSOLA and other time-domain methods.** They lock onto one period and suit a single voice, but a chord or a mix has no single period, and they repeat or drop pieces of transients. The shifter is meant for voices, music and effects alike.
- **Formants.** Like a tape played faster, the shifter moves the spectral envelope with the partials. Keeping formants needs an envelope estimate (cepstral or LPC) and is left for a later version if hosts ask for it.
