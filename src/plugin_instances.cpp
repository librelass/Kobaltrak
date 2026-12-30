#include "plugin_instances.h"

#include "common/stdafx.h"
#include "soundlib/Sndfile.h"
#include "soundlib/plugins/PlugInterface.h"
#include "soundlib/plugins/PluginManager.h"

#include <clap/clap.h>
#include "plugin_abi/lv2_abi.h"
#include "plugin_abi/vst3_abi.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace kobaltrak {

using OpenMPT::int32;
using OpenMPT::uint32;

namespace {

// ---------------------------------------------------------------------------
// 1. Utility Helpers: String, Hex, Hashing, Lock-Free SPSC Ring Buffer
// ---------------------------------------------------------------------------

template <typename T, size_t Capacity>
class SpscRing {
public:
    bool Push(const T& item) {
        size_t w = m_write.load(std::memory_order_relaxed);
        size_t next = (w + 1) % Capacity;
        if (next == m_read.load(std::memory_order_acquire)) return false;
        m_buf[w] = item;
        m_write.store(next, std::memory_order_release);
        return true;
    }

    bool Pop(T& out) {
        size_t r = m_read.load(std::memory_order_relaxed);
        if (r == m_write.load(std::memory_order_acquire)) return false;
        out = m_buf[r];
        m_read.store((r + 1) % Capacity, std::memory_order_release);
        return true;
    }

