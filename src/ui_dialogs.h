#pragma once

#include "app_paths.h"
#include "audio_engine.h"
#include "font_manager.h"
#include "midi_io.h"
#include "module_doc.h"
#include "plugin_host.h"

#include <functional>
#include <string>
#include <vector>

namespace kobaltrak {

struct ExampleSongEntry {
    std::string filename;
    std::string fullPath;
};

enum class FileDialogMode {
    OpenModule,
    SaveModule,
    LoadSample,
    SaveSampleWav
};

struct DialogState {
    bool showQuickStart = false;
    bool showSetup = false;
    bool showStreamExport = false;
    bool showPluginInspector = false;
    bool showChannelManager = false;
    bool showSystemInfo = false;
    bool showShortcuts = false;
    bool showAbout = false;
    bool showFileDialog = false;
    FileDialogMode fileDialogMode = FileDialogMode::OpenModule;
    bool fileDialogCompatExport = false;
    int fileDialogTargetSample = 1;

    std::string fileDialogDir;
    char fileDialogDirBuf[512] = {};
    char fileDialogNameBuf[256] = {};
    int fileDialogFilterIdx = 0;
    bool showOverwriteConfirm = false;
    std::string pendingOverwritePath;

    // Unsaved changes confirmation modal & post-save continuation
    bool showUnsavedConfirm = false;
    std::function<void()> pendingDiscardAction;
    std::function<void()> pendingPostSaveAction;

    char quickStartFilter[128] = {};

    // Cached device list per selected audio backend in Setup
    std::string cachedAudioBackend;
    std::vector<std::string> cachedAudioDevices;

    ExportOptions exportOpts;
    char exportPathBuf[512] = {};
    bool wasExporting = false;

    std::string licenseText;
    std::string oflText;
};

class DialogsUI {
public:
    static std::vector<ExampleSongEntry> ListBundledExamples();

    static void DrawAll(DialogState& ds,
                        ModuleDoc& doc,
                        AudioEngine& audio,
                        MidiIO& midi,
                        PluginHost& plugins,
                        AppConfig& cfg,
                        const FontSet& fonts,
                        const std::vector<ExampleSongEntry>& examples,
                        const std::string& displayDriver,
                        float dpiScale,
                        const std::function<void(const std::string&)>& onRequestOpenModule,
                        const std::function<void(const std::string&)>& onOpenModuleDirect,
                        const std::function<void(const std::string&)>& onRequestNewModule,
                        const std::function<void(std::function<void()>)>& onSaveThen,
                        const std::function<void(int)>& onOpenPluginSlot,
                        const std::function<void(const std::string&)>& onNotify);
};

} // namespace kobaltrak
