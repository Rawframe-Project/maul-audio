// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The voice processors against WebRTC's audio processing module (the
// freedesktop.org build that PulseAudio and PipeWire use) and SpeexDSP,
// on the same work per 10 ms block, mono, at 16 and 48 kHz:
//
// - noise suppression, on white noise with tone bursts, as
//   bench_voice's;
// - echo cancellation with a 0.2 s path, on a render of noise and its
//   echo, as bench_voice's. WebRTC's AEC3 sizes its own filter; SpeexDSP
//   takes a 0.2 s filter.
//
// Each library does that one part alone: WebRTC with only that part of
// its config enabled, SpeexDSP's preprocessor with only its denoiser.

#include "aec_split.h"
#include "compare.h"

#include "maul-audio/voice.h"
#include "speex/speex_echo.h"
#include "speex/speex_preprocess.h"

#if MAUD_COMPARE_WEBRTC
#include "api/audio/audio_processing.h"
#endif

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{

// 100 blocks of the input at a rate, looped: noise with a tone every
// other 30 blocks for the suppressor, and a render with its echo for the
// canceller.
struct Input
{
    int frames;
    std::vector<float> noisy;
    std::vector<float> render;
    std::vector<float> echo;

    explicit Input(int rate)
        : frames(rate / 100), noisy(100 * frames), render(100 * frames), echo(100 * frames)
    {
        uint32_t state = 1;
        float tail = 0.0f;
        for (int b = 0; b < 100; ++b)
        {
            for (int i = 0; i < frames; ++i)
            {
                size_t at = (size_t)b * frames + i;
                state = state * 1664525u + 1013904223u;
                float noise = ((float)(state >> 8) / 16777216.0f - 0.5f) * 0.02f;
                noisy[at] = noise + ((b / 30) % 2 ? 0.2f * std::sin(0.07f * (float)i) : 0.0f);
                state = state * 1664525u + 1013904223u;
                render[at] = ((float)(state >> 8) / 16777216.0f - 0.5f) * 0.2f;
                tail = 0.9f * tail + 0.05f * render[at];
                echo[at] = tail;
            }
        }
    }

    const float* Noisy(int block) const
    {
        return noisy.data() + (size_t)(block % 100) * frames;
    }
    const float* Render(int block) const
    {
        return render.data() + (size_t)(block % 100) * frames;
    }
    const float* Echo(int block) const
    {
        return echo.data() + (size_t)(block % 100) * frames;
    }
};

void ToShort(const float* in, short* out, int frames)
{
    for (int i = 0; i < frames; ++i)
    {
        out[i] = (short)std::lround(in[i] * 32767.0f);
    }
}

void AddMaul(int rate)
{
    std::string suffix = "." + std::to_string(rate / 1000) + "k";
    compare::Add("maul.ns" + suffix, rate / 100,
                 [rate]() -> std::function<void(int)>
                 {
                     maudNoiseSuppressorDef def = maudDefaultNoiseSuppressorDef();
                     def.sampleRate = (uint32_t)rate;
                     def.layout = maud_layoutMono;
                     maudNoiseSuppressor* s = nullptr;
                     if (maudCreateNoiseSuppressor(&def, &s) != maud_success)
                     {
                         return {};
                     }
                     auto input = std::make_shared<Input>(rate);
                     auto frames = std::make_shared<std::vector<float>>(input->frames);
                     return [=](int i)
                     {
                         std::copy_n(input->Noisy(i), input->frames, frames->data());
                         (void)maudNoiseSuppressor_Suppress(s, frames->data(),
                                                            (uint32_t)input->frames, nullptr);
                     };
                 });
    compare::Add("maul.aec" + suffix, rate / 100,
                 [rate]() -> std::function<void(int)>
                 {
                     maudEchoCancellerDef def = maudDefaultEchoCancellerDef();
                     def.sampleRate = (uint32_t)rate;
                     maudEchoCanceller* c = nullptr;
                     if (maudCreateEchoCanceller(&def, &c) != maud_success)
                     {
                         return {};
                     }
                     auto input = std::make_shared<Input>(rate);
                     auto frames = std::make_shared<std::vector<float>>(input->frames);
                     return [=](int i)
                     {
                         std::copy_n(input->Echo(i), input->frames, frames->data());
                         (void)maudEchoCanceller_Cancel(c, frames->data(), input->Render(i),
                                                        (uint32_t)input->frames, nullptr);
                     };
                 });
    if (rate == 48000)
    {
        // The band-split prototype (aec_split.h): a canceller at 16 kHz
        // below 8 kHz, one gain a block above, and with the high band's
        // own echo model (split2).
        for (bool model : {false, true})
        {
            compare::Add(model ? "split2.aec.48k" : "split.aec.48k", rate / 100,
                         [rate, model]() -> std::function<void(int)>
                         {
                             auto c = std::make_shared<aec_split::Canceller>();
                             if (!c->Init(model))
                             {
                                 return {};
                             }
                             auto input = std::make_shared<Input>(rate);
                             auto frames = std::make_shared<std::vector<float>>(input->frames);
                             return [=](int i)
                             {
                                 std::copy_n(input->Echo(i), input->frames, frames->data());
                                 c->Process(frames->data(), input->Render(i));
                             };
                         });
        }
    }
}

void AddSpeex(int rate)
{
    std::string suffix = "." + std::to_string(rate / 1000) + "k";
    compare::Add("speex.ns" + suffix, rate / 100,
                 [rate]() -> std::function<void(int)>
                 {
                     auto input = std::make_shared<Input>(rate);
                     SpeexPreprocessState* state = speex_preprocess_state_init(input->frames, rate);
                     if (state == nullptr)
                     {
                         return {};
                     }
                     int on = 1;
                     int off = 0;
                     speex_preprocess_ctl(state, SPEEX_PREPROCESS_SET_DENOISE, &on);
                     speex_preprocess_ctl(state, SPEEX_PREPROCESS_SET_AGC, &off);
                     speex_preprocess_ctl(state, SPEEX_PREPROCESS_SET_VAD, &off);
                     speex_preprocess_ctl(state, SPEEX_PREPROCESS_SET_DEREVERB, &off);
                     auto frames = std::make_shared<std::vector<short>>(input->frames);
                     return [=](int i)
                     {
                         ToShort(input->Noisy(i), frames->data(), input->frames);
                         speex_preprocess_run(state, frames->data());
                     };
                 });
    compare::Add("speex.aec" + suffix, rate / 100,
                 [rate]() -> std::function<void(int)>
                 {
                     auto input = std::make_shared<Input>(rate);
                     SpeexEchoState* state = speex_echo_state_init(input->frames, rate / 5);
                     if (state == nullptr)
                     {
                         return {};
                     }
                     int sampleRate = rate;
                     speex_echo_ctl(state, SPEEX_ECHO_SET_SAMPLING_RATE, &sampleRate);
                     auto record = std::make_shared<std::vector<short>>(input->frames);
                     auto play = std::make_shared<std::vector<short>>(input->frames);
                     auto out = std::make_shared<std::vector<short>>(input->frames);
                     return [=](int i)
                     {
                         ToShort(input->Echo(i), record->data(), input->frames);
                         ToShort(input->Render(i), play->data(), input->frames);
                         speex_echo_cancellation(state, record->data(), play->data(), out->data());
                     };
                 });
}

#if MAUD_COMPARE_WEBRTC
// WebRTC's module with only noise suppression (at its high level) or
// only the echo canceller (AEC3) enabled.
std::function<void(int)> MakeWebrtc(int rate, bool echo)
{
    rtc::scoped_refptr<webrtc::AudioProcessing> apm = webrtc::AudioProcessingBuilder().Create();
    if (!apm)
    {
        return {};
    }
    webrtc::AudioProcessing::Config config;
    config.high_pass_filter.enabled = false;
    config.echo_canceller.enabled = echo;
    config.echo_canceller.mobile_mode = false;
    config.noise_suppression.enabled = !echo;
    config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh;
    config.gain_controller1.enabled = false;
    config.gain_controller2.enabled = false;
    apm->ApplyConfig(config);
    auto input = std::make_shared<Input>(rate);
    auto frames = std::make_shared<std::vector<float>>(input->frames);
    auto reverse = std::make_shared<std::vector<float>>(input->frames);
    webrtc::StreamConfig stream(rate, 1);
    return [=](int i)
    {
        float* capture[1] = {frames->data()};
        if (echo)
        {
            float* render[1] = {reverse->data()};
            const float* renderIn[1] = {input->Render(i)};
            apm->ProcessReverseStream(renderIn, stream, stream, render);
            apm->set_stream_delay_ms(0);
            std::copy_n(input->Echo(i), input->frames, frames->data());
        }
        else
        {
            std::copy_n(input->Noisy(i), input->frames, frames->data());
        }
        const float* in[1] = {frames->data()};
        apm->ProcessStream(in, stream, stream, capture);
    };
}

void AddWebrtc(int rate)
{
    std::string suffix = "." + std::to_string(rate / 1000) + "k";
    compare::Add("webrtc.ns" + suffix, rate / 100, [rate] { return MakeWebrtc(rate, false); });
    compare::Add("webrtc.aec" + suffix, rate / 100, [rate] { return MakeWebrtc(rate, true); });
}
#endif

} // namespace

int main(int argc, char** argv)
{
    for (int rate : {16000, 48000})
    {
        AddMaul(rate);
        AddSpeex(rate);
#if MAUD_COMPARE_WEBRTC
        AddWebrtc(rate);
#endif
    }
    return compare::Main(argc, argv);
}