    void Clear() {
        m_read.store(m_write.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    std::array<T, Capacity> m_buf{};
    std::atomic<size_t> m_read{0};
    std::atomic<size_t> m_write{0};
};

struct RawMidiMsg {
    uint8_t data[3] = {0, 0, 0};
    uint8_t size = 0;
};

struct QueuedParamMsg {
    uint32_t paramId = 0;
    uint32_t paramIndex = 0;
    double plainOrNorm = 0.0;
    void* cookie = nullptr;
};

std::string Utf16ToUtf8(const char16_t* s, size_t maxChars = 128) {
    if (!s) return {};
    std::string out;
    for (size_t i = 0; i < maxChars && s[i] != 0; ++i) {
        uint32_t cp = s[i];
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

void Utf8ToUtf16(const std::string& in, char16_t* out, size_t maxChars) {
    if (!out || maxChars == 0) return;
    size_t n = std::min(in.size(), maxChars - 1);
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<unsigned char>(in[i]);
    out[n] = 0;
}

std::string BytesToHex(const char bytes[16]) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out(32, '0');
    for (int i = 0; i < 16; ++i) {
        unsigned char b = static_cast<unsigned char>(bytes[i]);
        out[i * 2]     = kHex[(b >> 4) & 0xF];
        out[i * 2 + 1] = kHex[b & 0xF];
    }
    return out;
}

bool HexToBytes16(const std::string& hex, char out[16]) {
    if (hex.size() != 32) return false;
    auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (int i = 0; i < 16; ++i) {
        int hi = hv(hex[i * 2]);
        int lo = hv(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<char>((hi << 4) | lo);
    }
    return true;
}

void AppendU32LE(std::vector<std::byte>& out, uint32_t v) {
    out.push_back(std::byte(v & 0xFF));
    out.push_back(std::byte((v >> 8) & 0xFF));
    out.push_back(std::byte((v >> 16) & 0xFF));
    out.push_back(std::byte((v >> 24) & 0xFF));
}

bool ReadU32LE(const std::vector<std::byte>& in, size_t& pos, uint32_t& v) {
    if (pos + 4 > in.size()) return false;
    v = static_cast<uint32_t>(std::to_integer<uint8_t>(in[pos]))
      | (static_cast<uint32_t>(std::to_integer<uint8_t>(in[pos + 1])) << 8)
      | (static_cast<uint32_t>(std::to_integer<uint8_t>(in[pos + 2])) << 16)
      | (static_cast<uint32_t>(std::to_integer<uint8_t>(in[pos + 3])) << 24);
    pos += 4;
    return true;
}

std::string FormatFloatClean(double v, const std::string& unit) {
    char buf[64];
    if (std::fabs(v) >= 100.0 || std::fabs(v - std::round(v)) < 1e-4) {
        std::snprintf(buf, sizeof(buf), "%.1f", v);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f", v);
    }
    std::string s(buf);
    if (!unit.empty()) {
        s += " ";
        s += unit;
    }
    return s;
}

// ---------------------------------------------------------------------------
// 2. Dynamic X11 Floating Window Host (dlopen libX11.so.6 — zero DT_NEEDED!)
// ---------------------------------------------------------------------------

class X11PluginWindow {
public:
    ~X11PluginWindow() { Destroy(); }

    static void InitThreadSafety() {
        static bool inited = false;
        if (inited) return;
        inited = true;
        if (!LoadX11()) return;
        if (fn_XInitThreads) fn_XInitThreads();
        if (fn_XSetErrorHandler) fn_XSetErrorHandler(&NonFatalErrorHandler);
    }

    static void EnsureNonFatalErrorHandler() {
        if (!LoadX11()) return;
        if (fn_XSetErrorHandler) fn_XSetErrorHandler(&NonFatalErrorHandler);
    }

    bool Create(const std::string& title, uint32_t width, uint32_t height) {
        Destroy();
        if (!LoadX11()) return false;
        EnsureNonFatalErrorHandler();
        m_display = fn_XOpenDisplay(nullptr);
        if (!m_display) return false;
        int screen = fn_XDefaultScreen(m_display);
        unsigned long root = fn_XRootWindow(m_display, screen);
        unsigned long bg = 0x1e1e2eUL;
        m_width = std::clamp<uint32_t>(width, 200, 2400);
        m_height = std::clamp<uint32_t>(height, 120, 1600);
        m_window = fn_XCreateSimpleWindow(m_display, root, 80, 80, m_width, m_height, 0, bg, bg);
        if (!m_window) {
            fn_XCloseDisplay(m_display);
            m_display = nullptr;
            return false;
        }
        fn_XStoreName(m_display, m_window, title.c_str());
        if (fn_XChangeProperty) {
            unsigned long netWmName = fn_XInternAtom(m_display, "_NET_WM_NAME", 0);
            unsigned long utf8Str = fn_XInternAtom(m_display, "UTF8_STRING", 0);
            if (netWmName && utf8Str) {
                fn_XChangeProperty(m_display, m_window, netWmName, utf8Str, 8, 0 /* PropModeReplace */,
                                   reinterpret_cast<const unsigned char*>(title.c_str()),
                                   static_cast<int>(title.size()));
            }
        }
        m_wmDeleteAtom = fn_XInternAtom(m_display, "WM_DELETE_WINDOW", 0);
        if (m_wmDeleteAtom) {
            fn_XSetWMProtocols(m_display, m_window, &m_wmDeleteAtom, 1);
        }
        // StructureNotifyMask (1<<17)
        fn_XSelectInput(m_display, m_window, (1L << 17));
        fn_XMapWindow(m_display, m_window);
        if (fn_XSync) fn_XSync(m_display, 0);
        else fn_XFlush(m_display);
        m_closeRequested = false;
        m_resized = false;
        return true;
    }

    void Resize(uint32_t w, uint32_t h) {
        if (!m_display || !m_window) return;
        m_width = std::clamp<uint32_t>(w, 160, 2400);
        m_height = std::clamp<uint32_t>(h, 100, 1600);
        fn_XResizeWindow(m_display, m_window, m_width, m_height);
        fn_XFlush(m_display);
    }

    void Sync() {
        if (!m_display) return;
        if (fn_XSync) fn_XSync(m_display, 0);
        else if (fn_XFlush) fn_XFlush(m_display);
    }

    bool ConsumeResized(uint32_t& outW, uint32_t& outH) {
        if (!m_resized) return false;
        m_resized = false;
        outW = m_width;
        outH = m_height;
        return true;
    }

    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

    // Returns true if window was closed by user
    bool PumpEvents() {
        if (!m_display || !m_window) return false;
        alignas(8) unsigned char evBuf[192] = {};
        while (fn_XPending(m_display) > 0) {
            fn_XNextEvent(m_display, evBuf);
            int evType = *reinterpret_cast<const int*>(evBuf);
            // DestroyNotify = 17: only treat destruction of our own host window as a close
            // (XDestroyWindowEvent.window is at byte offset 40 on x86-64 LP64).
            if (evType == 17) {
                unsigned long destroyedWin = *reinterpret_cast<const unsigned long*>(evBuf + 40);
                if (destroyedWin == m_window) {
                    m_window = 0;
                    m_closeRequested = true;
                    break;
                }
            }
            // ConfigureNotify = 22: window resized by WM/user
            // (XConfigureEvent: window @ 40, width @ 56, height @ 60 on x86-64 LP64).
            if (evType == 22) {
                unsigned long cfgWin = *reinterpret_cast<const unsigned long*>(evBuf + 40);
                if (cfgWin == m_window) {
                    int newW = *reinterpret_cast<const int*>(evBuf + 56);
                    int newH = *reinterpret_cast<const int*>(evBuf + 60);
                    if (newW > 0 && newH > 0) {
                        uint32_t uw = static_cast<uint32_t>(newW);
                        uint32_t uh = static_cast<uint32_t>(newH);
                        if (uw != m_width || uh != m_height) {
                            m_width = uw;
                            m_height = uh;
                            m_resized = true;
                        }
                    }
                }
            }
            // ClientMessage = 33; data.l[0] at offset 56 on x86-64 LP64 XClientMessageEvent
            if (evType == 33) {
                unsigned long atom = *reinterpret_cast<const unsigned long*>(evBuf + 56);
                if (atom == m_wmDeleteAtom) {
                    m_closeRequested = true;
                }
            }
        }
        if (m_display && m_window) fn_XFlush(m_display);
        return m_closeRequested;
    }

    void Destroy() {
        if (m_display && m_window) {
            fn_XDestroyWindow(m_display, m_window);
            fn_XFlush(m_display);
        }
        if (m_display) {
            fn_XCloseDisplay(m_display);
        }
        m_display = nullptr;
        m_window = 0;
        m_closeRequested = false;
        m_resized = false;
    }

    bool IsOpen() const { return m_display != nullptr && m_window != 0; }
    unsigned long WindowId() const { return m_window; }

private:
    using XErrorHandlerFn = int (*)(void*, void*);
    using PFN_XInitThreads = int (*)();
    using PFN_XSetErrorHandler = XErrorHandlerFn (*)(XErrorHandlerFn);
    using PFN_XOpenDisplay = void* (*)(const char*);
    using PFN_XCloseDisplay = int (*)(void*);
    using PFN_XDefaultScreen = int (*)(void*);
    using PFN_XRootWindow = unsigned long (*)(void*, int);
    using PFN_XCreateSimpleWindow = unsigned long (*)(void*, unsigned long, int, int, unsigned int, unsigned int, unsigned int, unsigned long, unsigned long);
    using PFN_XDestroyWindow = int (*)(void*, unsigned long);
    using PFN_XMapWindow = int (*)(void*, unsigned long);
    using PFN_XResizeWindow = int (*)(void*, unsigned long, unsigned int, unsigned int);
    using PFN_XStoreName = int (*)(void*, unsigned long, const char*);
    using PFN_XChangeProperty = int (*)(void*, unsigned long, unsigned long, unsigned long, int, int, const unsigned char*, int);
    using PFN_XInternAtom = unsigned long (*)(void*, const char*, int);
    using PFN_XSetWMProtocols = int (*)(void*, unsigned long, unsigned long*, int);
    using PFN_XSelectInput = int (*)(void*, unsigned long, long);
    using PFN_XFlush = int (*)(void*);
    using PFN_XSync = int (*)(void*, int);
    using PFN_XPending = int (*)(void*);
    using PFN_XNextEvent = int (*)(void*, void*);

    static int NonFatalErrorHandler(void*, void*) {
        return 0;
    }

    static bool LoadX11() {
        static bool attempted = false;
        static bool ok = false;
        if (attempted) return ok;
        attempted = true;
        void* h = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h) return false;
        fn_XInitThreads = reinterpret_cast<PFN_XInitThreads>(dlsym(h, "XInitThreads"));
        fn_XSetErrorHandler = reinterpret_cast<PFN_XSetErrorHandler>(dlsym(h, "XSetErrorHandler"));
        fn_XOpenDisplay = reinterpret_cast<PFN_XOpenDisplay>(dlsym(h, "XOpenDisplay"));
        fn_XCloseDisplay = reinterpret_cast<PFN_XCloseDisplay>(dlsym(h, "XCloseDisplay"));
        fn_XDefaultScreen = reinterpret_cast<PFN_XDefaultScreen>(dlsym(h, "XDefaultScreen"));
        fn_XRootWindow = reinterpret_cast<PFN_XRootWindow>(dlsym(h, "XRootWindow"));
        fn_XCreateSimpleWindow = reinterpret_cast<PFN_XCreateSimpleWindow>(dlsym(h, "XCreateSimpleWindow"));
        fn_XDestroyWindow = reinterpret_cast<PFN_XDestroyWindow>(dlsym(h, "XDestroyWindow"));
        fn_XMapWindow = reinterpret_cast<PFN_XMapWindow>(dlsym(h, "XMapWindow"));
        fn_XResizeWindow = reinterpret_cast<PFN_XResizeWindow>(dlsym(h, "XResizeWindow"));
        fn_XStoreName = reinterpret_cast<PFN_XStoreName>(dlsym(h, "XStoreName"));
        fn_XChangeProperty = reinterpret_cast<PFN_XChangeProperty>(dlsym(h, "XChangeProperty"));
        fn_XInternAtom = reinterpret_cast<PFN_XInternAtom>(dlsym(h, "XInternAtom"));
        fn_XSetWMProtocols = reinterpret_cast<PFN_XSetWMProtocols>(dlsym(h, "XSetWMProtocols"));
        fn_XSelectInput = reinterpret_cast<PFN_XSelectInput>(dlsym(h, "XSelectInput"));
        fn_XFlush = reinterpret_cast<PFN_XFlush>(dlsym(h, "XFlush"));
        fn_XSync = reinterpret_cast<PFN_XSync>(dlsym(h, "XSync"));
        fn_XPending = reinterpret_cast<PFN_XPending>(dlsym(h, "XPending"));
        fn_XNextEvent = reinterpret_cast<PFN_XNextEvent>(dlsym(h, "XNextEvent"));
        ok = (fn_XOpenDisplay && fn_XCloseDisplay && fn_XDefaultScreen && fn_XRootWindow &&
              fn_XCreateSimpleWindow && fn_XDestroyWindow && fn_XMapWindow && fn_XResizeWindow &&
              fn_XStoreName && fn_XInternAtom && fn_XSetWMProtocols && fn_XSelectInput &&
              fn_XFlush && fn_XPending && fn_XNextEvent);
        return ok;
    }

    static inline PFN_XInitThreads fn_XInitThreads = nullptr;
    static inline PFN_XSetErrorHandler fn_XSetErrorHandler = nullptr;
    static inline PFN_XOpenDisplay fn_XOpenDisplay = nullptr;
    static inline PFN_XCloseDisplay fn_XCloseDisplay = nullptr;
    static inline PFN_XDefaultScreen fn_XDefaultScreen = nullptr;
    static inline PFN_XRootWindow fn_XRootWindow = nullptr;
    static inline PFN_XCreateSimpleWindow fn_XCreateSimpleWindow = nullptr;
    static inline PFN_XDestroyWindow fn_XDestroyWindow = nullptr;
    static inline PFN_XMapWindow fn_XMapWindow = nullptr;
    static inline PFN_XResizeWindow fn_XResizeWindow = nullptr;
    static inline PFN_XStoreName fn_XStoreName = nullptr;
    static inline PFN_XChangeProperty fn_XChangeProperty = nullptr;
    static inline PFN_XInternAtom fn_XInternAtom = nullptr;
    static inline PFN_XSetWMProtocols fn_XSetWMProtocols = nullptr;
    static inline PFN_XSelectInput fn_XSelectInput = nullptr;
    static inline PFN_XFlush fn_XFlush = nullptr;
    static inline PFN_XSync fn_XSync = nullptr;
    static inline PFN_XPending fn_XPending = nullptr;
    static inline PFN_XNextEvent fn_XNextEvent = nullptr;

    void* m_display = nullptr;
    unsigned long m_window = 0;
    unsigned long m_wmDeleteAtom = 0;
    uint32_t m_width = 640;
    uint32_t m_height = 400;
    bool m_closeRequested = false;
    bool m_resized = false;
};

// ---------------------------------------------------------------------------
// 3. Static OpenMPT VSTPluginLib Factories for Native Formats
// ---------------------------------------------------------------------------

std::mutex& FactoryListMutex() {
    static std::mutex m;
    return m;
}

OpenMPT::VSTPluginLib& GetFormatFactory(PluginInfo::Format fmt) {
    static OpenMPT::VSTPluginLib s_clap(nullptr, true, OpenMPT::mpt::PathString(), OpenMPT::mpt::PathString::FromUTF8("CLAP"));
    static OpenMPT::VSTPluginLib s_lv2(nullptr, true, OpenMPT::mpt::PathString(), OpenMPT::mpt::PathString::FromUTF8("LV2"));
    static OpenMPT::VSTPluginLib s_vst3(nullptr, true, OpenMPT::mpt::PathString(), OpenMPT::mpt::PathString::FromUTF8("VST3"));
    if (fmt == PluginInfo::LV2) return s_lv2;
    if (fmt == PluginInfo::VST3) return s_vst3;
    return s_clap;
}

// ---------------------------------------------------------------------------
// 4. Shared Base Class: KobaltrakMixPlugin (OpenMPT IMidiPlugin + INativeMixPlugin)
// ---------------------------------------------------------------------------

class KobaltrakMixPlugin : public OpenMPT::IMidiPlugin, public INativeMixPlugin {
public:
    KobaltrakMixPlugin(OpenMPT::VSTPluginLib& factory, OpenMPT::CSoundFile& sndFile,
                       OpenMPT::SNDMIXPLUGIN& mixStruct, PluginInfo::Format fmt,
                       std::string id, std::string path, std::string name, std::string vendor,
                       bool isInstrument)
        : OpenMPT::IMidiPlugin(factory, sndFile, mixStruct)
        , m_format(fmt)
        , m_id(std::move(id))
        , m_path(std::move(path))
        , m_name(std::move(name))
        , m_vendor(std::move(vendor))
        , m_isInstrument(isInstrument) {
        m_mixBuffer.Initialize(2, 2);
    }

    ~KobaltrakMixPlugin() override {
        std::lock_guard<std::mutex> lk(FactoryListMutex());
        m_Factory.RemovePluginInstanceFromList(*this);
    }

    PluginInfo::Format NativeFormat() const override { return m_format; }
    std::string PluginId() const override { return m_id; }
    std::string PluginPath() const override { return m_path; }
    std::string PluginName() const override { return m_name; }
    std::string PluginVendor() const override { return m_vendor; }

    int32 GetUID() const override { return static_cast<int32>(HashPluginId(m_id)); }
    int32 GetVersion() const override { return 1; }
    void Idle() override { PumpNativeGui(); }

    bool IsInstrument() const override { return m_isInstrument; }
    bool CanRecieveMidiEvents() override { return true; }
    bool ShouldProcessSilence() override { return true; }
    int GetNumInputChannels() const override { return m_numInChn; }
    int GetNumOutputChannels() const override { return m_numOutChn; }

    bool MidiSend(mpt::const_byte_span midiData) override {
        if (midiData.empty()) return true;
        RawMidiMsg msg;
        msg.size = static_cast<uint8_t>(std::min<size_t>(3, midiData.size()));
        for (uint8_t i = 0; i < msg.size; ++i) {
            msg.data[i] = std::to_integer<uint8_t>(midiData[i]);
        }
        m_midiQueue.Push(msg);
        ResetSilence();
        return true;
    }

    void SendRawMidi(uint8_t status, uint8_t data1, uint8_t data2) override {
        RawMidiMsg msg;
        msg.data[0] = status;
        msg.data[1] = data1;
        msg.data[2] = data2;
        msg.size = ((status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0) ? 2 : 3;
        m_midiQueue.Push(msg);
        ResetSilence();
    }

    void HardAllNotesOff() override {
        for (uint8_t ch = 0; ch < 16; ++ch) {
            SendRawMidi(static_cast<uint8_t>(0xB0 | ch), 123, 0); // All Notes Off
            SendRawMidi(static_cast<uint8_t>(0xB0 | ch), 120, 0); // All Sound Off
        }
    }

    void SaveAllParameters() override {
        if (!m_pMixStruct) return;
        NativeStateEnvelope env;
        env.format = m_format;
        env.path = m_path;
        env.id = m_id;
        env.nativeState = SaveNativeStateBytes();
        m_pMixStruct->pluginData = EncodeNativeStateEnvelope(env);
    }

    void RestoreAllParameters(int32 program) override {
        (void)program;
        if (!m_pMixStruct || m_pMixStruct->pluginData.empty()) return;
        NativeStateEnvelope env;
        if (DecodeNativeStateEnvelope(m_pMixStruct->pluginData, env) && !env.nativeState.empty()) {
            LoadNativeStateBytes(env.nativeState);
        }
    }

    bool ProgramsAreChunks() const override { return true; }

    int32 GetNumPrograms() const override { return 0; }
    int32 GetCurrentProgram() override { return 0; }
    void SetCurrentProgram(int32) override {}
    std::vector<std::string> QueryPrograms() override { return {}; }

protected:
    virtual std::vector<uint8_t> SaveNativeStateBytes() = 0;
    virtual bool LoadNativeStateBytes(const std::vector<uint8_t>& bytes) = 0;

    PluginInfo::Format m_format;
    std::string m_id;
    std::string m_path;
    std::string m_name;
    std::string m_vendor;
    bool m_isInstrument = false;
    int m_numInChn = 2;
    int m_numOutChn = 2;
    SpscRing<RawMidiMsg, 512> m_midiQueue;
    SpscRing<QueuedParamMsg, 256> m_paramQueue;
};

// ---------------------------------------------------------------------------
// 5. Native CLAP Plugin Host Implementation (Refcounted Module Registry)
// ---------------------------------------------------------------------------

struct SharedClapModule {
    std::string key;
    void* dlHandle = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;
    int refCount = 0;
};

std::mutex& ClapModuleMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<std::string, std::unique_ptr<SharedClapModule>>& ClapModuleMap() {
    static std::unordered_map<std::string, std::unique_ptr<SharedClapModule>> map;
    return map;
}

SharedClapModule* AcquireClapModule(const std::string& path, std::string& outError) {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(path, ec);
    std::string key = (!ec && !canon.empty()) ? canon.string() : path;

    std::lock_guard<std::mutex> lk(ClapModuleMutex());
    auto& map = ClapModuleMap();
    auto it = map.find(key);
    if (it != map.end()) {
        ++it->second->refCount;
        return it->second.get();
    }

    void* handle = dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        outError = std::string("dlopen failed for CLAP: ") + (dlerror() ? dlerror() : path);
        return nullptr;
    }
    auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
    if (!entry || !entry->init || !entry->get_factory) {
        dlclose(handle);
        outError = "Invalid CLAP entry symbol in " + path;
        return nullptr;
    }
    if (!entry->init(path.c_str())) {
        dlclose(handle);
        outError = "clap_entry.init() failed for " + path;
        return nullptr;
    }
    auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory || !factory->get_plugin_count || !factory->get_plugin_descriptor || !factory->create_plugin) {
        if (entry->deinit) entry->deinit();
        dlclose(handle);
        outError = "CLAP plugin factory missing in " + path;
        return nullptr;
    }

    auto mod = std::make_unique<SharedClapModule>();
    mod->key = key;
    mod->dlHandle = handle;
    mod->entry = entry;
    mod->factory = factory;
    mod->refCount = 1;
    SharedClapModule* raw = mod.get();
    map.emplace(key, std::move(mod));
    return raw;
}

void ReleaseClapModule(SharedClapModule* mod) {
    if (!mod) return;
    std::lock_guard<std::mutex> lk(ClapModuleMutex());
    auto& map = ClapModuleMap();
    auto it = map.find(mod->key);
    if (it == map.end()) return;
    if (--it->second->refCount <= 0) {
        if (it->second->entry && it->second->entry->deinit) it->second->entry->deinit();
        if (it->second->dlHandle) dlclose(it->second->dlHandle);
        map.erase(it);
    }
}

class ClapMixPlugin final : public KobaltrakMixPlugin {
public:
    static ClapMixPlugin* Create(const PluginInfo& info, OpenMPT::SNDMIXPLUGIN& mixPlugin,
                                 OpenMPT::CSoundFile& sndFile, std::string& outError) {
        SharedClapModule* mod = AcquireClapModule(info.path, outError);
        if (!mod) return nullptr;
        const clap_plugin_factory_t* factory = mod->factory;

        uint32_t cnt = factory->get_plugin_count(factory);
        const clap_plugin_descriptor_t* chosen = nullptr;
        for (uint32_t i = 0; i < cnt; ++i) {
            const clap_plugin_descriptor_t* d = factory->get_plugin_descriptor(factory, i);
            if (!d || !d->id) continue;
            if (info.id.empty() || info.id == d->id) {
                chosen = d;
                break;
            }
        }
        if (!chosen && cnt > 0) chosen = factory->get_plugin_descriptor(factory, 0);
        if (!chosen || !chosen->id) {
            ReleaseClapModule(mod);
            outError = "No matching CLAP plugin descriptor found in " + info.path;
            return nullptr;
        }

        bool isInst = info.isInstrument;
        if (chosen->features) {
            for (const char* const* f = chosen->features; *f; ++f) {
                if (std::string(*f) == CLAP_PLUGIN_FEATURE_INSTRUMENT) isInst = true;
            }
        }
        std::string pname = (chosen->name && chosen->name[0]) ? chosen->name : info.name;
        std::string pvendor = (chosen->vendor && chosen->vendor[0]) ? chosen->vendor : info.vendor;

        auto* inst = new ClapMixPlugin(
            GetFormatFactory(PluginInfo::CLAP), sndFile, mixPlugin,
            mod, chosen->id, info.path, pname, pvendor, isInst
        );
        if (!inst->InitClap(factory, outError)) {
            delete inst;
            return nullptr;
        }
        return inst;
    }

    ~ClapMixPlugin() override {
        CloseNativeGui();
        Suspend();
        if (m_plugin) {
            if (m_plugin->destroy) m_plugin->destroy(m_plugin);
            m_plugin = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(m_eventLoopMutex);
            m_registeredFds.clear();
            m_registeredTimers.clear();
        }
        ReleaseClapModule(m_module);
        m_module = nullptr;
    }

    uint32 GetLatency() const override {
        if (m_extLatency && m_extLatency->get && m_plugin) {
            return m_extLatency->get(m_plugin);
        }
        return 0;
    }

    OpenMPT::PlugParamIndex GetNumParameters() const override {
        return static_cast<OpenMPT::PlugParamIndex>(m_paramMeta.size());
    }

    OpenMPT::PlugParamValue GetParameter(OpenMPT::PlugParamIndex nIndex) override {
        if (nIndex >= m_paramMeta.size()) return 0.0f;
        const auto& pm = m_paramMeta[nIndex];
        double val = pm.defaultVal;
        if (m_extParams && m_extParams->get_value && m_plugin) {
            double got = val;
            if (m_extParams->get_value(m_plugin, pm.id, &got) && std::isfinite(got)) val = got;
        }
        double range = pm.maxVal - pm.minVal;
        if (range <= 1e-12) return 0.0f;
        return static_cast<float>(std::clamp((val - pm.minVal) / range, 0.0, 1.0));
    }

    void SetParameter(OpenMPT::PlugParamIndex paramIndex, OpenMPT::PlugParamValue paramValue,
                      OpenMPT::PlayState* = nullptr, OpenMPT::CHANNELINDEX = OpenMPT::CHANNELINDEX_INVALID) override {
        SetNormalizedParameter(paramIndex, paramValue);
    }

    std::vector<PluginParamSnapshot> QueryParameters() override {
        std::lock_guard<std::mutex> lk(m_metaMutex);
        std::vector<PluginParamSnapshot> out;
        out.reserve(m_paramMeta.size());
        for (uint32_t i = 0; i < m_paramMeta.size(); ++i) {
            const auto& pm = m_paramMeta[i];
            PluginParamSnapshot ps;
            ps.index = i;
            ps.id = pm.id;
            ps.name = pm.name;
            ps.minPlain = pm.minVal;
            ps.maxPlain = pm.maxVal;
            ps.isStepped = pm.isStepped;
            ps.isToggle = pm.isStepped && std::fabs((pm.maxVal - pm.minVal) - 1.0) < 1e-4;
            ps.stepCount = pm.isStepped ? static_cast<int>(std::round(pm.maxVal - pm.minVal)) : 0;
            ps.isReadOnly = pm.isReadOnly;

            double cur = pm.cachedPlain;
            bool isPending = (i < m_paramPendingCount.load(std::memory_order_acquire) &&
                              m_paramPendingFlush && m_paramPendingFlush[i].load(std::memory_order_acquire));
            if (!isPending && m_extParams && m_extParams->get_value && m_plugin) {
                double got = cur;
                if (m_extParams->get_value(m_plugin, pm.id, &got) && std::isfinite(got)) cur = got;
            }
            if (!std::isfinite(cur)) cur = pm.defaultVal;
            double range = pm.maxVal - pm.minVal;
            ps.normalizedValue = (range > 1e-12) ? static_cast<float>(std::clamp((cur - pm.minVal) / range, 0.0, 1.0)) : 0.0f;
            ps.defaultNormalized = (range > 1e-12) ? static_cast<float>(std::clamp((pm.defaultVal - pm.minVal) / range, 0.0, 1.0)) : 0.0f;

            char txt[128] = {};
            if (m_extParams && m_extParams->value_to_text && m_plugin &&
                m_extParams->value_to_text(m_plugin, pm.id, cur, txt, sizeof(txt))) {
                ps.displayValue = txt;
            } else {
                ps.displayValue = FormatFloatClean(cur, "");
            }
            out.push_back(std::move(ps));
        }
        return out;
    }

    bool SetNormalizedParameter(uint32_t paramIndex, float normVal) override {
        double plain = 0.0;
        clap_id pid = 0;
        void* cookie = nullptr;
        {
            std::lock_guard<std::mutex> lk(m_metaMutex);
            if (paramIndex >= m_paramMeta.size()) return false;
            auto& pm = m_paramMeta[paramIndex];
            float n = std::clamp(normVal, 0.0f, 1.0f);
            plain = pm.minVal + double(n) * (pm.maxVal - pm.minVal);
            if (pm.isStepped) plain = std::round(plain);
            pm.cachedPlain = plain;
            if (paramIndex < m_paramPendingCount.load(std::memory_order_acquire) && m_paramPendingFlush) {
                m_paramPendingFlush[paramIndex].store(true, std::memory_order_release);
            }
            pid = pm.id;
            cookie = pm.cookie;
        }
        m_paramQueue.Push({pid, paramIndex, plain, cookie});
        // Flush on main thread when song transport isn't actively calling Process(),
        // per CLAP spec (stop_processing if active -> flush) so get_value() and state::save() stay in sync!
        if (!m_isSongPlaying && m_extParams && m_extParams->flush && m_plugin) {
            if (m_processingActive.exchange(false, std::memory_order_acq_rel) && m_plugin->stop_processing) {
                m_plugin->stop_processing(m_plugin);
            }
            FlushQueuedParamsMainThread();
        }
        return true;
    }

    bool ResetParameterToDefault(uint32_t paramIndex) override {
        float defNorm = 0.0f;
        {
            std::lock_guard<std::mutex> lk(m_metaMutex);
            if (paramIndex >= m_paramMeta.size()) return false;
            const auto& pm = m_paramMeta[paramIndex];
            double range = pm.maxVal - pm.minVal;
            defNorm = (range > 1e-12) ? static_cast<float>(std::clamp((pm.defaultVal - pm.minVal) / range, 0.0, 1.0)) : 0.0f;
        }
        return SetNormalizedParameter(paramIndex, defNorm);
    }

    void Resume() override {
        // CLAP spec: activate()/deactivate() run on main thread; start_processing() runs on audio thread in Process()
        if (!m_plugin) return;
        double sr = static_cast<double>(std::max<uint32_t>(8000, m_SndFile.GetSampleRate()));
        if (m_activated && std::fabs(sr - m_sampleRate) > 1.0) {
            Suspend();
        }
        if (!m_activated) {
            m_sampleRate = sr;
            if (!m_plugin->activate || m_plugin->activate(m_plugin, sr, 1, MIXBUFFERSIZE)) {
                m_activated = true;
            }
        }
        m_isResumed = m_activated;
    }

    void Suspend() override {
        if (!m_plugin) return;
        if (m_processingActive.exchange(false, std::memory_order_acq_rel) && m_plugin->stop_processing) {
            m_plugin->stop_processing(m_plugin);
        }
        if (m_activated) {
            if (m_plugin->deactivate) m_plugin->deactivate(m_plugin);
            m_activated = false;
        }
        m_isResumed = false;
    }

    void PositionChanged() override {
        if (m_plugin && m_activated && m_plugin->reset) {
            m_plugin->reset(m_plugin);
        }
    }

    void Process(float* pOutL, float* pOutR, uint32 numFrames) override {
        if (!m_plugin || !m_plugin->process || !m_mixBuffer.Ok() || numFrames == 0) return;
        struct AudioThreadScope {
            bool prev;
            AudioThreadScope() : prev(s_inAudioThread) { s_inAudioThread = true; }
            ~AudioThreadScope() { s_inAudioThread = prev; }
        } audioScope;
        numFrames = std::min<uint32>(numFrames, MIXBUFFERSIZE);
        // Never call activate() from the audio thread (CLAP spec main-thread only)
        if (!m_activated) return;
        if (!m_processingActive.load(std::memory_order_acquire)) {
            if (!m_plugin->start_processing || m_plugin->start_processing(m_plugin)) {
                m_processingActive.store(true, std::memory_order_release);
            } else {
                return;
            }
        }

        // Gather input events (MIDI + Parameter changes) — pre-reserved, zero RT heap allocation
        m_inEventsStorage.clear();
        m_inEventPtrs.clear();

        const size_t pendCnt = m_paramPendingCount.load(std::memory_order_acquire);
        QueuedParamMsg pm;
        while (m_paramQueue.Pop(pm)) {
            if (pm.paramIndex < pendCnt && m_paramPendingFlush) {
                m_paramPendingFlush[pm.paramIndex].store(false, std::memory_order_release);
            }
            if (m_inEventsStorage.size() >= kMaxClapEvents) continue;
            ClapEventUnion u{};
            u.param.header.size = sizeof(clap_event_param_value_t);
            u.param.header.time = 0;
            u.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            u.param.header.type = CLAP_EVENT_PARAM_VALUE;
            u.param.header.flags = 0;
            u.param.param_id = pm.paramId;
            u.param.cookie = pm.cookie;
            u.param.note_id = -1;
            u.param.port_index = -1;
            u.param.channel = -1;
            u.param.key = -1;
            u.param.value = pm.plainOrNorm;
            m_inEventsStorage.push_back(u);
        }

        const bool useClapNotes = m_supportsClapNotes || !m_supportsMidiNotes;
        RawMidiMsg mm;
        while (m_midiQueue.Pop(mm)) {
            if (m_inEventsStorage.size() >= kMaxClapEvents) continue;
            uint8_t st = mm.data[0] & 0xF0;
            int16_t ch = mm.data[0] & 0x0F;
            bool isNoteOn = (st == 0x90 && mm.data[2] > 0);
            bool isNoteOff = (st == 0x80 || (st == 0x90 && mm.data[2] == 0));

            if (useClapNotes && (isNoteOn || isNoteOff)) {
                ClapEventUnion u{};
                u.note.header.size = sizeof(clap_event_note_t);
                u.note.header.time = 0;
                u.note.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                u.note.header.type = isNoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
                u.note.header.flags = 0;
                u.note.note_id = -1;
                u.note.port_index = 0;
                u.note.channel = ch;
                u.note.key = mm.data[1];
                u.note.velocity = double(mm.data[2]) / 127.0;
                m_inEventsStorage.push_back(u);
            } else {
                // Emit raw MIDI for CC/PitchBend/ProgramChange, or for plugins using CLAP_NOTE_DIALECT_MIDI only
                ClapEventUnion um{};
                um.midi.header.size = sizeof(clap_event_midi_t);
                um.midi.header.time = 0;
                um.midi.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                um.midi.header.type = CLAP_EVENT_MIDI;
                um.midi.header.flags = 0;
                um.midi.port_index = 0;
                um.midi.data[0] = mm.data[0];
                um.midi.data[1] = mm.data[1];
                um.midi.data[2] = mm.data[2];
                m_inEventsStorage.push_back(um);
            }
        }

        for (const auto& u : m_inEventsStorage) {
            m_inEventPtrs.push_back(&u.header);
        }

        clap_input_events_t inEvents{};
        inEvents.ctx = &m_inEventPtrs;
        inEvents.size = [](const clap_input_events_t* list) -> uint32_t {
            return static_cast<uint32_t>(static_cast<const std::vector<const clap_event_header_t*>*>(list->ctx)->size());
        };
        inEvents.get = [](const clap_input_events_t* list, uint32_t idx) -> const clap_event_header_t* {
            const auto& v = *static_cast<const std::vector<const clap_event_header_t*>*>(list->ctx);
            return (idx < v.size()) ? v[idx] : nullptr;
        };

        clap_output_events_t outEvents{};
        outEvents.ctx = this;
        outEvents.try_push = [](const clap_output_events_t*, const clap_event_header_t*) -> bool {
            return true;
        };

        float* inPtrs[2] = { m_mixBuffer.GetInputBuffer(0), m_mixBuffer.GetInputBuffer(1) };
        float* outPtrs[2] = { m_mixBuffer.GetOutputBuffer(0), m_mixBuffer.GetOutputBuffer(1) };
        std::memset(outPtrs[0], 0, numFrames * sizeof(float));
        std::memset(outPtrs[1], 0, numFrames * sizeof(float));
        if (!m_scratchIn.empty()) {
            std::memset(m_scratchIn.data(), 0, numFrames * sizeof(float));
        }

        // Bind all declared CLAP input & output ports/channels (sidechain/aux ports get scratch buffers)
        size_t inOff = 0;
        for (size_t p = 0; p < m_inPortChns.size(); ++p) {
            uint32_t chCnt = m_inPortChns[p];
            for (uint32_t c = 0; c < chCnt; ++c) {
                m_inChanPtrs[inOff + c] = (p == m_mainInPort && c < 2) ? inPtrs[c] : m_scratchIn.data();
            }
            m_inClapBufs[p].data32 = (chCnt > 0) ? &m_inChanPtrs[inOff] : nullptr;
            m_inClapBufs[p].data64 = nullptr;
            m_inClapBufs[p].channel_count = chCnt;
            m_inClapBufs[p].latency = 0;
            m_inClapBufs[p].constant_mask = (p == m_mainInPort) ? 0ULL : ~0ULL;
            inOff += chCnt;
        }

        size_t outOff = 0;
        for (size_t p = 0; p < m_outPortChns.size(); ++p) {
            uint32_t chCnt = m_outPortChns[p];
            for (uint32_t c = 0; c < chCnt; ++c) {
                m_outChanPtrs[outOff + c] = (p == m_mainOutPort && c < 2) ? outPtrs[c] : m_scratchOut.data();
            }
            m_outClapBufs[p].data32 = (chCnt > 0) ? &m_outChanPtrs[outOff] : nullptr;
            m_outClapBufs[p].data64 = nullptr;
            m_outClapBufs[p].channel_count = chCnt;
            m_outClapBufs[p].latency = 0;
            m_outClapBufs[p].constant_mask = 0;
            outOff += chCnt;
        }

        clap_event_transport_t transport{};
        transport.header.size = sizeof(clap_event_transport_t);
        transport.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        transport.header.type = CLAP_EVENT_TRANSPORT;
        transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                          (m_isSongPlaying ? CLAP_TRANSPORT_IS_PLAYING : 0);
        transport.tempo = m_SndFile.GetCurrentBPM();
        transport.tsig_num = 4;
        transport.tsig_denom = 4;

        clap_process_t proc{};
        proc.steady_time = m_steadyTime;
        proc.frames_count = numFrames;
        proc.transport = &transport;
        proc.audio_inputs = m_inClapBufs.empty() ? nullptr : m_inClapBufs.data();
        proc.audio_inputs_count = static_cast<uint32_t>(m_inClapBufs.size());
        proc.audio_outputs = m_outClapBufs.empty() ? nullptr : m_outClapBufs.data();
        proc.audio_outputs_count = static_cast<uint32_t>(m_outClapBufs.size());
        proc.in_events = &inEvents;
        proc.out_events = &outEvents;

        m_plugin->process(m_plugin, &proc);
        m_steadyTime += numFrames;

        if (m_numOutChn == 1) {
            std::memcpy(outPtrs[1], outPtrs[0], numFrames * sizeof(float));
        }

        ProcessMixOps(pOutL, pOutR, outPtrs[0], outPtrs[1], numFrames);
    }

    bool HasNativeGui() const override {
        return m_hasGui;
    }

    bool IsNativeGuiOpen() const override { return m_guiCreated && (m_guiFloating || m_x11Win.IsOpen()); }

    bool OpenNativeGui(const std::string& title) override {
        if (!m_hasGui || !m_extGui || !m_plugin || !m_extGui->create) return false;
        if (IsNativeGuiOpen()) return true;
        X11PluginWindow::EnsureNonFatalErrorHandler();

        if (m_guiFloating) {
            if (!m_extGui->create(m_plugin, CLAP_WINDOW_API_X11, true)) return false;
            m_guiCreated = true;
            if (m_extGui->set_scale) m_extGui->set_scale(m_plugin, 1.0);
            if (m_extGui->suggest_title) m_extGui->suggest_title(m_plugin, title.c_str());
            if (m_extGui->show) m_extGui->show(m_plugin);
            PumpClapEventLoop();
            return true;
        }

        if (!m_extGui->set_parent) return false;
        if (!m_extGui->create(m_plugin, CLAP_WINDOW_API_X11, false)) return false;
        m_guiCreated = true;

        // Per CLAP gui.h: set_scale before get_size, then create parent, set_parent, and show
        if (m_extGui->set_scale) {
            m_extGui->set_scale(m_plugin, 1.0);
        }
        uint32_t w = 800, h = 520;
        if (m_extGui->get_size) {
            uint32_t gw = 0, gh = 0;
            if (m_extGui->get_size(m_plugin, &gw, &gh) && gw > 0 && gh > 0) {
                w = gw;
                h = gh;
            }
        }
        if (!m_x11Win.Create(title, w, h)) {
            if (m_extGui->destroy) m_extGui->destroy(m_plugin);
            m_guiCreated = false;
            return false;
        }
        if ((m_x11Win.Width() != w || m_x11Win.Height() != h) &&
            m_extGui->can_resize && m_extGui->can_resize(m_plugin) && m_extGui->set_size) {
            m_extGui->set_size(m_plugin, m_x11Win.Width(), m_x11Win.Height());
        }
        clap_window_t win{};
        win.api = CLAP_WINDOW_API_X11;
        win.x11 = m_x11Win.WindowId();
        if (!m_extGui->set_parent(m_plugin, &win)) {
            m_x11Win.Destroy();
            if (m_extGui->destroy) m_extGui->destroy(m_plugin);
            m_guiCreated = false;
            return false;
        }
        if (m_extGui->show) m_extGui->show(m_plugin);
        m_x11Win.Sync();
        PumpClapEventLoop();
        return true;
    }

    void CloseNativeGui() override {
        if (m_guiCreated && m_extGui && m_plugin) {
            if (m_extGui->hide) m_extGui->hide(m_plugin);
            if (m_extGui->destroy) m_extGui->destroy(m_plugin);
        }
        m_guiCreated = false;
        m_x11Win.Destroy();
    }

    void PumpNativeGui() override {
        PumpClapEventLoop();
        if (m_guiCreated && !m_guiFloating && m_x11Win.IsOpen()) {
            if (m_x11Win.PumpEvents()) {
                CloseNativeGui();
                return;
            }
            uint32_t newW = 0, newH = 0;
            if (m_x11Win.ConsumeResized(newW, newH) && m_extGui && m_plugin &&
                m_extGui->can_resize && m_extGui->can_resize(m_plugin) && m_extGui->set_size) {
                if (m_extGui->adjust_size) {
                    m_extGui->adjust_size(m_plugin, &newW, &newH);
                }
                m_extGui->set_size(m_plugin, newW, newH);
            }
        }
    }

protected:
    std::vector<uint8_t> SaveNativeStateBytes() override {
        std::vector<uint8_t> out;
        if (!m_extState || !m_extState->save || !m_plugin) return out;
        if (!m_isSongPlaying && m_extParams && m_extParams->flush) {
            if (m_processingActive.exchange(false, std::memory_order_acq_rel) && m_plugin->stop_processing) {
                m_plugin->stop_processing(m_plugin);
            }
            FlushQueuedParamsMainThread();
        }
        clap_ostream_t os{};
        os.ctx = &out;
        os.write = [](const clap_ostream_t* s, const void* buf, uint64_t sz) -> int64_t {
            auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
            const auto* b = static_cast<const uint8_t*>(buf);
            v->insert(v->end(), b, b + sz);
            return static_cast<int64_t>(sz);
        };
        m_extState->save(m_plugin, &os);
        return out;
    }

    bool LoadNativeStateBytes(const std::vector<uint8_t>& bytes) override {
        if (!m_extState || !m_extState->load || !m_plugin || bytes.empty()) return false;
        struct MemRead { const std::vector<uint8_t>* data; size_t pos; };
        MemRead mr{&bytes, 0};
        clap_istream_t is{};
        is.ctx = &mr;
        is.read = [](const clap_istream_t* s, void* buf, uint64_t sz) -> int64_t {
            auto* r = static_cast<MemRead*>(s->ctx);
            if (r->pos >= r->data->size()) return 0;
            size_t avail = std::min<size_t>(static_cast<size_t>(sz), r->data->size() - r->pos);
            std::memcpy(buf, r->data->data() + r->pos, avail);
            r->pos += avail;
            return static_cast<int64_t>(avail);
        };
        bool ok = m_extState->load(m_plugin, &is);
        if (ok) RefreshParamMetadata();
        return ok;
    }

private:
    union ClapEventUnion {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
    };

    static constexpr size_t kMaxClapEvents = 1024;

    struct ClapParamMeta {
        clap_id id = 0;
        void* cookie = nullptr;
        std::string name;
        double minVal = 0.0;
        double maxVal = 1.0;
        double defaultVal = 0.0;
        double cachedPlain = 0.0;
        bool isStepped = false;
        bool isReadOnly = false;
    };

    ClapMixPlugin(OpenMPT::VSTPluginLib& factory, OpenMPT::CSoundFile& sndFile,
                  OpenMPT::SNDMIXPLUGIN& mixStruct, SharedClapModule* mod,
                  std::string id, std::string path,
                  std::string name, std::string vendor, bool isInst)
        : KobaltrakMixPlugin(factory, sndFile, mixStruct, PluginInfo::CLAP,
                             std::move(id), std::move(path), std::move(name), std::move(vendor), isInst)
        , m_module(mod)
        , m_mainThreadId(std::this_thread::get_id()) {
        m_inEventsStorage.reserve(kMaxClapEvents);
        m_inEventPtrs.reserve(kMaxClapEvents);
        m_host.clap_version = CLAP_VERSION_INIT;
        m_host.host_data = this;
        m_host.name = "Kobaltrak";
        m_host.vendor = "Kobaltrak Contributors";
        m_host.url = "https://github.com/kobaltrak/kobaltrak";
        m_host.version = "1.32.12.00";
        m_host.get_extension = &ClapMixPlugin::HostGetExtension;
        m_host.request_restart = [](const clap_host_t*) {};
        m_host.request_process = [](const clap_host_t*) {};
        m_host.request_callback = [](const clap_host_t* h) {
            if (h && h->host_data) {
                static_cast<ClapMixPlugin*>(h->host_data)->m_callbackRequested.store(true, std::memory_order_release);
            }
        };
    }

    static const void* HostGetExtension(const clap_host_t*, const char* extId) {
        if (!extId) return nullptr;
        static const clap_host_params_t s_hostParams = {
            [](const clap_host_t* h, clap_param_rescan_flags flags) {
                if (h && h->host_data && flags != 0) {
                    static_cast<ClapMixPlugin*>(h->host_data)->m_rescanRequested.store(true, std::memory_order_release);
                }
            },
            [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
            [](const clap_host_t* h) {
                if (h && h->host_data) {
                    static_cast<ClapMixPlugin*>(h->host_data)->m_flushRequested.store(true, std::memory_order_release);
                }
            }
        };
        static const clap_host_state_t s_hostState = {
            [](const clap_host_t*) {}
        };
        static const clap_host_gui_t s_hostGui = {
            [](const clap_host_t*) {},
            [](const clap_host_t* h, uint32_t w, uint32_t hh) -> bool {
                if (h && h->host_data) {
                    static_cast<ClapMixPlugin*>(h->host_data)->m_x11Win.Resize(w, hh);
                    return true;
                }
                return false;
            },
            [](const clap_host_t*) -> bool { return true; },
            [](const clap_host_t*) -> bool { return true; },
            [](const clap_host_t* h, bool wasDestroyed) {
                if (h && h->host_data) {
                    auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                    if (wasDestroyed) self->m_guiCreated = false;
                    self->CloseNativeGui();
                }
            }
        };
        static const clap_host_posix_fd_support_t s_hostPosixFd = {
            [](const clap_host_t* h, int fd, clap_posix_fd_flags_t flags) -> bool {
                if (!h || !h->host_data || fd < 0) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                std::lock_guard<std::mutex> lk(self->m_eventLoopMutex);
                for (const auto& e : self->m_registeredFds) {
                    if (e.fd == fd) return false;
                }
                self->m_registeredFds.push_back({fd, flags});
                return true;
            },
            [](const clap_host_t* h, int fd, clap_posix_fd_flags_t flags) -> bool {
                if (!h || !h->host_data || fd < 0) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                std::lock_guard<std::mutex> lk(self->m_eventLoopMutex);
                for (auto& e : self->m_registeredFds) {
                    if (e.fd == fd) {
                        e.flags = flags;
                        return true;
                    }
                }
                return false;
            },
            [](const clap_host_t* h, int fd) -> bool {
                if (!h || !h->host_data) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                std::lock_guard<std::mutex> lk(self->m_eventLoopMutex);
                for (auto it = self->m_registeredFds.begin(); it != self->m_registeredFds.end(); ++it) {
                    if (it->fd == fd) {
                        self->m_registeredFds.erase(it);
                        return true;
                    }
                }
                return false;
            }
        };
        static const clap_host_timer_support_t s_hostTimer = {
            [](const clap_host_t* h, uint32_t periodMs, clap_id* timerId) -> bool {
                if (!h || !h->host_data || !timerId) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                std::lock_guard<std::mutex> lk(self->m_eventLoopMutex);
                clap_id id = self->m_nextTimerId++;
                if (id == 0 || id == UINT32_MAX) {
                    id = 1;
                    self->m_nextTimerId = 2;
                }
                uint32_t clampedMs = std::max<uint32_t>(periodMs, 1u);
                self->m_registeredTimers.push_back({
                    id, clampedMs, std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedMs)
                });
                *timerId = id;
                return true;
            },
            [](const clap_host_t* h, clap_id timerId) -> bool {
                if (!h || !h->host_data) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                std::lock_guard<std::mutex> lk(self->m_eventLoopMutex);
                for (auto it = self->m_registeredTimers.begin(); it != self->m_registeredTimers.end(); ++it) {
                    if (it->id == timerId) {
                        self->m_registeredTimers.erase(it);
                        return true;
                    }
                }
                return false;
            }
        };
        static const clap_host_thread_check_t s_hostThreadCheck = {
            [](const clap_host_t* h) -> bool {
                if (!h || !h->host_data) return false;
                auto* self = static_cast<ClapMixPlugin*>(h->host_data);
                return !s_inAudioThread && (std::this_thread::get_id() == self->m_mainThreadId);
            },
            [](const clap_host_t*) -> bool {
                return s_inAudioThread;
            }
        };
        static const clap_host_log_t s_hostLog = {
            [](const clap_host_t*, clap_log_severity, const char*) {}
        };
        static const clap_host_latency_t s_hostLatency = {
            [](const clap_host_t*) {}
        };
        if (std::strcmp(extId, CLAP_EXT_PARAMS) == 0) return &s_hostParams;
        if (std::strcmp(extId, CLAP_EXT_STATE) == 0) return &s_hostState;
        if (std::strcmp(extId, CLAP_EXT_GUI) == 0) return &s_hostGui;
        if (std::strcmp(extId, CLAP_EXT_POSIX_FD_SUPPORT) == 0) return &s_hostPosixFd;
        if (std::strcmp(extId, CLAP_EXT_TIMER_SUPPORT) == 0) return &s_hostTimer;
        if (std::strcmp(extId, CLAP_EXT_THREAD_CHECK) == 0) return &s_hostThreadCheck;
        if (std::strcmp(extId, CLAP_EXT_LOG) == 0) return &s_hostLog;
        if (std::strcmp(extId, CLAP_EXT_LATENCY) == 0) return &s_hostLatency;
        return nullptr;
    }

    bool InitClap(const clap_plugin_factory_t* factory, std::string& outError) {
        m_plugin = factory->create_plugin(factory, &m_host, m_id.c_str());
        if (!m_plugin) {
            outError = "CLAP create_plugin returned null for " + m_id;
            return false;
        }
        if (!m_plugin->init || !m_plugin->init(m_plugin)) {
            outError = "CLAP plugin->init() failed for " + m_id;
            return false;
        }
        if (m_plugin->get_extension) {
            m_extParams  = static_cast<const clap_plugin_params_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_PARAMS));
            m_extState   = static_cast<const clap_plugin_state_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_STATE));
            m_extGui     = static_cast<const clap_plugin_gui_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_GUI));
            m_extLatency = static_cast<const clap_plugin_latency_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_LATENCY));
            m_extAudio   = static_cast<const clap_plugin_audio_ports_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_AUDIO_PORTS));
            m_extPosixFd = static_cast<const clap_plugin_posix_fd_support_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_POSIX_FD_SUPPORT));
            m_extTimer   = static_cast<const clap_plugin_timer_support_t*>(m_plugin->get_extension(m_plugin, CLAP_EXT_TIMER_SUPPORT));
        }

        m_inPortChns.clear();
        m_outPortChns.clear();
        m_mainInPort = 0;
        m_mainOutPort = 0;
        if (m_extAudio && m_extAudio->count && m_extAudio->get) {
            uint32_t inC = std::min<uint32_t>(m_extAudio->count(m_plugin, true), 64u);
            uint32_t outC = std::min<uint32_t>(m_extAudio->count(m_plugin, false), 64u);
            bool foundMainIn = false;
            for (uint32_t p = 0; p < inC; ++p) {
                clap_audio_port_info_t pi{};
                uint32_t ch = 0;
                if (m_extAudio->get(m_plugin, p, true, &pi)) {
                    ch = std::min<uint32_t>(pi.channel_count, 64u);
                    if (!foundMainIn && (pi.flags & CLAP_AUDIO_PORT_IS_MAIN)) {
                        m_mainInPort = p;
                        foundMainIn = true;
                    }
                }
                m_inPortChns.push_back(ch);
            }
            bool foundMainOut = false;
            for (uint32_t p = 0; p < outC; ++p) {
                clap_audio_port_info_t pi{};
                uint32_t ch = 0;
                if (m_extAudio->get(m_plugin, p, false, &pi)) {
                    ch = std::min<uint32_t>(pi.channel_count, 64u);
                    if (!foundMainOut && (pi.flags & CLAP_AUDIO_PORT_IS_MAIN)) {
                        m_mainOutPort = p;
                        foundMainOut = true;
                    }
                }
                m_outPortChns.push_back(ch);
            }
        } else {
            if (!m_isInstrument) m_inPortChns.push_back(2);
            m_outPortChns.push_back(2);
        }

        m_numInChn = (m_mainInPort < m_inPortChns.size())
            ? std::clamp<int>(static_cast<int>(m_inPortChns[m_mainInPort]), 0, 2)
            : 0;
        m_numOutChn = (m_mainOutPort < m_outPortChns.size())
            ? std::clamp<int>(static_cast<int>(m_outPortChns[m_mainOutPort]), 0, 2)
            : 0;

        size_t totalInCh = 0;
        for (uint32_t c : m_inPortChns) totalInCh += c;
        size_t totalOutCh = 0;
        for (uint32_t c : m_outPortChns) totalOutCh += c;
        m_inClapBufs.resize(m_inPortChns.size());
        m_outClapBufs.resize(m_outPortChns.size());
        m_inChanPtrs.resize(totalInCh, nullptr);
        m_outChanPtrs.resize(totalOutCh, nullptr);
        m_scratchIn.assign(MIXBUFFERSIZE, 0.0f);
        m_scratchOut.assign(MIXBUFFERSIZE, 0.0f);

        if (m_plugin->get_extension) {
            auto* extNotePorts = static_cast<const clap_plugin_note_ports_t*>(
                m_plugin->get_extension(m_plugin, CLAP_EXT_NOTE_PORTS));
            if (extNotePorts && extNotePorts->count && extNotePorts->get) {
                if (extNotePorts->count(m_plugin, true) > 0) {
                    clap_note_port_info_t npi{};
                    if (extNotePorts->get(m_plugin, 0, true, &npi)) {
                        m_supportsClapNotes = (npi.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0;
                        m_supportsMidiNotes = (npi.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0;
                    }
                }
            }
        }
        m_guiFloating = false;
        if (m_extGui && m_extGui->is_api_supported) {
            if (m_extGui->is_api_supported(m_plugin, CLAP_WINDOW_API_X11, false)) {
                m_hasGui = true;
            } else if (m_extGui->is_api_supported(m_plugin, CLAP_WINDOW_API_X11, true)) {
                m_hasGui = true;
                m_guiFloating = true;
            }
        }
        RefreshParamMetadata();
        Resume();
        if (!m_activated) {
            outError = "CLAP plugin->activate() failed for " + m_id;
            return false;
        }
        return true;
    }

    void RefreshParamMetadata() {
        std::lock_guard<std::mutex> lk(m_metaMutex);
        m_paramMeta.clear();
        m_paramPendingCount.store(0, std::memory_order_release);
        if (!m_extParams || !m_extParams->count || !m_extParams->get_info || !m_plugin) return;
        uint32_t cnt = std::min<uint32_t>(m_extParams->count(m_plugin), 8192u);
        m_paramMeta.reserve(cnt);
        for (uint32_t i = 0; i < cnt; ++i) {
            clap_param_info_t pi{};
            if (!m_extParams->get_info(m_plugin, i, &pi)) continue;
            if (pi.flags & CLAP_PARAM_IS_HIDDEN) continue;
            ClapParamMeta pm;
            pm.id = pi.id;
            pm.cookie = pi.cookie;
            pm.name = pi.name[0] ? std::string(pi.name) : ("Param " + std::to_string(i));
            pm.minVal = std::isfinite(pi.min_value) ? pi.min_value : 0.0;
            pm.maxVal = std::isfinite(pi.max_value) ? pi.max_value : 1.0;
            pm.defaultVal = std::isfinite(pi.default_value) ? pi.default_value : pm.minVal;
            pm.cachedPlain = pm.defaultVal;
            if (m_extParams->get_value) {
                double got = pm.cachedPlain;
                if (m_extParams->get_value(m_plugin, pi.id, &got) && std::isfinite(got)) {
                    pm.cachedPlain = got;
                }
            }
            pm.isStepped = (pi.flags & CLAP_PARAM_IS_STEPPED) != 0;
            pm.isReadOnly = (pi.flags & CLAP_PARAM_IS_READONLY) != 0;
            m_paramMeta.push_back(std::move(pm));
        }
        m_paramPendingFlush = std::make_unique<std::atomic<bool>[]>(m_paramMeta.size());
        for (size_t i = 0; i < m_paramMeta.size(); ++i) {
            m_paramPendingFlush[i].store(false, std::memory_order_relaxed);
        }
        m_paramPendingCount.store(m_paramMeta.size(), std::memory_order_release);
    }

    void PumpClapEventLoop() {
        if (!m_plugin) return;

        if (m_callbackRequested.exchange(false, std::memory_order_acq_rel) && m_plugin->on_main_thread) {
            m_plugin->on_main_thread(m_plugin);
        }

        if (m_flushRequested.exchange(false, std::memory_order_acq_rel) && !m_isSongPlaying &&
            !m_processingActive.load(std::memory_order_acquire) && m_extParams && m_extParams->flush) {
            FlushQueuedParamsMainThread(true);
        }

        if (m_rescanRequested.exchange(false, std::memory_order_acq_rel) &&
            m_extParams && m_extParams->get_value) {
            // Refresh cached plain values in-place without reallocating RT-read m_paramPendingFlush
            std::lock_guard<std::mutex> lk(m_metaMutex);
            for (auto& pm : m_paramMeta) {
                double got = pm.cachedPlain;
                if (m_extParams->get_value(m_plugin, pm.id, &got) && std::isfinite(got)) {
                    pm.cachedPlain = got;
                }
            }
        }

        // 1. Poll registered CLAP POSIX FDs (non-blocking) for Linux X11/XCB/pipe GUI event loops
        std::vector<ClapFdEntry> fdSnap;
        {
            std::lock_guard<std::mutex> lk(m_eventLoopMutex);
            fdSnap = m_registeredFds;
        }
        if (!fdSnap.empty()) {
            if (!m_extPosixFd && m_plugin->get_extension) {
                m_extPosixFd = static_cast<const clap_plugin_posix_fd_support_t*>(
                    m_plugin->get_extension(m_plugin, CLAP_EXT_POSIX_FD_SUPPORT));
            }
            if (m_extPosixFd && m_extPosixFd->on_fd) {
                std::vector<pollfd> pfds(fdSnap.size());
                for (size_t i = 0; i < fdSnap.size(); ++i) {
                    pfds[i].fd = fdSnap[i].fd;
                    short ev = 0;
                    if (fdSnap[i].flags & CLAP_POSIX_FD_READ) ev |= POLLIN;
                    if (fdSnap[i].flags & CLAP_POSIX_FD_WRITE) ev |= POLLOUT;
                    pfds[i].events = ev;
                    pfds[i].revents = 0;
                }
                int ready = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 0);
                if (ready > 0) {
                    for (size_t i = 0; i < fdSnap.size(); ++i) {
                        clap_posix_fd_flags_t outFlags = 0;
                        if ((pfds[i].revents & POLLIN) && (fdSnap[i].flags & CLAP_POSIX_FD_READ)) {
                            outFlags |= CLAP_POSIX_FD_READ;
                        }
                        if ((pfds[i].revents & POLLOUT) && (fdSnap[i].flags & CLAP_POSIX_FD_WRITE)) {
                            outFlags |= CLAP_POSIX_FD_WRITE;
                        }
                        if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                            outFlags |= CLAP_POSIX_FD_ERROR;
                        }
                        if (outFlags == 0) continue;

                        bool stillRegistered = false;
                        {
                            std::lock_guard<std::mutex> lk(m_eventLoopMutex);
                            for (const auto& cur : m_registeredFds) {
                                if (cur.fd == fdSnap[i].fd) { stillRegistered = true; break; }
                            }
                        }
                        if (stillRegistered) {
                            m_extPosixFd->on_fd(m_plugin, fdSnap[i].fd, outFlags);
                        }
                        if (pfds[i].revents & POLLNVAL) {
                            std::lock_guard<std::mutex> lk(m_eventLoopMutex);
                            for (auto it = m_registeredFds.begin(); it != m_registeredFds.end(); ++it) {
                                if (it->fd == fdSnap[i].fd) { m_registeredFds.erase(it); break; }
                            }
                        }
                    }
                }
            }
        }

        // 2. Fire elapsed CLAP timers (drives Linux GUI repaints, animations, and UI timers)
        auto now = std::chrono::steady_clock::now();
        std::vector<clap_id> dueTimers;
        {
            std::lock_guard<std::mutex> lk(m_eventLoopMutex);
            for (auto& t : m_registeredTimers) {
                if (now >= t.nextFire) {
                    t.nextFire = now + std::chrono::milliseconds(t.periodMs);
                    dueTimers.push_back(t.id);
                }
            }
        }
        if (!dueTimers.empty()) {
            if (!m_extTimer && m_plugin->get_extension) {
                m_extTimer = static_cast<const clap_plugin_timer_support_t*>(
                    m_plugin->get_extension(m_plugin, CLAP_EXT_TIMER_SUPPORT));
            }
            if (m_extTimer && m_extTimer->on_timer) {
                for (clap_id tid : dueTimers) {
                    bool stillRegistered = false;
                    {
                        std::lock_guard<std::mutex> lk(m_eventLoopMutex);
                        for (const auto& cur : m_registeredTimers) {
                            if (cur.id == tid) { stillRegistered = true; break; }
                        }
                    }
                    if (stillRegistered) {
                        m_extTimer->on_timer(m_plugin, tid);
                    }
                }
            }
        }

        if (m_callbackRequested.exchange(false, std::memory_order_acq_rel) && m_plugin->on_main_thread) {
            m_plugin->on_main_thread(m_plugin);
        }
    }

    void FlushQueuedParamsMainThread(bool allowEmpty = false) {
        std::vector<ClapEventUnion> evs;
        const size_t pendCnt = m_paramPendingCount.load(std::memory_order_acquire);
        QueuedParamMsg pm;
        while (m_paramQueue.Pop(pm)) {
            if (pm.paramIndex < pendCnt && m_paramPendingFlush) {
                m_paramPendingFlush[pm.paramIndex].store(false, std::memory_order_release);
            }
            ClapEventUnion u{};
            u.param.header.size = sizeof(clap_event_param_value_t);
            u.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            u.param.header.type = CLAP_EVENT_PARAM_VALUE;
            u.param.param_id = pm.paramId;
            u.param.cookie = pm.cookie;
            u.param.note_id = -1;
            u.param.port_index = -1;
            u.param.channel = -1;
            u.param.key = -1;
            u.param.value = pm.plainOrNorm;
            evs.push_back(u);
        }
        if (evs.empty() && !allowEmpty) return;
        std::vector<const clap_event_header_t*> ptrs;
        for (const auto& e : evs) ptrs.push_back(&e.header);
        clap_input_events_t in{};
        in.ctx = &ptrs;
        in.size = [](const clap_input_events_t* l) -> uint32_t {
            return static_cast<uint32_t>(static_cast<const std::vector<const clap_event_header_t*>*>(l->ctx)->size());
        };
        in.get = [](const clap_input_events_t* l, uint32_t i) -> const clap_event_header_t* {
            const auto& v = *static_cast<const std::vector<const clap_event_header_t*>*>(l->ctx);
            return (i < v.size()) ? v[i] : nullptr;
        };
        clap_output_events_t out{};
        out.try_push = [](const clap_output_events_t*, const clap_event_header_t*) -> bool { return true; };
        m_extParams->flush(m_plugin, &in, &out);
    }

    struct ClapFdEntry {
        int fd = -1;
        clap_posix_fd_flags_t flags = 0;
    };

    struct ClapTimerEntry {
        clap_id id = 0;
        uint32_t periodMs = 16;
        std::chrono::steady_clock::time_point nextFire;
    };

    static inline thread_local bool s_inAudioThread = false;

    SharedClapModule* m_module = nullptr;
    std::thread::id m_mainThreadId;
    clap_host_t m_host{};
    const clap_plugin_t* m_plugin = nullptr;
    const clap_plugin_params_t* m_extParams = nullptr;
    const clap_plugin_state_t* m_extState = nullptr;
    const clap_plugin_gui_t* m_extGui = nullptr;
    const clap_plugin_latency_t* m_extLatency = nullptr;
    const clap_plugin_audio_ports_t* m_extAudio = nullptr;
    const clap_plugin_posix_fd_support_t* m_extPosixFd = nullptr;
    const clap_plugin_timer_support_t* m_extTimer = nullptr;
    bool m_supportsClapNotes = true;
    bool m_supportsMidiNotes = false;
    bool m_hasGui = false;

    std::mutex m_eventLoopMutex;
    std::vector<ClapFdEntry> m_registeredFds;
    std::vector<ClapTimerEntry> m_registeredTimers;
    clap_id m_nextTimerId = 1;

    std::vector<uint32_t> m_inPortChns;
    std::vector<uint32_t> m_outPortChns;
    uint32_t m_mainInPort = 0;
    uint32_t m_mainOutPort = 0;
    std::vector<clap_audio_buffer_t> m_inClapBufs;
    std::vector<clap_audio_buffer_t> m_outClapBufs;
    std::vector<float*> m_inChanPtrs;
    std::vector<float*> m_outChanPtrs;
    std::vector<float> m_scratchIn;
    std::vector<float> m_scratchOut;

    mutable std::mutex m_metaMutex;
    std::vector<ClapParamMeta> m_paramMeta;
    std::unique_ptr<std::atomic<bool>[]> m_paramPendingFlush;
    std::atomic<size_t> m_paramPendingCount{0};
    std::vector<ClapEventUnion> m_inEventsStorage;
    std::vector<const clap_event_header_t*> m_inEventPtrs;

    bool m_activated = false;
    std::atomic<bool> m_processingActive{false};
    std::atomic<bool> m_callbackRequested{false};
    std::atomic<bool> m_flushRequested{false};
    std::atomic<bool> m_rescanRequested{false};
    double m_sampleRate = 48000.0;
    int64_t m_steadyTime = 0;

    bool m_guiCreated = false;
    bool m_guiFloating = false;
    X11PluginWindow m_x11Win;
};

