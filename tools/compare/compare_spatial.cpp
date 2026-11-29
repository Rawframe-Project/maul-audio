// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// The Spatial part against Steam Audio (its release binaries, which use
// Intel IPP) and Resonance Audio, on the same work per 10 ms block at
// 48 kHz:
//
// - a binaural source, still and moving (its direction changing every
//   block), maul-audio on the shipped SADIE II set (128 taps), Steam
//   Audio on its default HRTF, nearest and bilinear;
// - a source encoded into a third-order bed, and the bed decoded for
//   both ears;
// - Resonance Audio's whole pipeline at third order (it renders every
//   source through its bed) with 1 and 16 sources, from which run.sh
//   takes a source's cost and the bed's;
// - a parametric reverb into a first-order bed (maul-audio, Steam
//   Audio), and Resonance Audio's room effects on one source.

#include "compare.h"
#include "phonon.h"

#include "api/resonance_audio_api.h"
#include "maul-audio/ambisonics.h"
#include "maul-audio/binaural.h"
#include "maul-audio/hrtf.h"
#include "maul-audio/reverb.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{

constexpr int kFrames = 480;
constexpr int kRate = 48000;

// A second of a signal with some breadth, looped block by block.
std::vector<float> Signal()
{
    std::vector<float> signal(kRate);
    uint32_t state = 7;
    for (size_t i = 0; i < signal.size(); ++i)
    {
        state = state * 1664525u + 1013904223u;
        float noise = ((float)(state >> 8) / 16777216.0f - 0.5f) * 0.1f;
        signal[i] = 0.3f * std::sin(0.05f * (float)i) + noise;
    }
    return signal;
}

const float* BlockOf(const std::vector<float>& signal, int block)
{
    return signal.data() + (size_t)(block % (kRate / kFrames)) * kFrames;
}

// The direction of a source at block i: still at a fixed angle, or
// turning 0.01 rad a block, as bench_binaural's.
void Direction(int i, bool moving, float* x, float* y, float* z)
{
    float angle = moving ? 0.01f * (float)i : 0.5f;
    *x = std::sin(angle);
    *y = 0.2f;
    *z = -std::cos(angle);
}

// maul-audio's set, loaded once.
const maudHrtf* MaulHrtf()
{
    static maudHrtf* hrtf = []
    {
        static std::vector<unsigned char> bytes;
        FILE* file = std::fopen(MAUD_DATA_DIR "/hrtf/sadie2-ku100-48k.maudhrtf", "rb");
        if (file == nullptr)
        {
            return (maudHrtf*)nullptr;
        }
        bytes.resize(1 << 20);
        bytes.resize(std::fread(bytes.data(), 1, bytes.size(), file));
        std::fclose(file);
        maudHrtfDef def = maudDefaultHrtfDef();
        def.bytes = bytes.data();
        def.byteCount = bytes.size();
        maudHrtf* loaded = nullptr;
        return maudLoadHrtf(&def, &loaded) == maud_success ? loaded : (maudHrtf*)nullptr;
    }();
    return hrtf;
}

struct Steam
{
    IPLContext context = nullptr;
    IPLHRTF hrtf = nullptr;
    IPLAudioSettings audio{kRate, kFrames};
};

// Steam Audio's context and default HRTF, made once.
Steam* SteamAudio()
{
    static Steam* steam = []
    {
        static Steam made;
        IPLContextSettings settings{};
        settings.version = STEAMAUDIO_VERSION;
        if (iplContextCreate(&settings, &made.context) != IPL_STATUS_SUCCESS)
        {
            return (Steam*)nullptr;
        }
        IPLHRTFSettings hrtf{};
        hrtf.type = IPL_HRTFTYPE_DEFAULT;
        hrtf.volume = 1.0f;
        if (iplHRTFCreate(made.context, &made.audio, &hrtf, &made.hrtf) != IPL_STATUS_SUCCESS)
        {
            return (Steam*)nullptr;
        }
        return &made;
    }();
    return steam;
}

