#include "audio/audio_mixer.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace ch::audio {

AudioMixer::~AudioMixer() {
    shutdown();
}

bool AudioMixer::init() {
    if (device_id_ != 0) return true;
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            return false;
        }
    }

    SDL_AudioSpec desired{};
    desired.freq = kSampleRate;
    desired.format = AUDIO_F32SYS;
    desired.channels = kChannels;
    desired.samples = 1024;
    desired.callback = &AudioMixer::sdl_callback;
    desired.userdata = this;

    SDL_AudioSpec obtained{};
    device_id_ = SDL_OpenAudioDevice(nullptr, 0, &desired, &obtained, 0);
    if (device_id_ == 0) {
        return false;
    }

    SDL_PauseAudioDevice(device_id_, 0);
    return true;
}

void AudioMixer::shutdown() {
    if (device_id_ != 0) {
        SDL_LockAudioDevice(device_id_);
        for (auto& v : voices_) v = Voice{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            clips_.clear();
        }
        SDL_UnlockAudioDevice(device_id_);
        SDL_CloseAudioDevice(device_id_);
        device_id_ = 0;
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        clips_.clear();
        for (auto& v : voices_) v = Voice{};
    }
}

void AudioMixer::set_volumes(float master, float sfx, bool muted) {
    if (device_id_ != 0) SDL_LockAudioDevice(device_id_);
    master_volume_ = std::clamp(master, 0.0f, 1.0f);
    sfx_volume_ = std::clamp(sfx, 0.0f, 1.0f);
    muted_ = muted;
    if (device_id_ != 0) SDL_UnlockAudioDevice(device_id_);
}

bool AudioMixer::load_wav(const std::string& cue, const std::string& file_path, std::string* err) {
    if (cue.empty() || file_path.empty()) {
        if (err) *err = "Empty audio cue or path";
        return false;
    }

    std::error_code ec;
    auto sz = std::filesystem::file_size(file_path, ec);
    if (ec || sz == 0 || sz > kMaxClipBytes) {
        if (err) *err = "WAV file missing, empty, or exceeds 8 MB limit";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (clips_.size() >= kMaxClips && clips_.find(cue) == clips_.end()) {
            if (err) *err = "Audio clip limit reached (64)";
            return false;
        }
    }

    SDL_AudioSpec wav_spec{};
    uint8_t* wav_buf = nullptr;
    uint32_t wav_len = 0;
    if (!SDL_LoadWAV(file_path.c_str(), &wav_spec, &wav_buf, &wav_len)) {
        if (err) *err = SDL_GetError();
        return false;
    }

    SDL_AudioCVT cvt{};
    int build_res = SDL_BuildAudioCVT(
        &cvt,
        wav_spec.format, wav_spec.channels, wav_spec.freq,
        AUDIO_F32SYS, kChannels, kSampleRate);
    if (build_res < 0) {
        SDL_FreeWAV(wav_buf);
        if (err) *err = SDL_GetError();
        return false;
    }

    Clip clip;
    if (build_res == 0) {
        size_t float_count = wav_len / sizeof(float);
        clip.samples.resize(float_count);
        std::memcpy(clip.samples.data(), wav_buf, float_count * sizeof(float));
    } else {
        size_t dst_bytes = static_cast<size_t>(wav_len) * static_cast<size_t>(std::max(1, cvt.len_mult));
        if (dst_bytes > kMaxClipBytes * 8u) {
            SDL_FreeWAV(wav_buf);
            if (err) *err = "Decoded WAV exceeds safe memory bound";
            return false;
        }
        std::vector<uint8_t> buf(dst_bytes);
        std::memcpy(buf.data(), wav_buf, wav_len);
        cvt.len = static_cast<int>(wav_len);
        cvt.buf = buf.data();
        if (SDL_ConvertAudio(&cvt) != 0) {
            SDL_FreeWAV(wav_buf);
            if (err) *err = SDL_GetError();
            return false;
        }
        size_t out_bytes = static_cast<size_t>(std::max(0, cvt.len_cvt));
        size_t float_count = out_bytes / sizeof(float);
        clip.samples.resize(float_count);
        std::memcpy(clip.samples.data(), buf.data(), float_count * sizeof(float));
    }
    SDL_FreeWAV(wav_buf);

    if (device_id_ != 0) SDL_LockAudioDevice(device_id_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Stop any voices referencing an overwritten clip before mutating the map entry.
        auto it = clips_.find(cue);
        if (it != clips_.end()) {
            const Clip* old_ptr = &it->second;
            for (auto& v : voices_) {
                if (v.clip == old_ptr) v = Voice{};
            }
            it->second = std::move(clip);
        } else {
            clips_.emplace(cue, std::move(clip));
        }
    }
    if (device_id_ != 0) SDL_UnlockAudioDevice(device_id_);
    return true;
}

void AudioMixer::clear_clips() {
    if (device_id_ != 0) SDL_LockAudioDevice(device_id_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& v : voices_) v = Voice{};
        clips_.clear();
    }
    if (device_id_ != 0) SDL_UnlockAudioDevice(device_id_);
}

void AudioMixer::play(const std::string& cue, float gain) {
    if (device_id_ == 0 || cue.empty()) return;
    SDL_LockAudioDevice(device_id_);
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = clips_.find(cue);
    if (it != clips_.end() && !it->second.samples.empty()) {
        size_t slot = kMaxVoices;
        for (size_t i = 0; i < kMaxVoices; ++i) {
            if (!voices_[i].active) {
                slot = i;
                break;
            }
        }
        if (slot == kMaxVoices) {
            // Steal the furthest-along voice when all channels are busy.
            size_t best_cursor = 0;
            slot = 0;
            for (size_t i = 0; i < kMaxVoices; ++i) {
                if (voices_[i].cursor >= best_cursor) {
                    best_cursor = voices_[i].cursor;
                    slot = i;
                }
            }
        }
        voices_[slot].clip = &it->second;
        voices_[slot].cursor = 0;
        voices_[slot].gain = std::clamp(gain, 0.0f, 2.0f);
        voices_[slot].active = true;
    }
    SDL_UnlockAudioDevice(device_id_);
}

size_t AudioMixer::loaded_clip_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clips_.size();
}

void AudioMixer::sdl_callback(void* userdata, uint8_t* stream, int len) {
    auto* self = static_cast<AudioMixer*>(userdata);
    if (!self || !stream || len <= 0) return;
    std::memset(stream, 0, static_cast<size_t>(len));
    size_t frames = static_cast<size_t>(len) / (sizeof(float) * kChannels);
    self->mix(reinterpret_cast<float*>(stream), frames);
}

void AudioMixer::mix(float* out, size_t frame_count) {
    if (muted_) return;
    float vol = master_volume_ * sfx_volume_;
    if (vol <= 0.0001f) return;

    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& v : voices_) {
        if (!v.active || !v.clip) continue;
        size_t total_frames = v.clip->samples.size() / kChannels;
        float g = vol * v.gain;
        size_t i = 0;
        for (; i < frame_count && v.cursor < total_frames; ++i, ++v.cursor) {
            out[i * 2 + 0] += v.clip->samples[v.cursor * 2 + 0] * g;
            out[i * 2 + 1] += v.clip->samples[v.cursor * 2 + 1] * g;
        }
        if (v.cursor >= total_frames) {
            v = Voice{};
        }
    }

    for (size_t i = 0; i < frame_count * kChannels; ++i) {
        out[i] = std::clamp(out[i], -1.0f, 1.0f);
    }
}

} // namespace ch::audio