// ---------------------------------------------------------------------------
// 6. Lightweight Pure-C++ LV2 Turtle (.ttl) Bundle Parser
// ---------------------------------------------------------------------------

std::string AsciiLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct TtlTokenizer {
    std::string src;
    size_t pos = 0;

    void SkipWsAndComments() {
        while (pos < src.size()) {
            char c = src[pos];
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++pos;
            } else if (c == '#') {
                while (pos < src.size() && src[pos] != '\n') ++pos;
            } else {
                break;
            }
        }
    }

    void SkipLiteralSuffix() {
        if (pos < src.size() && src[pos] == '@') {
            while (pos < src.size() && !std::isspace(static_cast<unsigned char>(src[pos])) &&
                   src[pos] != ';' && src[pos] != ',' && src[pos] != '.' && src[pos] != ']' && src[pos] != ')') {
                ++pos;
            }
        } else if (pos + 1 < src.size() && src[pos] == '^' && src[pos + 1] == '^') {
            pos += 2;
            (void)Next();
        }
    }

    std::string Next() {
        SkipWsAndComments();
        if (pos >= src.size()) return {};
        char c = src[pos];
        if (c == '<') {
            size_t start = pos++;
            while (pos < src.size() && src[pos] != '>') ++pos;
            if (pos < src.size()) ++pos;
            return src.substr(start, pos - start);
        }
        if (c == '"' || c == '\'') {
            char q = c;
            bool triple = (pos + 2 < src.size() && src[pos + 1] == q && src[pos + 2] == q);
            if (triple) {
                pos += 3;
                std::string val = "\"";
                while (pos + 2 < src.size() && !(src[pos] == q && src[pos + 1] == q && src[pos + 2] == q)) {
                    if (src[pos] == '\\' && pos + 1 < src.size()) {
                        ++pos;
                        val.push_back(src[pos++]);
                    } else {
                        val.push_back(src[pos++]);
                    }
                }
                if (pos + 2 < src.size()) pos += 3;
                else pos = src.size();
                val.push_back('"');
                SkipLiteralSuffix();
                return val;
            }
            ++pos;
            std::string val = "\"";
            while (pos < src.size() && src[pos] != q) {
                if (src[pos] == '\\' && pos + 1 < src.size()) {
                    ++pos;
                    val.push_back(src[pos++]);
                } else {
                    val.push_back(src[pos++]);
                }
            }
            if (pos < src.size()) ++pos;
            val.push_back('"');
            SkipLiteralSuffix();
            return val;
        }
        if (c == '[' || c == ']' || c == '(' || c == ')' || c == ';' || c == ',') {
            ++pos;
            return std::string(1, c);
        }
        if (c == '.' && (pos + 1 >= src.size() || std::isspace(static_cast<unsigned char>(src[pos + 1])) ||
                         src[pos + 1] == '#' || src[pos + 1] == ']' || src[pos + 1] == ')')) {
            ++pos;
            return ".";
        }
        size_t start = pos;
        while (pos < src.size()) {
            char ch = src[pos];
            if (std::isspace(static_cast<unsigned char>(ch)) || ch == ';' || ch == ',' ||
                ch == '[' || ch == ']' || ch == '(' || ch == ')' || ch == '#' || ch == '<' || ch == '"' || ch == '\'') {
                break;
            }
            if (ch == '.' && (pos + 1 >= src.size() || std::isspace(static_cast<unsigned char>(src[pos + 1])) ||
                              src[pos + 1] == ';' || src[pos + 1] == ',' || src[pos + 1] == ']' || src[pos + 1] == ')')) {
                break;
            }
            ++pos;
        }
        return src.substr(start, pos - start);
    }
};

std::string Unquote(const std::string& tok) {
    if (tok.size() >= 2 && tok.front() == '"' && tok.back() == '"') return tok.substr(1, tok.size() - 2);
    if (tok.size() >= 2 && tok.front() == '<' && tok.back() == '>') return tok.substr(1, tok.size() - 2);
    return tok;
}

std::string ResolveTtlUri(const std::string& tok,
                          const std::unordered_map<std::string, std::string>& prefixes,
                          const std::string& baseUri) {
    if (tok.empty()) return {};
    if (tok.front() == '<' && tok.back() == '>') {
        std::string inner = tok.substr(1, tok.size() - 2);
        if (inner.find("://") != std::string::npos || inner.rfind("urn:", 0) == 0) {
            return inner;
        }
        if (!baseUri.empty()) {
            if (inner.empty()) return baseUri;
            if (inner[0] == '#') {
                auto hash = baseUri.find('#');
                return (hash != std::string::npos ? baseUri.substr(0, hash) : baseUri) + inner;
            }
            if (inner[0] != '/') {
                auto slash = baseUri.rfind('/');
                if (slash != std::string::npos) return baseUri.substr(0, slash + 1) + inner;
                return baseUri + inner;
            }
        }
        return inner;
    }
    auto col = tok.find(':');
    if (col != std::string::npos) {
        std::string pfx = tok.substr(0, col);
        auto it = prefixes.find(pfx);
        if (it != prefixes.end()) return it->second + tok.substr(col + 1);
    }
    return tok;
}

void SkipBalancedGroup(const std::vector<std::string>& toks, size_t& i,
                       const char* openTok, const char* closeTok) {
    if (i >= toks.size() || toks[i] != openTok) return;
    int depth = 1;
    ++i;
    while (i < toks.size() && depth > 0) {
        if (toks[i] == openTok) ++depth;
        else if (toks[i] == closeTok) --depth;
        ++i;
    }
}

