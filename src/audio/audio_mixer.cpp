#include "audio/audio_mixer.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>

extern "C" {
int stb_vorbis_decode_memory(const unsigned char* mem, int len, int* channels, int* sample_rate, short** output);
}

namespace ch::audio {

namespace {
std::string ext_lower(const std::string& p) {
    std::string e = std::filesystem::path(p).extension().string();
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}
} // namespace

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

    install_clip(cue, std::move(clip));
    return true;
}

bool AudioMixer::load_ogg(const std::string& cue, const std::string& file_path, std::string* err) {
    if (cue.empty() || file_path.empty()) {
        if (err) *err = "Empty audio cue or path";
        return false;
    }
    std::error_code ec;
    auto sz = std::filesystem::file_size(file_path, ec);
    if (ec || sz == 0 || sz > kMaxClipBytes) {
        if (err) *err = "OGG file missing, empty, or exceeds 8 MB limit";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (clips_.size() >= kMaxClips && clips_.find(cue) == clips_.end()) {
            if (err) *err = "Audio clip limit reached (64)";
            return false;
        }
    }
    std::ifstream in(file_path, std::ios::binary);
    if (!in) {
        if (err) *err = "Cannot open OGG file";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(sz))) {
        if (err) *err = "Failed reading OGG file";
        return false;
    }

    int ch = 0, sr = 0;
    short* pcm = nullptr;
    int samples_per_ch = stb_vorbis_decode_memory(raw.data(), static_cast<int>(raw.size()), &ch, &sr, &pcm);
    if (samples_per_ch <= 0 || !pcm || ch <= 0 || ch > 8 || sr <= 0) {
        if (pcm) std::free(pcm);
        if (err) *err = "Invalid or unsupported OGG Vorbis stream";
        return false;
    }
    size_t src_bytes = static_cast<size_t>(samples_per_ch) * static_cast<size_t>(ch) * sizeof(short);
    if (src_bytes > kMaxDecodedBytes) {
        std::free(pcm);
        if (err) *err = "Decoded OGG exceeds 32 MB limit";
        return false;
    }

    SDL_AudioCVT cvt{};
    int build_res = SDL_BuildAudioCVT(&cvt, AUDIO_S16SYS, static_cast<Uint8>(ch), sr,
                                      AUDIO_F32SYS, kChannels, kSampleRate);
    if (build_res < 0) {
        std::free(pcm);
        if (err) *err = SDL_GetError();
        return false;
    }
    size_t dst_bytes = src_bytes * static_cast<size_t>(std::max(1, cvt.len_mult));
    if (dst_bytes > kMaxDecodedBytes * 2u) {
        std::free(pcm);
        if (err) *err = "Resampled OGG exceeds safe memory limit";
        return false;
    }
    std::vector<uint8_t> buf(dst_bytes);
    std::memcpy(buf.data(), pcm, src_bytes);
    std::free(pcm);

    Clip clip;
    if (build_res == 0) {
        size_t fc = src_bytes / sizeof(float);
        clip.samples.resize(fc);
        std::memcpy(clip.samples.data(), buf.data(), fc * sizeof(float));
    } else {
        cvt.len = static_cast<int>(src_bytes);
        cvt.buf = buf.data();
        if (SDL_ConvertAudio(&cvt) != 0) {
            if (err) *err = SDL_GetError();
            return false;
        }
        size_t out_bytes = static_cast<size_t>(std::max(0, cvt.len_cvt));
        size_t fc = out_bytes / sizeof(float);
        clip.samples.resize(fc);
        std::memcpy(clip.samples.data(), buf.data(), fc * sizeof(float));
    }

    install_clip(cue, std::move(clip));
    return true;
}

bool AudioMixer::load_audio(const std::string& cue, const std::string& file_path, std::string* err) {
    if (ext_lower(file_path) == ".ogg") return load_ogg(cue, file_path, err);
    return load_wav(cue, file_path, err);
}

void AudioMixer::install_clip(const std::string& cue, Clip&& clip) {
    if (device_id_ != 0) SDL_LockAudioDevice(device_id_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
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

void AudioMixer::play(const std::string& cue, float gain, bool loop) {
    if (device_id_ == 0 || cue.empty()) return;
    SDL_LockAudioDevice(device_id_);
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = clips_.find(cue);
    if (it != clips_.end() && !it->second.samples.empty()) {
        float clamped_g = std::clamp(gain, 0.0f, 2.0f);
        if (loop) {
            for (auto& v : voices_) {
                if (v.active && v.loop && v.cue == cue) {
                    v.gain = clamped_g;
                    SDL_UnlockAudioDevice(device_id_);
                    return;
                }
            }
        }
        size_t slot = kMaxVoices;
        for (size_t i = 0; i < kMaxVoices; ++i) {
            if (!voices_[i].active) {
                slot = i;
                break;
            }
        }
        if (slot == kMaxVoices) {
            // Prefer stealing a non-looping voice furthest along.
            size_t best_cursor = 0;
            slot = 0;
            bool found_non_loop = false;
            for (size_t i = 0; i < kMaxVoices; ++i) {
                if (!voices_[i].loop) {
                    if (!found_non_loop || voices_[i].cursor >= best_cursor) {
                        found_non_loop = true;
                        best_cursor = voices_[i].cursor;
                        slot = i;
                    }
                } else if (!found_non_loop && voices_[i].cursor >= best_cursor) {
                    best_cursor = voices_[i].cursor;
                    slot = i;
                }
            }
        }
        voices_[slot].clip = &it->second;
        voices_[slot].cue = cue;
        voices_[slot].cursor = 0;
        voices_[slot].gain = clamped_g;
        voices_[slot].loop = loop;
        voices_[slot].active = true;
    }
    SDL_UnlockAudioDevice(device_id_);
}

void AudioMixer::stop(const std::string& cue) {
    if (device_id_ == 0 || cue.empty()) return;
    SDL_LockAudioDevice(device_id_);
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& v : voices_) {
        if (v.active && v.cue == cue) v = Voice{};
    }
    SDL_UnlockAudioDevice(device_id_);
}

void AudioMixer::stop_all() {
    if (device_id_ == 0) return;
    SDL_LockAudioDevice(device_id_);
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& v : voices_) v = Voice{};
    SDL_UnlockAudioDevice(device_id_);
}

bool AudioMixer::is_playing(const std::string& cue) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& v : voices_) {
        if (v.active && v.cue == cue) return true;
    }
    return false;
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
        while (i < frame_count) {
            size_t avail = (v.cursor < total_frames) ? (total_frames - v.cursor) : 0;
            if (avail == 0) {
                if (v.loop && total_frames > 0) {
                    v.cursor = 0;
                    continue;
                }
                v = Voice{};
                break;
            }
            size_t chunk = std::min(frame_count - i, avail);
            for (size_t k = 0; k < chunk; ++k, ++i, ++v.cursor) {
                out[i * 2 + 0] += v.clip->samples[v.cursor * 2 + 0] * g;
                out[i * 2 + 1] += v.clip->samples[v.cursor * 2 + 1] * g;
            }
        }
    }

    for (size_t i = 0; i < frame_count * kChannels; ++i) {
        out[i] = std::clamp(out[i], -1.0f, 1.0f);
    }
}

} // namespace ch::audio
