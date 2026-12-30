#pragma once

#include "font_manager.h"
#include "module_doc.h"
#include "plugin_host.h"

#include <functional>
#include <set>
#include <string>

namespace kobaltrak {

struct PluginsUIState {
    int selectedSlot = 1; // 1..50
    char paramFilter[128] = {};
    char pickerFilter[128] = {};
    int pickerFormatTab = 0; // 0=All, 1=Built-in DSP, 2=CLAP, 3=LV2, 4=VST3
    bool showAddPicker = false;
    int pickerTargetSlot = 0; // 0 = auto next free slot, 1..50 = replace specific slot
    bool autoAssignSynthInst = true;  // Auto-create dedicated Instrument (MIDI Ch 1) when loading a Synth
    bool autoRouteEffectMaster = false; // Optionally enable Master FX automatically when loading an Effect
    bool showEffectAudition = false;  // Allow optional MIDI audition bar on non-instrument native plugins
    int auditionOctave = 4;
    int heldAuditionNote = -1;
    int heldAuditionSlot = 0;
    std::set<int> floatingEditorSlots; // 1-based slots detached as floating parameter windows
    char customScanDir[256] = {};
};

class PluginsUI {
public:
    static void DrawPluginsTab(ModuleDoc& doc, PluginHost& host, const FontSet& fonts,
                               PluginsUIState& state,
                               const std::function<void(const std::string&)>& onNotify);

    static void DrawFloatingEditors(ModuleDoc& doc, PluginHost& host, const FontSet& fonts,
                                    PluginsUIState& state,
                                    const std::function<void(const std::string&)>& onNotify);

    static void DrawPluginPickerModal(ModuleDoc& doc, PluginHost& host, const FontSet& fonts,
                                      PluginsUIState& state,
                                      const std::function<void(const std::string&)>& onNotify);
};

} // namespace kobaltrak
