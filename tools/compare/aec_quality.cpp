// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Echo cancellation quality at 48 kHz, below and above 8 kHz: the
// full-band maudEchoCanceller, the band-split prototype (aec_split.h)
// with the low band's gain alone above 8 kHz (split) or also the high
// band's own echo model (split2), and WebRTC's AEC3, on the same scenes.
// AEC3's own delay estimate is printed at 12, 30 and 40 s.
//
// A scene is 40 s: the far end alone (0-12 s), the near end alone
// (12-16 s), both (16-24 s), the far end alone (24-30 s), then the echo
// path changes and the far end goes on alone (30-40 s). The capture is
// the render through a path, the near end and white noise at -90 dBFS.
// The far and near ends come from one corpus:
//
// - synthetic: formant-synthesized speech, voiced syllables with
//   aspiration, sibilants and breaths, from a fixed seed;
// - vctk: VCTK 0.92's 48 kHz recordings (mic1), CC BY 4.0, read from the
//   directory given (aec_quality.sh fetches it by checksum).
//
// Paths are 48 kHz responses of decaying noise whose highs fade faster,
// after a direct sound, behind a small loudspeaker's 200 Hz highpass.
//
// Each system's output is aligned on the near end alone; the metrics are
// per band (below 8 kHz, 8-24 kHz, both):
//
// - ERLE: the echo's power over the output's, the far end alone;
// - convergence: the time from the start, and from the path change,
//   until 0.5 s windows of ERLE reach 10 and 20 dB and stay there 1 s;
// - the near end alone: the output's power over the near end's;
// - double talk: the near end's gain in the output, a projection per
//   100 ms window (averaged in dB over windows where it speaks), and the
//   echo's power over the output's remainder (ERLE during double talk).
//
//     aec_quality synthetic
//     aec_quality vctk <dir of wav48_silence_trimmed>

#include "aec_split.h"
#include "maul-audio/voice.h"

#if MAUD_COMPARE_WEBRTC
#include "api/audio/audio_processing.h"
#endif

#define MA_NO_DEVICE_IO
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace
{

constexpr int kRate = 48000;
constexpr int kBlock = 480;
constexpr double kPi = 3.14159265358979323846;
constexpr double kSeconds = 40.0;
const int kLength = (int)(kSeconds * kRate);

using Signal = std::vector<double>;

int At(double seconds)
{
    return (int)(seconds * kRate);
}

// ---- Random numbers, FFT and convolution ----

struct Random
{
    uint64_t state;
    explicit Random(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 1) {}
    double Uniform()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return (double)(state >> 11) / 9007199254740992.0;
    }
    double Gauss()
    {
        double u = std::max(Uniform(), 1e-300), v = Uniform();
        return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * kPi * v);
    }
};

void Fft(std::vector<std::complex<double>>& a, bool inverse)
{
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
        {
            j ^= bit;
        }
        j ^= bit;
        if (i < j)
        {
            std::swap(a[i], a[j]);
        }
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        double angle = 2.0 * kPi / (double)len * (inverse ? 1.0 : -1.0);
        std::complex<double> w(std::cos(angle), std::sin(angle));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<double> wk(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k)
            {
                std::complex<double> u = a[i + k], v = a[i + k + len / 2] * wk;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                wk *= w;
            }
        }
    }
    if (inverse)
    {
        for (auto& x : a)
        {
            x /= (double)n;
        }
    }
}

// x convolved with h, as long as x.
Signal Convolve(const Signal& x, const Signal& h)
{
    size_t n = 1;
    while (n < 2 * h.size())
    {
        n <<= 1;
    }
    n = std::max<size_t>(n, 1 << 16);
    size_t step = n - h.size() + 1;
    std::vector<std::complex<double>> hf(n);
    for (size_t i = 0; i < h.size(); ++i)
    {
        hf[i] = h[i];
    }
    Fft(hf, false);
    Signal y(x.size(), 0.0);
    std::vector<std::complex<double>> buf(n);
    for (size_t start = 0; start < x.size(); start += step)
    {
        std::fill(buf.begin(), buf.end(), 0.0);
        for (size_t i = 0; i < step && start + i < x.size(); ++i)
        {
            buf[i] = x[start + i];
        }
        Fft(buf, false);
        for (size_t i = 0; i < n; ++i)
        {
            buf[i] *= hf[i];
        }
        Fft(buf, true);
        for (size_t i = 0; i < n && start + i < y.size(); ++i)
        {
            y[start + i] += buf[i].real();
        }
    }
    return y;
}

