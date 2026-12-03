// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// A prototype of a band-split echo canceller at 48 kHz, built on
// the public API, to measure before anything goes into the library: the
// capture and the render are decimated to 16 kHz below 8 kHz, a
// maudEchoCanceller at 16 kHz takes the echo out of that band, and the
// rest of the capture, above 8 kHz, takes one gain a 10 ms block from
// what the canceller left of the low band's top (4 to 8 kHz), as WebRTC
// AEC3 derives its upper bands' gains from its lower band's.
//
// The output is y = g x + up(out - g in): x the capture delayed as the
// low band is, in the low band's capture as the canceller saw it, out
// its output, g the high band's gain and up the interpolation. With the
// canceller passing its input and g = 1, y is x, delayed: the split is
// complementary, whatever the filter.

#ifndef MAUL_AUDIO_COMPARE_AEC_SPLIT_H
#define MAUL_AUDIO_COMPARE_AEC_SPLIT_H

#include "maul-audio/voice.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace aec_split
{

// The half-band filter's taps (odd, so its delay is whole: 24 samples at
// 48 kHz), and the canceller's own lag, two 128-frame blocks at 16 kHz.
constexpr int kTaps = 49;
constexpr int kHalf = (kTaps - 1) / 2;
constexpr int kLowLag = 256;
constexpr int kBlock = 480;
constexpr int kLowBlock = kBlock / 3;
// The output's lag at 48 kHz: the decimation's and the interpolation's
// filters, then the canceller's.
constexpr int kLag = 2 * kHalf + 3 * kLowLag;

// A Kaiser-windowed lowpass at 8 kHz of 48 kHz, unity gain at DC.
inline std::vector<float> Lowpass()
{
    const double pi = 3.14159265358979323846;
    const double beta = 6.0;
    auto bessel = [](double x)
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 30; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    };
    std::vector<double> h(kTaps);
    double total = 0.0;
    for (int k = 0; k < kTaps; ++k)
    {
        double m = k - kHalf;
        double sinc = m == 0 ? 1.0 / 3.0 : std::sin(pi * m / 3.0) / (pi * m);
        double r = m / kHalf;
        h[k] = sinc * bessel(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel(beta);
        total += h[k];
    }
    std::vector<float> out(kTaps);
    for (int k = 0; k < kTaps; ++k)
    {
        out[k] = (float)(h[k] / total);
    }
    return out;
}

// A second-order Butterworth highpass: at 4 kHz of 16 kHz, to weigh the
// low band's top, or at 8 kHz of 48 kHz, to weigh the high band.
struct Highpass
{
    double b0, b1, b2, a1, a2, s1 = 0.0, s2 = 0.0;
    explicit Highpass(double corner = 4000.0, double rate = 16000.0)
    {
        const double pi = 3.14159265358979323846;
        double w = 2.0 * pi * corner / rate;
        double alpha = std::sin(w) / (2.0 * std::sqrt(0.5));
        double c = std::cos(w);
        double a0 = 1.0 + alpha;
        b0 = (1.0 + c) / 2.0 / a0;
        b1 = -(1.0 + c) / a0;
        b2 = b0;
        a1 = -2.0 * c / a0;
        a2 = (1.0 - alpha) / a0;
    }
    double Run(double x)
    {
        double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

// The blocks of the high band's echo model: 0.4 s of the render's power.
constexpr int kEnvelope = 40;

class Canceller
{
  public:
    // With model, the high band's gain is also held under its own echo
    // estimate: the render's high-band power over the last 0.4 s, block by
    // block, weighed by a response learnt (NLMS on powers) while the low
    // band shows echo alone, and taken from the capture's high band as a
    // spectral subtraction twice over, to a floor of -40 dB.
    bool Init(bool model = false)
    {
        model_ = model;
        renderDelay_.assign(kLag + kBlock, 0.0f);
        envelope_.assign(kEnvelope, 0.0);
        weights_.assign(kEnvelope, 0.0);
        maudEchoCancellerDef def = maudDefaultEchoCancellerDef();
        def.sampleRate = 16000;
        if (maudCreateEchoCanceller(&def, &low_) != maud_success)
        {
            return false;
        }
        h_ = Lowpass();
        capture_.assign(kTaps - 1 + kBlock, 0.0f);
        render_.assign(kTaps - 1 + kBlock, 0.0f);
        lowIn_.assign(kLowBlock, 0.0f);
        lowRender_.assign(kLowBlock, 0.0f);
        inDelay_.assign(kLowLag + kLowBlock, 0.0f);
        diff_.assign(kTaps / 3 + 1 + kLowBlock, 0.0f);
        xDelay_.assign(kLag + kBlock, 0.0f);
        return true;
    }
    ~Canceller()
    {
        maudDestroyEchoCanceller(low_);
    }

    // One 10 ms block at 48 kHz, in place.
    void Process(float* capture, const float* render)
    {
        Push(capture_, capture);
        Push(render_, render);
        Decimate(capture_, lowIn_.data());
        Decimate(render_, lowRender_.data());
        // The capture as the canceller will have seen it when its output
        // comes out.
        std::copy(inDelay_.begin() + kLowBlock, inDelay_.end(), inDelay_.begin());
        std::copy(lowIn_.begin(), lowIn_.end(), inDelay_.end() - kLowBlock);
        (void)maudEchoCanceller_Cancel(low_, lowIn_.data(), lowRender_.data(), kLowBlock, nullptr);
        const float* seen = inDelay_.data();
        const float* out = lowIn_.data();
        // The high band's gain: what the canceller left of 4 to 8 kHz.
        double in = 0.0, left = 0.0;
        for (int i = 0; i < kLowBlock; ++i)
        {
            double a = topIn_.Run(seen[i]);
            double b = topOut_.Run(out[i]);
            in += a * a;
            left += b * b;
        }
        double target = in > 1e-20 ? std::min(1.0, std::sqrt(left / in)) : 1.0;
        // Falls at once, rises over a few blocks.
        double gain = target < gain_ ? target : gain_ + 0.5 * (target - gain_);
        std::copy(xDelay_.begin() + kBlock, xDelay_.end(), xDelay_.begin());
        std::copy(capture, capture + kBlock, xDelay_.end() - kBlock);
        std::copy(renderDelay_.begin() + kBlock, renderDelay_.end(), renderDelay_.begin());
        std::copy(render, render + kBlock, renderDelay_.end() - kBlock);
        if (model_)
        {
            gain = std::min(gain, ModelGain(target < 0.3));
        }
        // The difference out - g in, ramping g over the block at 16 kHz.
        std::copy(diff_.begin() + kLowBlock, diff_.end(), diff_.begin());
        float* d = diff_.data() + diff_.size() - kLowBlock;
        for (int i = 0; i < kLowBlock; ++i)
        {
            double g = gain_ + (gain - gain_) * (i + 1) / kLowBlock;
            d[i] = (float)(out[i] - g * seen[i]);
        }
        // x delayed by kLag, then g x + up(d).
        const float* x = xDelay_.data();
        const float* hist = diff_.data() + diff_.size() - kLowBlock;
        for (int n = 0; n < kBlock; ++n)
        {
            // up(d)[n] = 3 sum_k h[k] z[n - k], z holding d every third sample.
            double sum = 0.0;
            for (int k = n % 3; k < kTaps; k += 3)
            {
                int m = (n - k) / 3; // whole: n - k is a multiple of 3
                sum += (double)h_[k] * hist[m];
            }
            double g = gain_ + (gain - gain_) * (n + 1) / kBlock;
            capture[n] = (float)(g * x[n] + 3.0 * sum);
        }
        gain_ = gain;
    }

  private:
    // The high band's gain from its echo model, at the output's time.
    double ModelGain(bool learn)
    {
        double captured = 0.0, played = 0.0;
        for (int n = 0; n < kBlock; ++n)
        {
            double c = hiCapture2_.Run(hiCapture1_.Run(xDelay_[n]));
            double r = hiRender2_.Run(hiRender1_.Run(renderDelay_[n]));
            captured += c * c;
            played += r * r;
        }
        std::copy_backward(envelope_.begin(), envelope_.end() - 1, envelope_.end());
        envelope_[0] = played;
        double echo = 0.0, norm = 1e-30;
        for (int k = 0; k < kEnvelope; ++k)
        {
            echo += weights_[k] * envelope_[k];
            norm += envelope_[k] * envelope_[k];
        }
        if (learn && played > 1e-12)
        {
            double error = captured - echo;
            for (int k = 0; k < kEnvelope; ++k)
            {
                weights_[k] = std::max(0.0, weights_[k] + 0.2 * error * envelope_[k] / norm);
            }
        }
        if (captured <= 1e-20)
        {
            return 1.0;
        }
        double power = std::max(1e-4, (captured - 2.0 * echo) / captured);
        return std::sqrt(std::min(1.0, power));
    }

    static void Push(std::vector<float>& history, const float* block)
    {
        std::copy(history.begin() + kBlock, history.end(), history.begin());
        std::copy(block, block + kBlock, history.end() - kBlock);
    }
    // 160 outputs from the last 480 inputs and their history: out[m] =
    // sum_k h[k] x[3 m - k], so that sample m stands for 48 kHz's 3 m less
    // the filter's delay, as the interpolation places it.
    void Decimate(const std::vector<float>& history, float* out) const
    {
        const float* x = history.data() + kTaps - 1;
        for (int m = 0; m < kLowBlock; ++m)
        {
            double sum = 0.0;
            for (int k = 0; k < kTaps; ++k)
            {
                sum += (double)h_[k] * x[3 * m - k];
            }
            out[m] = (float)sum;
        }
    }

    maudEchoCanceller* low_ = nullptr;
    std::vector<float> h_, capture_, render_, lowIn_, lowRender_, inDelay_, diff_, xDelay_;
    Highpass topIn_, topOut_;
    Highpass hiCapture1_{8000.0, 48000.0}, hiCapture2_{8000.0, 48000.0};
    Highpass hiRender1_{8000.0, 48000.0}, hiRender2_{8000.0, 48000.0};
    std::vector<float> renderDelay_;
    std::vector<double> envelope_, weights_;
    bool model_ = false;
    double gain_ = 1.0;
};

} // namespace aec_split

#endif // MAUL_AUDIO_COMPARE_AEC_SPLIT_H
