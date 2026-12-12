#include "midi_io.h"

#include <chrono>
#include <cstring>
#include <dlfcn.h>

namespace {

struct snd_seq_t;
struct snd_seq_client_info_t;
struct snd_seq_port_info_t;
struct snd_seq_addr_t { unsigned char client; unsigned char port; };
struct snd_seq_ev_note_t {
    unsigned char channel, note, velocity, off_velocity;
    unsigned int duration;
};
struct snd_seq_ev_ctrl_t {
    unsigned char channel, unused[3];
    unsigned int param;
    signed int value;
};
struct snd_seq_event_t {
    unsigned char type, flags, tag, queue;
    unsigned int time[2];
    snd_seq_addr_t source, dest;
    union { snd_seq_ev_note_t note; snd_seq_ev_ctrl_t control; unsigned char raw[12]; } data;
};

constexpr int SND_SEQ_OPEN_DUPLEX = 3;
constexpr int SND_SEQ_NONBLOCK = 1;
constexpr unsigned int SND_SEQ_PORT_CAP_READ = (1 << 0);
constexpr unsigned int SND_SEQ_PORT_CAP_WRITE = (1 << 1);
constexpr unsigned int SND_SEQ_PORT_CAP_SUBS_READ = (1 << 5);
constexpr unsigned int SND_SEQ_PORT_CAP_SUBS_WRITE = (1 << 6);
constexpr unsigned int SND_SEQ_PORT_TYPE_MIDI_GENERIC = (1 << 1);
constexpr unsigned int SND_SEQ_PORT_TYPE_APPLICATION = (1 << 20);
constexpr unsigned char SND_SEQ_EVENT_NOTEON = 6;
constexpr unsigned char SND_SEQ_EVENT_NOTEOFF = 7;
constexpr unsigned char SND_SEQ_EVENT_CONTROLLER = 10;

using fn_seq_open = int (*)(snd_seq_t**, const char*, int, int);
using fn_seq_close = int (*)(snd_seq_t*);
using fn_seq_set_client_name = int (*)(snd_seq_t*, const char*);
using fn_seq_create_simple_port = int (*)(snd_seq_t*, const char*, unsigned int, unsigned int);
using fn_seq_connect_from = int (*)(snd_seq_t*, int, int, int);
using fn_seq_event_input = int (*)(snd_seq_t*, snd_seq_event_t**);
using fn_seq_event_input_pending = int (*)(snd_seq_t*, int);
using fn_client_info_malloc = int (*)(snd_seq_client_info_t**);
using fn_client_info_free = void (*)(snd_seq_client_info_t*);
using fn_client_info_set_client = void (*)(snd_seq_client_info_t*, int);
using fn_client_info_get_client = int (*)(const snd_seq_client_info_t*);
using fn_client_info_get_name = const char* (*)(const snd_seq_client_info_t*);
using fn_query_next_client = int (*)(snd_seq_t*, snd_seq_client_info_t*);
using fn_port_info_malloc = int (*)(snd_seq_port_info_t**);
using fn_port_info_free = void (*)(snd_seq_port_info_t*);
using fn_port_info_set_client = void (*)(snd_seq_port_info_t*, int);
using fn_port_info_set_port = void (*)(snd_seq_port_info_t*, int);
using fn_port_info_get_port = int (*)(const snd_seq_port_info_t*);
using fn_port_info_get_name = const char* (*)(const snd_seq_port_info_t*);
using fn_port_info_get_capability = unsigned int (*)(const snd_seq_port_info_t*);
using fn_query_next_port = int (*)(snd_seq_t*, snd_seq_port_info_t*);

// JACK MIDI dynamic ABI
struct jack_client_t;
struct jack_port_t;
struct jack_midi_event_t {
    uint32_t time;
    size_t size;
    uint8_t* buffer;
};
using fn_jack_client_open = jack_client_t* (*)(const char*, int, int*, ...);
using fn_jack_client_close = int (*)(jack_client_t*);
using fn_jack_get_ports = const char** (*)(jack_client_t*, const char*, const char*, unsigned long);
using fn_jack_free = void (*)(void*);
using fn_jack_port_register = jack_port_t* (*)(jack_client_t*, const char*, const char*, unsigned long, unsigned long);
using fn_jack_port_name = const char* (*)(const jack_port_t*);
using fn_jack_set_process_callback = int (*)(jack_client_t*, int (*)(uint32_t, void*), void*);
using fn_jack_activate = int (*)(jack_client_t*);
using fn_jack_deactivate = int (*)(jack_client_t*);
using fn_jack_connect = int (*)(jack_client_t*, const char*, const char*);

} // namespace

