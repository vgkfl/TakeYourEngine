#include "AudioWorld.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>
#if defined(TYE_AUDIO_SDL3)
#include <SDL3/SDL.h>
#endif

namespace tye::audio {
namespace {

std::atomic<std::uint64_t> NextInstance{1};

bool Valid(Vec3 v) noexcept {
    return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z) &&
        std::abs(v.X) <= 1e6f && std::abs(v.Y) <= 1e6f && std::abs(v.Z) <= 1e6f;
}
bool Valid(const VoiceParams* p) noexcept {
    return p && std::isfinite(p->Gain) && p->Gain >= 0 && p->Gain <= 4 &&
        std::isfinite(p->Pitch) && p->Pitch >= .125f && p->Pitch <= 4 &&
        std::isfinite(p->Pan) && std::abs(p->Pan) <= 1 &&
        std::isfinite(p->SpatialBlend) && p->SpatialBlend >= 0 && p->SpatialBlend <= 1 &&
        Valid(p->Position) && std::isfinite(p->MinDistance) && p->MinDistance >= 0 &&
        std::isfinite(p->MaxDistance) && p->MaxDistance >= p->MinDistance &&
        p->MaxDistance <= 1e6f && p->Loop <= 1 && p->RampFrames <= SampleRate;
}
bool ValidPcm(const float* samples, std::uint32_t frames, std::uint32_t channels,
              std::uint32_t rate) noexcept {
    if (!samples || !frames || frames > MaxClipFrames || (channels != 1 && channels != 2) ||
        rate < 8000 || rate > 192000) return false;
    for (std::uint32_t i = 0; i < frames * channels; ++i)
        if (!std::isfinite(samples[i]) || std::abs(samples[i]) > 1) return false;
    return true;
}

std::uint64_t AllocateInstance() {
    auto next = NextInstance.load(std::memory_order_relaxed);
    for (;;) {
        if (next == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Audio instance identity exhausted");
        if (NextInstance.compare_exchange_weak(next, next + 1,
                                               std::memory_order_relaxed))
            return next;
    }
}

}  // namespace

World::World(WorldHandle world, ModuleGenerationOwner owner)
    : _world(world), _owner(owner), _instance(AllocateInstance()) {
    if (!world.IsValid() || !owner.IsValid())
        throw std::invalid_argument("Audio requires a valid World and module generation");
    for (auto& clip : _clips) clip.Samples.resize(MaxClipFrames * 2);
}

World::~World() { Reset(); }

bool World::Owns(ClipHandle handle) const noexcept {
    return handle.World == _world && handle.Owner == _owner &&
           handle.Instance == _instance && handle.Serial != 0;
}

bool World::Owns(VoiceHandle handle) const noexcept {
    return handle.World == _world && handle.Owner == _owner &&
           handle.Instance == _instance && handle.Serial != 0;
}

std::uint32_t World::CreateClip(const float* samples, std::uint32_t frames,
                                ClipHandle* output) noexcept {
    return CreatePcmClip(samples, frames, 1, SampleRate, output);
}

std::uint32_t World::CreatePcmClip(const float* samples, std::uint32_t frames,
                                  std::uint32_t channels, std::uint32_t rate, ClipHandle* output) noexcept {
    if (!output || !ValidPcm(samples, frames, channels, rate)) return Invalid;
    std::lock_guard lock(_mutex);
    auto found = std::find_if(_clips.begin(), _clips.end(),
                              [](const Clip& clip) { return !clip.Active; });
    if (found == _clips.end()) return Full;
    if (_nextClipSerial == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    const ClipHandle handle{_world, _owner, _instance, _nextClipSerial++};
    std::copy_n(samples, frames * channels, found->Samples.begin());
    found->Handle = handle;
    found->Frames = frames;
    found->Active = true;
    found->Channels = channels;
    found->Rate = rate;
    found->Streaming = false;
    found->End = true;
    found->Read = 0;
    found->Written = frames;
    *output = handle;
    return Ok;
}

std::uint32_t World::DestroyClip(ClipHandle handle) noexcept {
    if (!Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    auto found = std::find_if(_clips.begin(), _clips.end(),
                              [handle](const Clip& clip) {
                                  return clip.Active && clip.Handle == handle;
                              });
    if (found == _clips.end()) return Missing;
    found->Active = false;
    found->Frames = 0;
    for (auto& voice : _voices)
        if (voice.Active && voice.ClipId == handle) voice.Active = false;
    return Ok;
}

std::uint32_t World::Play(ClipHandle clip, float gain,
                          VoiceHandle* output) noexcept {
    VoiceParams params{};
    params.Gain = gain;
    return PlayVoice(clip, &params, output);
}

std::uint32_t World::PlayVoice(ClipHandle clip, const VoiceParams* params,
                              VoiceHandle* output,module::ClientRetirementToken* client) noexcept {
    if (!Owns(clip) || !output || !Valid(params)) return Invalid;
    std::lock_guard lock(_mutex);
    if(module::IsClientRetirementTokenRetired(client))return Invalid;
    auto source = std::find_if(_clips.begin(), _clips.end(),
                               [clip](const Clip& item) {
                                   return item.Active && item.Handle == clip;
                               });
    if (source == _clips.end()) return Missing;
    SweepClients();
    if (source->Streaming) {
        if (params->Loop) return Invalid;
        for (const auto& voice : _voices)
            if (voice.Active && voice.ClipId == clip) return Full;
    }
    auto found = std::find_if(_voices.begin(), _voices.end(),
                              [](const Voice& voice) { return !voice.Active; });
    if (found == _voices.end()) return Full;
    if (_nextVoiceSerial == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    const VoiceHandle handle{_world, _owner, _instance, _nextVoiceSerial++};
    *found = {};
    found->Handle = handle;
    found->ClipId = clip;
    found->ClipSlot = static_cast<std::uint32_t>(source - _clips.begin());
    found->Cursor = source->Streaming ? static_cast<double>(source->Read) : 0;
    found->Params = *params;
    found->Gain = params->Gain;
    found->Pan = params->Pan;
    found->Active = true;
    module::RetainClientRetirementToken(client);_voiceClients[std::size_t(found-_voices.begin())]=client;
    *output = handle;
    return Ok;
}

std::uint32_t World::Stop(VoiceHandle handle) noexcept {
    if (!Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    auto found = std::find_if(_voices.begin(), _voices.end(),
                              [handle](const Voice& voice) {
                                  return voice.Active && voice.Handle == handle;
                              });
    if (found == _voices.end()) return Missing;
    found->Active = false;
    return Ok;
}

std::uint32_t World::Mix(float* output, std::uint32_t frames) noexcept {
    if (!output || frames == 0 || frames > MaxMixFrames) return Invalid;
    std::lock_guard lock(_mutex);
    SweepClients();
    if (_mixedFrames > std::numeric_limits<std::uint64_t>::max() - frames)
        return Exhausted;
    Render(output, frames, 1);
    RetireStreamFrames();
    return Ok;
}

void World::SweepClients() noexcept {
    for(std::size_t i=0;i<_voices.size();++i) {
        auto*& client=_voiceClients[i];
        if(client && (!_voices[i].Active || module::IsClientRetirementTokenRetired(client))) {
            _voices[i].Active=false;module::ReleaseClientRetirementToken(client);client=nullptr;
        }
    }
}
std::uint32_t World::CollectRetiredClients() noexcept {std::lock_guard lock(_mutex);SweepClients();return Ok;}
std::uint32_t World::PlayOwnedVoice(ClipHandle clip,const VoiceParams* params,module::ClientRetirementToken* client,VoiceHandle* output) noexcept {
    return client?PlayVoice(clip,params,output,client):Invalid;
}

std::uint32_t World::Describe(AudioStats* output) const noexcept {
    if (!output) return Invalid;
    std::lock_guard lock(_mutex);
    AudioStats result{};
    result.MixedFrames = _mixedFrames;
    result.UnderrunFrames = _underrunFrames;
#if defined(TYE_AUDIO_SDL3)
    result.DeviceOpen = _device != nullptr;
    if (_device) {
        const int bytes = SDL_GetAudioStreamQueued(static_cast<SDL_AudioStream*>(_device));
        if (bytes < 0) return DeviceError;
        result.QueuedFrames = static_cast<std::uint32_t>(bytes) / (2 * sizeof(float));
    }
#endif
    for (const auto& clip : _clips) result.Clips += clip.Active;
    for (const auto& voice : _voices) result.Voices += voice.Active;
    *output = result;
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    CloseDeviceLocked();
    for (auto& clip : _clips) {
        clip.Active = false;
        clip.Frames = 0;
    }
    for (auto& voice : _voices) voice.Active = false;
    SweepClients();
    _mixedFrames = 0;
    _underrunFrames = 0;
    _listener = {};
    _output = {};
    _dsp = {};
}

std::uint32_t World::UpdateVoice(VoiceHandle handle, const VoiceParams* params) noexcept {
    if (!Owns(handle) || !Valid(params)) return Invalid;
    std::lock_guard lock(_mutex);
    for (auto& voice : _voices) {
        if (!voice.Active || voice.Handle != handle) continue;
        if (_clips[voice.ClipSlot].Streaming && params->Loop) return Invalid;
        voice.Params = *params;
        voice.Ramp = params->RampFrames;
        return Ok;
    }
    return Missing;
}

std::uint32_t World::SetListener(const Listener* listener) noexcept {
    if (!listener || !Valid(listener->Position) || !Valid(listener->Right)) return Invalid;
    const auto r = listener->Right;
    const auto length = std::sqrt(r.X * r.X + r.Y * r.Y + r.Z * r.Z);
    if (length < 1e-8f) return Invalid;
    std::lock_guard lock(_mutex);
    _listener = *listener;
    _listener.Right = {r.X / length, r.Y / length, r.Z / length};
    for (auto& voice : _voices)
        if (voice.Active && voice.Params.SpatialBlend > 0) voice.Ramp = voice.Params.RampFrames;
    return Ok;
}

std::uint32_t World::MixStereo(float* output, std::uint32_t frames) noexcept {
    if (!output || !frames || frames > MaxMixFrames) return Invalid;
    std::lock_guard lock(_mutex);
    SweepClients();
    if (_mixedFrames > std::numeric_limits<std::uint64_t>::max() - frames) return Exhausted;
    Render(output, frames, 2);
    RetireStreamFrames();
    return Ok;
}

void World::Render(float* output, std::uint32_t frames, std::uint32_t channels) noexcept {
    std::fill_n(output, frames * channels, 0.f);
    // Preserve the original slot accumulation order and contiguous mono fast
    // path. Both output formats share voice cursors and the same DSP clock.
    for (auto& voice : _voices) {
        if (!voice.Active) continue;
        const auto& clip = _clips[voice.ClipSlot];
        const auto& params = voice.Params;
        const auto end = clip.Streaming ? clip.Written : clip.Frames;
        const auto step = static_cast<double>(clip.Rate) / SampleRate * params.Pitch;
        float spatialGain = 1, pan = params.Pan;
        if (params.SpatialBlend > 0) {
            const Vec3 delta{params.Position.X - _listener.Position.X,
                params.Position.Y - _listener.Position.Y, params.Position.Z - _listener.Position.Z};
            const float distance = std::sqrt(delta.X * delta.X + delta.Y * delta.Y + delta.Z * delta.Z);
            if (params.MaxDistance <= params.MinDistance)
                spatialGain = distance <= params.MinDistance ? 1.f : 0.f;
            else spatialGain = std::clamp(1.f - (distance - params.MinDistance) /
                (params.MaxDistance - params.MinDistance), 0.f, 1.f);
            if (distance > 1e-8f)
                pan = std::clamp((delta.X * _listener.Right.X + delta.Y * _listener.Right.Y +
                    delta.Z * _listener.Right.Z) / distance + params.Pan, -1.f, 1.f);
        }
        if (!voice.Ramp && channels == 1 && clip.Channels == 1 && !clip.Streaming &&
            !params.Loop && params.Pitch == 1 && clip.Rate == SampleRate && params.SpatialBlend == 0) {
            voice.Gain = params.Gain;
            const auto cursor = static_cast<std::uint32_t>(voice.Cursor);
            const auto count = std::min(frames, clip.Frames - cursor);
            for (std::uint32_t frame = 0; frame < count; ++frame)
                output[frame] += clip.Samples[cursor + frame] * voice.Gain;
            voice.Cursor += count;
            if (voice.Cursor == clip.Frames) voice.Active = false;
            continue;
        }
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            if (voice.Cursor >= end) {
                if (params.Loop && !clip.Streaming) voice.Cursor = std::fmod(voice.Cursor, double(end));
                else if (clip.End) { voice.Active = false; break; }
                else { if (_underrunFrames != UINT64_MAX) ++_underrunFrames; continue; }
            }
            const auto index = static_cast<std::uint64_t>(voice.Cursor);
            const auto fraction = static_cast<float>(voice.Cursor - static_cast<double>(index));
            auto next = index + 1;
            if (next >= end) {
                if (params.Loop && !clip.Streaming) next = 0;
                else if (!clip.End && fraction > 0) {
                    if (_underrunFrames != UINT64_MAX) ++_underrunFrames;
                    continue;
                } else next = index;
            }
            const auto sample = [&](std::uint32_t channel) {
                const auto c = std::min(channel, clip.Channels - 1);
                const auto a = clip.Samples[(index % MaxClipFrames) * clip.Channels + c];
                const auto b = clip.Samples[(next % MaxClipFrames) * clip.Channels + c];
                return a + (b - a) * fraction;
            };
            if (voice.Ramp) {
                const float remaining = static_cast<float>(voice.Ramp--);
                voice.Gain += (params.Gain - voice.Gain) / remaining;
                voice.Pan += (pan - voice.Pan) / remaining;
                voice.SpatialGain += (spatialGain - voice.SpatialGain) / remaining;
            } else {
                voice.Gain = params.Gain;
                voice.Pan = pan;
                voice.SpatialGain = spatialGain;
            }
            const float left = sample(0), right = sample(1);
            constexpr float HalfPi = 1.5707963267948966f;
            const float angle = (voice.Pan + 1.f) * .5f * HalfPi;
            const float point = .5f * (left + right) * voice.SpatialGain;
            const float l = voice.Gain * (left + (point * std::cos(angle) - left) * params.SpatialBlend);
            const float r = voice.Gain * (right + (point * std::sin(angle) - right) * params.SpatialBlend);
            if (channels == 1) output[frame] += .5f * (l + r);
            else { output[2 * frame] += l; output[2 * frame + 1] += r; }
            voice.Cursor += step;
        }
        if (!params.Loop && clip.End && voice.Cursor >= end) voice.Active = false;
    }
    const float threshold = std::pow(10.f, _output.ThresholdDb / 20.f);
    const float attack = std::exp(-1.f / (.001f * _output.AttackMillis * SampleRate));
    const float release = std::exp(-1.f / (.001f * _output.ReleaseMillis * SampleRate));
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        float values[2]{output[frame * channels] * _output.Gain,
            output[frame * channels + channels - 1] * _output.Gain};
        if (_output.LowPassHz > 0) {
            for (std::uint32_t c = 0; c < 2; ++c) {
                const float filtered = _dsp.B0 * values[c] + _dsp.Z1[c];
                _dsp.Z1[c] = _dsp.B1 * values[c] - _dsp.A1 * filtered + _dsp.Z2[c];
                _dsp.Z2[c] = _dsp.B2 * values[c] - _dsp.A2 * filtered;
                values[c] = filtered;
            }
        }
        if (_output.Ratio > 1) {
            const float peak = std::max(std::abs(values[0]), std::abs(values[1]));
            const float coefficient = peak > _dsp.Envelope ? attack : release;
            _dsp.Envelope = peak + coefficient * (_dsp.Envelope - peak);
            const float gain = _dsp.Envelope > threshold ?
                std::pow(_dsp.Envelope / threshold, 1.f / _output.Ratio - 1.f) : 1.f;
            values[0] *= gain;
            values[1] *= gain;
        }
        output[frame * channels] = std::clamp(values[0], -1.f, 1.f);
        if (channels == 2) output[2 * frame + 1] = std::clamp(values[1], -1.f, 1.f);
    }
    _mixedFrames += frames;
}

void World::RetireStreamFrames() noexcept {
    for (const auto& voice : _voices) {
        auto& clip = _clips[voice.ClipSlot];
        if (!clip.Active || !clip.Streaming || clip.Handle != voice.ClipId) continue;
        clip.Read = std::max(clip.Read, std::min(clip.Written, static_cast<std::uint64_t>(voice.Cursor)));
    }
}

std::uint32_t World::CreateStream(std::uint32_t channels, std::uint32_t rate, ClipHandle* output) noexcept {
    if (!output || (channels != 1 && channels != 2) || rate < 8000 || rate > 192000) return Invalid;
    std::lock_guard lock(_mutex);
    for (auto& clip : _clips) {
        if (clip.Active) continue;
        if (_nextClipSerial == UINT64_MAX) return Exhausted;
        clip.Handle = {_world, _owner, _instance, _nextClipSerial++};
        clip.Channels = channels;
        clip.Rate = rate;
        clip.Streaming = clip.Active = true;
        clip.End = false;
        clip.Read = clip.Written = clip.Frames = 0;
        *output = clip.Handle;
        return Ok;
    }
    return Full;
}

std::uint32_t World::AppendStream(ClipHandle handle, const float* samples, std::uint32_t frames,
                                 std::uint32_t end) noexcept {
    if (!Owns(handle) || frames > MaxClipFrames || (frames && !samples) || end > 1) return Invalid;
    std::lock_guard lock(_mutex);
    for (auto& clip : _clips) {
        if (!clip.Active || clip.Handle != handle) continue;
        if (!clip.Streaming || clip.End) return Invalid;
        if (frames && !ValidPcm(samples, frames, clip.Channels, clip.Rate)) return Invalid;
        if (frames > MaxClipFrames - (clip.Written - clip.Read)) return Full;
        // Double cursors represent every integer exactly within this range.
        if (clip.Written > (1ull << 52) - frames) return Exhausted;
        for (std::uint32_t i = 0; i < frames; ++i)
            for (std::uint32_t c = 0; c < clip.Channels; ++c)
                clip.Samples[((clip.Written + i) % MaxClipFrames) * clip.Channels + c] = samples[i * clip.Channels + c];
        clip.Written += frames;
        clip.End = end != 0;
        return Ok;
    }
    return Missing;
}

std::uint32_t World::ConfigureOutput(const OutputSettings* settings) noexcept {
    if (!settings || !std::isfinite(settings->Gain) || settings->Gain < 0 || settings->Gain > 4 ||
        !std::isfinite(settings->LowPassHz) || settings->LowPassHz < 0 || settings->LowPassHz >= SampleRate / 2 ||
        (settings->LowPassHz > 0 && settings->LowPassHz < 10) ||
        !std::isfinite(settings->ThresholdDb) || settings->ThresholdDb < -60 || settings->ThresholdDb > 0 ||
        !std::isfinite(settings->Ratio) || settings->Ratio < 1 || settings->Ratio > 20 ||
        !std::isfinite(settings->AttackMillis) || settings->AttackMillis < .1f || settings->AttackMillis > 2000 ||
        !std::isfinite(settings->ReleaseMillis) || settings->ReleaseMillis < .1f || settings->ReleaseMillis > 2000) return Invalid;
    std::lock_guard lock(_mutex);
    _output = *settings;
    _dsp = {};
    if (settings->LowPassHz > 0) {
        // RBJ low-pass biquad, Q = 1/sqrt(2), transposed direct form II.
        const float omega = 6.283185307179586f * settings->LowPassHz / SampleRate;
        const float cosine = std::cos(omega), alpha = std::sin(omega) * .7071067811865475f;
        const float inverse = 1.f / (1.f + alpha);
        _dsp.B0 = _dsp.B2 = (1.f - cosine) * .5f * inverse;
        _dsp.B1 = (1.f - cosine) * inverse;
        _dsp.A1 = -2.f * cosine * inverse;
        _dsp.A2 = (1.f - alpha) * inverse;
    }
    return Ok;
}

std::uint32_t World::OpenDevice() noexcept {
    std::lock_guard lock(_mutex);
#if defined(TYE_AUDIO_SDL3)
    if (_device) return Ok;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return Unavailable;
    _audioInitialized = true;
    const SDL_AudioSpec format{SDL_AUDIO_F32, 2, static_cast<int>(SampleRate)};
    _device = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &format, nullptr, nullptr);
    if (!_device || !SDL_ResumeAudioStreamDevice(static_cast<SDL_AudioStream*>(_device))) {
        CloseDeviceLocked();
        return Unavailable;
    }
    return Ok;
#else
    return Unavailable;
#endif
}

std::uint32_t World::Submit(std::uint32_t frames) noexcept {
    if (!frames || frames > MaxMixFrames) return Invalid;
    std::lock_guard lock(_mutex);
    SweepClients();
#if defined(TYE_AUDIO_SDL3)
    if (!_device) return Unavailable;
    const auto queued = SDL_GetAudioStreamQueued(static_cast<SDL_AudioStream*>(_device));
    if (queued < 0) return DeviceError;
    if (static_cast<std::uint32_t>(queued) > (MaxQueuedFrames - frames) * 2 * sizeof(float)) return Full;
    if (_mixedFrames > UINT64_MAX - frames) return Exhausted;
    const auto voices = _voices;
    const auto dsp = _dsp;
    const auto mixed = _mixedFrames, underrun = _underrunFrames;
    Render(_deviceBlock.data(), frames, 2);
    if (!SDL_PutAudioStreamData(static_cast<SDL_AudioStream*>(_device), _deviceBlock.data(),
                                static_cast<int>(frames * 2 * sizeof(float)))) {
        _voices = voices;
        _dsp = dsp;
        _mixedFrames = mixed;
        _underrunFrames = underrun;
        return DeviceError;
    }
    RetireStreamFrames();
    return Ok;
#else
    return Unavailable;
#endif
}

void World::CloseDeviceLocked() noexcept {
#if defined(TYE_AUDIO_SDL3)
    if (_device) SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(_device));
    if (_audioInitialized) SDL_QuitSubSystem(SDL_INIT_AUDIO);
#endif
    _device = nullptr;
    _audioInitialized = false;
}

std::uint32_t World::CloseDevice() noexcept {
    std::lock_guard lock(_mutex);
    CloseDeviceLocked();
    return Ok;
}

}  // namespace tye::audio
