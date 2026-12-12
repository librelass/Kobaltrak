#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kobaltrak {

struct AudioSettings {
    std::string backend = "PipeWire"; // "PipeWire", "JACK", "ALSA"
    std::string device = "Default";
    int sampleRate = 48000;
    int bufferFrames = 256;
};

struct VuMeters {
    float leftPeak = 0.0f;
    float rightPeak = 0.0f;
    float leftDb = -60.0f;
    float rightDb = -60.0f;
    bool clipLeft = false;
    bool clipRight = false;
};

class AudioEngine {
public:
    using RenderCallback = std::function<void(float* stereoInterleaved, int frames, int sampleRate)>;

    AudioEngine();
    ~AudioEngine();

    bool Start(const AudioSettings& settings, RenderCallback cb);
    void Stop();
    bool Restart(const AudioSettings& settings);

    std::vector<std::string> EnumerateBackends() const;

    // Dynamically queries devices for the specified backend WITHOUT interrupting live playback
    // (probes non-active backends in an isolated child process with bounded timeout!)
    std::vector<std::string> EnumerateDevices(const std::string& backend) const;

    // Child-process CLI helper: probes an SDL audio driver safely and prints device names to stdout
    static int RunSubprocessAudioProbe(const std::string& sdlDriver);

    bool IsRunning() const { return m_running.load(); }
    const AudioSettings& CurrentSettings() const { return m_settings; }
    std::string ActiveDriverName() const { return m_activeDriver; }
    std::string LastError() const { return m_lastError; }

    void SetMuted(bool muted) { m_muted.store(muted); }
    bool IsMuted() const { return m_muted.load(); }
    void ClearClipIndicators();

    VuMeters GetVuMeters() const;
    void GetScopeSamples(float* outMono, int count) const;

private:
    static constexpr size_t kScopeRingSize = 512;

    static void SdlCallback(void* userdata, uint8_t* stream, int len);
    void ProcessAudio(float* out, int frames);

    uint32_t m_deviceId = 0;
    AudioSettings m_settings;
    std::string m_activeDriver;
    std::string m_lastError;
    RenderCallback m_callback;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_muted{false};
    std::atomic<float> m_leftPeak{0.0f};
    std::atomic<float> m_rightPeak{0.0f};
    std::atomic<bool> m_clipLeft{false};
    std::atomic<bool> m_clipRight{false};

    // Lock-free mono oscilloscope ring (zero mutex locks on RT audio callback!)
    std::array<float, kScopeRingSize> m_scopeRing{};
    std::atomic<size_t> m_scopePos{0};
};

} // namespace kobaltrak
