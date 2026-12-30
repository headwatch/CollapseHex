#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ch::audio {

// Native SDL2 WAV audio mixer. Intentionally contains zero built-in procedural
// sound effects: the game remains silent unless mods supply .wav cue files.
class AudioMixer {
public:
    AudioMixer() = default;
    ~AudioMixer();

    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    bool init();
    void shutdown();
    bool is_available() const { return device_id_ != 0; }

    void set_volumes(float master, float sfx, bool muted);
    float master_volume() const { return master_volume_; }
    float sfx_volume() const { return sfx_volume_; }
    bool is_muted() const { return muted_; }

    bool load_wav(const std::string& cue, const std::string& file_path, std::string* err = nullptr);
    bool load_ogg(const std::string& cue, const std::string& file_path, std::string* err = nullptr);
    bool load_audio(const std::string& cue, const std::string& file_path, std::string* err = nullptr);
    void clear_clips();
    void play(const std::string& cue, float gain = 1.0f, bool loop = false);
    void stop(const std::string& cue);
    void stop_all();
    bool is_playing(const std::string& cue) const;
    size_t loaded_clip_count() const;

private:
    struct Clip {
        std::vector<float> samples; // interleaved stereo float32 at 44100 Hz
    };

    struct Voice {
        const Clip* clip = nullptr;
        std::string cue;
        size_t cursor = 0; // frame index (1 frame = 2 floats)
        float gain = 1.0f;
        bool loop = false;
        bool active = false;
    };

    static void sdl_callback(void* userdata, uint8_t* stream, int len);
    void mix(float* out, size_t frame_count);
    void install_clip(const std::string& cue, Clip&& clip);

    static constexpr int kSampleRate = 44100;
    static constexpr int kChannels = 2;
    static constexpr size_t kMaxClips = 64;
    static constexpr size_t kMaxClipBytes = 8u * 1024u * 1024u;
    static constexpr size_t kMaxDecodedBytes = 32u * 1024u * 1024u;
    static constexpr size_t kMaxVoices = 16;

    uint32_t device_id_ = 0;
    float master_volume_ = 0.8f;
    float sfx_volume_ = 0.8f;
    bool muted_ = false;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Clip> clips_;
    Voice voices_[kMaxVoices]{};
};

} // namespace ch::audio