// ---- Bands ----

// The part below 8 kHz by a linear-phase lowpass of 1023 taps
// (Blackman), its delay taken out; the part above is the rest.
struct Bands
{
    Signal low, high;
};

Bands Split(const Signal& x)
{
    const int taps = 1023, half = taps / 2;
    Signal h(taps);
    double fc = 8000.0 / kRate;
    for (int k = 0; k < taps; ++k)
    {
        double m = k - half;
        double sinc = m == 0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * m) / (kPi * m);
        double w = 0.42 - 0.5 * std::cos(2.0 * kPi * k / (taps - 1)) +
                   0.08 * std::cos(4.0 * kPi * k / (taps - 1));
        h[k] = sinc * w;
    }
    Signal full = Convolve(x, h);
    Bands b{Signal(x.size(), 0.0), Signal(x.size(), 0.0)};
    for (size_t i = 0; i < x.size(); ++i)
    {
        b.low[i] = i + half < full.size() ? full[i + half] : 0.0;
        b.high[i] = x[i] - b.low[i];
    }
    return b;
}

// ---- Corpora ----

// RBJ biquads.
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, s1 = 0, s2 = 0;
    static Biquad Bandpass(double f, double q)
    {
        double w = 2 * kPi * f / kRate, alpha = std::sin(w) / (2 * q), a0 = 1 + alpha;
        Biquad b;
        b.b0 = alpha / a0;
        b.b1 = 0;
        b.b2 = -alpha / a0;
        b.a1 = -2 * std::cos(w) / a0;
        b.a2 = (1 - alpha) / a0;
        return b;
    }
    static Biquad Highpass(double f, double q)
    {
        double w = 2 * kPi * f / kRate, alpha = std::sin(w) / (2 * q), c = std::cos(w);
        double a0 = 1 + alpha;
        Biquad b;
        b.b0 = (1 + c) / 2 / a0;
        b.b1 = -(1 + c) / a0;
        b.b2 = b.b0;
        b.a1 = -2 * c / a0;
        b.a2 = (1 - alpha) / a0;
        return b;
    }
    double Run(double x)
    {
        double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

// Formant-synthesized speech: words of three to five syllables 30 ms
// apart, 0.3 to 0.7 s between words. A syllable is voiced (a sawtooth
// at the talker's pitch through a vowel's three formants, with
// aspiration noise above 2 kHz), a sibilant (/s/, noise at 5-12 kHz;
// /sh/, at 2.5-6 kHz) or a breath.
Signal SynthSpeech(uint64_t seed, double pitch, double seconds)
{
    static const double vowels[5][3] = {
        {730, 1090, 2440}, {270, 2290, 3010}, {300, 870, 2240}, {530, 1840, 2480}, {570, 840, 2410}};
    Random r(seed);
    Signal out((size_t)(seconds * kRate), 0.0);
    size_t at = 0;
    while (at < out.size())
    {
        int syllables = 3 + (int)(r.Uniform() * 3);
        for (int s = 0; s < syllables && at < out.size(); ++s)
        {
            double kind = r.Uniform();
            size_t length = (size_t)((0.12 + 0.18 * r.Uniform()) * kRate);
            std::vector<Biquad> filters;
            double phase = 0.0, voiced = 0.0, hiss = 0.0;
            const double* v = vowels[(int)(r.Uniform() * 5)];
            if (kind < 0.7)
            {
                voiced = 1.0;
                for (int f = 0; f < 3; ++f)
                {
                    filters.push_back(Biquad::Bandpass(v[f], 5.0 + 3.0 * f));
                }
                filters.push_back(Biquad::Highpass(2000.0, 0.7));
                hiss = 0.03;
            }
            else if (kind < 0.85)
            {
                filters.push_back(Biquad::Bandpass(7000.0 + 3000.0 * r.Uniform(), 1.5));
                hiss = 0.5;
            }
            else if (kind < 0.95)
            {
                filters.push_back(Biquad::Bandpass(3500.0 + 1000.0 * r.Uniform(), 1.2));
                hiss = 0.5;
            }
            else
            {
                filters.push_back(Biquad::Highpass(300.0, 0.7));
                hiss = 0.08;
            }
            double glide = 0.85 + 0.3 * r.Uniform();
            for (size_t i = 0; i < length && at + i < out.size(); ++i)
            {
                double t = (double)i / (double)length;
                double env = std::sin(kPi * t);
                env = std::sqrt(env);
                double sample = 0.0;
                if (voiced > 0.0)
                {
                    double f0 = pitch * (glide + (1.0 - glide) * t);
                    phase += f0 / kRate;
                    phase -= std::floor(phase);
                    double saw = 2.0 * phase - 1.0;
                    double formant = filters[0].Run(saw) + 0.5 * filters[1].Run(saw) +
                                     0.25 * filters[2].Run(saw);
                    sample = formant + hiss * filters[3].Run(r.Gauss()) + 0.02 * saw;
                }
                else
                {
                    sample = hiss * filters[0].Run(r.Gauss());
                }
                out[at + i] = env * sample;
            }
            at += length + (size_t)(0.03 * kRate);
        }
        at += (size_t)((0.3 + 0.4 * r.Uniform()) * kRate);
    }
    return out;
}

bool EndsWith(const std::string& s, const std::string& end)
{
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

// A talker's mic1 recordings in order, 0.25 s apart, until seconds.
Signal VctkSpeech(const std::string& dir, const std::string& talker, double seconds)
{
    std::string path = dir + "/" + talker;
    std::vector<std::string> files;
    if (DIR* d = opendir(path.c_str()))
    {
        while (dirent* e = readdir(d))
        {
            std::string name = e->d_name;
            if (EndsWith(name, "_mic1.flac"))
            {
                files.push_back(path + "/" + name);
            }
        }
        closedir(d);
    }
    std::sort(files.begin(), files.end());
    Signal out;
    size_t want = (size_t)(seconds * kRate);
    for (const std::string& file : files)
    {
        if (out.size() >= want)
        {
            break;
        }
        ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 1, kRate);
        ma_decoder decoder;
        if (ma_decoder_init_file(file.c_str(), &config, &decoder) != MA_SUCCESS)
        {
            continue;
        }
        float chunk[4096];
        ma_uint64 read = 0;
        while (ma_decoder_read_pcm_frames(&decoder, chunk, 4096, &read) == MA_SUCCESS && read > 0)
        {
            out.insert(out.end(), chunk, chunk + read);
        }
        ma_decoder_uninit(&decoder);
        out.insert(out.end(), (size_t)(0.25 * kRate), 0.0);
    }
    if (out.size() < want)
    {
        std::fprintf(stderr, "vctk: %s has %.1f s, %.1f wanted\n", talker.c_str(),
                     (double)out.size() / kRate, seconds);
        out.resize(want, 0.0);
    }
    out.resize(want);
    return out;
}

void Scale(Signal& x, double rmsDb)
{
    double sum = 0.0;
    for (double v : x)
    {
        sum += v * v;
    }
    double rms = std::sqrt(sum / (double)x.size());
    double gain = rms > 0 ? std::pow(10.0, rmsDb / 20.0) / rms : 0.0;
    for (double& v : x)
    {
        v *= gain;
    }
}

// ---- Echo paths ----

// A direct sound at 1 to 3 ms, then decaying noise over the RT60 given,
// its highs fading faster (a lowpass whose corner falls from 16 kHz to
// 1 kHz as the tail decays 60 dB), half the direct sound's energy.
Signal Path(uint64_t seed, double rt60)
{
    Random r(seed);
    size_t length = (size_t)(std::min(1.2 * rt60, 0.5) * kRate);
    Signal h(length, 0.0);
    size_t direct = (size_t)((0.001 + 0.002 * r.Uniform()) * kRate);
    h[direct] = 1.0;
    double y = 0.0, energy = 0.0;
    Signal tail(length, 0.0);
    for (size_t n = direct + 24; n < length; ++n)
    {
        double t = (double)(n - direct) / kRate;
        double corner = std::max(1000.0, 16000.0 * std::pow(1000.0 / 16000.0, t / rt60));
        double a = std::exp(-2.0 * kPi * corner / kRate);
        y = a * y + (1.0 - a) * r.Gauss();
        tail[n] = y * std::exp(-6.9078 * t / rt60);
        energy += tail[n] * tail[n];
    }
    double gain = std::sqrt(0.5 / energy);
    for (size_t n = 0; n < length; ++n)
    {
        h[n] += gain * tail[n];
    }
    return h;
}

// ---- The scene ----

struct Scene
{
    Signal render, near, echo, capture;
};

Scene MakeScene(Signal far, Signal near, const Signal& pathA, const Signal& pathB)
{
    Scene s;
    // The far end: alone, quiet while the near end is alone.
    for (int i = At(12.0); i < At(16.0); ++i)
    {
        far[i] = 0.0;
    }
    // The near end: only from 12 to 24 s.
    for (int i = 0; i < kLength; ++i)
    {
        if (i < At(12.0) || i >= At(24.0))
        {
            near[i] = 0.0;
        }
    }
    Scale(far, -24.0);
    Scale(near, -30.0);
    s.render = far;
    Biquad speaker = Biquad::Highpass(200.0, 0.7);
    Signal played(kLength);
    for (int i = 0; i < kLength; ++i)
    {
        played[i] = speaker.Run(far[i]);
    }
    Signal a = Convolve(played, pathA), b = Convolve(played, pathB);
    s.echo.resize(kLength);
    for (int i = 0; i < kLength; ++i)
    {
        s.echo[i] = i < At(30.0) ? a[i] : b[i];
    }
    // The echo at the near end's level while both speak: about 0 dB.
    double echoPower = 0.0, nearPower = 0.0;
    for (int i = At(16.0); i < At(24.0); ++i)
    {
        echoPower += s.echo[i] * s.echo[i];
        nearPower += near[i] * near[i];
    }
    double g = std::sqrt(nearPower / std::max(echoPower, 1e-30));
    Random noise(99);
    s.near = near;
    s.capture.resize(kLength);
    for (int i = 0; i < kLength; ++i)
    {
        s.echo[i] *= g;
        s.capture[i] = s.echo[i] + near[i] + std::pow(10.0, -90.0 / 20.0) * noise.Gauss();
    }
    return s;
}

// ---- The systems ----

using System = std::function<void(float* capture, const float* render)>;

std::shared_ptr<System> Full()
{
    maudEchoCancellerDef def = maudDefaultEchoCancellerDef();
    maudEchoCanceller* c = nullptr;
    if (maudCreateEchoCanceller(&def, &c) != maud_success)
    {
        return nullptr;
    }
    std::shared_ptr<maudEchoCanceller> owner(c, maudDestroyEchoCanceller);
    return std::make_shared<System>(
        [owner](float* capture, const float* render)
        { (void)maudEchoCanceller_Cancel(owner.get(), capture, render, kBlock, nullptr); });
}

std::shared_ptr<System> SplitSystem(bool model)
{
    auto c = std::make_shared<aec_split::Canceller>();
    if (!c->Init(model))
    {
        return nullptr;
    }
    return std::make_shared<System>([c](float* capture, const float* render)
                                    { c->Process(capture, render); });
}

#if MAUD_COMPARE_WEBRTC
std::shared_ptr<System> Aec3()
{
    rtc::scoped_refptr<webrtc::AudioProcessing> apm = webrtc::AudioProcessingBuilder().Create();
    if (!apm)
    {
        return nullptr;
    }
    webrtc::AudioProcessing::Config config;
    config.high_pass_filter.enabled = false;
    config.echo_canceller.enabled = true;
    config.echo_canceller.mobile_mode = false;
    config.noise_suppression.enabled = false;
    config.gain_controller1.enabled = false;
    config.gain_controller2.enabled = false;
    apm->ApplyConfig(config);
    auto reverse = std::make_shared<std::vector<float>>(kBlock);
    auto blocks = std::make_shared<int>(0);
    return std::make_shared<System>(
        [apm, reverse, blocks](float* capture, const float* render)
        {
            // AEC3's own delay estimate, at the end of each far-end stretch.
            *blocks += 1;
            if (*blocks == 1200 || *blocks == 3000 || *blocks == 4000)
            {
                webrtc::AudioProcessingStats stats = apm->GetStatistics();
                std::printf("  aec3 at %.0f s: delay %d ms\n", *blocks / 100.0,
                            stats.delay_ms ? *stats.delay_ms : -1);
            }
            webrtc::StreamConfig stream(kRate, 1);
            const float* renderIn[1] = {render};
            float* renderOut[1] = {reverse->data()};
            apm->ProcessReverseStream(renderIn, stream, stream, renderOut);
            apm->set_stream_delay_ms(0);
            const float* in[1] = {capture};
            float* out[1] = {capture};
            apm->ProcessStream(in, stream, stream, out);
        });
}
#endif

Signal Run(System& system, const Scene& s)
{
    std::vector<float> capture(kBlock), render(kBlock);
    Signal out(kLength, 0.0);
    for (int start = 0; start + kBlock <= kLength; start += kBlock)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            capture[i] = (float)s.capture[start + i];
            render[i] = (float)s.render[start + i];
        }
        system(capture.data(), render.data());
        for (int i = 0; i < kBlock; ++i)
        {
            out[start + i] = capture[i];
        }
    }
    return out;
}