std::string ReadTextFileStr(const fs::path& p) {
    std::ifstream in(p);
    if (!in.is_open()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void MergeLv2Port(std::vector<Lv2PortDesc>& ports, Lv2PortDesc incoming) {
    for (auto& existing : ports) {
        if (existing.index == incoming.index) {
            if (existing.kind == Lv2PortDesc::Unknown && incoming.kind != Lv2PortDesc::Unknown) existing.kind = incoming.kind;
            if (existing.symbol.empty()) existing.symbol = std::move(incoming.symbol);
            if (existing.name.empty()) existing.name = std::move(incoming.name);
            if (existing.unit.empty()) existing.unit = std::move(incoming.unit);
            if (existing.scalePoints.empty() && !incoming.scalePoints.empty()) existing.scalePoints = std::move(incoming.scalePoints);
            if (existing.minVal == 0.0f && existing.maxVal == 1.0f &&
                (incoming.minVal != 0.0f || incoming.maxVal != 1.0f)) {
                existing.minVal = incoming.minVal;
                existing.maxVal = incoming.maxVal;
            }
            if (existing.defaultVal == 0.0f && incoming.defaultVal != 0.0f) {
                existing.defaultVal = incoming.defaultVal;
            }
            existing.isToggle = existing.isToggle || incoming.isToggle;
            existing.isInteger = existing.isInteger || incoming.isInteger;
            existing.isLogarithmic = existing.isLogarithmic || incoming.isLogarithmic;
            existing.isEnumeration = existing.isEnumeration || incoming.isEnumeration;
            return;
        }
    }
    ports.push_back(std::move(incoming));
}

bool ParsePortBlankNode(const std::vector<std::string>& toks, size_t& i,
                        const std::unordered_map<std::string, std::string>& pfx,
                        const std::string& baseUri,
                        Lv2PortDesc& port) {
    // Assumes toks[i] == "["
    ++i;
    bool isInput = false, isOutput = false;
    bool isAudio = false, isControl = false, isAtom = false, isCv = false;
    bool hasIndex = false;
    std::string curPred;
    while (i < toks.size() && toks[i] != "]") {
        const std::string& t = toks[i];
        if (t == ";") { curPred.clear(); ++i; continue; }
        if (t == ",") { ++i; continue; }
        if (curPred.empty()) {
            curPred = (t == "a") ? "rdf:type" : ResolveTtlUri(t, pfx, baseUri);
            ++i;
            continue;
        }
        // Object token
        if (t == "(") {
            SkipBalancedGroup(toks, i, "(", ")");
            continue;
        }
        if (t == "[") {
            // Nested blank node: e.g. lv2:scalePoint [ rdfs:label "..."; rdf:value 1.0 ]
            bool isScale = (curPred.find("scalePoint") != std::string::npos);
            Lv2ScalePoint sp;
            std::string subPred;
            ++i;
            int depth = 1;
            while (i < toks.size() && depth > 0) {
                if (toks[i] == "[") { ++depth; ++i; continue; }
                if (toks[i] == "]") { --depth; ++i; continue; }
                if (toks[i] == "(") { SkipBalancedGroup(toks, i, "(", ")"); continue; }
                if (depth == 1) {
                    if (toks[i] == ";") { subPred.clear(); ++i; continue; }
                    if (toks[i] == ",") { ++i; continue; }
                    if (subPred.empty()) {
                        subPred = ResolveTtlUri(toks[i], pfx, baseUri);
                        ++i;
                        continue;
                    }
                    if (isScale) {
                        if (subPred.find("label") != std::string::npos) sp.label = Unquote(toks[i]);
                        else if (subPred.find("value") != std::string::npos) sp.value = std::strtof(toks[i].c_str(), nullptr);
                    }
                }
                ++i;
            }
            if (isScale && !sp.label.empty()) port.scalePoints.push_back(std::move(sp));
            continue;
        }

        std::string objResolved = ResolveTtlUri(t, pfx, baseUri);
        if (curPred == "rdf:type" || curPred.find("#type") != std::string::npos) {
            if (objResolved.find("InputPort") != std::string::npos) isInput = true;
            else if (objResolved.find("OutputPort") != std::string::npos) isOutput = true;
            else if (objResolved.find("AudioPort") != std::string::npos) isAudio = true;
            else if (objResolved.find("ControlPort") != std::string::npos) isControl = true;
            else if (objResolved.find("AtomPort") != std::string::npos || objResolved.find("EventPort") != std::string::npos) isAtom = true;
            else if (objResolved.find("CVPort") != std::string::npos) isCv = true;
        } else if (curPred.find("#index") != std::string::npos) {
            port.index = static_cast<uint32_t>(std::strtoul(t.c_str(), nullptr, 10));
            hasIndex = true;
        } else if (curPred.find("#symbol") != std::string::npos && curPred.find("units") == std::string::npos) {
            port.symbol = Unquote(t);
        } else if (curPred.find("#name") != std::string::npos) {
            port.name = Unquote(t);
        } else if (curPred.find("#minimum") != std::string::npos) {
            port.minVal = std::strtof(t.c_str(), nullptr);
        } else if (curPred.find("#maximum") != std::string::npos) {
            port.maxVal = std::strtof(t.c_str(), nullptr);
        } else if (curPred.find("#default") != std::string::npos) {
            port.defaultVal = std::strtof(t.c_str(), nullptr);
        } else if (curPred.find("portProperty") != std::string::npos) {
            if (objResolved.find("toggled") != std::string::npos) port.isToggle = true;
            if (objResolved.find("integer") != std::string::npos) port.isInteger = true;
            if (objResolved.find("logarithmic") != std::string::npos) port.isLogarithmic = true;
            if (objResolved.find("enumeration") != std::string::npos) port.isEnumeration = true;
        } else if (curPred.find("units#unit") != std::string::npos) {
            auto hash = objResolved.rfind('#');
            if (hash != std::string::npos) port.unit = objResolved.substr(hash + 1);
        }
        ++i;
    }
    if (i < toks.size() && toks[i] == "]") ++i;

    if (isAudio && isInput) port.kind = Lv2PortDesc::AudioIn;
    else if (isAudio && isOutput) port.kind = Lv2PortDesc::AudioOut;
    else if (isControl && isInput) port.kind = Lv2PortDesc::ControlIn;
    else if (isControl && isOutput) port.kind = Lv2PortDesc::ControlOut;
    else if (isAtom && isInput) port.kind = Lv2PortDesc::AtomIn;
    else if (isAtom && isOutput) port.kind = Lv2PortDesc::AtomOut;
    else if (isCv && isInput) port.kind = Lv2PortDesc::CvIn;
    else if (isCv && isOutput) port.kind = Lv2PortDesc::CvOut;
    return hasIndex;
}

struct Lv2TtlParseState {
    std::map<std::string, Lv2PluginDesc> plugins;
    std::map<std::string, Lv2UiDesc> uis;
    std::map<std::string, std::string> binaries;
    std::map<std::string, std::vector<std::string>> reqFeatures;
    std::map<std::string, std::vector<std::string>> pluginUiRefs;
};

void ParseTtlFile(const fs::path& ttlPath, const std::string& bundleDir,
                  Lv2TtlParseState& state,
                  std::vector<fs::path>& seeAlsoFiles) {
    auto& plugins = state.plugins;
    std::string content = ReadTextFileStr(ttlPath);
    if (content.empty()) return;

    TtlTokenizer tk{content, 0};
    std::vector<std::string> toks;
    while (true) {
        std::string t = tk.Next();
        if (t.empty()) break;
        toks.push_back(std::move(t));
    }

    std::unordered_map<std::string, std::string> pfx;
    std::string baseUri;
    size_t i = 0;
    while (i < toks.size()) {
        std::string low = AsciiLower(toks[i]);
        if ((low == "@prefix" || low == "prefix") && i + 2 < toks.size()) {
            std::string name = toks[i + 1];
            if (!name.empty() && name.back() == ':') name.pop_back();
            pfx[name] = Unquote(toks[i + 2]);
            i += 3;
            if (i < toks.size() && toks[i] == ".") ++i;
            continue;
        }
        if ((low == "@base" || low == "base") && i + 1 < toks.size()) {
            baseUri = Unquote(toks[i + 1]);
            i += 2;
            if (i < toks.size() && toks[i] == ".") ++i;
            continue;
        }
        if (toks[i] == ".") {
            ++i;
            continue;
        }
        // Top-level blank node or list subject: skip its full statement cleanly until '.'
        if (toks[i] == "[" || toks[i] == "(") {
            if (toks[i] == "[") SkipBalancedGroup(toks, i, "[", "]");
            else SkipBalancedGroup(toks, i, "(", ")");
            while (i < toks.size() && toks[i] != ".") {
                if (toks[i] == "[") SkipBalancedGroup(toks, i, "[", "]");
                else if (toks[i] == "(") SkipBalancedGroup(toks, i, "(", ")");
                else ++i;
            }
            if (i < toks.size() && toks[i] == ".") ++i;
            continue;
        }

        // Subject
        std::string subj = ResolveTtlUri(toks[i++], pfx, baseUri);
        std::string curPred;
        while (i < toks.size() && toks[i] != ".") {
            if (toks[i] == ";") { curPred.clear(); ++i; continue; }
            if (toks[i] == ",") { ++i; continue; }
            if (curPred.empty()) {
                curPred = (toks[i] == "a") ? "rdf:type" : ResolveTtlUri(toks[i], pfx, baseUri);
                ++i;
                continue;
            }
            if (toks[i] == "(") {
                SkipBalancedGroup(toks, i, "(", ")");
                continue;
            }
            if (toks[i] == "[") {
                if (curPred.find("#port") != std::string::npos) {
                    Lv2PortDesc port;
                    if (ParsePortBlankNode(toks, i, pfx, baseUri, port)) {
                        auto& pl = plugins[subj];
                        pl.uri = subj;
                        pl.bundleDir = bundleDir;
                        MergeLv2Port(pl.ports, std::move(port));
                    }
                } else {
                    // Check for maintainer [ foaf:name "..." ]
                    bool isMaint = (curPred.find("maintainer") != std::string::npos);
                    int depth = 1;
                    ++i;
                    std::string subPred;
                    while (i < toks.size() && depth > 0) {
                        if (toks[i] == "[") { ++depth; ++i; continue; }
                        if (toks[i] == "]") { --depth; ++i; continue; }
                        if (toks[i] == "(") { SkipBalancedGroup(toks, i, "(", ")"); continue; }
                        if (depth == 1 && isMaint) {
                            if (toks[i] == ";") { subPred.clear(); ++i; continue; }
                            if (subPred.empty()) { subPred = ResolveTtlUri(toks[i], pfx, baseUri); ++i; continue; }
                            if (subPred.find("name") != std::string::npos) {
                                plugins[subj].vendor = Unquote(toks[i]);
                            }
                        }
                        ++i;
                    }
                }
                continue;
            }

            std::string objTok = toks[i++];
            std::string objUri = ResolveTtlUri(objTok, pfx, baseUri);
            if (curPred == "rdf:type" || curPred.find("#type") != std::string::npos) {
                if (objUri.find("Plugin") != std::string::npos && subj.find("://") != std::string::npos) {
                    auto& pl = plugins[subj];
                    pl.uri = subj;
                    pl.bundleDir = bundleDir;
                    if (objUri.find("InstrumentPlugin") != std::string::npos ||
                        objUri.find("GeneratorPlugin") != std::string::npos) {
                        pl.isInstrument = true;
                    }
                } else if ((objUri == lv2_uri::kUiX11 || objUri.find("#X11UI") != std::string::npos) &&
                           subj.find("://") != std::string::npos) {
                    auto& ui = state.uis[subj];
                    ui.uri = subj;
                    ui.isX11 = true;
                }
            } else if (curPred.find("extensions/ui#ui") != std::string::npos ||
                       curPred.ends_with(":ui") || curPred.ends_with("#ui")) {
                if (subj.find("://") != std::string::npos && !objUri.empty()) {
                    auto& refs = state.pluginUiRefs[subj];
                    if (std::find(refs.begin(), refs.end(), objUri) == refs.end()) {
                        refs.push_back(objUri);
                    }
                }
            } else if (curPred.find("lv2core#binary") != std::string::npos ||
                       curPred.find("extensions/ui#binary") != std::string::npos ||
                       curPred.find(":binary") != std::string::npos) {
                std::string rel = Unquote(objTok);
                if (rel.rfind("file://", 0) == 0) rel = rel.substr(7);
                fs::path bin = (!rel.empty() && rel[0] == '/') ? fs::path(rel) : (fs::path(bundleDir) / rel);
                if (subj.find("://") != std::string::npos) {
                    state.binaries[subj] = bin.string();
                }
            } else if (curPred.find("seeAlso") != std::string::npos) {
                std::string rel = Unquote(objTok);
                if (rel.rfind("file://", 0) == 0) rel = rel.substr(7);
                if (rel.find("://") == std::string::npos) {
                    fs::path nextTtl = (!rel.empty() && rel[0] == '/') ? fs::path(rel) : (fs::path(bundleDir) / rel);
                    std::error_code fsEc;
                    if (fs::exists(nextTtl, fsEc)) seeAlsoFiles.push_back(nextTtl);
                }
            } else if (curPred.find("requiredFeature") != std::string::npos) {
                if (subj.find("://") != std::string::npos && !objUri.empty()) {
                    auto& reqs = state.reqFeatures[subj];
                    if (std::find(reqs.begin(), reqs.end(), objUri) == reqs.end()) {
                        reqs.push_back(objUri);
                    }
                }
            } else if (curPred.find("doap") != std::string::npos && curPred.find("name") != std::string::npos) {
                if (subj.find("://") != std::string::npos) {
                    plugins[subj].name = Unquote(objTok);
                }
            } else if (curPred.find("foaf") != std::string::npos && curPred.find("name") != std::string::npos) {
                if (plugins.count(subj) && plugins[subj].vendor.empty()) {
                    plugins[subj].vendor = Unquote(objTok);
                }
            }
        }
        if (i < toks.size() && toks[i] == ".") ++i;
    }
}

// ---------------------------------------------------------------------------
// 7. Native LV2 Plugin Host Implementation
// ---------------------------------------------------------------------------

class Lv2MixPlugin final : public KobaltrakMixPlugin {
public:
    static Lv2MixPlugin* Create(const PluginInfo& info, OpenMPT::SNDMIXPLUGIN& mixPlugin,
                                OpenMPT::CSoundFile& sndFile, std::string& outError) {
        auto descs = ParseLv2Bundle(info.path);
        if (descs.empty()) {
            outError = "No LV2 plugins found in bundle: " + info.path;
            return nullptr;
        }
        const Lv2PluginDesc* chosen = nullptr;
        for (const auto& d : descs) {
            if (info.id.empty() || d.uri == info.id) {
                chosen = &d;
                break;
            }
        }
        if (!chosen) chosen = &descs.front();
        std::error_code fsEc;
        if (chosen->binaryPath.empty() || !fs::exists(chosen->binaryPath, fsEc)) {
            outError = "LV2 binary missing for " + chosen->uri;
            return nullptr;
        }
        if (chosen->ports.empty()) {
            outError = "LV2 metadata contains no usable port definitions for " + chosen->uri;
            return nullptr;
        }
        for (const auto& feat : chosen->requiredFeatures) {
            if (!IsSupportedLv2Feature(feat)) {
                outError = "LV2 plugin requires unsupported host feature: " + feat;
                return nullptr;
            }
        }

        void* handle = dlopen(chosen->binaryPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!handle) {
            outError = std::string("dlopen failed for LV2: ") + (dlerror() ? dlerror() : chosen->binaryPath);
            return nullptr;
        }
        auto fn = reinterpret_cast<LV2_Descriptor_Function>(dlsym(handle, "lv2_descriptor"));
        if (!fn) {
            dlclose(handle);
            outError = "Missing lv2_descriptor symbol in " + chosen->binaryPath;
            return nullptr;
        }

        const LV2_Descriptor* matchedDesc = nullptr;
        for (uint32_t idx = 0; idx < 4096u; ++idx) {
            const LV2_Descriptor* d = fn(idx);
            if (!d) break;
            if (d->URI && chosen->uri == d->URI) {
                matchedDesc = d;
                break;
            }
        }
        if (!matchedDesc || !matchedDesc->instantiate || !matchedDesc->connect_port || !matchedDesc->run) {
            dlclose(handle);
            outError = "LV2 descriptor missing or incomplete in binary: " + chosen->uri;
            return nullptr;
        }

        std::string pname = chosen->name.empty() ? info.name : chosen->name;
        std::string pvendor = chosen->vendor.empty() ? info.vendor : chosen->vendor;
        auto* inst = new Lv2MixPlugin(
            GetFormatFactory(PluginInfo::LV2), sndFile, mixPlugin,
            handle, matchedDesc, *chosen, pname, pvendor
        );
        if (!inst->InitLv2(outError)) {
            delete inst;
            return nullptr;
        }
        return inst;
    }

    ~Lv2MixPlugin() override {
        CloseNativeGui();
        StopWorkerThread();
        Suspend();
        if (m_handle && m_desc && m_desc->cleanup) {
            m_desc->cleanup(m_handle);
            m_handle = nullptr;
        }
        if (m_dlHandle) dlclose(m_dlHandle);
    }

    uint32 GetLatency() const override { return 0; }

    OpenMPT::PlugParamIndex GetNumParameters() const override {
        return static_cast<OpenMPT::PlugParamIndex>(m_controlIndices.size());
    }

    OpenMPT::PlugParamValue GetParameter(OpenMPT::PlugParamIndex nIndex) override {
        if (nIndex >= m_controlIndices.size()) return 0.0f;
        size_t portPos = m_controlIndices[nIndex];
        const auto& pd = m_meta.ports[portPos];
        float v = m_controlValues[nIndex].load(std::memory_order_acquire);
        return PlainToNorm(pd, v);
    }

    void SetParameter(OpenMPT::PlugParamIndex paramIndex, OpenMPT::PlugParamValue paramValue,
                      OpenMPT::PlayState* = nullptr, OpenMPT::CHANNELINDEX = OpenMPT::CHANNELINDEX_INVALID) override {
        SetNormalizedParameter(paramIndex, paramValue);
    }

    std::vector<PluginParamSnapshot> QueryParameters() override {
        std::vector<PluginParamSnapshot> out;
        out.reserve(m_controlIndices.size());
        for (uint32_t i = 0; i < m_controlIndices.size(); ++i) {
            const auto& pd = m_meta.ports[m_controlIndices[i]];
            float cur = m_controlValues[i].load(std::memory_order_acquire);
            if (!std::isfinite(cur)) cur = pd.defaultVal;
            PluginParamSnapshot ps;
            ps.index = i;
            ps.id = pd.index;
            ps.name = pd.name.empty() ? pd.symbol : pd.name;
            ps.unit = pd.unit;
            ps.minPlain = pd.minVal;
            ps.maxPlain = pd.maxVal;
            ps.normalizedValue = PlainToNorm(pd, cur);
            ps.defaultNormalized = PlainToNorm(pd, pd.defaultVal);
            ps.isToggle = pd.isToggle;
            ps.isStepped = pd.isToggle || pd.isInteger || pd.isEnumeration;
            ps.stepCount = ps.isStepped ? static_cast<int>(std::round(pd.maxVal - pd.minVal)) : 0;
            ps.isReadOnly = (pd.kind == Lv2PortDesc::ControlOut);

            // Check scale points for human-readable display
            std::string matchedScale;
            for (const auto& sp : pd.scalePoints) {
                if (std::fabs(sp.value - cur) < 1e-3f) {
                    matchedScale = sp.label;
                    break;
                }
            }
            if (!matchedScale.empty()) ps.displayValue = matchedScale;
            else if (pd.isToggle) ps.displayValue = (cur >= 0.5f) ? "On" : "Off";
            else ps.displayValue = FormatFloatClean(cur, pd.unit);
            out.push_back(std::move(ps));
        }
        return out;
    }

    bool SetNormalizedParameter(uint32_t paramIndex, float normVal) override {
        if (paramIndex >= m_controlIndices.size()) return false;
        const auto& pd = m_meta.ports[m_controlIndices[paramIndex]];
        if (pd.kind == Lv2PortDesc::ControlOut) return false;
        float plain = NormToPlain(pd, std::clamp(normVal, 0.0f, 1.0f));
        m_controlValues[paramIndex].store(plain, std::memory_order_release);
        return true;
    }

    bool ResetParameterToDefault(uint32_t paramIndex) override {
        if (paramIndex >= m_controlIndices.size()) return false;
        const auto& pd = m_meta.ports[m_controlIndices[paramIndex]];
        m_controlValues[paramIndex].store(pd.defaultVal, std::memory_order_release);
        return true;
    }

    void Resume() override {
        if (!m_handle || !m_desc) return;
        double sr = static_cast<double>(std::max<uint32_t>(8000, m_SndFile.GetSampleRate()));
        if (std::fabs(sr - m_sampleRate) > 1.0) {
            // Re-instantiate at new sample rate
            Suspend();
            if (m_desc->cleanup) m_desc->cleanup(m_handle);
            m_handle = nullptr;
            std::string err;
            InstantiateHandle(sr, err);
        }
        if (m_handle && !m_activated) {
            ResetAtomBuffers();
            if (m_desc->activate) m_desc->activate(m_handle);
            m_activated = true;
        }
        m_isResumed = m_activated;
    }

    void Suspend() override {
        if (m_handle && m_desc && m_activated) {
            if (m_desc->deactivate) m_desc->deactivate(m_handle);
        }
        m_activated = false;
        m_isResumed = false;
    }

    void PositionChanged() override {}

    void Process(float* pOutL, float* pOutR, uint32 numFrames) override {
        if (!m_handle || !m_desc || !m_desc->run || !m_mixBuffer.Ok() || numFrames == 0) return;
        numFrames = std::min<uint32>(numFrames, MIXBUFFERSIZE);
        if (!m_activated) Resume();
        if (!m_handle) return;

        // Copy atomic control values into LV2 connected float storage
        for (size_t i = 0; i < m_controlStorage.size(); ++i) {
            if (m_meta.ports[m_controlIndices[i]].kind == Lv2PortDesc::ControlIn) {
                m_controlStorage[i] = m_controlValues[i].load(std::memory_order_acquire);
            }
        }

        // Reset all Atom input/output buffers and inject MIDI + UI->DSP Atom messages
        ResetAtomBuffers();
        if (!m_atomInBufs.empty()) {
            auto& buf = m_atomInBufs[0];
            auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(buf.data());
            size_t writeOff = sizeof(LV2_Atom_Sequence);
            RawMidiMsg mm;
            while (m_midiQueue.Pop(mm)) {
                size_t evSize = sizeof(LV2_Atom_Event) + mm.size;
                size_t padded = (evSize + 7) & ~size_t(7);
                if (writeOff + padded > buf.size()) break;
                auto* ev = reinterpret_cast<LV2_Atom_Event*>(buf.data() + writeOff);
                ev->time.frames = 0;
                ev->body.size = mm.size;
                ev->body.type = m_uridMidiEvent;
                std::memcpy(reinterpret_cast<uint8_t*>(ev) + sizeof(LV2_Atom_Event), mm.data, mm.size);
                writeOff += padded;
                seq->atom.size = static_cast<uint32_t>(writeOff - sizeof(LV2_Atom));
            }
        }

        // Inject any UI->DSP Atom eventTransfer messages into their target AtomIn sequence
        if (!m_atomInBufs.empty()) {
            std::deque<AtomTransferMsg> uiMsgs;
            {
                std::unique_lock<std::mutex> lk(m_uiToDspMutex, std::try_to_lock);
                if (lk.owns_lock() && !m_uiToDspAtoms.empty()) {
                    uiMsgs.swap(m_uiToDspAtoms);
                }
            }
            for (const auto& msg : uiMsgs) {
                if (msg.data.size() < sizeof(LV2_Atom)) continue;
                size_t targetIdx = 0;
                for (size_t k = 0; k < m_atomInPortIndices.size(); ++k) {
                    if (m_atomInPortIndices[k] == msg.portIndex) { targetIdx = k; break; }
                }
                auto& buf = m_atomInBufs[targetIdx];
                auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(buf.data());
                size_t curEnd = sizeof(LV2_Atom) + seq->atom.size;
                curEnd = (curEnd + 7) & ~size_t(7);
                LV2_Atom hdr{};
                std::memcpy(&hdr, msg.data.data(), sizeof(LV2_Atom));
                size_t bodyBytes = std::min<size_t>(hdr.size, msg.data.size() - sizeof(LV2_Atom));
                size_t evSize = sizeof(LV2_Atom_Event) + bodyBytes;
                size_t padded = (evSize + 7) & ~size_t(7);
                if (curEnd + padded > buf.size()) continue;
                auto* ev = reinterpret_cast<LV2_Atom_Event*>(buf.data() + curEnd);
                ev->time.frames = 0;
                ev->body.size = static_cast<uint32_t>(bodyBytes);
                ev->body.type = hdr.type;
                if (bodyBytes > 0) {
                    std::memcpy(reinterpret_cast<uint8_t*>(ev) + sizeof(LV2_Atom_Event),
                                msg.data.data() + sizeof(LV2_Atom), bodyBytes);
                }
                curEnd += padded;
                seq->atom.size = static_cast<uint32_t>(curEnd - sizeof(LV2_Atom));
            }
        }

        // Deliver any completed LV2 worker responses on the audio thread
        if (m_workerIface && m_workerIface->work_response) {
            std::deque<std::vector<uint8_t>> resps;
            {
                std::unique_lock<std::mutex> lk(m_workRespMutex, std::try_to_lock);
                if (lk.owns_lock() && !m_workResponses.empty()) {
                    resps.swap(m_workResponses);
                }
            }
            for (const auto& r : resps) {
                m_workerIface->work_response(m_handle, static_cast<uint32_t>(r.size()), r.data());
            }
        }

        std::memset(m_dummyAudioIn.data(), 0, numFrames * sizeof(float));
        float* outL = m_mixBuffer.GetOutputBuffer(0);
        float* outR = m_mixBuffer.GetOutputBuffer(1);
        std::memset(outL, 0, numFrames * sizeof(float));
        std::memset(outR, 0, numFrames * sizeof(float));

        m_desc->run(m_handle, numFrames);

        if (m_workerIface && m_workerIface->end_run) {
            m_workerIface->end_run(m_handle);
        }

        // Reflect control outputs back to atomics
        for (size_t i = 0; i < m_controlStorage.size(); ++i) {
            if (m_meta.ports[m_controlIndices[i]].kind == Lv2PortDesc::ControlOut) {
                float v = m_controlStorage[i];
                if (std::isfinite(v)) {
                    m_controlValues[i].store(v, std::memory_order_release);
                }
            }
        }

        // Forward DSP->UI Atom output events if native LV2 UI is open
        if (m_uiOpenAtomic.load(std::memory_order_acquire) && !m_atomOutBufs.empty()) {
            std::unique_lock<std::mutex> lk(m_dspToUiMutex, std::try_to_lock);
            if (lk.owns_lock() && m_dspToUiAtoms.size() < 64) {
                for (size_t k = 0; k < m_atomOutBufs.size(); ++k) {
                    const auto& buf = m_atomOutBufs[k];
                    const auto* seq = reinterpret_cast<const LV2_Atom_Sequence*>(buf.data());
                    if (seq->atom.type != m_uridAtomSequence || seq->atom.size <= sizeof(LV2_Atom_Sequence_Body)) {
                        continue;
                    }
                    size_t seqEnd = std::min<size_t>(buf.size(), sizeof(LV2_Atom) + seq->atom.size);
                    size_t off = sizeof(LV2_Atom_Sequence);
                    while (off + sizeof(LV2_Atom_Event) <= seqEnd && m_dspToUiAtoms.size() < 64) {
                        const auto* ev = reinterpret_cast<const LV2_Atom_Event*>(buf.data() + off);
                        size_t atomTotal = sizeof(LV2_Atom) + ev->body.size;
                        if (off + sizeof(LV2_Atom_Event) + ev->body.size > seqEnd) break;
                        if (atomTotal <= 4096) {
                            AtomTransferMsg msg;
                            msg.portIndex = m_atomOutPortIndices[k];
                            msg.data.resize(atomTotal);
                            std::memcpy(msg.data.data(), &ev->body, atomTotal);
                            m_dspToUiAtoms.push_back(std::move(msg));
                        }
                        size_t step = (sizeof(LV2_Atom_Event) + ev->body.size + 7) & ~size_t(7);
                        if (step == 0) break;
                        off += step;
                    }
                }
            }
        }

        if (m_numOutChn == 1) {
            std::memcpy(outR, outL, numFrames * sizeof(float));
        }
        ProcessMixOps(pOutL, pOutR, outL, outR, numFrames);
    }

    bool HasNativeGui() const override { return m_hasUi; }
    bool IsNativeGuiOpen() const override { return m_uiHandle != nullptr && m_x11Win.IsOpen(); }

    bool OpenNativeGui(const std::string& title) override {
        if (!m_hasUi || m_selectedUi.binaryPath.empty() || !m_handle) return false;
        if (IsNativeGuiOpen()) return true;
        X11PluginWindow::EnsureNonFatalErrorHandler();

        void* uiDl = dlopen(m_selectedUi.binaryPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!uiDl) {
            m_hasUi = false;
            return false;
        }
        auto uiFn = reinterpret_cast<LV2UI_Descriptor_Function>(dlsym(uiDl, "lv2ui_descriptor"));
        if (!uiFn) {
            dlclose(uiDl);
            m_hasUi = false;
            return false;
        }
        const LV2UI_Descriptor* matchedUi = nullptr;
        for (uint32_t idx = 0; idx < 4096u; ++idx) {
            const LV2UI_Descriptor* d = uiFn(idx);
            if (!d) break;
            if (d->URI && m_selectedUi.uri == d->URI) {
                matchedUi = d;
                break;
            }
        }
        if (!matchedUi || !matchedUi->instantiate) {
            dlclose(uiDl);
            m_hasUi = false;
            return false;
        }

        if (!m_x11Win.Create(title, 800, 520)) {
            dlclose(uiDl);
            return false;
        }

        m_uiResizeFeatData.handle = this;
        m_uiResizeFeatData.ui_resize = [](LV2UI_Feature_Handle h, int w, int hh) -> int {
            if (h && w > 0 && hh > 0) {
                static_cast<Lv2MixPlugin*>(h)->m_x11Win.Resize(static_cast<uint32_t>(w), static_cast<uint32_t>(hh));
                return 0;
            }
            return 1;
        };
        m_uiPortMapFeatData.handle = this;
        m_uiPortMapFeatData.port_index = [](LV2UI_Feature_Handle h, const char* sym) -> uint32_t {
            if (!h || !sym) return UINT32_MAX;
            auto* self = static_cast<Lv2MixPlugin*>(h);
            for (const auto& p : self->m_meta.ports) {
                if (p.symbol == sym) return p.index;
            }
            return UINT32_MAX;
        };
        m_dataAccessFeatData.data_access = m_desc ? m_desc->extension_data : nullptr;

        m_uiFeatures[0] = {lv2_uri::kUiParent, reinterpret_cast<void*>(static_cast<uintptr_t>(m_x11Win.WindowId()))};
        m_uiFeatures[1] = {lv2_uri::kUiResize, &m_uiResizeFeatData};
        m_uiFeatures[2] = {lv2_uri::kUiPortMap, &m_uiPortMapFeatData};
        m_uiFeatures[3] = {lv2_uri::kUridMap, &m_uridMapFeatData};
        m_uiFeatures[4] = {lv2_uri::kUridUnmap, &m_uridUnmapFeatData};
        m_uiFeatures[5] = {lv2_uri::kOptions, m_options};
        m_uiFeatures[6] = {lv2_uri::kLogLog, &m_logFeatData};
        m_uiFeatures[7] = {lv2_uri::kInstanceAccess, m_handle};
        m_uiFeatures[8] = {lv2_uri::kDataAccess, &m_dataAccessFeatData};
        for (size_t k = 0; k < 9; ++k) m_uiFeaturePtrs[k] = &m_uiFeatures[k];
        m_uiFeaturePtrs[9] = nullptr;

        std::string bpath = m_meta.bundleDir;
        if (!bpath.empty() && bpath.back() != '/') bpath.push_back('/');
        LV2UI_Widget widget = nullptr;
        LV2UI_Handle uiHandle = matchedUi->instantiate(
            matchedUi, m_meta.uri.c_str(), bpath.c_str(),
            &Lv2MixPlugin::Lv2UiWriteCb, this, &widget, m_uiFeaturePtrs
        );
        if (!uiHandle) {
            m_x11Win.Destroy();
            dlclose(uiDl);
            return false;
        }

        m_uiDlHandle = uiDl;
        m_uiDesc = matchedUi;
        m_uiHandle = uiHandle;
        if (m_uiDesc->extension_data) {
            m_uiIdle = static_cast<const LV2UI_Idle_Interface*>(m_uiDesc->extension_data(lv2_uri::kUiIdleInterface));
            m_uiResizeIface = static_cast<const LV2UI_Resize*>(m_uiDesc->extension_data(lv2_uri::kUiResize));
            m_uiShow = static_cast<const LV2UI_Show_Interface*>(m_uiDesc->extension_data(lv2_uri::kUiShowInterface));
        }
        if (m_uiShow && m_uiShow->show) {
            m_uiShow->show(m_uiHandle);
        }

        m_uiLastSentControl.assign(m_controlIndices.size(), 0.0f);
        for (size_t i = 0; i < m_controlIndices.size(); ++i) {
            float cur = m_controlValues[i].load(std::memory_order_acquire);
            m_uiLastSentControl[i] = cur;
            if (m_uiDesc->port_event) {
                m_uiDesc->port_event(m_uiHandle, m_meta.ports[m_controlIndices[i]].index, sizeof(float), 0, &cur);
            }
        }
        m_uiOpenAtomic.store(true, std::memory_order_release);
        m_x11Win.Sync();
        if (m_uiIdle && m_uiIdle->idle) {
            m_uiIdle->idle(m_uiHandle);
        }
        return true;
    }

    void CloseNativeGui() override {
        m_uiOpenAtomic.store(false, std::memory_order_release);
        if (m_uiHandle && m_uiDesc) {
            if (m_uiShow && m_uiShow->hide) m_uiShow->hide(m_uiHandle);
            if (m_uiDesc->cleanup) m_uiDesc->cleanup(m_uiHandle);
        }
        m_uiHandle = nullptr;
        m_uiDesc = nullptr;
        m_uiIdle = nullptr;
        m_uiResizeIface = nullptr;
        m_uiShow = nullptr;
        if (m_uiDlHandle) {
            dlclose(m_uiDlHandle);
            m_uiDlHandle = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(m_dspToUiMutex);
            m_dspToUiAtoms.clear();
        }
        m_x11Win.Destroy();
    }

    void PumpNativeGui() override {
        if (!IsNativeGuiOpen() || !m_uiDesc) return;

        // Sync changed control port values (host/automation/DSP outputs -> UI)
        if (m_uiDesc->port_event) {
            for (size_t i = 0; i < m_controlIndices.size(); ++i) {
                float cur = m_controlValues[i].load(std::memory_order_acquire);
                if (i < m_uiLastSentControl.size() && std::fabs(cur - m_uiLastSentControl[i]) > 1e-6f) {
                    m_uiLastSentControl[i] = cur;
                    m_uiDesc->port_event(m_uiHandle, m_meta.ports[m_controlIndices[i]].index, sizeof(float), 0, &cur);
                }
            }
            // Deliver DSP->UI Atom output events
            std::deque<AtomTransferMsg> toUi;
            {
                std::lock_guard<std::mutex> lk(m_dspToUiMutex);
                toUi.swap(m_dspToUiAtoms);
            }
            for (const auto& msg : toUi) {
                m_uiDesc->port_event(m_uiHandle, msg.portIndex, static_cast<uint32_t>(msg.data.size()),
                                     m_uridAtomEventTransfer, msg.data.data());
            }
        }

        if (m_uiIdle && m_uiIdle->idle) {
            if (m_uiIdle->idle(m_uiHandle) != 0) {
                CloseNativeGui();
                return;
            }
        }
        if (m_x11Win.PumpEvents()) {
            CloseNativeGui();
            return;
        }
        uint32_t newW = 0, newH = 0;
        if (m_x11Win.ConsumeResized(newW, newH) && m_uiResizeIface && m_uiResizeIface->ui_resize) {
            m_uiResizeIface->ui_resize(m_uiHandle, static_cast<int>(newW), static_cast<int>(newH));
        }
    }

protected:
    std::vector<uint8_t> SaveNativeStateBytes() override {
        // Format: uint32 count + [uint32 portIdx, float value]
        std::vector<uint8_t> out;
        uint32_t cnt = static_cast<uint32_t>(m_controlIndices.size());
        auto pushU32 = [&](uint32_t v) {
            for (int b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>((v >> (b * 8)) & 0xFF));
        };
        pushU32(cnt);
        for (size_t i = 0; i < m_controlIndices.size(); ++i) {
            pushU32(m_meta.ports[m_controlIndices[i]].index);
            float f = m_controlValues[i].load(std::memory_order_acquire);
            uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            pushU32(bits);
        }
        return out;
    }

    bool LoadNativeStateBytes(const std::vector<uint8_t>& bytes) override {
        if (bytes.size() < 4) return false;
        auto readU32 = [&](size_t off) -> uint32_t {
            return uint32_t(bytes[off]) | (uint32_t(bytes[off + 1]) << 8) |
                   (uint32_t(bytes[off + 2]) << 16) | (uint32_t(bytes[off + 3]) << 24);
        };
        uint32_t cnt = readU32(0);
        size_t pos = 4;
        for (uint32_t k = 0; k < cnt && pos + 8 <= bytes.size(); ++k) {
            uint32_t pIdx = readU32(pos); pos += 4;
            uint32_t bits = readU32(pos); pos += 4;
            float val = 0.0f;
            std::memcpy(&val, &bits, 4);
            for (size_t i = 0; i < m_controlIndices.size(); ++i) {
                if (m_meta.ports[m_controlIndices[i]].index == pIdx) {
                    const auto& pd = m_meta.ports[m_controlIndices[i]];
                    m_controlValues[i].store(std::clamp(val, pd.minVal, pd.maxVal), std::memory_order_release);
                    break;
                }
            }
        }
        return true;
    }

private:
    static float PlainToNorm(const Lv2PortDesc& pd, float plain) {
        if (pd.maxVal <= pd.minVal + 1e-9f) return 0.0f;
        if (pd.isLogarithmic && pd.minVal > 0.0f && pd.maxVal > pd.minVal) {
            float p = std::clamp(plain, pd.minVal, pd.maxVal);
            return std::clamp(std::log(p / pd.minVal) / std::log(pd.maxVal / pd.minVal), 0.0f, 1.0f);
        }
        return std::clamp((plain - pd.minVal) / (pd.maxVal - pd.minVal), 0.0f, 1.0f);
    }

    static float NormToPlain(const Lv2PortDesc& pd, float norm) {
        float v = pd.minVal;
        if (pd.isLogarithmic && pd.minVal > 0.0f && pd.maxVal > pd.minVal) {
            v = pd.minVal * std::pow(pd.maxVal / pd.minVal, norm);
        } else {
            v = pd.minVal + norm * (pd.maxVal - pd.minVal);
        }
        if (pd.isToggle) v = (norm >= 0.5f) ? 1.0f : 0.0f;
        else if (pd.isInteger || pd.isEnumeration) v = std::round(v);
        return std::clamp(v, pd.minVal, pd.maxVal);
    }

    static int NoOpLv2LogPrintf(LV2_Log_Handle, LV2_URID, const char*, ...) { return 0; }
    static int NoOpLv2LogVprintf(LV2_Log_Handle, LV2_URID, const char*, va_list) { return 0; }

    LV2_URID MapUrid(const char* uri) {
        if (!uri) return 0;
        std::lock_guard<std::mutex> lk(m_uridMutex);
        auto it = m_uriToId.find(uri);
        if (it != m_uriToId.end()) return it->second;
        LV2_URID id = static_cast<LV2_URID>(m_idToUri.size() + 1);
        m_idToUri.push_back(uri);
        m_uriToId[uri] = id;
        return id;
    }

    const char* UnmapUrid(LV2_URID urid) {
        std::lock_guard<std::mutex> lk(m_uridMutex);
        if (urid == 0 || urid > m_idToUri.size()) return nullptr;
        return m_idToUri[urid - 1].c_str();
    }

    void ResetAtomBuffers() {
        for (auto& buf : m_atomInBufs) {
            auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(buf.data());
            seq->atom.type = m_uridAtomSequence;
            seq->atom.size = sizeof(LV2_Atom_Sequence_Body);
            seq->body.unit = 0;
            seq->body.pad = 0;
        }
        for (auto& buf : m_atomOutBufs) {
            auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(buf.data());
            seq->atom.type = m_uridAtomChunk;
            seq->atom.size = static_cast<uint32_t>(buf.size() - sizeof(LV2_Atom));
        }
    }

    Lv2MixPlugin(OpenMPT::VSTPluginLib& factory, OpenMPT::CSoundFile& sndFile,
                 OpenMPT::SNDMIXPLUGIN& mixStruct, void* dlHandle,
                 const LV2_Descriptor* desc, Lv2PluginDesc meta,
                 std::string name, std::string vendor)
        : KobaltrakMixPlugin(factory, sndFile, mixStruct, PluginInfo::LV2,
                             meta.uri, meta.bundleDir, std::move(name), std::move(vendor), meta.isInstrument)
        , m_dlHandle(dlHandle)
        , m_desc(desc)
        , m_meta(std::move(meta))
        , m_dummyAudioIn(MIXBUFFERSIZE, 0.0f)
        , m_dummyAudioOut(MIXBUFFERSIZE, 0.0f)
        , m_dummyPortBuf(std::max<size_t>(MIXBUFFERSIZE * sizeof(float), 8192), 0) {}

    struct AtomTransferMsg {
        uint32_t portIndex = 0;
        std::vector<uint8_t> data;
    };

    static LV2_Worker_Status WorkerRespondCb(LV2_Worker_Respond_Handle h, uint32_t size, const void* data) {
        if (!h || (!data && size > 0) || size > 65536u) return LV2_WORKER_ERR_UNKNOWN;
        auto* self = static_cast<Lv2MixPlugin*>(h);
        std::lock_guard<std::mutex> lk(self->m_workRespMutex);
        if (self->m_workResponses.size() >= 128) return LV2_WORKER_ERR_NO_SPACE;
        std::vector<uint8_t> bytes(size);
        if (size > 0) std::memcpy(bytes.data(), data, size);
        self->m_workResponses.push_back(std::move(bytes));
        return LV2_WORKER_SUCCESS;
    }

    static LV2_Worker_Status WorkerScheduleCb(LV2_Worker_Schedule_Handle h, uint32_t size, const void* data) {
        if (!h || (!data && size > 0) || size > 65536u) return LV2_WORKER_ERR_UNKNOWN;
        auto* self = static_cast<Lv2MixPlugin*>(h);
        if (!self->m_workerIface || !self->m_workerIface->work) return LV2_WORKER_ERR_UNKNOWN;
        {
            std::lock_guard<std::mutex> lk(self->m_workReqMutex);
            if (self->m_workRequests.size() >= 128) return LV2_WORKER_ERR_NO_SPACE;
            std::vector<uint8_t> bytes(size);
            if (size > 0) std::memcpy(bytes.data(), data, size);
            self->m_workRequests.push_back(std::move(bytes));
        }
        self->m_workCv.notify_one();
        return LV2_WORKER_SUCCESS;
    }

    static void Lv2UiWriteCb(LV2UI_Controller ctrl, uint32_t portIndex, uint32_t bufferSize,
                             uint32_t portProtocol, const void* buffer) {
        if (!ctrl || !buffer) return;
        auto* self = static_cast<Lv2MixPlugin*>(ctrl);
        if (portProtocol == 0 && bufferSize == sizeof(float)) {
            float val = 0.0f;
            std::memcpy(&val, buffer, sizeof(float));
            if (!std::isfinite(val)) return;
            for (size_t i = 0; i < self->m_controlIndices.size(); ++i) {
                const auto& pd = self->m_meta.ports[self->m_controlIndices[i]];
                if (pd.index == portIndex && pd.kind == Lv2PortDesc::ControlIn) {
                    float clamped = std::clamp(val, pd.minVal, pd.maxVal);
                    self->m_controlValues[i].store(clamped, std::memory_order_release);
                    if (i < self->m_uiLastSentControl.size()) self->m_uiLastSentControl[i] = clamped;
                    break;
                }
            }
        } else if (portProtocol == self->m_uridAtomEventTransfer &&
                   bufferSize >= sizeof(LV2_Atom) && bufferSize <= 4096) {
            std::lock_guard<std::mutex> lk(self->m_uiToDspMutex);
            if (self->m_uiToDspAtoms.size() < 64) {
                AtomTransferMsg msg;
                msg.portIndex = portIndex;
                msg.data.resize(bufferSize);
                std::memcpy(msg.data.data(), buffer, bufferSize);
                self->m_uiToDspAtoms.push_back(std::move(msg));
            }
        }
    }

    void StartWorkerThreadIfNeeded() {
        if (m_workerThread.joinable() || !m_workerIface || !m_workerIface->work) return;
        m_workerStop.store(false, std::memory_order_release);
        m_workerThread = std::thread([this]() {
            while (true) {
                std::deque<std::vector<uint8_t>> batch;
                {
                    std::unique_lock<std::mutex> lk(m_workReqMutex);
                    m_workCv.wait(lk, [this]() {
                        return m_workerStop.load(std::memory_order_acquire) || !m_workRequests.empty();
                    });
                    if (m_workerStop.load(std::memory_order_acquire) && m_workRequests.empty()) break;
                    batch.swap(m_workRequests);
                }
                for (const auto& req : batch) {
                    if (m_workerStop.load(std::memory_order_acquire)) break;
                    if (m_handle && m_workerIface && m_workerIface->work) {
                        m_workerIface->work(m_handle, &Lv2MixPlugin::WorkerRespondCb, this,
                                            static_cast<uint32_t>(req.size()), req.data());
                    }
                }
            }
        });
    }

    void StopWorkerThread() {
        m_workerStop.store(true, std::memory_order_release);
        m_workCv.notify_all();
        if (m_workerThread.joinable()) {
            m_workerThread.join();
        }
        {
            std::lock_guard<std::mutex> lk(m_workReqMutex);
            m_workRequests.clear();
        }
        {
            std::lock_guard<std::mutex> lk(m_workRespMutex);
            m_workResponses.clear();
        }
    }

    bool InitLv2(std::string& outError) {
        std::sort(m_meta.ports.begin(), m_meta.ports.end(),
                  [](const Lv2PortDesc& a, const Lv2PortDesc& b) { return a.index < b.index; });
        m_meta.ports.erase(
            std::unique(m_meta.ports.begin(), m_meta.ports.end(),
                        [](const Lv2PortDesc& a, const Lv2PortDesc& b) { return a.index == b.index; }),
            m_meta.ports.end()
        );
        if (m_meta.ports.empty()) {
            outError = "LV2 plugin has no valid ports: " + m_meta.uri;
            return false;
        }

        int inAud = 0, outAud = 0;
        m_atomInPortIndices.clear();
        m_atomOutPortIndices.clear();
        for (size_t i = 0; i < m_meta.ports.size(); ++i) {
            const auto& p = m_meta.ports[i];
            if (p.kind == Lv2PortDesc::AudioIn) ++inAud;
            else if (p.kind == Lv2PortDesc::AudioOut) ++outAud;
            else if (p.kind == Lv2PortDesc::ControlIn || p.kind == Lv2PortDesc::ControlOut) {
                m_controlIndices.push_back(i);
            } else if (p.kind == Lv2PortDesc::AtomIn) m_atomInPortIndices.push_back(p.index);
            else if (p.kind == Lv2PortDesc::AtomOut) m_atomOutPortIndices.push_back(p.index);
        }
        m_numInChn = std::clamp(inAud, 0, 2);
        m_numOutChn = std::clamp(outAud, 0, 2);

        m_atomInBufs.assign(m_atomInPortIndices.size(), std::vector<uint8_t>(8192, 0));
        m_atomOutBufs.assign(m_atomOutPortIndices.size(), std::vector<uint8_t>(8192, 0));

        m_controlStorage.resize(m_controlIndices.size(), 0.0f);
        m_controlValues = std::make_unique<std::atomic<float>[]>(m_controlIndices.size());
        for (size_t i = 0; i < m_controlIndices.size(); ++i) {
            float def = m_meta.ports[m_controlIndices[i]].defaultVal;
            if (!std::isfinite(def)) def = 0.0f;
            m_controlStorage[i] = def;
            m_controlValues[i].store(def, std::memory_order_relaxed);
        }

        m_uridMapFeatData.handle = this;
        m_uridMapFeatData.map = [](LV2_URID_Map_Handle h, const char* uri) -> LV2_URID {
            return static_cast<Lv2MixPlugin*>(h)->MapUrid(uri);
        };
        m_uridUnmapFeatData.handle = this;
        m_uridUnmapFeatData.unmap = [](LV2_URID_Unmap_Handle h, LV2_URID id) -> const char* {
            return static_cast<Lv2MixPlugin*>(h)->UnmapUrid(id);
        };
        m_logFeatData.handle = this;
        m_logFeatData.printf = &Lv2MixPlugin::NoOpLv2LogPrintf;
        m_logFeatData.vprintf = &Lv2MixPlugin::NoOpLv2LogVprintf;
        m_workerSchedFeatData.handle = this;
        m_workerSchedFeatData.schedule_work = &Lv2MixPlugin::WorkerScheduleCb;

        m_uridAtomSequence      = MapUrid(lv2_uri::kAtomSequence);
        m_uridAtomChunk         = MapUrid(lv2_uri::kAtomChunk);
        m_uridAtomEventTransfer = MapUrid(lv2_uri::kAtomEventTransfer);
        m_uridMidiEvent         = MapUrid(lv2_uri::kMidiEvent);
        LV2_URID atomInt        = MapUrid(lv2_uri::kAtomInt);

        m_maxBlockLen = MIXBUFFERSIZE;
        m_minBlockLen = 1;
        m_options[0] = {LV2_OPTIONS_INSTANCE, 0, MapUrid(lv2_uri::kBufSizeMax), sizeof(int32_t), atomInt, &m_maxBlockLen};
        m_options[1] = {LV2_OPTIONS_INSTANCE, 0, MapUrid(lv2_uri::kBufSizeNom), sizeof(int32_t), atomInt, &m_maxBlockLen};
        m_options[2] = {LV2_OPTIONS_INSTANCE, 0, MapUrid(lv2_uri::kBufSizeMin), sizeof(int32_t), atomInt, &m_minBlockLen};
        m_options[3] = {LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr};

        m_features[0] = {lv2_uri::kUridMap, &m_uridMapFeatData};
        m_features[1] = {lv2_uri::kUridUnmap, &m_uridUnmapFeatData};
        m_features[2] = {lv2_uri::kOptions, m_options};
        m_features[3] = {lv2_uri::kBufSizeBound, nullptr};
        m_features[4] = {lv2_uri::kLogLog, &m_logFeatData};
        m_features[5] = {lv2_uri::kWorkerSchedule, &m_workerSchedFeatData};
        for (size_t k = 0; k < 6; ++k) m_featurePtrs[k] = &m_features[k];
        m_featurePtrs[6] = nullptr;

        if (m_desc->extension_data) {
            m_workerIface = static_cast<const LV2_Worker_Interface*>(
                m_desc->extension_data(lv2_uri::kWorkerInterface));
        }

        // Select first supported native X11 UI if declared in bundle metadata
        std::error_code fsEc;
        for (const auto& ui : m_meta.uis) {
            if (!ui.isX11 || ui.binaryPath.empty() || !fs::exists(ui.binaryPath, fsEc)) continue;
            bool uiFeatsOk = true;
            for (const auto& f : ui.requiredFeatures) {
                if (!IsSupportedLv2UiFeature(f)) { uiFeatsOk = false; break; }
            }
            if (uiFeatsOk) {
                m_selectedUi = ui;
                m_hasUi = true;
                break;
            }
        }

        double sr = static_cast<double>(std::max<uint32_t>(8000, m_SndFile.GetSampleRate()));
        if (!InstantiateHandle(sr, outError)) return false;
        StartWorkerThreadIfNeeded();
        Resume();
        if (!m_activated) {
            outError = "LV2 activate() failed for " + m_meta.uri;
            return false;
        }
        return true;
    }

    bool InstantiateHandle(double sr, std::string& outError) {
        m_sampleRate = sr;
        std::string bpath = m_meta.bundleDir;
        if (!bpath.empty() && bpath.back() != '/') bpath.push_back('/');
        m_handle = m_desc->instantiate(m_desc, sr, bpath.c_str(), m_featurePtrs);
        if (!m_handle) {
            outError = "LV2 instantiate() returned null for " + m_meta.uri;
            return false;
        }
        ResetAtomBuffers();
        int inIdx = 0, outIdx = 0;
        size_t ctrlCursor = 0;
        size_t atomInCursor = 0, atomOutCursor = 0;
        uint32_t expectedIdx = 0;
        for (const auto& p : m_meta.ports) {
            // Ensure no gap port index is ever left unconnected (prevents NULL deref in run())
            while (expectedIdx < p.index && expectedIdx < 4096u) {
                m_desc->connect_port(m_handle, expectedIdx++, m_dummyPortBuf.data());
            }
            if (p.kind == Lv2PortDesc::AudioIn) {
                float* ptr = (inIdx < 2) ? m_mixBuffer.GetInputBuffer(inIdx) : m_dummyAudioIn.data();
                m_desc->connect_port(m_handle, p.index, ptr);
                ++inIdx;
            } else if (p.kind == Lv2PortDesc::AudioOut) {
                float* ptr = (outIdx < 2) ? m_mixBuffer.GetOutputBuffer(outIdx) : m_dummyAudioOut.data();
                m_desc->connect_port(m_handle, p.index, ptr);
                ++outIdx;
            } else if (p.kind == Lv2PortDesc::ControlIn || p.kind == Lv2PortDesc::ControlOut) {
                m_desc->connect_port(m_handle, p.index, &m_controlStorage[ctrlCursor++]);
            } else if (p.kind == Lv2PortDesc::AtomIn) {
                m_desc->connect_port(m_handle, p.index, m_atomInBufs[atomInCursor++].data());
            } else if (p.kind == Lv2PortDesc::AtomOut) {
                m_desc->connect_port(m_handle, p.index, m_atomOutBufs[atomOutCursor++].data());
            } else if (p.kind == Lv2PortDesc::CvIn) {
                m_desc->connect_port(m_handle, p.index, m_dummyAudioIn.data());
            } else if (p.kind == Lv2PortDesc::CvOut) {
                m_desc->connect_port(m_handle, p.index, m_dummyAudioOut.data());
            } else {
                m_desc->connect_port(m_handle, p.index, m_dummyPortBuf.data());
            }
            expectedIdx = p.index + 1;
        }
        return true;
    }

    void* m_dlHandle = nullptr;
    const LV2_Descriptor* m_desc = nullptr;
    LV2_Handle m_handle = nullptr;
    Lv2PluginDesc m_meta;
    std::vector<size_t> m_controlIndices;
    std::vector<float> m_controlStorage;
    std::unique_ptr<std::atomic<float>[]> m_controlValues;

    std::mutex m_uridMutex;
    std::unordered_map<std::string, LV2_URID> m_uriToId;
    std::deque<std::string> m_idToUri;
    LV2_URID m_uridAtomSequence = 0;
    LV2_URID m_uridAtomChunk = 0;
    LV2_URID m_uridAtomEventTransfer = 0;
    LV2_URID m_uridMidiEvent = 0;

    LV2_URID_Map m_uridMapFeatData{};
    LV2_URID_Unmap m_uridUnmapFeatData{};
    LV2_Log_Log m_logFeatData{};
    LV2_Worker_Schedule m_workerSchedFeatData{};
    const LV2_Worker_Interface* m_workerIface = nullptr;
    int32_t m_maxBlockLen = MIXBUFFERSIZE;
    int32_t m_minBlockLen = 1;
    LV2_Options_Option m_options[4]{};
    LV2_Feature m_features[6]{};
    const LV2_Feature* m_featurePtrs[7]{};

    std::vector<uint32_t> m_atomInPortIndices;
    std::vector<uint32_t> m_atomOutPortIndices;
    std::vector<std::vector<uint8_t>> m_atomInBufs;
    std::vector<std::vector<uint8_t>> m_atomOutBufs;
    std::vector<float> m_dummyAudioIn;
    std::vector<float> m_dummyAudioOut;
    alignas(16) std::vector<uint8_t> m_dummyPortBuf;

    // LV2 Worker background thread & queues
    std::thread m_workerThread;
    std::atomic<bool> m_workerStop{false};
    std::mutex m_workReqMutex;
    std::condition_variable m_workCv;
    std::deque<std::vector<uint8_t>> m_workRequests;
    std::mutex m_workRespMutex;
    std::deque<std::vector<uint8_t>> m_workResponses;

    // LV2 Native X11 UI state + Atom UI<->DSP queues
    bool m_hasUi = false;
    Lv2UiDesc m_selectedUi;
    void* m_uiDlHandle = nullptr;
    const LV2UI_Descriptor* m_uiDesc = nullptr;
    LV2UI_Handle m_uiHandle = nullptr;
    const LV2UI_Idle_Interface* m_uiIdle = nullptr;
    const LV2UI_Resize* m_uiResizeIface = nullptr;
    const LV2UI_Show_Interface* m_uiShow = nullptr;
    LV2UI_Resize m_uiResizeFeatData{};
    LV2UI_Port_Map m_uiPortMapFeatData{};
    LV2_Extension_Data_Feature m_dataAccessFeatData{};
    LV2_Feature m_uiFeatures[9]{};
    const LV2_Feature* m_uiFeaturePtrs[10]{};
    std::vector<float> m_uiLastSentControl;
    std::atomic<bool> m_uiOpenAtomic{false};
    std::mutex m_uiToDspMutex;
    std::deque<AtomTransferMsg> m_uiToDspAtoms;
    std::mutex m_dspToUiMutex;
    std::deque<AtomTransferMsg> m_dspToUiAtoms;
    X11PluginWindow m_x11Win;

    bool m_activated = false;
    double m_sampleRate = 48000.0;
};

// ---------------------------------------------------------------------------
// 8. Native VST3 Plugin Host Implementation (Clean-Room COM ABI)
// ---------------------------------------------------------------------------

class Vst3MemoryStream final : public vst3::IBStream {
public:
    std::vector<uint8_t> data;
    size_t pos = 0;

    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIBStreamIID.bytes)) {
            *obj = static_cast<vst3::IBStream*>(this);
            addRef();
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }

    vst3::TResult read(void* buffer, int32_t numBytes, int32_t* numBytesRead) override {
        if (numBytes < 0 || !buffer) return vst3::kInvalidArgument;
        size_t avail = (pos < data.size()) ? std::min<size_t>(static_cast<size_t>(numBytes), data.size() - pos) : 0;
        if (avail > 0) std::memcpy(buffer, data.data() + pos, avail);
        pos += avail;
        if (numBytesRead) *numBytesRead = static_cast<int32_t>(avail);
        return vst3::kResultOk;
    }

    vst3::TResult write(void* buffer, int32_t numBytes, int32_t* numBytesWritten) override {
        if (numBytes < 0 || !buffer) return vst3::kInvalidArgument;
        size_t need = pos + static_cast<size_t>(numBytes);
        if (need > data.size()) data.resize(need);
        if (numBytes > 0) std::memcpy(data.data() + pos, buffer, static_cast<size_t>(numBytes));
        pos += static_cast<size_t>(numBytes);
        if (numBytesWritten) *numBytesWritten = numBytes;
        return vst3::kResultOk;
    }

    vst3::TResult seek(int64_t offset, int32_t mode, int64_t* result) override {
        int64_t np = 0;
        if (mode == kIBSeekSet) np = offset;
        else if (mode == kIBSeekCur) np = static_cast<int64_t>(pos) + offset;
        else if (mode == kIBSeekEnd) np = static_cast<int64_t>(data.size()) + offset;
        if (np < 0) np = 0;
        pos = static_cast<size_t>(np);
        if (result) *result = static_cast<int64_t>(pos);
        return vst3::kResultOk;
    }

    vst3::TResult tell(int64_t* outPos) override {
        if (outPos) *outPos = static_cast<int64_t>(pos);
        return vst3::kResultOk;
    }
};

