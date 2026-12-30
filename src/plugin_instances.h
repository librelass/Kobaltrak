#pragma once

#include "plugin_host.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace OpenMPT {
class CSoundFile;
class IMixPlugin;
struct SNDMIXPLUGIN;
}

namespace kobaltrak {

// Kobaltrak native Linux plugin magic IDs stored in SNDMIXPLUGININFO::dwPluginId1
inline constexpr int32_t kClapMagic = 0x434C4150; // 'CLAP'
inline constexpr int32_t kLv2Magic  = 0x4C563250; // 'LV2P'
inline constexpr int32_t kVst3Magic = 0x56535433; // 'VST3'

// Parsed LV2 bundle metadata (pure C++ Turtle parser — zero GPL/LGPL dependencies)
struct Lv2ScalePoint {
    std::string label;
    float value = 0.0f;
};

struct Lv2PortDesc {
    uint32_t index = 0;
    std::string symbol;
    std::string name;
    enum Kind { AudioIn, AudioOut, ControlIn, ControlOut, AtomIn, AtomOut, CvIn, CvOut, Unknown } kind = Unknown;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float defaultVal = 0.0f;
    bool isToggle = false;
    bool isInteger = false;
    bool isLogarithmic = false;
    bool isEnumeration = false;
    std::string unit;
    std::vector<Lv2ScalePoint> scalePoints;
};

struct Lv2UiDesc {
    std::string uri;
    std::string binaryPath;
    bool isX11 = false;
    std::vector<std::string> requiredFeatures;
};

struct Lv2PluginDesc {
    std::string uri;
    std::string name;
    std::string vendor;
    std::string bundleDir;
    std::string binaryPath;
    bool isInstrument = false;
    std::vector<std::string> requiredFeatures;
    std::vector<Lv2UiDesc> uis;
    std::vector<Lv2PortDesc> ports;
};

// Parse all LV2 plugin descriptions in a .lv2 bundle directory
std::vector<Lv2PluginDesc> ParseLv2Bundle(const std::string& bundleDir);

// Check whether an LV2 requiredFeature URI is satisfied by Kobaltrak's LV2 DSP/UI host
bool IsSupportedLv2Feature(const std::string& uri);
bool IsSupportedLv2UiFeature(const std::string& uri);

// Dynamic libX11 safety helpers (zero DT_NEEDED on libX11):
// Call InitX11HostSafety() before SDL_Init() and InstallNonFatalX11ErrorHandler() after SDL_Init().
void InitX11HostSafety();
void InstallNonFatalX11ErrorHandler();

// Hash string to deterministic 32-bit pluginId2
uint32_t HashPluginId(const std::string& s);

// Encode/decode KBP1 plugin state envelope stored in SNDMIXPLUGIN::pluginData
struct NativeStateEnvelope {
    PluginInfo::Format format = PluginInfo::CLAP;
    std::string path;
    std::string id;
    std::vector<uint8_t> nativeState;
};

std::vector<std::byte> EncodeNativeStateEnvelope(const NativeStateEnvelope& env);
bool DecodeNativeStateEnvelope(const std::vector<std::byte>& data, NativeStateEnvelope& out);

// Common interface for Kobaltrak's hosted native Linux plugins (CLAP, LV2, VST3)
class INativeMixPlugin {
public:
    virtual ~INativeMixPlugin() = default;

    virtual PluginInfo::Format NativeFormat() const = 0;
    virtual std::string PluginId() const = 0;
    virtual std::string PluginPath() const = 0;
    virtual std::string PluginName() const = 0;
    virtual std::string PluginVendor() const = 0;

    virtual std::vector<PluginParamSnapshot> QueryParameters() = 0;
    virtual bool SetNormalizedParameter(uint32_t paramIndex, float normVal) = 0;
    virtual bool ResetParameterToDefault(uint32_t paramIndex) = 0;

    virtual std::vector<std::string> QueryPrograms() = 0;

    virtual bool HasNativeGui() const = 0;
    virtual bool IsNativeGuiOpen() const = 0;
    virtual bool OpenNativeGui(const std::string& title) = 0;
    virtual void CloseNativeGui() = 0;
    virtual void PumpNativeGui() = 0;

    virtual void SendRawMidi(uint8_t status, uint8_t data1, uint8_t data2) = 0;
};

// Create and attach a native CLAP/LV2/VST3 plugin directly from PluginInfo into a SNDMIXPLUGIN slot
bool InstantiateNativePlugin(const PluginInfo& info, OpenMPT::SNDMIXPLUGIN& mixPlugin,
                             OpenMPT::CSoundFile& sndFile, std::string& outError,
                             bool preserveSlotSettings = false);

// Called by OpenMPT's CreateMixPluginProc when loading saved modules / export clones
bool CreateNativeMixPluginFromSlot(OpenMPT::SNDMIXPLUGIN& mixPlugin, OpenMPT::CSoundFile& sndFile);

// Cast helper to check if an IMixPlugin is a Kobaltrak native plugin (CLAP/LV2/VST3)
INativeMixPlugin* AsNativeMixPlugin(OpenMPT::IMixPlugin* plug);

// Query human-readable parameter snapshots for ANY OpenMPT IMixPlugin (both native CLAP/LV2/VST3 and built-in DSP/DMO!)
std::vector<PluginParamSnapshot> QueryAnyPluginParameters(OpenMPT::IMixPlugin* plug, const OpenMPT::SNDMIXPLUGIN& slot);
bool ResetAnyPluginParameter(OpenMPT::IMixPlugin* plug, const OpenMPT::SNDMIXPLUGIN& slot, uint32_t paramIndex);

} // namespace kobaltrak