// The output's lag: the one that best matches the near end alone.
int Lag(const Signal& out, const Signal& near)
{
    int best = 0;
    double bestScore = -1.0;
    for (int lag = 0; lag <= 3000; ++lag)
    {
        double xy = 0.0, yy = 0.0;
        for (int i = At(12.5); i < At(15.5); i += 2)
        {
            xy += out[i + lag] * near[i];
            yy += out[i + lag] * out[i + lag];
        }
        double score = yy > 0 ? xy / std::sqrt(yy) : 0.0;
        if (score > bestScore)
        {
            bestScore = score;
            best = lag;
        }
    }
    return best;
}

// ---- Metrics ----

double Db(double ratio)
{
    return 10.0 * std::log10(std::max(ratio, 1e-30));
}

double Power(const Signal& x, int from, int to, int shift = 0)
{
    double sum = 0.0;
    for (int i = from; i < to; ++i)
    {
        int j = i + shift;
        if (j >= 0 && j < (int)x.size())
        {
            sum += x[j] * x[j];
        }
    }
    return sum;
}

// The time from `from` until 0.5 s windows of ERLE reach `target` dB and
// stay there 1 s (windows whose echo is 30 dB under the stretch's mean
// skipped); -1 when they never do before `to`.
double Convergence(const Signal& echo, const Signal& out, int lag, int from, int to, double target)
{
    const int window = At(0.5), hop = At(0.1);
    double mean = Power(echo, from, to) / (to - from) * window;
    std::vector<std::pair<double, double>> erle; // end time, dB (NaN skipped)
    for (int s = from; s + window <= to; s += hop)
    {
        double e = Power(echo, s, s + window);
        double o = Power(out, s, s + window, lag);
        erle.push_back({(double)(s + window - from) / kRate,
                        e < mean * 1e-3 ? std::nan("") : Db(e / std::max(o, 1e-30))});
    }
    for (size_t i = 0; i < erle.size(); ++i)
    {
        if (std::isnan(erle[i].second) || erle[i].second < target)
        {
            continue;
        }
        bool held = true;
        for (size_t j = i; j < erle.size() && erle[j].first <= erle[i].first + 1.0; ++j)
        {
            held = held && (std::isnan(erle[j].second) || erle[j].second >= target);
        }
        if (held)
        {
            return erle[i].first;
        }
    }
    return -1.0;
}