class Vst3ParamValueQueue final : public vst3::IParamValueQueue {
public:
    static constexpr int32_t kMaxPoints = 16;
    vst3::ParamID id = 0;
    struct Pt { int32_t offset = 0; vst3::ParamValue val = 0.0; };
    std::array<Pt, kMaxPoints> pts{};
    int32_t count = 0;

    void Reset(vst3::ParamID newId) { id = newId; count = 0; }

    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIParamValueQueueIID.bytes)) {
            *obj = this; return vst3::kResultOk;
        }
        *obj = nullptr; return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }
    vst3::ParamID getParameterId() override { return id; }
    int32_t getPointCount() override { return count; }
    vst3::TResult getPoint(int32_t index, int32_t& sampleOffset, vst3::ParamValue& value) override {
        if (index < 0 || index >= count) return vst3::kInvalidArgument;
        sampleOffset = pts[static_cast<size_t>(index)].offset;
        value = pts[static_cast<size_t>(index)].val;
        return vst3::kResultOk;
    }
    vst3::TResult addPoint(int32_t sampleOffset, vst3::ParamValue value, int32_t& index) override {
        if (count >= kMaxPoints) {
            index = kMaxPoints - 1;
            pts[static_cast<size_t>(index)] = {sampleOffset, value};
            return vst3::kResultOk;
        }
        index = count++;
        pts[static_cast<size_t>(index)] = {sampleOffset, value};
        return vst3::kResultOk;
    }
};

