#pragma once

#include "app_paths.h"
#include "audio_engine.h"
#include "font_manager.h"
#include "midi_io.h"
#include "module_doc.h"
#include "plugin_host.h"
#include "ui_dialogs.h"
#include "ui_pattern_editor.h"
#include "ui_plugins.h"
#include "ui_sample_inst.h"

#include <functional>
#include <string>
#include <vector>

namespace kobaltrak {

class KobaltrakUI {
public:
    KobaltrakUI(ModuleDoc& doc, AudioEngine& audio, MidiIO& midi, PluginHost& plugins,
                AppConfig& cfg, FontSet& fonts, const std::string& displayDriver, float dpiScale);

    void LoadInitialModule(const std::string& pathOrEmpty);
    bool OpenModule(const std::string& path);

    // Dirty-state-guarded entry points (used by menus, shortcuts, dialogs, and OS drag-and-drop)
    void RequestOpenModule(const std::string& pathOrEmptyForDialog);
    void RequestNewModule(const std::string& typeExt);
    void RequestClose();

    void SetInitialTab(int tabIdx) { m_pendingTab = tabIdx; }
    void OpenDialogByName(const std::string& name);
    void OpenPluginSlot(int slotIdx, bool floating = false);
    void SetDpiScale(float scale) { m_dpiScale = scale; }

    std::string DesiredWindowTitle() const;

    // Returns false if the application should exit
    bool DrawFrame(int windowW, int windowH);

private:
    void ConfirmDiscardThen(std::function<void()> action);
    void TriggerSave(bool saveAs, bool compatExport, std::function<void()> postSaveAction = nullptr);
    void ProcessGlobalShortcuts();
    void ProcessIncomingMidi();
    void DrawMenuBar();
    void DrawMainToolbar(const PlaybackSnapshot& snap);
    void DrawTreeBrowser(const PlaybackSnapshot& snap);
    void DrawGeneralTab(const PlaybackSnapshot& snap);
    void DrawCommentsTab();
    void DrawStatusBar(const PlaybackSnapshot& snap);

    ModuleDoc& m_doc;
    AudioEngine& m_audio;
    MidiIO& m_midi;
    PluginHost& m_plugins;
    AppConfig& m_cfg;
    FontSet& m_fonts;
    std::string m_displayDriver;
    float m_dpiScale = 1.0f;

    std::vector<ExampleSongEntry> m_examples;
    PatternEditorState m_patState;
    SampleEditorState m_smpState;
    InstrumentEditorState m_insState;
    PluginsUIState m_pluginsUI;
    DialogState m_dialogs;

    int m_activeTab = 1; // 0=General, 1=Patterns, 2=Samples, 3=Instruments, 4=Comments, 5=Plugins
    int m_pendingTab = 1;
    bool m_requestExit = false;
    float m_treeWidth = 236.0f;
    std::string m_statusNotice;
    double m_lastTapTime = 0.0;
};

} // namespace kobaltrak
