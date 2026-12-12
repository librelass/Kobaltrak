#pragma once

#include "font_manager.h"
#include "module_doc.h"

#include <functional>

namespace kobaltrak {

struct SampleEditorState {
    int selectedSample = 1;
    float zoom = 1.0f;
};

struct InstrumentEditorState {
    int selectedInstrument = 1;
    int activeEnvTab = 0; // 0=Volume, 1=Panning, 2=Pitch/Filter
    int draggingPoint = -1;
    int mapTargetSample = 1;
};

class SampleInstUI {
public:
    static void DrawSamplesTab(ModuleDoc& doc, const FontSet& fonts, SampleEditorState& state,
                               const std::function<void(int)>& onLoadSample,
                               const std::function<void(int)>& onSaveSample);
    static void DrawInstrumentsTab(ModuleDoc& doc, const FontSet& fonts, InstrumentEditorState& state,
                                   const std::function<void(int)>& onOpenPluginSlot = nullptr);
};

} // namespace kobaltrak
