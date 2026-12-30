#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kobaltrak {

struct PluginInfo {
    enum Format { CLAP, LV2, VST3, BuiltInDsp, WindowsUnsupported } format = CLAP;
    std::string id;
    std::string name;
    std::string vendor;
    std::string version;
    std::string path;
    bool isInstrument = false;
    bool loadable = true;
};

struct ModulePluginSlot {
    int slotIndex = 0; // 1..MAX_MIXPLUGINS
    PluginInfo::Format format = PluginInfo::BuiltInDsp;
    std::string name;
    std::string libraryName;
    bool isWindowsOnly = false;
    bool isBuiltInActive = false;
    bool isNativeActive = false;
    bool isInstrument = false;
    bool bypassed = false;
    std::string statusNote;
};

struct PluginParamSnapshot {
    uint32_t index = 0;
    uint32_t id = 0;
    std::string name;
    std::string unit;
    std::string displayValue;
    float normalizedValue = 0.0f;
    float defaultNormalized = 0.0f;
    double minPlain = 0.0;
    double maxPlain = 1.0;
    int stepCount = 0;
    bool isToggle = false;
    bool isStepped = false;
    bool isReadOnly = false;
};

struct PluginSlotDetail {
    int slotIndex = 0; // 1..MAX_MIXPLUGINS
    bool occupied = false;
    bool active = false;
    bool isWindowsOnly = false;
    bool isBuiltIn = false;
    bool isInstrument = false;
    PluginInfo::Format format = PluginInfo::BuiltInDsp;
    std::string name;
    std::string libraryName;
    std::string vendor;
    std::string pluginId;
    std::string pluginPath;
    std::string statusNote;
    bool bypassed = false;
    bool masterEffect = false;
    float dryRatio = 0.0f;   // 0 = 100% wet, 1 = 100% dry
    int gain = 10;           // 10 = 1.0x (0..127)
    int mixMode = 0;         // OpenMPT PluginMixMode 0..6
    int outputPlugin = 0;    // 0 = Master, 1..50 = FX slot
    uint32_t latencySamples = 0;
    bool hasNativeGui = false;
    bool nativeGuiOpen = false;
    int currentProgram = 0;
    std::vector<std::string> programs;
    std::vector<PluginParamSnapshot> params;
    std::vector<int> routedChannels;    // 1-based channel indices
    std::vector<int> routedInstruments; // 1-based instrument indices
};

// Built-in OpenMPT DSP plugin descriptor
struct BuiltInDspInfo {
    const char* name;
    const char* libraryName;
    const char* category;
    uint32_t pluginId1;
    uint32_t pluginId2;
};

class PluginHost {
public:
    PluginHost();
    ~PluginHost();

    // Load cached plugin scan results immediately (zero in-process dlopen at startup!)
    void LoadCache();

    // Run out-of-process background scan with 3-second per-plugin timeout & graceful cancellation
    void StartAsyncScan();
    void CancelScan();
    bool IsScanning() const { return m_scanning.load(); }

    // Synchronous scan of a single custom directory (useful for tests & user-added paths)
    std::vector<PluginInfo> ScanDirectorySync(const std::string& dir);

    // Register extra discovered plugins in memory (used by tests & custom directory scans)
    void RegisterPlugins(const std::vector<PluginInfo>& extras);

    // Child-process CLI helpers: probe a single CLAP, LV2, or VST3 binary safely and write descriptor lines to stdout
    static int RunSubprocessClapProbe(const std::string& clapPath);
    static int RunSubprocessLv2Probe(const std::string& lv2SoPath);
    static int RunSubprocessVst3Probe(const std::string& vst3SoPath);

    std::vector<PluginInfo> DiscoveredPlugins() const;
    bool FindPluginByIdOrPath(PluginInfo::Format fmt, const std::string& id, const std::string& pathHint, PluginInfo& out) const;

    static const std::vector<BuiltInDspInfo>& BuiltInDspCatalog();
    static const char* FormatName(PluginInfo::Format fmt);

    // Global pointer to active PluginHost instance for OpenMPT CreateMixPluginProc fallback lookups
    static void SetGlobalInstance(PluginHost* host);
    static PluginHost* GlobalInstance();

private:
    void ScanWorker();
    void ScanClapDirIsolated(const std::string& dir, std::vector<PluginInfo>& out);
    void ScanLv2Dir(const std::string& dir, std::vector<PluginInfo>& out);
    void ScanVst3DirIsolated(const std::string& dir, std::vector<PluginInfo>& out);
    void SaveCache(const std::vector<PluginInfo>& list);

    mutable std::mutex m_mutex;
    std::vector<PluginInfo> m_plugins;
    std::atomic<bool> m_scanning{false};
    std::atomic<bool> m_cancel{false};
    std::thread m_worker;
};

} // namespace kobaltrak