namespace kobaltrak {

MidiIO::MidiIO() {
    m_alsaLib = dlopen("libasound.so.2", RTLD_LAZY);
    m_jackLib = dlopen("libjack.so.0", RTLD_LAZY);
    RefreshPorts();
}

MidiIO::~MidiIO() {
    Close();
    if (m_jackLib) { dlclose(m_jackLib); m_jackLib = nullptr; }
    if (m_alsaLib) { dlclose(m_alsaLib); m_alsaLib = nullptr; }
}

bool MidiIO::PushEventLockFree(const MidiEvent& ev) noexcept {
    const size_t w = m_writeIdx.load(std::memory_order_relaxed);
    const size_t nextW = (w + 1) & (kRingCapacity - 1);
    if (nextW == m_readIdx.load(std::memory_order_acquire)) {
        return false; // Ring full — drop cleanly without blocking or allocating
    }
    m_ring[w] = ev;
    m_writeIdx.store(nextW, std::memory_order_release);
    return true;
}

bool MidiIO::PopEvent(MidiEvent& out) {
    const size_t r = m_readIdx.load(std::memory_order_relaxed);
    if (r == m_writeIdx.load(std::memory_order_acquire)) {
        return false;
    }
    out = m_ring[r];
    m_readIdx.store((r + 1) & (kRingCapacity - 1), std::memory_order_release);
    return true;
}

void MidiIO::RefreshPorts() {
    m_inputPorts.clear();
    m_outputPorts.clear();

    if (m_alsaLib) {
        auto seq_open = reinterpret_cast<fn_seq_open>(dlsym(m_alsaLib, "snd_seq_open"));
        auto seq_close = reinterpret_cast<fn_seq_close>(dlsym(m_alsaLib, "snd_seq_close"));
        auto ci_malloc = reinterpret_cast<fn_client_info_malloc>(dlsym(m_alsaLib, "snd_seq_client_info_malloc"));
        auto ci_free = reinterpret_cast<fn_client_info_free>(dlsym(m_alsaLib, "snd_seq_client_info_free"));
        auto ci_set = reinterpret_cast<fn_client_info_set_client>(dlsym(m_alsaLib, "snd_seq_client_info_set_client"));
        auto ci_get = reinterpret_cast<fn_client_info_get_client>(dlsym(m_alsaLib, "snd_seq_client_info_get_client"));
        auto ci_name = reinterpret_cast<fn_client_info_get_name>(dlsym(m_alsaLib, "snd_seq_client_info_get_name"));
        auto q_client = reinterpret_cast<fn_query_next_client>(dlsym(m_alsaLib, "snd_seq_query_next_client"));
        auto pi_malloc = reinterpret_cast<fn_port_info_malloc>(dlsym(m_alsaLib, "snd_seq_port_info_malloc"));
        auto pi_free = reinterpret_cast<fn_port_info_free>(dlsym(m_alsaLib, "snd_seq_port_info_free"));
        auto pi_set_c = reinterpret_cast<fn_port_info_set_client>(dlsym(m_alsaLib, "snd_seq_port_info_set_client"));
        auto pi_set_p = reinterpret_cast<fn_port_info_set_port>(dlsym(m_alsaLib, "snd_seq_port_info_set_port"));
        auto pi_get_p = reinterpret_cast<fn_port_info_get_port>(dlsym(m_alsaLib, "snd_seq_port_info_get_port"));
        auto pi_name = reinterpret_cast<fn_port_info_get_name>(dlsym(m_alsaLib, "snd_seq_port_info_get_name"));
        auto pi_cap = reinterpret_cast<fn_port_info_get_capability>(dlsym(m_alsaLib, "snd_seq_port_info_get_capability"));
        auto q_port = reinterpret_cast<fn_query_next_port>(dlsym(m_alsaLib, "snd_seq_query_next_port"));

        if (seq_open && seq_close && ci_malloc && pi_malloc && q_client && q_port) {
            snd_seq_t* seq = nullptr;
            if (seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) == 0 && seq) {
                snd_seq_client_info_t* cinfo = nullptr;
                snd_seq_port_info_t* pinfo = nullptr;
                ci_malloc(&cinfo);
                pi_malloc(&pinfo);
                ci_set(cinfo, -1);
                while (q_client(seq, cinfo) >= 0) {
                    int client = ci_get(cinfo);
                    if (client == 0) continue;
                    const char* cname = ci_name(cinfo);
                    pi_set_c(pinfo, client);
                    pi_set_p(pinfo, -1);
                    while (q_port(seq, pinfo) >= 0) {
                        unsigned int cap = pi_cap(pinfo);
                        int port = pi_get_p(pinfo);
                        const char* pname = pi_name(pinfo);
                        std::string full = std::string(cname ? cname : "Client") + ": " + (pname ? pname : "Port");
                        std::string backend = (full.find("PipeWire") != std::string::npos) ? "PipeWire MIDI" : "ALSA Sequencer";
                        if ((cap & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) == (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) {
                            m_inputPorts.push_back({backend, full, client, port});
                        }
                        if ((cap & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) == (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) {
                            m_outputPorts.push_back({backend, full, client, port});
                        }
                    }
                }
                ci_free(cinfo);
                pi_free(pinfo);
                seq_close(seq);
            }
        }
    }

    if (m_jackLib) {
        auto jopen = reinterpret_cast<fn_jack_client_open>(dlsym(m_jackLib, "jack_client_open"));
        auto jclose = reinterpret_cast<fn_jack_client_close>(dlsym(m_jackLib, "jack_client_close"));
        auto jports = reinterpret_cast<fn_jack_get_ports>(dlsym(m_jackLib, "jack_get_ports"));
        auto jfree = reinterpret_cast<fn_jack_free>(dlsym(m_jackLib, "jack_free"));
        if (jopen && jclose && jports && jfree) {
            int status = 0;
            jack_client_t* jc = jopen("kobaltrak_midi_probe", 1, &status);
            if (jc) {
                const char** ins = jports(jc, nullptr, "8 bit raw midi", 2);
                if (ins) {
                    for (int i = 0; ins[i]; ++i) m_inputPorts.push_back({"JACK MIDI", ins[i], -1, i});
                    jfree(ins);
                }
                const char** outs = jports(jc, nullptr, "8 bit raw midi", 1);
                if (outs) {
                    for (int i = 0; outs[i]; ++i) m_outputPorts.push_back({"JACK MIDI", outs[i], -1, i});
                    jfree(outs);
                }
                jclose(jc);
            }
        }
    }

    if (!m_open.load()) {
        m_statusText = std::to_string(m_inputPorts.size()) + " input port(s), " +
                       std::to_string(m_outputPorts.size()) + " output port(s)";
    }
}

// Strict real-time safe JACK process callback:
// ZERO dlsym(), ZERO mutex locks, ZERO heap allocations, ZERO syscalls.
int MidiIO::JackProcessCallback(uint32_t nframes, void* arg) {
    auto* self = static_cast<MidiIO*>(arg);
    if (!self || !self->m_jackMidiPort ||
        !self->m_fnJackPortGetBuffer || !self->m_fnJackMidiGetEventCount || !self->m_fnJackMidiEventGet) {
        return 0;
    }

    void* portBuf = self->m_fnJackPortGetBuffer(self->m_jackMidiPort, nframes);
    if (!portBuf) return 0;

    uint32_t count = self->m_fnJackMidiGetEventCount(portBuf);
    for (uint32_t i = 0; i < count; ++i) {
        jack_midi_event_t jev{};
        if (self->m_fnJackMidiEventGet(&jev, portBuf, i) == 0 && jev.size >= 3 && jev.buffer) {
            uint8_t status = jev.buffer[0] & 0xF0;
            uint8_t ch = jev.buffer[0] & 0x0F;
            MidiEvent me;
            bool push = false;
            if (status == 0x90 && jev.buffer[2] > 0) {
                me = {MidiEvent::NoteOn, ch, static_cast<uint8_t>(jev.buffer[1] & 0x7F), static_cast<uint8_t>(jev.buffer[2] & 0x7F)};
                push = true;
            } else if (status == 0x80 || (status == 0x90 && jev.buffer[2] == 0)) {
                me = {MidiEvent::NoteOff, ch, static_cast<uint8_t>(jev.buffer[1] & 0x7F), 0};
                push = true;
            } else if (status == 0xB0) {
                me = {MidiEvent::ControlChange, ch, static_cast<uint8_t>(jev.buffer[1] & 0x7F), static_cast<uint8_t>(jev.buffer[2] & 0x7F)};
                push = true;
            }
            if (push) {
                self->PushEventLockFree(me);
            }
        }
    }
    return 0;
}

bool MidiIO::OpenInput(const std::string& backend, const std::string& portName) {
    Close();
    if (portName.empty() || portName == "None") {
        m_activePort = "None";
        m_statusText = "No MIDI input connected";
        return true;
    }

    const MidiPortInfo* target = nullptr;
    for (const auto& p : m_inputPorts) {
        if (p.name == portName && (backend.empty() || p.backend == backend)) { target = &p; break; }
    }
    if (!target) {
        for (const auto& p : m_inputPorts) {
            if (p.name == portName) { target = &p; break; }
        }
    }
    if (!target) {
        m_statusText = "MIDI port not found: " + portName;
        return false;
    }

    // Reset ring indices before starting producer thread / RT callback
    m_readIdx.store(0, std::memory_order_relaxed);
    m_writeIdx.store(0, std::memory_order_relaxed);

    // Native JACK MIDI input path
    if (target->backend == "JACK MIDI" && m_jackLib) {
        auto jopen = reinterpret_cast<fn_jack_client_open>(dlsym(m_jackLib, "jack_client_open"));
        auto jclose = reinterpret_cast<fn_jack_client_close>(dlsym(m_jackLib, "jack_client_close"));
        auto jreg = reinterpret_cast<fn_jack_port_register>(dlsym(m_jackLib, "jack_port_register"));
        auto jname = reinterpret_cast<fn_jack_port_name>(dlsym(m_jackLib, "jack_port_name"));
        auto jcb = reinterpret_cast<fn_jack_set_process_callback>(dlsym(m_jackLib, "jack_set_process_callback"));
        auto jact = reinterpret_cast<fn_jack_activate>(dlsym(m_jackLib, "jack_activate"));
        auto jconn = reinterpret_cast<fn_jack_connect>(dlsym(m_jackLib, "jack_connect"));

        // Pre-resolve ALL RT symbols once before activating the JACK client!
        m_fnJackPortGetBuffer = reinterpret_cast<void* (*)(void*, uint32_t)>(dlsym(m_jackLib, "jack_port_get_buffer"));
        m_fnJackMidiGetEventCount = reinterpret_cast<uint32_t (*)(void*)>(dlsym(m_jackLib, "jack_midi_get_event_count"));
        m_fnJackMidiEventGet = reinterpret_cast<int (*)(void*, void*, uint32_t)>(dlsym(m_jackLib, "jack_midi_event_get"));

        if (jopen && jclose && jreg && jname && jcb && jact && jconn &&
            m_fnJackPortGetBuffer && m_fnJackMidiGetEventCount && m_fnJackMidiEventGet) {
            int status = 0;
            jack_client_t* jc = jopen("Kobaltrak", 1, &status);
            if (jc) {
                jack_port_t* jp = jreg(jc, "midi_in", "8 bit raw midi", 1 /*JackPortIsInput*/, 0);
                if (jp) {
                    m_jackClient = jc;
                    m_jackMidiPort = jp;
                    jcb(jc, &MidiIO::JackProcessCallback, this);
                    if (jact(jc) == 0) {
                        jconn(jc, target->name.c_str(), jname(jp));
                        m_activePort = target->name;
                        m_isJack.store(true, std::memory_order_release);
                        m_open.store(true, std::memory_order_release);
                        m_statusText = "Connected (JACK MIDI): " + target->name;
                        return true;
                    }
                }
                jclose(jc);
                m_jackClient = nullptr;
                m_jackMidiPort = nullptr;
            }
        }
        m_fnJackPortGetBuffer = nullptr;
        m_fnJackMidiGetEventCount = nullptr;
        m_fnJackMidiEventGet = nullptr;
        m_statusText = "Could not connect JACK MIDI port: " + target->name;
        return false;
    }

    // Native ALSA Sequencer / PipeWire MIDI input path
    if (target->clientId < 0 || !m_alsaLib) return false;
    auto seq_open = reinterpret_cast<fn_seq_open>(dlsym(m_alsaLib, "snd_seq_open"));
    auto seq_name = reinterpret_cast<fn_seq_set_client_name>(dlsym(m_alsaLib, "snd_seq_set_client_name"));
    auto seq_port = reinterpret_cast<fn_seq_create_simple_port>(dlsym(m_alsaLib, "snd_seq_create_simple_port"));
    auto seq_conn = reinterpret_cast<fn_seq_connect_from>(dlsym(m_alsaLib, "snd_seq_connect_from"));
    if (!seq_open || !seq_name || !seq_port || !seq_conn) return false;

    snd_seq_t* seq = nullptr;
    if (seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) != 0 || !seq) return false;
    seq_name(seq, "Kobaltrak");
    int lp = seq_port(seq, "MIDI In",
                      SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
                      SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (lp < 0) {
        auto seq_close = reinterpret_cast<fn_seq_close>(dlsym(m_alsaLib, "snd_seq_close"));
        if (seq_close) seq_close(seq);
        return false;
    }

    seq_conn(seq, lp, target->clientId, target->portId);
    m_seqHandle = seq;
    m_localPort = lp;
    m_activePort = target->name;
    m_isJack.store(false, std::memory_order_release);
    m_open.store(true, std::memory_order_release);
    m_stopThread.store(false, std::memory_order_release);
    m_statusText = "Connected (" + target->backend + "): " + target->name;
    m_thread = std::thread(&MidiIO::AlsaThreadLoop, this);
    return true;
}

void MidiIO::Close() {
    m_stopThread.store(true, std::memory_order_release);
    if (m_thread.joinable()) m_thread.join();

    if (m_seqHandle && m_alsaLib) {
        auto seq_close = reinterpret_cast<fn_seq_close>(dlsym(m_alsaLib, "snd_seq_close"));
        if (seq_close) seq_close(static_cast<snd_seq_t*>(m_seqHandle));
        m_seqHandle = nullptr;
    }
    if (m_jackClient && m_jackLib) {
        auto jdeact = reinterpret_cast<fn_jack_deactivate>(dlsym(m_jackLib, "jack_deactivate"));
        auto jclose = reinterpret_cast<fn_jack_client_close>(dlsym(m_jackLib, "jack_client_close"));
        if (jdeact) jdeact(static_cast<jack_client_t*>(m_jackClient));
        if (jclose) jclose(static_cast<jack_client_t*>(m_jackClient));
        m_jackClient = nullptr;
        m_jackMidiPort = nullptr;
    }
    m_fnJackPortGetBuffer = nullptr;
    m_fnJackMidiGetEventCount = nullptr;
    m_fnJackMidiEventGet = nullptr;
    m_localPort = -1;
    m_isJack.store(false, std::memory_order_release);
    m_open.store(false, std::memory_order_release);
}

void MidiIO::AlsaThreadLoop() {
    auto ev_pending = reinterpret_cast<fn_seq_event_input_pending>(dlsym(m_alsaLib, "snd_seq_event_input_pending"));
    auto ev_input = reinterpret_cast<fn_seq_event_input>(dlsym(m_alsaLib, "snd_seq_event_input"));
    if (!ev_pending || !ev_input) return;

    auto* seq = static_cast<snd_seq_t*>(m_seqHandle);
    while (!m_stopThread.load(std::memory_order_acquire)) {
        bool anyPushed = false;
        while (ev_pending(seq, 1) > 0) {
            snd_seq_event_t* ev = nullptr;
            if (ev_input(seq, &ev) >= 0 && ev) {
                MidiEvent me;
                bool push = false;
                if (ev->type == SND_SEQ_EVENT_NOTEON && ev->data.note.velocity > 0) {
                    me = {MidiEvent::NoteOn, ev->data.note.channel, ev->data.note.note, ev->data.note.velocity};
                    push = true;
                } else if (ev->type == SND_SEQ_EVENT_NOTEOFF || (ev->type == SND_SEQ_EVENT_NOTEON && ev->data.note.velocity == 0)) {
                    me = {MidiEvent::NoteOff, ev->data.note.channel, ev->data.note.note, 0};
                    push = true;
                } else if (ev->type == SND_SEQ_EVENT_CONTROLLER) {
                    me = {MidiEvent::ControlChange, ev->data.control.channel,
                          static_cast<uint8_t>(ev->data.control.param & 0x7F),
                          static_cast<uint8_t>(ev->data.control.value & 0x7F)};
                    push = true;
                }
                if (push && PushEventLockFree(me)) {
                    anyPushed = true;
                }
            }
        }
        // Event-driven UI wakeup for sub-millisecond MIDI latency even when main loop is idling
        if (anyPushed && m_wakeupCb) {
            m_wakeupCb();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace kobaltrak