class Vst3ParamChanges final : public vst3::IParameterChanges {
public:
    static constexpr int32_t kMaxQueues = 256;
    std::array<Vst3ParamValueQueue, kMaxQueues> queues{};
    int32_t count = 0;

    void Clear() { count = 0; }

    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIParameterChangesIID.bytes)) {
            *obj = this; return vst3::kResultOk;
        }
        *obj = nullptr; return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }
    int32_t getParameterCount() override { return count; }
    vst3::IParamValueQueue* getParameterData(int32_t index) override {
        if (index < 0 || index >= count) return nullptr;
        return &queues[static_cast<size_t>(index)];
    }
    vst3::IParamValueQueue* addParameterData(const vst3::ParamID& id, int32_t& index) override {
        for (int32_t i = 0; i < count; ++i) {
            if (queues[static_cast<size_t>(i)].id == id) {
                index = i;
                return &queues[static_cast<size_t>(i)];
            }
        }
        if (count >= kMaxQueues) return nullptr;
        index = count++;
        queues[static_cast<size_t>(index)].Reset(id);
        return &queues[static_cast<size_t>(index)];
    }
};

class Vst3EventList final : public vst3::IEventList {
public:
    static constexpr int32_t kMaxEvents = 512;
    std::array<vst3::Event, kMaxEvents> events{};
    int32_t count = 0;

    void Clear() { count = 0; }

    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIEventListIID.bytes)) {
            *obj = this; return vst3::kResultOk;
        }
        *obj = nullptr; return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }
    int32_t getEventCount() override { return count; }
    vst3::TResult getEvent(int32_t index, vst3::Event& e) override {
        if (index < 0 || index >= count) return vst3::kInvalidArgument;
        e = events[static_cast<size_t>(index)];
        return vst3::kResultOk;
    }
    vst3::TResult addEvent(vst3::Event& e) override {
        if (count >= kMaxEvents) return vst3::kInternalError;
        events[static_cast<size_t>(count++)] = e;
        return vst3::kResultOk;
    }
};

class Vst3AttributeList final : public vst3::IAttributeList {
public:
    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIAttributeListIID.bytes)) {
            *obj = static_cast<vst3::IAttributeList*>(this);
            addRef();
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }
    uint32_t addRef() override { return ++m_ref; }
    uint32_t release() override {
        uint32_t r = --m_ref;
        if (r == 0) delete this;
        return r;
    }
    vst3::TResult setInt(AttrID id, int64_t value) override {
        if (!id) return vst3::kInvalidArgument;
        m_ints[id] = value;
        return vst3::kResultOk;
    }
    vst3::TResult getInt(AttrID id, int64_t& value) override {
        if (!id) return vst3::kInvalidArgument;
        auto it = m_ints.find(id);
        if (it == m_ints.end()) return vst3::kResultFalse;
        value = it->second;
        return vst3::kResultOk;
    }
    vst3::TResult setFloat(AttrID id, double value) override {
        if (!id) return vst3::kInvalidArgument;
        m_floats[id] = value;
        return vst3::kResultOk;
    }
    vst3::TResult getFloat(AttrID id, double& value) override {
        if (!id) return vst3::kInvalidArgument;
        auto it = m_floats.find(id);
        if (it == m_floats.end()) return vst3::kResultFalse;
        value = it->second;
        return vst3::kResultOk;
    }
    vst3::TResult setString(AttrID id, const vst3::TChar* str) override {
        if (!id || !str) return vst3::kInvalidArgument;
        std::u16string s;
        for (size_t i = 0; i < 4096 && str[i] != 0; ++i) s.push_back(str[i]);
        m_strings[id] = std::move(s);
        return vst3::kResultOk;
    }
    vst3::TResult getString(AttrID id, vst3::TChar* str, uint32_t sizeInBytes) override {
        if (!id || !str || sizeInBytes < sizeof(vst3::TChar)) return vst3::kInvalidArgument;
        auto it = m_strings.find(id);
        if (it == m_strings.end()) return vst3::kResultFalse;
        size_t maxChars = (sizeInBytes / sizeof(vst3::TChar)) - 1;
        size_t n = std::min(maxChars, it->second.size());
        if (n > 0) std::memcpy(str, it->second.data(), n * sizeof(vst3::TChar));
        str[n] = 0;
        return vst3::kResultOk;
    }
    vst3::TResult setBinary(AttrID id, const void* data, uint32_t sizeInBytes) override {
        if (!id || (!data && sizeInBytes > 0)) return vst3::kInvalidArgument;
        std::vector<uint8_t> b(sizeInBytes);
        if (sizeInBytes > 0) std::memcpy(b.data(), data, sizeInBytes);
        m_bins[id] = std::move(b);
        return vst3::kResultOk;
    }
    vst3::TResult getBinary(AttrID id, const void*& data, uint32_t& sizeInBytes) override {
        if (!id) return vst3::kInvalidArgument;
        auto it = m_bins.find(id);
        if (it == m_bins.end()) return vst3::kResultFalse;
        data = it->second.empty() ? nullptr : it->second.data();
        sizeInBytes = static_cast<uint32_t>(it->second.size());
        return vst3::kResultOk;
    }

private:
    std::atomic<uint32_t> m_ref{1};
    std::unordered_map<std::string, int64_t> m_ints;
    std::unordered_map<std::string, double> m_floats;
    std::unordered_map<std::string, std::u16string> m_strings;
    std::unordered_map<std::string, std::vector<uint8_t>> m_bins;
};

class Vst3Message final : public vst3::IMessage {
public:
    Vst3Message() : m_attrs(new Vst3AttributeList()) {}
    ~Vst3Message() {
        if (m_attrs) m_attrs->release();
    }
    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIMessageIID.bytes)) {
            *obj = static_cast<vst3::IMessage*>(this);
            addRef();
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }
    uint32_t addRef() override { return ++m_ref; }
    uint32_t release() override {
        uint32_t r = --m_ref;
        if (r == 0) delete this;
        return r;
    }
    const char* getMessageID() override { return m_id.c_str(); }
    void setMessageID(const char* id) override { m_id = id ? id : ""; }
    vst3::IAttributeList* getAttributes() override { return m_attrs; }

private:
    std::atomic<uint32_t> m_ref{1};
    std::string m_id;
    Vst3AttributeList* m_attrs = nullptr;
};

class Vst3HostApp final : public vst3::IHostApplication {
public:
    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIHostApplicationIID.bytes)) {
            *obj = static_cast<vst3::IHostApplication*>(this); return vst3::kResultOk;
        }
        *obj = nullptr; return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }
    vst3::TResult getName(vst3::String128 name) override {
        Utf8ToUtf16("Kobaltrak", name, 128);
        return vst3::kResultOk;
    }
    vst3::TResult createInstance(vst3::TUID cid, vst3::TUID _iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        *obj = nullptr;
        if (vst3::EqualIID(cid, vst3::kIMessageIID.bytes) || vst3::EqualIID(_iid, vst3::kIMessageIID.bytes)) {
            *obj = static_cast<vst3::IMessage*>(new Vst3Message());
            return vst3::kResultOk;
        }
        if (vst3::EqualIID(cid, vst3::kIAttributeListIID.bytes) || vst3::EqualIID(_iid, vst3::kIAttributeListIID.bytes)) {
            *obj = static_cast<vst3::IAttributeList*>(new Vst3AttributeList());
            return vst3::kResultOk;
        }
        return vst3::kNotImplemented;
    }
};

struct SharedVst3Module {
    std::string key;
    void* dlHandle = nullptr;
    vst3::ModuleExitFn modExit = nullptr;
    vst3::IPluginFactory* factory = nullptr;
    int refCount = 0;
};

std::mutex& Vst3ModuleMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<std::string, std::unique_ptr<SharedVst3Module>>& Vst3ModuleMap() {
    static std::unordered_map<std::string, std::unique_ptr<SharedVst3Module>> map;
    return map;
}

SharedVst3Module* AcquireVst3Module(const std::string& path, std::string& outError) {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(path, ec);
    std::string key = (!ec && !canon.empty()) ? canon.string() : path;

    std::lock_guard<std::mutex> lk(Vst3ModuleMutex());
    auto& map = Vst3ModuleMap();
    auto it = map.find(key);
    if (it != map.end()) {
        ++it->second->refCount;
        return it->second.get();
    }

    void* handle = dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        outError = std::string("dlopen failed for VST3: ") + (dlerror() ? dlerror() : path);
        return nullptr;
    }
    auto modEntry = reinterpret_cast<vst3::ModuleEntryFn>(dlsym(handle, "ModuleEntry"));
    auto modExit  = reinterpret_cast<vst3::ModuleExitFn>(dlsym(handle, "ModuleExit"));
    auto getFac   = reinterpret_cast<vst3::GetPluginFactoryFn>(dlsym(handle, "GetPluginFactory"));
    if (!getFac) {
        dlclose(handle);
        outError = "Missing GetPluginFactory symbol in " + path;
        return nullptr;
    }
    if (modEntry && !modEntry(handle)) {
        dlclose(handle);
        outError = "VST3 ModuleEntry() returned false for " + path;
        return nullptr;
    }
    vst3::IPluginFactory* factory = getFac();
    if (!factory) {
        if (modExit) modExit();
        dlclose(handle);
        outError = "GetPluginFactory() returned null for " + path;
        return nullptr;
    }

    auto mod = std::make_unique<SharedVst3Module>();
    mod->key = key;
    mod->dlHandle = handle;
    mod->modExit = modExit;
    mod->factory = factory;
    mod->refCount = 1;
    SharedVst3Module* raw = mod.get();
    map.emplace(key, std::move(mod));
    return raw;
}

void ReleaseVst3Module(SharedVst3Module* mod) {
    if (!mod) return;
    std::lock_guard<std::mutex> lk(Vst3ModuleMutex());
    auto& map = Vst3ModuleMap();
    auto it = map.find(mod->key);
    if (it == map.end()) return;
    if (--it->second->refCount <= 0) {
        if (it->second->factory) it->second->factory->release();
        if (it->second->modExit) it->second->modExit();
        if (it->second->dlHandle) dlclose(it->second->dlHandle);
        map.erase(it);
    }
}

