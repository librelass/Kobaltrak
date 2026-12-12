#include "audio_engine.h"

#include <SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace kobaltrak {

namespace {

bool SdlHasAudioDriver(const char* name) {
    int n = SDL_GetNumAudioDrivers();
    for (int i = 0; i < n; ++i) {
        const char* d = SDL_GetAudioDriver(i);
        if (d && std::strcmp(d, name) == 0) return true;
    }
    return false;
}

std::string PrimarySdlDriverFor(const std::string& backend) {
    if (backend == "JACK") return "jack";
    if (backend == "ALSA") return "alsa";
    return "pipewire";
}

std::vector<std::string> FallbackDriversFor(const std::string& backend) {
    if (backend == "JACK") return {"jack", "pipewire", "alsa"};
    if (backend == "ALSA") return {"alsa", "pipewire"};
    return {"pipewire", "alsa", "jack"};
}

std::string PrettyDriverName(const std::string& sdlDrv) {
    if (sdlDrv == "pipewire") return "PipeWire";
    if (sdlDrv == "jack") return "JACK";
    if (sdlDrv == "alsa") return "ALSA";
    if (sdlDrv == "dummy") return "Silent";
    return sdlDrv;
}

std::string SelfExePath() {
    char buf[PATH_MAX] = {};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

} // namespace

AudioEngine::AudioEngine() = default;

AudioEngine::~AudioEngine() {
    Stop();
}

std::vector<std::string> AudioEngine::EnumerateBackends() const {
    std::vector<std::string> out;
    if (SdlHasAudioDriver("pipewire")) out.push_back("PipeWire");
    if (SdlHasAudioDriver("jack")) out.push_back("JACK");
    if (SdlHasAudioDriver("alsa")) out.push_back("ALSA");
    if (out.empty()) out.push_back("PipeWire");
    return out;
}

int AudioEngine::RunSubprocessAudioProbe(const std::string& sdlDriver) {
    if (SDL_AudioInit(sdlDriver.c_str()) != 0) {
        return 1;
    }
    int count = SDL_GetNumAudioDevices(0);
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetAudioDeviceName(i, 0);
        if (name && name[0] != '\0') {
            std::cout << "DEV\t" << name << '\n';
        }
    }
    std::cout.flush();
    SDL_AudioQuit();
    return 0;
}

std::vector<std::string> AudioEngine::EnumerateDevices(const std::string& backend) const {
    std::vector<std::string> out;
    out.push_back("Default");

    std::string targetDrv = PrimarySdlDriverFor(backend);
    if (!SdlHasAudioDriver(targetDrv.c_str())) {
        return out;
    }

    const char* curDrv = SDL_GetCurrentAudioDriver();
    if (curDrv && targetDrv == curDrv) {
        int count = SDL_GetNumAudioDevices(0);
        for (int i = 0; i < count; ++i) {
            const char* name = SDL_GetAudioDeviceName(i, 0);
            if (name && name[0] != '\0') out.emplace_back(name);
        }
        return out;
    }

    // Probe non-active backend in an isolated child process with a 2-second timeout
    // so live audio playback is NEVER interrupted while browsing backends in Preferences!
    std::string selfExe = SelfExePath();
    if (selfExe.empty()) return out;

    int pipefd[2];
    if (pipe(pipefd) != 0) return out;
    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execl(selfExe.c_str(), selfExe.c_str(), "--probe-audio", targetDrv.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    } else if (pid > 0) {
        close(pipefd[1]);
        fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

        std::string captured;
        char buf[512];
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        bool timedOut = false;

        while (true) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                timedOut = true;
                break;
            }
            int remainMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            pollfd pfd{pipefd[0], POLLIN, 0};
            int pr = poll(&pfd, 1, std::min(remainMs, 100));
            if (pr > 0) {
                ssize_t r = read(pipefd[0], buf, sizeof(buf));
                if (r > 0) {
                    captured.append(buf, static_cast<size_t>(r));
                    continue;
                }
                if (r == 0) break; // EOF
                if (errno != EAGAIN && errno != EWOULDBLOCK) break;
            } else if (pr < 0 && errno != EINTR) {
                break;
            }
        }
        close(pipefd[0]);

        if (timedOut) {
            kill(pid, SIGKILL);
        }
        int status = 0;
        waitpid(pid, &status, 0);

        if (!timedOut && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            std::istringstream ss(captured);
            std::string line;
            while (std::getline(ss, line)) {
                if (line.rfind("DEV\t", 0) == 0 && line.size() > 4) {
                    out.push_back(line.substr(4));
                }
            }
        }
    } else {
        close(pipefd[0]);
        close(pipefd[1]);
    }
    return out;
}