// A set of planar channels for Steam Audio's buffers.
struct Planar
{
    std::vector<std::vector<float>> channels;
    std::vector<float*> pointers;
    IPLAudioBuffer buffer{};

    explicit Planar(int count) : channels(count, std::vector<float>(kFrames)), pointers(count)
    {
        for (int c = 0; c < count; ++c)
        {
            pointers[c] = channels[c].data();
        }
        buffer.numChannels = count;
        buffer.numSamples = kFrames;
        buffer.data = pointers.data();
    }
};

void AddMaul()
{
    // Rows 0 and 2 without the near field, as Steam Audio's binaural
    // effect has none; rows 1 and 3 with it.
    for (int row = 0; row < 4; ++row)
    {
        static const char* names[4] = {"maul.binaural.still", "maul.binaural.still.near",
                                       "maul.binaural.moving", "maul.binaural.moving.near"};
        compare::Add(names[row], kFrames,
                     [row]() -> std::function<void(int)>
                     {
                         maudBinauralDef def = maudDefaultBinauralDef();
                         def.hrtf = MaulHrtf();
                         def.maxFrames = kFrames;
                         def.enableNearField = row % 2 == 1;
                         maudBinaural* effect = nullptr;
                         if (def.hrtf == nullptr ||
                             maudCreateBinaural(&def, &effect) != maud_success)
                         {
                             return {};
                         }
                         auto signal = std::make_shared<std::vector<float>>(Signal());
                         auto out = std::make_shared<std::vector<float>>(2 * kFrames);
                         return [=](int i)
                         {
                             maudBinauralParams params{};
                             Direction(i, row >= 2, &params.position.x, &params.position.y,
                                       &params.position.z);
                             params.gain = 1.0f;
                             float* channels[2] = {out->data(), out->data() + kFrames};
                             (void)maudBinaural_Process(effect, &params, BlockOf(*signal, i),
                                                        channels, kFrames);
                         };
                     });
    }
    compare::Add("maul.bed.encode3", kFrames,
                 []() -> std::function<void(int)>
                 {
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto bed = std::make_shared<std::vector<float>>(16 * kFrames);
                     return [=](int i)
                     {
                         float* channels[16];
                         for (int c = 0; c < 16; ++c)
                         {
                             channels[c] = bed->data() + c * kFrames;
                         }
                         float x0, y0, z0, x1, y1, z1;
                         Direction(i, true, &x0, &y0, &z0);
                         Direction(i + 1, true, &x1, &y1, &z1);
                         maudPanSource from = {{x0, y0, z0}, 1.0f};
                         maudPanSource to = {{x1, y1, z1}, 1.0f};
                         (void)maudEncodeAmbisonic(3, &from, &to, BlockOf(*signal, i), channels,
                                                   kFrames);
                     };
                 });
    compare::Add("maul.bed.decode3", kFrames,
                 []() -> std::function<void(int)>
                 {
                     maudBinauralDecoderDef def = maudDefaultBinauralDecoderDef();
                     def.hrtf = MaulHrtf();
                     def.maxFrames = kFrames;
                     maudBinauralDecoder* decoder = nullptr;
                     if (def.hrtf == nullptr ||
                         maudCreateBinauralDecoder(&def, &decoder) != maud_success)
                     {
                         return {};
                     }
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto out = std::make_shared<std::vector<float>>(2 * kFrames);
                     return [=](int i)
                     {
                         const float* bed[16];
                         for (int c = 0; c < 16; ++c)
                         {
                             bed[c] = BlockOf(*signal, i + c);
                         }
                         float* channels[2] = {out->data(), out->data() + kFrames};
                         (void)maudBinauralDecoder_Decode(decoder, bed, channels, kFrames);
                     };
                 });
    compare::Add("maul.reverb", kFrames,
                 []() -> std::function<void(int)>
                 {
                     maudReverbDef def = maudDefaultReverbDef();
                     maudReverb* reverb = nullptr;
                     if (maudCreateReverb(&def, &reverb) != maud_success)
                     {
                         return {};
                     }
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto bed = std::make_shared<std::vector<float>>(4 * kFrames);
                     return [=](int i)
                     {
                         float* channels[4];
                         for (int c = 0; c < 4; ++c)
                         {
                             channels[c] = bed->data() + c * kFrames;
                         }
                         maudReverbParams params = {{1.5f, 1.0f, 0.5f},
                                                    {0.0f, 0.0f, 0.0f},
                                                    0.0f,
                                                    {0.0f, 0.0f, 0.0f},
                                                    {0.0f, 0.0f, 0.0f}};
                         (void)maudReverb_Process(reverb, &params, BlockOf(*signal, i), channels,
                                                  kFrames);
                     };
                 });
}