class Vst3MixPlugin final : public KobaltrakMixPlugin,
                            public vst3::IComponentHandler,
                            public vst3::IPlugFrame,
                            public vst3::IRunLoop {
public:
    static Vst3MixPlugin* Create(const PluginInfo& info, OpenMPT::SNDMIXPLUGIN& mixPlugin,
                                 OpenMPT::CSoundFile& sndFile, std::string& outError) {
        SharedVst3Module* mod = AcquireVst3Module(info.path, outError);
        if (!mod) return nullptr;
        vst3::IPluginFactory* factory = mod->factory;

        vst3::IPluginFactory2* factory2 = nullptr;
        factory->queryInterface(vst3::kIPluginFactory2IID.bytes, reinterpret_cast<void**>(&factory2));

        vst3::PFactoryInfo finfo{};
        factory->getFactoryInfo(&finfo);

        char wantCid[16] = {};
        bool hasWantCid = HexToBytes16(info.id, wantCid);

        char chosenCid[16] = {};
        bool foundCid = false;
        std::string pname = info.name;
        std::string pvendor = finfo.vendor[0] ? std::string(finfo.vendor) : info.vendor;
        bool isInst = info.isInstrument;

        int32_t nClasses = factory->countClasses();
        for (int32_t i = 0; i < nClasses; ++i) {
            if (factory2) {
                vst3::PClassInfo2 ci2{};
                if (factory2->getClassInfo2(i, &ci2) != vst3::kResultOk) continue;
                if (std::strcmp(ci2.category, vst3::kAudioMediaClass) != 0) continue;
                if (!hasWantCid || std::memcmp(ci2.cid, wantCid, 16) == 0) {
                    std::memcpy(chosenCid, ci2.cid, 16);
                    foundCid = true;
                    if (ci2.name[0]) pname = ci2.name;
                    if (ci2.vendor[0]) pvendor = ci2.vendor;
                    std::string sub = ci2.subCategories;
                    if (sub.find("Instrument") != std::string::npos || sub.find("Synth") != std::string::npos) {
                        isInst = true;
                    }
                    break;
                }
            } else {
                vst3::PClassInfo ci{};
                if (factory->getClassInfo(i, &ci) != vst3::kResultOk) continue;
                if (std::strcmp(ci.category, vst3::kAudioMediaClass) != 0) continue;
                if (!hasWantCid || std::memcmp(ci.cid, wantCid, 16) == 0) {
                    std::memcpy(chosenCid, ci.cid, 16);
                    foundCid = true;
                    if (ci.name[0]) pname = ci.name;
                    break;
                }
            }
        }

        if (factory2) factory2->release();
        if (!foundCid) {
            ReleaseVst3Module(mod);
            outError = "No Audio Module Class found in VST3: " + info.path;
            return nullptr;
        }

        std::string cidHex = BytesToHex(chosenCid);
        auto* inst = new Vst3MixPlugin(
            GetFormatFactory(PluginInfo::VST3), sndFile, mixPlugin,
            mod, chosenCid, cidHex, info.path, pname, pvendor, isInst
        );
        if (!inst->InitVst3(outError)) {
            delete inst;
            return nullptr;
        }
        return inst;
    }

    ~Vst3MixPlugin() override {
        CloseNativeGui();
        ClearRunLoopHandlers();
        Suspend();
        if (m_compConn && m_ctrlConn) {
            m_compConn->disconnect(m_ctrlConn);
            m_ctrlConn->disconnect(m_compConn);
        }
        if (m_compConn) { m_compConn->release(); m_compConn = nullptr; }
        if (m_ctrlConn) { m_ctrlConn->release(); m_ctrlConn = nullptr; }
        if (m_controller && !m_singleComponent) {
            if (m_controllerInitialized) m_controller->terminate();
            m_controller->release();
            m_controller = nullptr;
        } else if (m_controller) {
            m_controller->release();
            m_controller = nullptr;
        }
        if (m_processor) { m_processor->release(); m_processor = nullptr; }
        if (m_component) {
            if (m_componentInitialized) m_component->terminate();
            m_component->release();
            m_component = nullptr;
        }
        ReleaseVst3Module(m_module);
        m_module = nullptr;
    }

    // IComponentHandler / IPlugFrame / IRunLoop FUnknown
    vst3::TResult queryInterface(const vst3::TUID iid, void** obj) override {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::EqualIID(iid, vst3::kFUnknownIID.bytes) || vst3::EqualIID(iid, vst3::kIComponentHandlerIID.bytes)) {
            *obj = static_cast<vst3::IComponentHandler*>(this); return vst3::kResultOk;
        }
        if (vst3::EqualIID(iid, vst3::kIPlugFrameIID.bytes)) {
            *obj = static_cast<vst3::IPlugFrame*>(this); return vst3::kResultOk;
        }
        if (vst3::EqualIID(iid, vst3::kIRunLoopIID.bytes)) {
            *obj = static_cast<vst3::IRunLoop*>(this); return vst3::kResultOk;
        }
        *obj = nullptr; return vst3::kNoInterface;
    }
    uint32_t addRef() override { return 1; }
    uint32_t release() override { return 1; }

    vst3::TResult beginEdit(vst3::ParamID) override { return vst3::kResultOk; }
    vst3::TResult performEdit(vst3::ParamID id, vst3::ParamValue valueNormalized) override {
        m_paramQueue.Push({id, 0, valueNormalized});
        return vst3::kResultOk;
    }
    vst3::TResult endEdit(vst3::ParamID) override { return vst3::kResultOk; }
    vst3::TResult restartComponent(int32_t) override { return vst3::kResultOk; }

    vst3::TResult resizeView(vst3::IPlugView* view, vst3::ViewRect* newSize) override {
        if (view && newSize && !m_inResize) {
            m_inResize = true;
            uint32_t w = static_cast<uint32_t>(std::max(100, newSize->right - newSize->left));
            uint32_t h = static_cast<uint32_t>(std::max(100, newSize->bottom - newSize->top));
            m_x11Win.Resize(w, h);
            view->onSize(newSize);
            m_inResize = false;
        }
        return vst3::kResultOk;
    }

    // Steinberg::Linux::IRunLoop implementation (main-thread FD polling + steady_clock timers)
    vst3::TResult registerEventHandler(vst3::IEventHandler* handler, vst3::FileDescriptor fd) override {
        if (!handler || fd < 0) return vst3::kInvalidArgument;
        std::lock_guard<std::mutex> lk(m_runLoopMutex);
        for (auto& e : m_fdHandlers) {
            if (e.handler == handler && e.fd == fd) return vst3::kResultOk;
        }
        handler->addRef();
        m_fdHandlers.push_back({handler, fd});
        return vst3::kResultOk;
    }

    vst3::TResult unregisterEventHandler(vst3::IEventHandler* handler) override {
        if (!handler) return vst3::kInvalidArgument;
        std::vector<vst3::IEventHandler*> toRelease;
        {
            std::lock_guard<std::mutex> lk(m_runLoopMutex);
            auto it = m_fdHandlers.begin();
            while (it != m_fdHandlers.end()) {
                if (it->handler == handler) {
                    toRelease.push_back(it->handler);
                    it = m_fdHandlers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto* h : toRelease) h->release();
        return vst3::kResultOk;
    }

    vst3::TResult registerTimer(vst3::ITimerHandler* handler, vst3::TimerInterval milliseconds) override {
        if (!handler) return vst3::kInvalidArgument;
        uint64_t intervalMs = std::max<uint64_t>(1, milliseconds);
        auto nextFire = std::chrono::steady_clock::now() + std::chrono::milliseconds(intervalMs);
        std::lock_guard<std::mutex> lk(m_runLoopMutex);
        for (auto& t : m_timerHandlers) {
            if (t.handler == handler) {
                t.intervalMs = intervalMs;
                t.nextFire = nextFire;
                return vst3::kResultOk;
            }
        }
        handler->addRef();
        m_timerHandlers.push_back({handler, intervalMs, nextFire});
        return vst3::kResultOk;
    }

    vst3::TResult unregisterTimer(vst3::ITimerHandler* handler) override {
        if (!handler) return vst3::kInvalidArgument;
        std::vector<vst3::ITimerHandler*> toRelease;
        {
            std::lock_guard<std::mutex> lk(m_runLoopMutex);
            auto it = m_timerHandlers.begin();
            while (it != m_timerHandlers.end()) {
                if (it->handler == handler) {
                    toRelease.push_back(it->handler);
                    it = m_timerHandlers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto* h : toRelease) h->release();
        return vst3::kResultOk;
    }

    uint32 GetLatency() const override {
        return m_processor ? m_processor->getLatencySamples() : 0;
    }

    OpenMPT::PlugParamIndex GetNumParameters() const override {
        return static_cast<OpenMPT::PlugParamIndex>(m_params.size());
    }

    OpenMPT::PlugParamValue GetParameter(OpenMPT::PlugParamIndex nIndex) override {
        if (nIndex >= m_params.size() || !m_controller) return 0.0f;
        return static_cast<float>(std::clamp(m_controller->getParamNormalized(m_params[nIndex].id), 0.0, 1.0));
    }

    void SetParameter(OpenMPT::PlugParamIndex paramIndex, OpenMPT::PlugParamValue paramValue,
                      OpenMPT::PlayState* = nullptr, OpenMPT::CHANNELINDEX = OpenMPT::CHANNELINDEX_INVALID) override {
        SetNormalizedParameter(paramIndex, paramValue);
    }

    std::vector<PluginParamSnapshot> QueryParameters() override {
        std::vector<PluginParamSnapshot> out;
        if (!m_controller) return out;
        out.reserve(m_params.size());
        for (uint32_t i = 0; i < m_params.size(); ++i) {
            const auto& pi = m_params[i];
            double rawCur = m_controller->getParamNormalized(pi.id);
            double cur = std::isfinite(rawCur) ? std::clamp(rawCur, 0.0, 1.0) : 0.0;
            double defNorm = std::isfinite(pi.defaultNormalizedValue) ? std::clamp(pi.defaultNormalizedValue, 0.0, 1.0) : 0.0;
            PluginParamSnapshot ps;
            ps.index = i;
            ps.id = pi.id;
            ps.name = Utf16ToUtf8(pi.title);
            ps.unit = Utf16ToUtf8(pi.units);
            ps.normalizedValue = static_cast<float>(cur);
            ps.defaultNormalized = static_cast<float>(defNorm);
            ps.minPlain = 0.0;
            ps.maxPlain = 1.0;
            ps.stepCount = pi.stepCount;
            ps.isToggle = (pi.stepCount == 1);
            ps.isStepped = (pi.stepCount > 0);
            ps.isReadOnly = (pi.flags & vst3::ParameterInfo::kIsReadOnly) != 0;

            vst3::String128 strBuf{};
            if (m_controller->getParamStringByValue(pi.id, cur, strBuf) == vst3::kResultOk) {
                ps.displayValue = Utf16ToUtf8(strBuf);
            }
            if (ps.displayValue.empty()) {
                double plain = m_controller->normalizedParamToPlain(pi.id, cur);
                ps.displayValue = FormatFloatClean(std::isfinite(plain) ? plain : cur, ps.unit);
            }
            out.push_back(std::move(ps));
        }
        return out;
    }

    bool SetNormalizedParameter(uint32_t paramIndex, float normVal) override {
        if (paramIndex >= m_params.size()) return false;
        double v = std::clamp<double>(normVal, 0.0, 1.0);
        vst3::ParamID id = m_params[paramIndex].id;
        if (m_controller) m_controller->setParamNormalized(id, v);
        m_paramQueue.Push({id, paramIndex, v});
        return true;
    }

    bool ResetParameterToDefault(uint32_t paramIndex) override {
        if (paramIndex >= m_params.size()) return false;
        return SetNormalizedParameter(paramIndex, static_cast<float>(m_params[paramIndex].defaultNormalizedValue));
    }

    void Resume() override {
        if (!m_component || !m_processor) return;
        double sr = static_cast<double>(std::max<uint32_t>(8000, m_SndFile.GetSampleRate()));
        if (m_activated && std::fabs(sr - m_sampleRate) > 1.0) {
            Suspend();
        }
        if (!m_activated) {
            m_sampleRate = sr;
            vst3::ProcessSetup setup{};
            setup.processMode = vst3::kRealtime;
            setup.symbolicSampleSize = vst3::kSample32;
            setup.maxSamplesPerBlock = MIXBUFFERSIZE;
            setup.sampleRate = sr;
            vst3::TResult srRes = m_processor->setupProcessing(setup);
            if (srRes != vst3::kResultOk && srRes != vst3::kNotImplemented) {
                m_isResumed = false;
                return;
            }
            vst3::TResult actRes = m_component->setActive(1);
            if (actRes != vst3::kResultOk && actRes != vst3::kNotImplemented) {
                m_isResumed = false;
                return;
            }
            m_processor->setProcessing(1);
            m_activated = true;
        }
        m_isResumed = m_activated;
    }

    void Suspend() override {
        if (!m_component || !m_processor) return;
        if (m_activated) {
            m_processor->setProcessing(0);
            m_component->setActive(0);
            m_activated = false;
        }
        m_isResumed = false;
    }

    void PositionChanged() override {}

    void Process(float* pOutL, float* pOutR, uint32 numFrames) override {
        if (!m_processor || !m_mixBuffer.Ok() || numFrames == 0) return;
        numFrames = std::min<uint32>(numFrames, MIXBUFFERSIZE);
        if (!m_activated) Resume();
        if (!m_activated) return;

        m_inParamChanges.Clear();
        m_outParamChanges.Clear();
        m_inEvents.Clear();
        m_outEvents.Clear();

        QueuedParamMsg pm;
        while (m_paramQueue.Pop(pm)) {
            int32_t qIdx = 0;
            auto* q = m_inParamChanges.addParameterData(pm.paramId, qIdx);
            if (q) {
                int32_t pIdx = 0;
                q->addPoint(0, pm.plainOrNorm, pIdx);
            }
        }

        RawMidiMsg mm;
        while (m_midiQueue.Pop(mm)) {
            uint8_t st = mm.data[0] & 0xF0;
            int16_t ch = mm.data[0] & 0x0F;
            if (st == 0x90 && mm.data[2] > 0) {
                vst3::Event ev{};
                ev.type = vst3::Event::kNoteOnEvent;
                ev.noteOn.channel = ch;
                ev.noteOn.pitch = mm.data[1];
                ev.noteOn.velocity = float(mm.data[2]) / 127.0f;
                ev.noteOn.noteId = -1;
                m_inEvents.addEvent(ev);
            } else if (st == 0x80 || (st == 0x90 && mm.data[2] == 0)) {
                vst3::Event ev{};
                ev.type = vst3::Event::kNoteOffEvent;
                ev.noteOff.channel = ch;
                ev.noteOff.pitch = mm.data[1];
                ev.noteOff.velocity = float(mm.data[2]) / 127.0f;
                ev.noteOff.noteId = -1;
                m_inEvents.addEvent(ev);
            }
        }

        float* outPtrs[2] = { m_mixBuffer.GetOutputBuffer(0), m_mixBuffer.GetOutputBuffer(1) };
        std::memset(outPtrs[0], 0, numFrames * sizeof(float));
        std::memset(outPtrs[1], 0, numFrames * sizeof(float));
        PrepareProcessBusBuffers(numFrames);

        vst3::ProcessContext ctx{};
        ctx.state = vst3::ProcessContext::kTempoValid | vst3::ProcessContext::kTimeSigValid |
                    (m_isSongPlaying ? vst3::ProcessContext::kPlaying : 0);
        ctx.sampleRate = m_sampleRate;
        ctx.projectTimeSamples = m_samplePos;
        ctx.tempo = m_SndFile.GetCurrentBPM();
        ctx.timeSigNumerator = 4;
        ctx.timeSigDenominator = 4;

        vst3::ProcessData pd{};
        pd.processMode = vst3::kRealtime;
        pd.symbolicSampleSize = vst3::kSample32;
        pd.numSamples = static_cast<int32_t>(numFrames);
        pd.numInputs = static_cast<int32_t>(m_inBusBufs.size());
        pd.numOutputs = static_cast<int32_t>(m_outBusBufs.size());
        pd.inputs = m_inBusBufs.empty() ? nullptr : m_inBusBufs.data();
        pd.outputs = m_outBusBufs.empty() ? nullptr : m_outBusBufs.data();
        pd.inputParameterChanges = &m_inParamChanges;
        pd.outputParameterChanges = &m_outParamChanges;
        pd.inputEvents = &m_inEvents;
        pd.outputEvents = &m_outEvents;
        pd.processContext = &ctx;

        m_processor->process(pd);
        m_samplePos += numFrames;

        if (m_numOutChn == 1) {
            std::memcpy(outPtrs[1], outPtrs[0], numFrames * sizeof(float));
        }
        ProcessMixOps(pOutL, pOutR, outPtrs[0], outPtrs[1], numFrames);
    }

    bool HasNativeGui() const override { return m_hasGui; }
    bool IsNativeGuiOpen() const override { return m_plugView != nullptr && m_x11Win.IsOpen(); }

    bool OpenNativeGui(const std::string& title) override {
        if (!m_controller || !m_hasGui) return false;
        if (IsNativeGuiOpen()) return true;
        X11PluginWindow::EnsureNonFatalErrorHandler();
        vst3::IPlugView* view = m_controller->createView("editor");
        if (!view) {
            m_hasGui = false;
            return false;
        }
        if (view->isPlatformTypeSupported(vst3::kPlatformTypeX11EmbedWindowID) != vst3::kResultOk) {
            view->release();
            m_hasGui = false;
            return false;
        }
        vst3::ViewRect rc{0, 0, 640, 420};
        view->getSize(&rc);
        uint32_t w = static_cast<uint32_t>(std::max(200, rc.right - rc.left));
        uint32_t h = static_cast<uint32_t>(std::max(120, rc.bottom - rc.top));
        if (!m_x11Win.Create(title, w, h)) {
            view->release();
            return false;
        }
        view->setFrame(this);
        if (view->attached(reinterpret_cast<void*>(static_cast<uintptr_t>(m_x11Win.WindowId())),
                           vst3::kPlatformTypeX11EmbedWindowID) != vst3::kResultOk) {
            view->setFrame(nullptr);
            ClearRunLoopHandlers();
            m_x11Win.Destroy();
            view->release();
            return false;
        }
        m_plugView = view;
        m_x11Win.Sync();
        PumpRunLoop();
        return true;
    }

    void CloseNativeGui() override {
        if (m_plugView) {
            m_plugView->removed();
            m_plugView->setFrame(nullptr);
            m_plugView->release();
            m_plugView = nullptr;
        }
        ClearRunLoopHandlers();
        m_x11Win.Destroy();
    }

    void PumpNativeGui() override {
        PumpRunLoop();
        if (IsNativeGuiOpen()) {
            if (m_x11Win.PumpEvents()) {
                CloseNativeGui();
                return;
            }
            uint32_t newW = 0, newH = 0;
            if (m_x11Win.ConsumeResized(newW, newH) && m_plugView &&
                m_plugView->canResize() == vst3::kResultOk) {
                vst3::ViewRect rc{0, 0, static_cast<int32_t>(newW), static_cast<int32_t>(newH)};
                m_plugView->checkSizeConstraint(&rc);
                m_plugView->onSize(&rc);
            }
        }
    }

protected:
    std::vector<uint8_t> SaveNativeStateBytes() override {
        // Flush pending parameter edits to the VST3 processor when stopped so getState() is up to date
        if (!m_isSongPlaying && m_processor && m_activated) {
            m_inParamChanges.Clear();
            m_outParamChanges.Clear();
            m_inEvents.Clear();
            m_outEvents.Clear();
            QueuedParamMsg pm;
            while (m_paramQueue.Pop(pm)) {
                int32_t qIdx = 0;
                if (auto* q = m_inParamChanges.addParameterData(pm.paramId, qIdx)) {
                    int32_t pIdx = 0;
                    q->addPoint(0, pm.plainOrNorm, pIdx);
                }
            }
            if (m_inParamChanges.getParameterCount() > 0) {
                PrepareProcessBusBuffers(0);
                vst3::ProcessContext ctx{};
                ctx.state = vst3::ProcessContext::kTempoValid | vst3::ProcessContext::kTimeSigValid;
                ctx.sampleRate = m_sampleRate;
                ctx.projectTimeSamples = m_samplePos;
                ctx.tempo = m_SndFile.GetCurrentBPM();
                ctx.timeSigNumerator = 4;
                ctx.timeSigDenominator = 4;

                vst3::ProcessData pd{};
                pd.processMode = vst3::kRealtime;
                pd.symbolicSampleSize = vst3::kSample32;
                pd.numSamples = 0;
                pd.numInputs = static_cast<int32_t>(m_inBusBufs.size());
                pd.numOutputs = static_cast<int32_t>(m_outBusBufs.size());
                pd.inputs = m_inBusBufs.empty() ? nullptr : m_inBusBufs.data();
                pd.outputs = m_outBusBufs.empty() ? nullptr : m_outBusBufs.data();
                pd.inputParameterChanges = &m_inParamChanges;
                pd.outputParameterChanges = &m_outParamChanges;
                pd.inputEvents = &m_inEvents;
                pd.outputEvents = &m_outEvents;
                pd.processContext = &ctx;
                m_processor->process(pd);
            }
        }
        Vst3MemoryStream compSt, ctrlSt;
        if (m_component) m_component->getState(&compSt);
        if (m_controller) m_controller->getState(&ctrlSt);
        std::vector<uint8_t> out;
        auto pushU32 = [&](uint32_t v) {
            for (int b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>((v >> (b * 8)) & 0xFF));
        };
        pushU32(static_cast<uint32_t>(compSt.data.size()));
        out.insert(out.end(), compSt.data.begin(), compSt.data.end());
        pushU32(static_cast<uint32_t>(ctrlSt.data.size()));
        out.insert(out.end(), ctrlSt.data.begin(), ctrlSt.data.end());
        return out;
    }

    bool LoadNativeStateBytes(const std::vector<uint8_t>& bytes) override {
        if (bytes.size() < 8) return false;
        auto readU32 = [&](size_t off) -> uint32_t {
            return uint32_t(bytes[off]) | (uint32_t(bytes[off + 1]) << 8) |
                   (uint32_t(bytes[off + 2]) << 16) | (uint32_t(bytes[off + 3]) << 24);
        };
        size_t pos = 0;
        uint32_t compLen = readU32(pos); pos += 4;
        if (pos + compLen + 4 > bytes.size()) return false;
        Vst3MemoryStream compSt;
        compSt.data.assign(bytes.begin() + pos, bytes.begin() + pos + compLen);
        pos += compLen;
        uint32_t ctrlLen = readU32(pos); pos += 4;
        if (pos + ctrlLen > bytes.size()) return false;
        Vst3MemoryStream ctrlSt;
        ctrlSt.data.assign(bytes.begin() + pos, bytes.begin() + pos + ctrlLen);

        if (m_component && !compSt.data.empty()) {
            compSt.pos = 0;
            m_component->setState(&compSt);
        }
        if (m_controller) {
            if (!compSt.data.empty()) {
                compSt.pos = 0;
                m_controller->setComponentState(&compSt);
            }
            if (!ctrlSt.data.empty()) {
                ctrlSt.pos = 0;
                m_controller->setState(&ctrlSt);
            }
        }
        return true;
    }

private:
    Vst3MixPlugin(OpenMPT::VSTPluginLib& factory, OpenMPT::CSoundFile& sndFile,
                  OpenMPT::SNDMIXPLUGIN& mixStruct, SharedVst3Module* mod,
                  const char cid[16], std::string cidHex, std::string path,
                  std::string name, std::string vendor, bool isInst)
        : KobaltrakMixPlugin(factory, sndFile, mixStruct, PluginInfo::VST3,
                             std::move(cidHex), std::move(path), std::move(name), std::move(vendor), isInst)
        , m_module(mod) {
        std::memcpy(m_cid, cid, 16);
    }

    static int32_t CountArrangementChannels(vst3::SpeakerArrangement arr) {
        int32_t count = 0;
        for (uint64_t m = arr; m != 0; m &= (m - 1)) ++count;
        return count;
    }

    static vst3::SpeakerArrangement DefaultArrangementForChannels(int32_t ch) {
        if (ch <= 0) return 0;
        if (ch == 1) return vst3::kSpeakerL;
        if (ch == 2) return vst3::kStereo;
        if (ch >= 63) return ~0ULL;
        return (1ULL << ch) - 1ULL;
    }

    void PrepareProcessBusBuffers(uint32 numFrames) {
        float* inPtrs[2] = { m_mixBuffer.GetInputBuffer(0), m_mixBuffer.GetInputBuffer(1) };
        float* outPtrs[2] = { m_mixBuffer.GetOutputBuffer(0), m_mixBuffer.GetOutputBuffer(1) };
        if (numFrames > 0 && !m_scratchIn.empty()) {
            std::memset(m_scratchIn.data(), 0, numFrames * sizeof(float));
        }

        size_t inOff = 0;
        for (size_t b = 0; b < m_inBusChns.size(); ++b) {
            int32_t chCnt = m_inBusChns[b];
            for (int32_t c = 0; c < chCnt; ++c) {
                m_inChanPtrs[inOff + static_cast<size_t>(c)] = (b == 0 && c < 2) ? inPtrs[c] : m_scratchIn.data();
            }
            m_inBusBufs[b].numChannels = chCnt;
            m_inBusBufs[b].silenceFlags = (b == 0) ? 0ULL : ~0ULL;
            m_inBusBufs[b].channelBuffers32 = (chCnt > 0) ? &m_inChanPtrs[inOff] : nullptr;
            inOff += static_cast<size_t>(chCnt);
        }

        size_t outOff = 0;
        for (size_t b = 0; b < m_outBusChns.size(); ++b) {
            int32_t chCnt = m_outBusChns[b];
            for (int32_t c = 0; c < chCnt; ++c) {
                m_outChanPtrs[outOff + static_cast<size_t>(c)] = (b == 0 && c < 2) ? outPtrs[c] : m_scratchOut.data();
            }
            m_outBusBufs[b].numChannels = chCnt;
            m_outBusBufs[b].silenceFlags = 0;
            m_outBusBufs[b].channelBuffers32 = (chCnt > 0) ? &m_outChanPtrs[outOff] : nullptr;
            outOff += static_cast<size_t>(chCnt);
        }
    }

    bool InitVst3(std::string& outError) {
        vst3::IPluginFactory* factory = m_module ? m_module->factory : nullptr;
        if (!factory || factory->createInstance(m_cid, vst3::kIComponentIID.bytes,
                                      reinterpret_cast<void**>(&m_component)) != vst3::kResultOk || !m_component) {
            outError = "VST3 createInstance(IComponent) failed";
            return false;
        }
        if (m_component->initialize(&m_hostApp) != vst3::kResultOk) {
            outError = "VST3 IComponent::initialize failed";
            return false;
        }
        m_componentInitialized = true;

        if (m_component->queryInterface(vst3::kIAudioProcessorIID.bytes,
                                        reinterpret_cast<void**>(&m_processor)) != vst3::kResultOk || !m_processor) {
            outError = "VST3 component does not implement IAudioProcessor";
            return false;
        }
        if (m_processor->canProcessSampleSize(vst3::kSample32) == vst3::kResultFalse) {
            outError = "VST3 plugin does not support 32-bit float processing";
            return false;
        }

        // Obtain IEditController (either single-component or separate class)
        if (m_component->queryInterface(vst3::kIEditControllerIID.bytes,
                                        reinterpret_cast<void**>(&m_controller)) == vst3::kResultOk && m_controller) {
            m_singleComponent = true;
            m_controllerInitialized = true;
        } else {
            vst3::TUID ctrlCid{};
            if (m_component->getControllerClassId(ctrlCid) == vst3::kResultOk) {
                if (factory->createInstance(ctrlCid, vst3::kIEditControllerIID.bytes,
                                              reinterpret_cast<void**>(&m_controller)) == vst3::kResultOk && m_controller) {
                    if (m_controller->initialize(&m_hostApp) == vst3::kResultOk) {
                        m_controllerInitialized = true;
                    } else {
                        m_controller->release();
                        m_controller = nullptr;
                    }
                }
            }
        }

        if (m_controller) {
            m_controller->setComponentHandler(this);
            if (!m_singleComponent) {
                m_component->queryInterface(vst3::kIConnectionPointIID.bytes, reinterpret_cast<void**>(&m_compConn));
                m_controller->queryInterface(vst3::kIConnectionPointIID.bytes, reinterpret_cast<void**>(&m_ctrlConn));
                if (m_compConn && m_ctrlConn) {
                    m_compConn->connect(m_ctrlConn);
                    m_ctrlConn->connect(m_compConn);
                }
                Vst3MemoryStream syncSt;
                if (m_component->getState(&syncSt) == vst3::kResultOk && !syncSt.data.empty()) {
                    syncSt.pos = 0;
                    m_controller->setComponentState(&syncSt);
                }
            }

            // Probe parameter catalog
            int32_t pCnt = std::clamp<int32_t>(m_controller->getParameterCount(), 0, 8192);
            m_params.reserve(static_cast<size_t>(pCnt));
            for (int32_t i = 0; i < pCnt; ++i) {
                vst3::ParameterInfo pi{};
                if (m_controller->getParameterInfo(i, pi) == vst3::kResultOk) {
                    if (pi.flags & vst3::ParameterInfo::kIsHidden) continue;
                    m_params.push_back(pi);
                }
            }

            // Do NOT eagerly invoke createView("editor") during plugin load:
            // creating a GUI view before bus/audio setup (and mid-ImGui frame) crashes real
            // JUCE/VSTGUI/X11/OpenGL plugins. Probe lazily on OpenNativeGui() instead.
            m_hasGui = true;
        }

        // Configure ALL declared audio & event buses; explicitly deactivate auxiliary buses 1..N-1
        // so kDefaultActive sidechain / multi-out buses never cause out-of-bounds reads in process().
        int32_t inAudioBuses = std::clamp<int32_t>(m_component->getBusCount(vst3::kAudio, vst3::kInput), 0, 64);
        int32_t outAudioBuses = std::clamp<int32_t>(m_component->getBusCount(vst3::kAudio, vst3::kOutput), 0, 64);
        int32_t inEventBuses = std::clamp<int32_t>(m_component->getBusCount(vst3::kEvent, vst3::kInput), 0, 64);
        int32_t outEventBuses = std::clamp<int32_t>(m_component->getBusCount(vst3::kEvent, vst3::kOutput), 0, 64);

        std::vector<vst3::SpeakerArrangement> inArrs(static_cast<size_t>(inAudioBuses), 0);
        std::vector<vst3::SpeakerArrangement> outArrs(static_cast<size_t>(outAudioBuses), 0);

        m_inBusChns.assign(static_cast<size_t>(inAudioBuses), 0);
        for (int32_t b = 0; b < inAudioBuses; ++b) {
            vst3::BusInfo bi{};
            int32_t ch = (b == 0) ? 2 : 0;
            if (m_component->getBusInfo(vst3::kAudio, vst3::kInput, b, bi) == vst3::kResultOk) {
                ch = std::clamp<int32_t>(bi.channelCount, 0, 64);
            }
            m_inBusChns[static_cast<size_t>(b)] = ch;
            inArrs[static_cast<size_t>(b)] = DefaultArrangementForChannels(ch > 0 ? (b == 0 ? std::min(ch, 2) : ch) : 0);
            m_component->activateBus(vst3::kAudio, vst3::kInput, b, (b == 0) ? 1 : 0);
        }

        m_outBusChns.assign(static_cast<size_t>(outAudioBuses), 0);
        for (int32_t b = 0; b < outAudioBuses; ++b) {
            vst3::BusInfo bi{};
            int32_t ch = (b == 0) ? 2 : 0;
            if (m_component->getBusInfo(vst3::kAudio, vst3::kOutput, b, bi) == vst3::kResultOk) {
                ch = std::clamp<int32_t>(bi.channelCount, 0, 64);
            }
            m_outBusChns[static_cast<size_t>(b)] = ch;
            outArrs[static_cast<size_t>(b)] = DefaultArrangementForChannels(ch > 0 ? (b == 0 ? std::min(ch, 2) : ch) : 0);
            m_component->activateBus(vst3::kAudio, vst3::kOutput, b, (b == 0) ? 1 : 0);
        }

        for (int32_t b = 0; b < inEventBuses; ++b) {
            m_component->activateBus(vst3::kEvent, vst3::kInput, b, (b == 0) ? 1 : 0);
        }
        for (int32_t b = 0; b < outEventBuses; ++b) {
            m_component->activateBus(vst3::kEvent, vst3::kOutput, b, 0);
        }

        m_processor->setBusArrangements(
            inArrs.empty() ? nullptr : inArrs.data(), static_cast<int32_t>(inArrs.size()),
            outArrs.empty() ? nullptr : outArrs.data(), static_cast<int32_t>(outArrs.size())
        );

        // Re-query final bus channel counts after setBusArrangements so buffer arrays match actual plugin layout
        size_t totalInCh = 0;
        for (int32_t b = 0; b < inAudioBuses; ++b) {
            vst3::SpeakerArrangement arr = 0;
            vst3::BusInfo bi{};
            if (m_processor->getBusArrangement(vst3::kInput, b, arr) == vst3::kResultOk && arr != 0) {
                m_inBusChns[static_cast<size_t>(b)] = std::clamp<int32_t>(CountArrangementChannels(arr), 0, 64);
            } else if (m_component->getBusInfo(vst3::kAudio, vst3::kInput, b, bi) == vst3::kResultOk) {
                m_inBusChns[static_cast<size_t>(b)] = std::clamp<int32_t>(bi.channelCount, 0, 64);
            }
            totalInCh += static_cast<size_t>(m_inBusChns[static_cast<size_t>(b)]);
        }
        size_t totalOutCh = 0;
        for (int32_t b = 0; b < outAudioBuses; ++b) {
            vst3::SpeakerArrangement arr = 0;
            vst3::BusInfo bi{};
            if (m_processor->getBusArrangement(vst3::kOutput, b, arr) == vst3::kResultOk && arr != 0) {
                m_outBusChns[static_cast<size_t>(b)] = std::clamp<int32_t>(CountArrangementChannels(arr), 0, 64);
            } else if (m_component->getBusInfo(vst3::kAudio, vst3::kOutput, b, bi) == vst3::kResultOk) {
                m_outBusChns[static_cast<size_t>(b)] = std::clamp<int32_t>(bi.channelCount, 0, 64);
            }
            totalOutCh += static_cast<size_t>(m_outBusChns[static_cast<size_t>(b)]);
        }

        m_numInChn = !m_inBusChns.empty() ? std::clamp(m_inBusChns[0], 0, 2) : 0;
        m_numOutChn = !m_outBusChns.empty() ? std::clamp(m_outBusChns[0], 0, 2) : 0;

        m_inBusBufs.resize(m_inBusChns.size());
        m_outBusBufs.resize(m_outBusChns.size());
        m_inChanPtrs.resize(totalInCh, nullptr);
        m_outChanPtrs.resize(totalOutCh, nullptr);
        m_scratchIn.assign(MIXBUFFERSIZE, 0.0f);
        m_scratchOut.assign(MIXBUFFERSIZE, 0.0f);
        PrepareProcessBusBuffers(0);

        Resume();
        if (!m_activated) {
            outError = "VST3 setupProcessing/setActive failed";
            return false;
        }
        return true;
    }

    SharedVst3Module* m_module = nullptr;
    vst3::IComponent* m_component = nullptr;
    vst3::IAudioProcessor* m_processor = nullptr;
    vst3::IEditController* m_controller = nullptr;
    vst3::IConnectionPoint* m_compConn = nullptr;
    vst3::IConnectionPoint* m_ctrlConn = nullptr;
    vst3::IPlugView* m_plugView = nullptr;
    Vst3HostApp m_hostApp;
    bool m_componentInitialized = false;
    bool m_controllerInitialized = false;
    bool m_singleComponent = false;
    bool m_hasGui = false;
    char m_cid[16] = {};

    std::vector<int32_t> m_inBusChns;
    std::vector<int32_t> m_outBusChns;
    std::vector<vst3::AudioBusBuffers> m_inBusBufs;
    std::vector<vst3::AudioBusBuffers> m_outBusBufs;
    std::vector<float*> m_inChanPtrs;
    std::vector<float*> m_outChanPtrs;
    std::vector<float> m_scratchIn;
    std::vector<float> m_scratchOut;

    std::vector<vst3::ParameterInfo> m_params;
    Vst3ParamChanges m_inParamChanges;
    Vst3ParamChanges m_outParamChanges;
    Vst3EventList m_inEvents;
    Vst3EventList m_outEvents;

    struct FdHandlerEntry {
        vst3::IEventHandler* handler = nullptr;
        vst3::FileDescriptor fd = -1;
    };

    struct TimerHandlerEntry {
        vst3::ITimerHandler* handler = nullptr;
        uint64_t intervalMs = 16;
        std::chrono::steady_clock::time_point nextFire;
    };

    void ClearRunLoopHandlers() {
        std::vector<FdHandlerEntry> fds;
        std::vector<TimerHandlerEntry> timers;
        {
            std::lock_guard<std::mutex> lk(m_runLoopMutex);
            fds.swap(m_fdHandlers);
            timers.swap(m_timerHandlers);
        }
        for (auto& f : fds) {
            if (f.handler) f.handler->release();
        }
        for (auto& t : timers) {
            if (t.handler) t.handler->release();
        }
    }

    void PumpRunLoop() {
        // 1. Poll registered FDs (non-blocking) using ref-counted snapshot to allow safe unregistration inside callbacks
        std::vector<FdHandlerEntry> fdSnap;
        {
            std::lock_guard<std::mutex> lk(m_runLoopMutex);
            fdSnap.reserve(m_fdHandlers.size());
            for (const auto& e : m_fdHandlers) {
                if (e.handler && e.fd >= 0) {
                    e.handler->addRef();
                    fdSnap.push_back(e);
                }
            }
        }
        if (!fdSnap.empty()) {
            std::vector<pollfd> pfds(fdSnap.size());
            for (size_t i = 0; i < fdSnap.size(); ++i) {
                pfds[i].fd = fdSnap[i].fd;
                pfds[i].events = POLLIN;
                pfds[i].revents = 0;
            }
            int ready = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 0);
            if (ready > 0) {
                for (size_t i = 0; i < fdSnap.size(); ++i) {
                    if ((pfds[i].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
                        bool stillRegistered = false;
                        {
                            std::lock_guard<std::mutex> lk(m_runLoopMutex);
                            for (const auto& cur : m_fdHandlers) {
                                if (cur.handler == fdSnap[i].handler && cur.fd == fdSnap[i].fd) {
                                    stillRegistered = true;
                                    break;
                                }
                            }
                        }
                        if (stillRegistered) {
                            fdSnap[i].handler->onFDIsSet(fdSnap[i].fd);
                        }
                    } else if ((pfds[i].revents & POLLNVAL) != 0) {
                        std::lock_guard<std::mutex> lk(m_runLoopMutex);
                        for (auto it = m_fdHandlers.begin(); it != m_fdHandlers.end(); ++it) {
                            if (it->handler == fdSnap[i].handler && it->fd == fdSnap[i].fd) {
                                it->handler->release();
                                m_fdHandlers.erase(it);
                                break;
                            }
                        }
                    }
                }
            }
            for (auto& e : fdSnap) e.handler->release();
        }

        // 2. Fire elapsed steady_clock timers using ref-counted snapshot
        auto now = std::chrono::steady_clock::now();
        std::vector<vst3::ITimerHandler*> dueTimers;
        {
            std::lock_guard<std::mutex> lk(m_runLoopMutex);
            for (auto& t : m_timerHandlers) {
                if (t.handler && now >= t.nextFire) {
                    t.nextFire = now + std::chrono::milliseconds(t.intervalMs);
                    t.handler->addRef();
                    dueTimers.push_back(t.handler);
                }
            }
        }
        for (auto* th : dueTimers) {
            bool stillRegistered = false;
            {
                std::lock_guard<std::mutex> lk(m_runLoopMutex);
                for (const auto& cur : m_timerHandlers) {
                    if (cur.handler == th) {
                        stillRegistered = true;
                        break;
                    }
                }
            }
            if (stillRegistered) {
                th->onTimer();
            }
            th->release();
        }
    }

    bool m_activated = false;
    bool m_inResize = false;
    double m_sampleRate = 48000.0;
    int64_t m_samplePos = 0;
    X11PluginWindow m_x11Win;

    std::mutex m_runLoopMutex;
    std::vector<FdHandlerEntry> m_fdHandlers;
    std::vector<TimerHandlerEntry> m_timerHandlers;
};

// ---------------------------------------------------------------------------
// 9. Built-In OpenMPT DSP Parameter Metadata Catalog (for Parameter UI!)
// ---------------------------------------------------------------------------

struct BuiltInParamDef {
    const char* name;
    const char* unit;
    float minPlain;
    float maxPlain;
    float defaultNorm;
    bool isStepped;
    const char* choices = nullptr; // Pipe-delimited labels for discrete stepped values
};

const std::vector<BuiltInParamDef>& LookupBuiltInParams(uint32_t id1, uint32_t id2) {
    static const std::vector<BuiltInParamDef> kEmpty;
    static const std::vector<BuiltInParamDef> kChorus = {
        {"Wet / Dry Mix", "%", 0.0f, 100.0f, 0.50f, false},
        {"Depth", "%", 0.0f, 100.0f, 0.10f, false},
        {"Frequency", "Hz", 0.0f, 10.0f, 0.11f, false},
        {"Wave Shape", "", 0.0f, 1.0f, 1.00f, true, "Triangle|Sine"},
        {"Phase", "deg", -180.0f, 180.0f, 0.75f, true, "-180 deg|-90 deg|0 deg|+90 deg|+180 deg"},
        {"Feedback", "%", -99.0f, 99.0f, 0.626f, false},
        {"Delay", "ms", 0.0f, 20.0f, 0.80f, false},
    };
    static const std::vector<BuiltInParamDef> kCompressor = {
        {"Gain", "dB", -60.0f, 60.0f, 0.50f, false},
        {"Attack", "ms", 0.01f, 500.0f, 0.02f, false},
        {"Release", "ms", 50.0f, 3000.0f, 0.05f, false},
        {"Threshold", "dB", -60.0f, 0.0f, 0.667f, false},
        {"Ratio", ":1", 1.0f, 100.0f, 0.02f, false},
        {"Predelay", "ms", 0.0f, 4.0f, 1.00f, false},
    };
    static const std::vector<BuiltInParamDef> kDistortion = {
        {"Gain", "dB", -60.0f, 0.0f, 0.70f, false},
        {"Edge", "%", 0.0f, 100.0f, 0.15f, false},
        {"Post-EQ Center", "Hz", 100.0f, 8000.0f, 0.291f, false},
        {"Post-EQ Bandwidth", "Hz", 100.0f, 8000.0f, 0.291f, false},
        {"Pre-Lowpass Cutoff", "Hz", 100.0f, 8000.0f, 1.00f, false},
    };
    static const std::vector<BuiltInParamDef> kEcho = {
        {"Wet / Dry Mix", "%", 0.0f, 100.0f, 0.50f, false},
        {"Feedback", "%", 0.0f, 100.0f, 0.50f, false},
        {"Left Delay", "ms", 1.0f, 2000.0f, 0.25f, false},
        {"Right Delay", "ms", 1.0f, 2000.0f, 0.25f, false},
        {"Pan Delay", "", 0.0f, 1.0f, 0.00f, true, "Off|On"},
    };
    static const std::vector<BuiltInParamDef> kFlanger = {
        {"Wet / Dry Mix", "%", 0.0f, 100.0f, 0.50f, false},
        {"Depth", "%", 0.0f, 100.0f, 1.00f, false},
        {"Feedback", "%", -99.0f, 99.0f, 0.247f, false},
        {"Frequency", "Hz", 0.0f, 10.0f, 0.025f, false},
        {"Wave Shape", "", 0.0f, 1.0f, 1.00f, true, "Triangle|Sine"},
        {"Delay", "ms", 0.0f, 4.0f, 0.50f, false},
        {"Phase", "deg", -180.0f, 180.0f, 0.50f, true, "-180 deg|-90 deg|0 deg|+90 deg|+180 deg"},
    };
    static const std::vector<BuiltInParamDef> kGargle = {
        {"Rate", "Hz", 1.0f, 1000.0f, 0.02f, false},
        {"Wave Shape", "", 0.0f, 1.0f, 0.00f, true, "Triangle|Square"},
    };
    static const std::vector<BuiltInParamDef> kI3DL2 = {
        {"Room", "mB", -10000.0f, 0.0f, 0.90f, false},
        {"Room HF", "mB", -10000.0f, 0.0f, 0.99f, false},
        {"Room Rolloff", "", 0.0f, 10.0f, 0.00f, false},
        {"Decay Time", "s", 0.1f, 20.0f, 0.07f, false},
        {"Decay HF Ratio", "", 0.1f, 2.0f, 0.38f, false},
        {"Reflections", "mB", -10000.0f, 1000.0f, 0.67f, false},
        {"Reflections Delay", "s", 0.0f, 0.3f, 0.023f, false},
        {"Reverb", "mB", -10000.0f, 2000.0f, 0.85f, false},
        {"Reverb Delay", "s", 0.0f, 0.1f, 0.11f, false},
        {"Diffusion", "%", 0.0f, 100.0f, 1.00f, false},
        {"Density", "%", 0.0f, 100.0f, 1.00f, false},
        {"HF Reference", "Hz", 20.0f, 20000.0f, 0.25f, false},
        {"Quality", "", 0.0f, 3.0f, 0.67f, true, "Low|Medium|High|Very High"},
    };
    static const std::vector<BuiltInParamDef> kParamEq = {
        {"Center Frequency", "Hz", 80.0f, 16000.0f, 0.50f, false},
        {"Bandwidth", "semi", 1.0f, 36.0f, 0.314f, false},
        {"Gain", "dB", -15.0f, 15.0f, 0.50f, false},
    };
    static const std::vector<BuiltInParamDef> kWavesReverb = {
        {"In Gain", "dB", -96.0f, 0.0f, 1.00f, false},
        {"Reverb Mix", "dB", -96.0f, 0.0f, 1.00f, false},
        {"Reverb Time", "ms", 0.001f, 3000.0f, 0.333f, false},
        {"HighFreq RT Ratio", "", 0.001f, 0.999f, 0.001f, false},
    };
    static const std::vector<BuiltInParamDef> kDbmEcho = {
        {"Delay", "ms", 0.0f, 510.0f, 80.0f / 255.0f, false},
        {"Feedback", "%", 0.0f, 100.0f, 150.0f / 255.0f, false},
        {"Wet / Dry Mix", "%", 0.0f, 100.0f, 80.0f / 255.0f, false},
        {"Cross Echo", "%", 0.0f, 100.0f, 1.00f, false},
    };
    static const std::vector<BuiltInParamDef> kLfo = {
        {"Amplitude", "%", -100.0f, 100.0f, 0.75f, false},
        {"Offset", "%", 0.0f, 100.0f, 0.50f, false},
        {"Frequency", "", 0.0f, 1.0f, 0.29f, false},
        {"Tempo Sync", "", 0.0f, 1.0f, 0.00f, true, "Free|Sync"},
        {"Waveform", "", 0.0f, 6.0f, 0.00f, true, "Sine|Triangle|Saw|Square|Noise|Smoothed Noise|S&H"},
        {"Polarity", "", 0.0f, 1.0f, 0.00f, true, "Normal|Inverted"},
        {"Bypassed", "", 0.0f, 1.0f, 0.00f, true, "Active|Bypassed"},
        {"Loop Mode", "", 0.0f, 1.0f, 0.00f, true, "Loop|One-Shot"},
        {"Current Phase", "", 0.0f, 1.0f, 0.00f, false},
    };
    static const std::vector<BuiltInParamDef> kSymEcho = {
        {"Delay Type", "", 0.0f, 3.0f, 0.00f, true, "Off|Normal|Cross|Center"},
        {"Delay", "rows", 0.0f, 127.0f, 0.03f, false},
        {"Feedback", "%", 0.0f, 100.0f, 0.50f, false},
    };

    if (id1 == static_cast<uint32_t>(OpenMPT::kDmoMagic)) {
        switch (id2) {
            case 0xEFE6629C: return kChorus;
            case 0xEF011F79: return kCompressor;
            case 0xEF114C90: return kDistortion;
            case 0xEF3E932C: return kEcho;
            case 0xEFCA3D92: return kFlanger;
            case 0xDAFD8210: return kGargle;
            case 0xEF985E71: return kI3DL2;
            case 0x120CED89: return kParamEq;
            case 0x87FC0268: return kWavesReverb;
            default: break;
        }
    }
    auto fourCC = [](const char s[4]) -> uint32_t {
        return uint32_t(uint8_t(s[0])) | (uint32_t(uint8_t(s[1])) << 8) |
               (uint32_t(uint8_t(s[2])) << 16) | (uint32_t(uint8_t(s[3])) << 24);
    };
    if (id1 == fourCC("DBM0")) return kDbmEcho;
    if (id1 == fourCC("OMPT")) return kLfo;
    if (id1 == fourCC("SymM")) return kSymEcho;
    return kEmpty;
}

} // namespace

// ---------------------------------------------------------------------------
// 10. Public Functions
// ---------------------------------------------------------------------------

uint32_t HashPluginId(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

std::vector<std::byte> EncodeNativeStateEnvelope(const NativeStateEnvelope& env) {
    std::vector<std::byte> out;
    out.reserve(24 + env.path.size() + env.id.size() + env.nativeState.size());
    out.push_back(std::byte('K'));
    out.push_back(std::byte('B'));
    out.push_back(std::byte('P'));
    out.push_back(std::byte('1'));
    uint8_t fmtCode = (env.format == PluginInfo::CLAP) ? 0 : (env.format == PluginInfo::LV2 ? 1 : 2);
    out.push_back(std::byte(fmtCode));
    AppendU32LE(out, static_cast<uint32_t>(env.path.size()));
    for (char c : env.path) out.push_back(std::byte(static_cast<uint8_t>(c)));
    AppendU32LE(out, static_cast<uint32_t>(env.id.size()));
    for (char c : env.id) out.push_back(std::byte(static_cast<uint8_t>(c)));
    AppendU32LE(out, static_cast<uint32_t>(env.nativeState.size()));
    for (uint8_t b : env.nativeState) out.push_back(std::byte(b));
    return out;
}

bool DecodeNativeStateEnvelope(const std::vector<std::byte>& data, NativeStateEnvelope& out) {
    if (data.size() < 17) return false;
    if (data[0] != std::byte('K') || data[1] != std::byte('B') ||
        data[2] != std::byte('P') || data[3] != std::byte('1')) {
        return false;
    }
    uint8_t fmtCode = std::to_integer<uint8_t>(data[4]);
    if (fmtCode == 0) out.format = PluginInfo::CLAP;
    else if (fmtCode == 1) out.format = PluginInfo::LV2;
    else if (fmtCode == 2) out.format = PluginInfo::VST3;
    else return false;

    size_t pos = 5;
    uint32_t pathLen = 0, idLen = 0, stLen = 0;
    if (!ReadU32LE(data, pos, pathLen) || pos + pathLen > data.size()) return false;
    out.path.assign(reinterpret_cast<const char*>(data.data() + pos), pathLen);
    pos += pathLen;

    if (!ReadU32LE(data, pos, idLen) || pos + idLen > data.size()) return false;
    out.id.assign(reinterpret_cast<const char*>(data.data() + pos), idLen);
    pos += idLen;

    if (!ReadU32LE(data, pos, stLen) || pos + stLen > data.size()) return false;
    out.nativeState.resize(stLen);
    if (stLen > 0) std::memcpy(out.nativeState.data(), data.data() + pos, stLen);
    return true;
}

bool IsSupportedLv2Feature(const std::string& uri) {
    return uri == lv2_uri::kUridMap ||
           uri == lv2_uri::kUridUnmap ||
           uri == lv2_uri::kOptions ||
           uri == lv2_uri::kLogLog ||
           uri == lv2_uri::kWorkerSchedule ||
           uri == lv2_uri::kBufSizeBound ||
           uri == lv2_uri::kHardRtCapable ||
           uri == lv2_uri::kInPlaceBroken ||
           uri == lv2_uri::kIsLive ||
           uri == lv2_uri::kStateLoadDefault;
}

bool IsSupportedLv2UiFeature(const std::string& uri) {
    return uri == lv2_uri::kUridMap ||
           uri == lv2_uri::kUridUnmap ||
           uri == lv2_uri::kOptions ||
           uri == lv2_uri::kLogLog ||
           uri == lv2_uri::kUiParent ||
           uri == lv2_uri::kUiResize ||
           uri == lv2_uri::kUiPortMap ||
           uri == lv2_uri::kUiIdleInterface ||
           uri == lv2_uri::kUiShowInterface ||
           uri == lv2_uri::kUiNoUserResize ||
           uri == lv2_uri::kUiFixedSize ||
           uri == lv2_uri::kInstanceAccess ||
           uri == lv2_uri::kDataAccess;
}

void InitX11HostSafety() {
    X11PluginWindow::InitThreadSafety();
}

void InstallNonFatalX11ErrorHandler() {
    X11PluginWindow::EnsureNonFatalErrorHandler();
}

std::vector<Lv2PluginDesc> ParseLv2Bundle(const std::string& bundleDir) {
    std::vector<Lv2PluginDesc> out;
    fs::path bdir(bundleDir);
    fs::path manifest = bdir / "manifest.ttl";
    std::error_code ec;
    if (!fs::exists(manifest, ec)) return out;

    Lv2TtlParseState state;
    std::vector<fs::path> seeAlso;
    ParseTtlFile(manifest, bundleDir, state, seeAlso);

    std::vector<fs::path> visited{manifest};
    for (size_t idx = 0; idx < seeAlso.size(); ++idx) {
        fs::path next = seeAlso[idx];
        bool seen = false;
        for (const auto& v : visited) {
            if (fs::equivalent(v, next, ec)) { seen = true; break; }
        }
        if (seen) continue;
        visited.push_back(next);
        ParseTtlFile(next, bundleDir, state, seeAlso);
    }

    // Attach binaries and requiredFeatures to parsed UI descriptors
    for (auto& [uiUri, ui] : state.uis) {
        if (auto bit = state.binaries.find(uiUri); bit != state.binaries.end()) {
            ui.binaryPath = bit->second;
        }
        if (auto fit = state.reqFeatures.find(uiUri); fit != state.reqFeatures.end()) {
            ui.requiredFeatures = fit->second;
        }
    }

    for (auto& [uri, desc] : state.plugins) {
        if (auto bit = state.binaries.find(uri); bit != state.binaries.end()) {
            desc.binaryPath = bit->second;
        }
        if (auto fit = state.reqFeatures.find(uri); fit != state.reqFeatures.end()) {
            desc.requiredFeatures = fit->second;
        }
        if (auto uit = state.pluginUiRefs.find(uri); uit != state.pluginUiRefs.end()) {
            for (const auto& uiUri : uit->second) {
                auto foundUi = state.uis.find(uiUri);
                if (foundUi != state.uis.end()) {
                    Lv2UiDesc uiCopy = foundUi->second;
                    if (uiCopy.binaryPath.empty()) uiCopy.binaryPath = desc.binaryPath;
                    desc.uis.push_back(std::move(uiCopy));
                }
            }
        }
        if (desc.binaryPath.empty()) continue;
        if (desc.name.empty()) desc.name = bdir.stem().string();
        if (desc.vendor.empty()) desc.vendor = "LV2";
        out.push_back(std::move(desc));
    }
    return out;
}

bool InstantiateNativePlugin(const PluginInfo& info, OpenMPT::SNDMIXPLUGIN& mixPlugin,
                             OpenMPT::CSoundFile& sndFile, std::string& outError,
                             bool preserveSlotSettings) {
    outError.clear();
    KobaltrakMixPlugin* plug = nullptr;
    int32_t magic = 0;

    if (info.format == PluginInfo::CLAP) {
        magic = kClapMagic;
        plug = ClapMixPlugin::Create(info, mixPlugin, sndFile, outError);
    } else if (info.format == PluginInfo::LV2) {
        magic = kLv2Magic;
        plug = Lv2MixPlugin::Create(info, mixPlugin, sndFile, outError);
    } else if (info.format == PluginInfo::VST3) {
        magic = kVst3Magic;
        plug = Vst3MixPlugin::Create(info, mixPlugin, sndFile, outError);
    } else {
        outError = "Unsupported native plugin format.";
        return false;
    }

    if (!plug) return false;

    {
        std::lock_guard<std::mutex> lk(FactoryListMutex());
        GetFormatFactory(info.format).InsertPluginInstanceIntoList(*plug);
    }

    mixPlugin.pMixPlugin = plug;
    mixPlugin.Info.dwPluginId1 = magic;
    mixPlugin.Info.dwPluginId2 = static_cast<int32_t>(HashPluginId(plug->PluginId()));
    if (!preserveSlotSettings || mixPlugin.Info.szName.empty()) {
        mixPlugin.Info.szName = plug->PluginName();
    }
    mixPlugin.Info.szLibraryName = plug->PluginId().size() < 63 ? plug->PluginId() : plug->PluginName();
    if (mixPlugin.Info.gain == 0) mixPlugin.Info.gain = 10;
    if (!preserveSlotSettings) {
        if (plug->IsInstrument()) {
            mixPlugin.SetMixMode(OpenMPT::PluginMixMode::Instrument);
            mixPlugin.fDryRatio = 0.0f;
        } else {
            mixPlugin.SetMixMode(OpenMPT::PluginMixMode::Default);
        }
    }
    plug->RecalculateGain();
    return true;
}

bool CreateNativeMixPluginFromSlot(OpenMPT::SNDMIXPLUGIN& mixPlugin, OpenMPT::CSoundFile& sndFile) {
    try {
        int32_t id1 = mixPlugin.Info.dwPluginId1;
        if (id1 != kClapMagic && id1 != kLv2Magic && id1 != kVst3Magic) {
            return false;
        }

        PluginInfo::Format fmt = (id1 == kClapMagic) ? PluginInfo::CLAP
                               : (id1 == kLv2Magic ? PluginInfo::LV2 : PluginInfo::VST3);

        PluginInfo info;
        info.format = fmt;

        NativeStateEnvelope env;
        bool hasEnv = DecodeNativeStateEnvelope(mixPlugin.pluginData, env);
        if (hasEnv) {
            info.format = env.format;
            info.path = env.path;
            info.id = env.id;
        } else {
            info.id = OpenMPT::mpt::ToCharset(OpenMPT::mpt::Charset::UTF8, mixPlugin.GetLibraryName());
        }

        std::error_code ec;
        if (info.path.empty() || !fs::exists(info.path, ec)) {
            if (auto* host = PluginHost::GlobalInstance()) {
                PluginInfo resolved;
                if (host->FindPluginByIdOrPath(info.format, info.id, info.path, resolved)) {
                    info = resolved;
                }
            }
        }
        if (info.path.empty() || !fs::exists(info.path, ec)) {
            return false;
        }

        std::string err;
        return InstantiateNativePlugin(info, mixPlugin, sndFile, err, true);
    } catch (...) {
        return false;
    }
}

INativeMixPlugin* AsNativeMixPlugin(OpenMPT::IMixPlugin* plug) {
    return dynamic_cast<INativeMixPlugin*>(plug);
}

std::vector<PluginParamSnapshot> QueryAnyPluginParameters(OpenMPT::IMixPlugin* plug, const OpenMPT::SNDMIXPLUGIN& slot) {
    if (!plug) return {};
    if (auto* native = AsNativeMixPlugin(plug)) {
        return native->QueryParameters();
    }

    // Built-in OpenMPT DSP / DMO plugin parameter introspection
    uint32_t cnt = plug->GetNumParameters();
    const auto& defs = LookupBuiltInParams(
        static_cast<uint32_t>(slot.Info.dwPluginId1.get()),
        static_cast<uint32_t>(slot.Info.dwPluginId2.get())
    );
    std::vector<PluginParamSnapshot> out;
    out.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        float norm = std::clamp(plug->GetParameter(i), 0.0f, 1.0f);
        PluginParamSnapshot ps;
        ps.index = i;
        ps.id = i;
        ps.normalizedValue = norm;
        if (i < defs.size()) {
            const auto& d = defs[i];
            ps.name = d.name;
            ps.unit = d.unit;
            ps.minPlain = d.minPlain;
            ps.maxPlain = d.maxPlain;
            ps.defaultNormalized = d.defaultNorm;
            ps.isStepped = d.isStepped;
            ps.isToggle = d.isStepped && std::fabs((d.maxPlain - d.minPlain) - 1.0f) < 1e-3f;
            ps.stepCount = d.isStepped ? static_cast<int>(std::round(d.maxPlain - d.minPlain)) : 0;
            double plain = d.minPlain + double(norm) * (d.maxPlain - d.minPlain);
            if (d.choices && d.choices[0] != '\0') {
                std::vector<std::string> opts;
                std::string cur;
                for (const char* p = d.choices; ; ++p) {
                    if (*p == '|' || *p == '\0') {
                        opts.push_back(cur);
                        cur.clear();
                        if (*p == '\0') break;
                    } else {
                        cur.push_back(*p);
                    }
                }
                if (!opts.empty()) {
                    size_t idx = static_cast<size_t>(std::clamp<int>(
                        static_cast<int>(std::lround(norm * float(opts.size() - 1))),
                        0, static_cast<int>(opts.size() - 1)));
                    ps.displayValue = opts[idx];
                }
            }
            if (ps.displayValue.empty()) {
                if (ps.isToggle) ps.displayValue = (norm >= 0.5f) ? "On" : "Off";
                else ps.displayValue = FormatFloatClean(plain, d.unit);
            }
        } else {
            ps.name = "Parameter " + std::to_string(i + 1);
            ps.defaultNormalized = 0.5f;
            ps.displayValue = FormatFloatClean(norm * 100.0, "%");
        }
        out.push_back(std::move(ps));
    }
    return out;
}

bool ResetAnyPluginParameter(OpenMPT::IMixPlugin* plug, const OpenMPT::SNDMIXPLUGIN& slot, uint32_t paramIndex) {
    if (!plug) return false;
    if (auto* native = AsNativeMixPlugin(plug)) {
        return native->ResetParameterToDefault(paramIndex);
    }
    const auto& defs = LookupBuiltInParams(
        static_cast<uint32_t>(slot.Info.dwPluginId1.get()),
        static_cast<uint32_t>(slot.Info.dwPluginId2.get())
    );
    float defNorm = (paramIndex < defs.size()) ? defs[paramIndex].defaultNorm : 0.5f;
    plug->SetParameter(paramIndex, defNorm);
    return true;
}

} // namespace kobaltrak