struct BandResult
{
    double erle, conv10, conv20, recovered, change10, change20, changedErle, nearAlone, dtNear,
        dtErle;
};

BandResult Measure(const Signal& echo, const Signal& near, const Signal& out, int lag)
{
    BandResult r{};
    r.erle = Db(Power(echo, At(6), At(12)) / Power(out, At(6), At(12), lag));
    r.conv10 = Convergence(echo, out, lag, 0, At(12), 10.0);
    r.conv20 = Convergence(echo, out, lag, 0, At(12), 20.0);
    r.recovered = Db(Power(echo, At(25), At(30)) / Power(out, At(25), At(30), lag));
    r.change10 = Convergence(echo, out, lag, At(30), At(40), 10.0);
    r.change20 = Convergence(echo, out, lag, At(30), At(40), 20.0);
    r.changedErle = Db(Power(echo, At(35), At(40)) / Power(out, At(35), At(40), lag));
    r.nearAlone = Db(Power(out, At(12.5), At(15.5), lag) / Power(near, At(12.5), At(15.5)));
    // Double talk, per 100 ms window: the near end's gain by projection,
    // and the rest.
    const int window = At(0.1);
    double nearMean = Power(near, At(16), At(24)) / (At(24) - At(16)) * window;
    double gainDb = 0.0, rest = 0.0;
    int counted = 0;
    for (int s = At(16); s + window <= At(24); s += window)
    {
        double nn = 0.0, ny = 0.0, yy = 0.0;
        for (int i = s; i < s + window; ++i)
        {
            nn += near[i] * near[i];
            ny += near[i] * out[i + lag];
            yy += out[i + lag] * out[i + lag];
        }
        double g = nn > 0 ? ny / nn : 0.0;
        rest += std::max(0.0, yy - 2.0 * g * ny + g * g * nn);
        if (nn > 0.1 * nearMean)
        {
            gainDb += 20.0 * std::log10(std::max(std::fabs(g), 1e-6));
            counted += 1;
        }
    }
    r.dtNear = counted > 0 ? gainDb / counted : 0.0;
    r.dtErle = Db(Power(echo, At(16), At(24)) / std::max(rest, 1e-30));
    return r;
}