void AddSteam()
{
    for (int row = 0; row < 4; ++row)
    {
        static const char* names[4] = {
            "steam.binaural.still.nearest", "steam.binaural.still.bilinear",
            "steam.binaural.moving.nearest", "steam.binaural.moving.bilinear"};
        compare::Add(names[row], kFrames,
                     [row]() -> std::function<void(int)>
                     {
                         Steam* steam = SteamAudio();
                         IPLBinauralEffect effect = nullptr;
                         IPLBinauralEffectSettings settings{};
                         if (steam == nullptr)
                         {
                             return {};
                         }
                         settings.hrtf = steam->hrtf;
                         if (iplBinauralEffectCreate(steam->context, &steam->audio, &settings,
                                                     &effect) != IPL_STATUS_SUCCESS)
                         {
                             return {};
                         }
                         auto signal = std::make_shared<std::vector<float>>(Signal());
                         auto in = std::make_shared<Planar>(1);
                         auto out = std::make_shared<Planar>(2);
                         return [=](int i)
                         {
                             IPLBinauralEffectParams params{};
                             Direction(i, row >= 2, &params.direction.x, &params.direction.y,
                                       &params.direction.z);
                             params.interpolation = row % 2 ? IPL_HRTFINTERPOLATION_BILINEAR
                                                            : IPL_HRTFINTERPOLATION_NEAREST;
                             params.spatialBlend = 1.0f;
                             params.hrtf = steam->hrtf;
                             std::copy_n(BlockOf(*signal, i), kFrames, in->channels[0].data());
                             iplBinauralEffectApply(effect, &params, &in->buffer, &out->buffer);
                         };
                     });
    }
    compare::Add("steam.bed.encode3", kFrames,
                 []() -> std::function<void(int)>
                 {
                     Steam* steam = SteamAudio();
                     IPLAmbisonicsEncodeEffect effect = nullptr;
                     IPLAmbisonicsEncodeEffectSettings settings{3};
                     if (steam == nullptr ||
                         iplAmbisonicsEncodeEffectCreate(steam->context, &steam->audio, &settings,
                                                         &effect) != IPL_STATUS_SUCCESS)
                     {
                         return {};
                     }
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto in = std::make_shared<Planar>(1);
                     auto out = std::make_shared<Planar>(16);
                     return [=](int i)
                     {
                         IPLAmbisonicsEncodeEffectParams params{};
                         Direction(i, true, &params.direction.x, &params.direction.y,
                                   &params.direction.z);
                         params.order = 3;
                         std::copy_n(BlockOf(*signal, i), kFrames, in->channels[0].data());
                         iplAmbisonicsEncodeEffectApply(effect, &params, &in->buffer, &out->buffer);
                     };
                 });
    compare::Add("steam.bed.decode3", kFrames,
                 []() -> std::function<void(int)>
                 {
                     Steam* steam = SteamAudio();
                     IPLAmbisonicsBinauralEffect effect = nullptr;
                     IPLAmbisonicsBinauralEffectSettings settings{};
                     if (steam == nullptr)
                     {
                         return {};
                     }
                     settings.hrtf = steam->hrtf;
                     settings.maxOrder = 3;
                     if (iplAmbisonicsBinauralEffectCreate(steam->context, &steam->audio, &settings,
                                                           &effect) != IPL_STATUS_SUCCESS)
                     {
                         return {};
                     }
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto in = std::make_shared<Planar>(16);
                     auto out = std::make_shared<Planar>(2);
                     return [=](int i)
                     {
                         IPLAmbisonicsBinauralEffectParams params{};
                         params.hrtf = steam->hrtf;
                         params.order = 3;
                         for (int c = 0; c < 16; ++c)
                         {
                             std::copy_n(BlockOf(*signal, i + c), kFrames, in->channels[c].data());
                         }
                         iplAmbisonicsBinauralEffectApply(effect, &params, &in->buffer,
                                                          &out->buffer);
                     };
                 });
    compare::Add("steam.reverb", kFrames,
                 []() -> std::function<void(int)>
                 {
                     Steam* steam = SteamAudio();
                     IPLReflectionEffect effect = nullptr;
                     IPLReflectionEffectSettings settings{};
                     if (steam == nullptr)
                     {
                         return {};
                     }
                     settings.type = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                     settings.irSize = 2 * kRate;
                     settings.numChannels = 4;
                     if (iplReflectionEffectCreate(steam->context, &steam->audio, &settings,
                                                   &effect) != IPL_STATUS_SUCCESS)
                     {
                         return {};
                     }
                     auto signal = std::make_shared<std::vector<float>>(Signal());
                     auto in = std::make_shared<Planar>(1);
                     auto out = std::make_shared<Planar>(4);
                     return [=](int i)
                     {
                         IPLReflectionEffectParams params{};
                         params.type = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                         params.reverbTimes[0] = 1.5f;
                         params.reverbTimes[1] = 1.0f;
                         params.reverbTimes[2] = 0.5f;
                         params.numChannels = 4;
                         params.irSize = 2 * kRate;
                         std::copy_n(BlockOf(*signal, i), kFrames, in->channels[0].data());
                         iplReflectionEffectApply(effect, &params, &in->buffer, &out->buffer,
                                                  nullptr);
                     };
                 });
}

