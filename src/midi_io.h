#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace kobaltrak {

struct MidiPortInfo {
    std::string backend; // "ALSA Sequencer", "PipeWire MIDI", "JACK MIDI"
    std::string name;
    int clientId = -1;
    int portId = -1;
};

struct MidiEvent {
    enum Type { NoteOn, NoteOff, ControlChange } type = NoteOn;
    uint8_t channel = 0;
    uint8_t data1 = 0;
    uint8_t data2 = 0;
};

class MidiIO {
public:
    MidiIO();
    ~MidiIO();

    // Optional callback invoked from non-RT thread when MIDI events arrive (e.g. SDL_PushEvent wakeup)
    void SetWakeupCallback(std::function<void()> cb) { m_wakeupCb = std::move(cb); }

    void RefreshPorts();
    const std::vector<MidiPortInfo>& InputPorts() const { return m_inputPorts; }
    const std::vector<MidiPortInfo>& OutputPorts() const { return m_outputPorts; }

    bool OpenInput(const std::string& backend, const std::string& portName);
    void Close();

    bool IsOpen() const { return m_open.load(std::memory_order_acquire); }
    bool IsJackBackend() const { return m_isJack.load(std::memory_order_acquire); }
    std::string ActivePortName() const { return m_activePort; }
    std::string StatusText() const { return m_statusText; }

    // Lock-free consumer pop (UI thread only)
    bool PopEvent(MidiEvent& out);

private:
    static constexpr size_t kRingCapacity = 512; // Power of 2 for mask wrap

    void AlsaThreadLoop();
    static int JackProcessCallback(uint32_t nframes, void* arg);
    bool PushEventLockFree(const MidiEvent& ev) noexcept;

    void* m_alsaLib = nullptr;
    void* m_seqHandle = nullptr;
    int m_localPort = -1;

    void* m_jackLib = nullptr;
    void* m_jackClient = nullptr;
    void* m_jackMidiPort = nullptr;

    // Pre-resolved JACK RT function pointers (ZERO dlsym() calls inside RT callback!)
    void* (*m_fnJackPortGetBuffer)(void*, uint32_t) = nullptr;
    uint32_t (*m_fnJackMidiGetEventCount)(void*) = nullptr;
    int (*m_fnJackMidiEventGet)(void*, void*, uint32_t) = nullptr;

    std::vector<MidiPortInfo> m_inputPorts;
    std::vector<MidiPortInfo> m_outputPorts;
    std::string m_activePort = "None";
    std::string m_statusText = "No MIDI input connected";

    std::atomic<bool> m_open{false};
    std::atomic<bool> m_isJack{false};
    std::atomic<bool> m_stopThread{false};
    std::thread m_thread;
    std::function<void()> m_wakeupCb;

    // Fixed-capacity lock-free SPSC ring buffer (ZERO allocations, ZERO locks on RT thread!)
    std::array<MidiEvent, kRingCapacity> m_ring{};
    std::atomic<size_t> m_writeIdx{0};
    std::atomic<size_t> m_readIdx{0};
};

} // namespace kobaltrak