void Print(const char* system, const char* band, const BandResult& r)
{
    auto t = [](double s)
    {
        static char text[4][16];
        static int at = 0;
        at = (at + 1) % 4;
        if (s < 0)
        {
            std::snprintf(text[at], sizeof(text[at]), "never");
        }
        else
        {
            std::snprintf(text[at], sizeof(text[at]), "%.1f s", s);
        }
        return text[at];
    };
    std::printf("  %-6s %-5s ERLE %5.1f dB | to 10/20 dB %7s %7s | after DT %5.1f dB | "
                "change: to 10/20 %7s %7s, then %5.1f dB | near alone %+5.1f dB | DT: near %+5.1f "
                "dB, ERLE %5.1f dB\n",
                system, band, r.erle, t(r.conv10), t(r.conv20), r.recovered, t(r.change10),
                t(r.change20), r.changedErle, r.nearAlone, r.dtNear, r.dtErle);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s synthetic | vctk <dir>\n", argv[0]);
        return 2;
    }
    std::string corpus = argv[1];
    // Far and near talkers: two pairs, each a woman and a man.
    struct Pair
    {
        Signal far, near;
        std::string name;
    };
    std::vector<Pair> pairs;
    if (corpus == "synthetic")
    {
        pairs.push_back({SynthSpeech(1, 210.0, kSeconds), SynthSpeech(2, 115.0, kSeconds),
                         "synthetic 210/115 Hz"});
        pairs.push_back({SynthSpeech(3, 120.0, kSeconds), SynthSpeech(4, 230.0, kSeconds),
                         "synthetic 120/230 Hz"});
    }
    else if (corpus == "vctk" && argc >= 3)
    {
        pairs.push_back({VctkSpeech(argv[2], "p225", kSeconds), VctkSpeech(argv[2], "p226", kSeconds),
                         "vctk p225/p226"});
        pairs.push_back({VctkSpeech(argv[2], "p227", kSeconds), VctkSpeech(argv[2], "p228", kSeconds),
                         "vctk p227/p228"});
    }
    else
    {
        std::fprintf(stderr, "unknown corpus\n");
        return 2;
    }
    struct PathPair
    {
        double rtA, rtB;
        uint64_t seed;
    };
    const PathPair paths[] = {{0.25, 0.4, 10}, {0.4, 0.6, 20}, {0.6, 0.25, 30}};
    struct Named
    {
        const char* name;
        std::function<std::shared_ptr<System>()> make;
    };
    std::vector<Named> systems = {{"full", Full},
                                  {"split", [] { return SplitSystem(false); }},
                                  {"split2", [] { return SplitSystem(true); }}};
#if MAUD_COMPARE_WEBRTC
    systems.push_back({"aec3", Aec3});
#endif
    for (const Pair& pair : pairs)
    {
        for (const PathPair& p : paths)
        {
            Scene scene = MakeScene(pair.far, pair.near, Path(p.seed, p.rtA), Path(p.seed + 1, p.rtB));
            Bands echo = Split(scene.echo), near = Split(scene.near);
            std::printf("%s, paths RT60 %.2f then %.2f s\n", pair.name.c_str(), p.rtA, p.rtB);
            for (const Named& named : systems)
            {
                std::shared_ptr<System> system = named.make();
                if (!system)
                {
                    std::printf("  %s refused\n", named.name);
                    continue;
                }
                Signal out = Run(*system, scene);
                int lag = Lag(out, scene.near);
                Bands o = Split(out);
                std::printf("  %s: lag %d samples\n", named.name, lag);
                Print(named.name, "all", Measure(scene.echo, scene.near, out, lag));
                Print(named.name, "<8k", Measure(echo.low, near.low, o.low, lag));
                Print(named.name, "8-24k", Measure(echo.high, near.high, o.high, lag));
            }
            std::fflush(stdout);
        }
    }
    return 0;
}