bool AudioEngine::Start(const AudioSettings& settings, RenderCallback cb) {
    Stop();
    m_settings = settings;
    m_callback = std::move(cb);
    m_lastError.clear();

    auto drivers = FallbackDriversFor(settings.backend);
    bool inited = false;
    for (const auto& drv : drivers) {
        if (!SdlHasAudioDriver(drv.c_str())) continue;
        if (SDL_AudioInit(drv.c_str()) == 0) {
            m_activeDriver = PrettyDriverName(drv);
            inited = true;
            break;
        }
    }
    if (!inited) {
        if (SDL_AudioInit("dummy") == 0) {
            m_activeDriver = "Silent";
            inited = true;
        } else {
            m_lastError = SDL_GetError();
            return false;
        }
    }

    SDL_AudioSpec want{};
    want.freq = std::clamp(settings.sampleRate, 8000, 192000);
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = static_cast<uint16_t>(std::clamp(settings.bufferFrames, 64, 4096));
    want.callback = &AudioEngine::SdlCallback;
    want.userdata = this;

    SDL_AudioSpec have{};
    const char* devName = (settings.device.empty() || settings.device == "Default")
        ? nullptr
        : settings.device.c_str();

    m_deviceId = SDL_OpenAudioDevice(devName, 0, &want, &have, 0);
    if (m_deviceId == 0 && devName != nullptr) {
        m_deviceId = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    }
    if (m_deviceId == 0) {
        m_lastError = SDL_GetError();
        SDL_AudioQuit();
        return false;
    }

    m_settings.sampleRate = have.freq;
    m_settings.bufferFrames = have.samples;
    m_running.store(true);
    SDL_PauseAudioDevice(m_deviceId, 0);
    return true;
}

void AudioEngine::Stop() {
    if (m_deviceId != 0) {
        SDL_PauseAudioDevice(m_deviceId, 1);
        SDL_CloseAudioDevice(m_deviceId);
        m_deviceId = 0;
    }
    if (m_running.exchange(false)) {
        SDL_AudioQuit();
    }
}

bool AudioEngine::Restart(const AudioSettings& settings) {
    auto cb = m_callback;
    return Start(settings, std::move(cb));
}

void AudioEngine::SdlCallback(void* userdata, uint8_t* stream, int len) {
    auto* self = static_cast<AudioEngine*>(userdata);
    int frames = len / (2 * static_cast<int>(sizeof(float)));
    self->ProcessAudio(reinterpret_cast<float*>(stream), frames);
}

void AudioEngine::ProcessAudio(float* out, int frames) {
    std::memset(out, 0, static_cast<size_t>(frames) * 2 * sizeof(float));
    if (m_callback) {
        m_callback(out, frames, m_settings.sampleRate);
    }

    if (m_muted.load(std::memory_order_relaxed)) {
        std::memset(out, 0, static_cast<size_t>(frames) * 2 * sizeof(float));
    }

    float peakL = 0.0f, peakR = 0.0f;
    size_t sp = m_scopePos.load(std::memory_order_relaxed);
    for (int i = 0; i < frames; ++i) {
        float l = out[i * 2];
        float r = out[i * 2 + 1];
        float al = std::fabs(l);
        float ar = std::fabs(r);
        if (al > peakL) peakL = al;
        if (ar > peakR) peakR = ar;
        if (al >= 0.995f) m_clipLeft.store(true, std::memory_order_relaxed);
        if (ar >= 0.995f) m_clipRight.store(true, std::memory_order_relaxed);
        out[i * 2] = std::clamp(l, -1.0f, 1.0f);
        out[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
        if ((i & 1) == 0) {
            m_scopeRing[sp] = 0.5f * (out[i * 2] + out[i * 2 + 1]);
            sp = (sp + 1) & (kScopeRingSize - 1);
        }
    }
    m_scopePos.store(sp, std::memory_order_release);

    float prevL = m_leftPeak.load(std::memory_order_relaxed);
    float prevR = m_rightPeak.load(std::memory_order_relaxed);
    m_leftPeak.store(std::max(peakL, prevL * 0.86f), std::memory_order_relaxed);
    m_rightPeak.store(std::max(peakR, prevR * 0.86f), std::memory_order_relaxed);
}

void AudioEngine::ClearClipIndicators() {
    m_clipLeft.store(false);
    m_clipRight.store(false);
}

VuMeters AudioEngine::GetVuMeters() const {
    VuMeters m;
    m.leftPeak = m_leftPeak.load(std::memory_order_relaxed);
    m.rightPeak = m_rightPeak.load(std::memory_order_relaxed);
    m.leftDb = (m.leftPeak > 0.0001f) ? (20.0f * std::log10(m.leftPeak)) : -60.0f;
    m.rightDb = (m.rightPeak > 0.0001f) ? (20.0f * std::log10(m.rightPeak)) : -60.0f;
    m.clipLeft = m_clipLeft.load(std::memory_order_relaxed);
    m.clipRight = m_clipRight.load(std::memory_order_relaxed);
    return m;
}

void AudioEngine::GetScopeSamples(float* outMono, int count) const {
    size_t sp = m_scopePos.load(std::memory_order_acquire);
    int n = std::min(count, static_cast<int>(kScopeRingSize));
    for (int i = 0; i < n; ++i) {
        size_t idx = (sp + kScopeRingSize - static_cast<size_t>(n) + static_cast<size_t>(i)) & (kScopeRingSize - 1);
        outMono[i] = m_scopeRing[idx];
    }
}

} // namespace kobaltrak