// Resonance Audio at third order with count sources, each moving, and
// with its room effects or not.
std::function<void(int)> MakeResonance(int count, bool room)
{
    vraudio::ResonanceAudioApi* api = vraudio::CreateResonanceAudioApi(2, kFrames, kRate);
    if (api == nullptr)
    {
        return {};
    }
    std::vector<vraudio::ResonanceAudioApi::SourceId> sources;
    for (int s = 0; s < count; ++s)
    {
        sources.push_back(
            api->CreateSoundObjectSource(vraudio::RenderingMode::kBinauralHighQuality));
    }
    if (room)
    {
        vraudio::ReverbProperties reverb;
        for (int band = 0; band < 9; ++band)
        {
            reverb.rt60_values[band] = 1.0f;
        }
        reverb.gain = 1.0f;
        api->SetReverbProperties(reverb);
        api->EnableRoomEffects(true);
    }
    auto signal = std::make_shared<std::vector<float>>(Signal());
    auto out = std::make_shared<std::vector<float>>(2 * kFrames);
    return [=](int i)
    {
        for (int s = 0; s < count; ++s)
        {
            float x, y, z;
            Direction(i + 7 * s, true, &x, &y, &z);
            api->SetSourcePosition(sources[s], x, y, z);
            api->SetInterleavedBuffer(sources[s], BlockOf(*signal, i + s), 1, kFrames);
        }
        api->FillInterleavedOutputBuffer(2, kFrames, out->data());
    };
}

void AddResonance()
{
    compare::Add("resonance.sources3.1", kFrames, [] { return MakeResonance(1, false); });
    compare::Add("resonance.sources3.16", kFrames, [] { return MakeResonance(16, false); });
    compare::Add("resonance.room.1", kFrames, [] { return MakeResonance(1, true); });
}

} // namespace

int main(int argc, char** argv)
{
    AddMaul();
    AddSteam();
    AddResonance();
    return compare::Main(argc, argv);
}
