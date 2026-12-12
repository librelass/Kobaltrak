#include "ui_dialogs.h"
#include "theme.h"

#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace kobaltrak {

namespace {

std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string ToLowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

void CenterDialogInViewport(float prefW, float prefH, bool alwaysCenter = false) {
    ImVec2 disp = ImGui::GetIO().DisplaySize;
    static ImVec2 s_lastDisp(0, 0);
    bool dispChanged = (std::fabs(disp.x - s_lastDisp.x) > 2.0f || std::fabs(disp.y - s_lastDisp.y) > 2.0f);
    if (dispChanged) s_lastDisp = disp;

    ImVec2 maxSz(std::max(320.0f, disp.x - 36.0f), std::max(260.0f, disp.y - 56.0f));
    ImVec2 sz(std::min(prefW, maxSz.x), std::min(prefH, maxSz.y));
    ImGuiCond cond = (alwaysCenter || dispChanged) ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowSizeConstraints(ImVec2(300.0f, 220.0f), maxSz);
    ImGui::SetNextWindowSize(sz, cond);
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), cond, ImVec2(0.5f, 0.5f));
}

bool MatchesModuleFilter(const std::string& extLower, int filterIdx) {
    switch (filterIdx) {
        case 0: return extLower == ".mptm" || extLower == ".it" || extLower == ".xm" || extLower == ".s3m" || extLower == ".mod" || extLower == ".umx";
        case 1: return extLower == ".mptm";
        case 2: return extLower == ".it";
        case 3: return extLower == ".xm";
        case 4: return extLower == ".s3m";
        case 5: return extLower == ".mod";
        default: return true;
    }
}

bool MatchesSampleFilter(const std::string& extLower, int filterIdx) {
    switch (filterIdx) {
        case 0: return extLower == ".wav" || extLower == ".flac" || extLower == ".ogg" || extLower == ".opus" ||
                       extLower == ".aiff" || extLower == ".aif" || extLower == ".its" || extLower == ".s3i" || extLower == ".iff";
        case 1: return extLower == ".wav";
        case 2: return extLower == ".flac";
        case 3: return extLower == ".ogg" || extLower == ".opus";
        default: return true;
    }
}

} // namespace

std::vector<ExampleSongEntry> DialogsUI::ListBundledExamples() {
    std::vector<ExampleSongEntry> out;
    std::string dir = AppPaths::ExampleSongsDir();
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = ToLowerStr(entry.path().extension().string());
        if (ext == ".mptm" || ext == ".it" || ext == ".xm" || ext == ".s3m" || ext == ".mod") {
            out.push_back({entry.path().filename().string(), entry.path().string()});
        }
    }
    std::sort(out.begin(), out.end(), [](const ExampleSongEntry& a, const ExampleSongEntry& b) {
        return ToLowerStr(a.filename) < ToLowerStr(b.filename);
    });
    return out;
}

void DialogsUI::DrawAll(DialogState& ds,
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
                        const std::function<void(const std::string&)>& onNotify) {

    // Notify when background export finishes
    bool nowExporting = doc.IsExporting();
    if (ds.wasExporting && !nowExporting) {
        std::string msg = doc.ExportStatusMessage();
        if (!msg.empty()) onNotify(msg);
    }
    ds.wasExporting = nowExporting;

    // 1. Quick Start / Example Songs (every destructive switch goes through dirty-state guard!)
    if (ds.showQuickStart) {
        CenterDialogInViewport(620, 470);
        if (ImGui::Begin("Example Songs", &ds.showQuickStart, ImGuiWindowFlags_NoCollapse)) {
            if (ImGui::Button("New Module")) {
                ds.showQuickStart = false;
                if (onRequestNewModule) onRequestNewModule("mptm");
            }
            ImGui::SameLine();
            if (ImGui::Button("Open...")) {
                ds.showQuickStart = false;
                if (onRequestOpenModule) onRequestOpenModule("");
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##FilterEx", "Filter example songs...", ds.quickStartFilter, sizeof(ds.quickStartFilter));

            ImGui::Separator();
            std::string flt = ToLowerStr(ds.quickStartFilter);

            ImGui::BeginChild("ExampleListScroll", ImVec2(0, -34), true);
            if (!cfg.recentFiles.empty()) {
                if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
                ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Recent Files");
                if (fonts.uiBold) ImGui::PopFont();
                for (const auto& rf : cfg.recentFiles) {
                    if (!flt.empty() && ToLowerStr(rf).find(flt) == std::string::npos) continue;
                    if (ImGui::Selectable((fs::path(rf).filename().string() + "##rec_" + rf).c_str())) {
                        ds.showQuickStart = false;
                        if (onRequestOpenModule) onRequestOpenModule(rf);
                    }
                }
                ImGui::Separator();
            }

            if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Example Songs (%u)", unsigned(examples.size()));
            if (fonts.uiBold) ImGui::PopFont();
            for (const auto& ex : examples) {
                if (!flt.empty() && ToLowerStr(ex.filename).find(flt) == std::string::npos) continue;
                if (ImGui::Selectable(ex.filename.c_str())) {
                    ds.showQuickStart = false;
                    if (onRequestOpenModule) onRequestOpenModule(ex.fullPath);
                }
            }
            ImGui::EndChild();

            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showQuickStart = false;
        }
        ImGui::End();
    }

    // 2. Setup / Preferences Dialog
    if (ds.showSetup) {
        CenterDialogInViewport(660, 450);
        if (ImGui::Begin("Preferences", &ds.showSetup, ImGuiWindowFlags_NoCollapse)) {
            if (ImGui::BeginTabBar("SetupTabs")) {
                if (ImGui::BeginTabItem("Audio")) {
                    auto backends = audio.EnumerateBackends();
                    if (ImGui::BeginCombo("Audio Backend", cfg.audioBackend.c_str())) {
                        for (const auto& b : backends) {
                            bool sel = (cfg.audioBackend == b);
                            if (ImGui::Selectable(b.c_str(), sel)) {
                                if (cfg.audioBackend != b) {
                                    cfg.audioBackend = b;
                                    cfg.audioDevice = "Default";
                                    ds.cachedAudioBackend.clear(); // probes non-active backend out-of-process, zero audio glitch!
                                }
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }

                    if (ds.cachedAudioBackend != cfg.audioBackend) {
                        ds.cachedAudioBackend = cfg.audioBackend;
                        ds.cachedAudioDevices = audio.EnumerateDevices(cfg.audioBackend);
                    }
                    if (ImGui::BeginCombo("Output Device", cfg.audioDevice.c_str())) {
                        for (const auto& d : ds.cachedAudioDevices) {
                            bool sel = (cfg.audioDevice == d);
                            if (ImGui::Selectable(d.c_str(), sel)) cfg.audioDevice = d;
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Refresh")) {
                        ds.cachedAudioDevices = audio.EnumerateDevices(cfg.audioBackend);
                    }

                    if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
                    const int rates[] = {8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
                    char rateLbl[32];
                    std::snprintf(rateLbl, sizeof(rateLbl), "%d Hz", cfg.sampleRate);
                    if (ImGui::BeginCombo("Sample Rate", rateLbl)) {
                        for (int r : rates) {
                            char opt[32]; std::snprintf(opt, sizeof(opt), "%d Hz", r);
                            if (ImGui::Selectable(opt, cfg.sampleRate == r)) cfg.sampleRate = r;
                        }
                        ImGui::EndCombo();
                    }

                    const int bufs[] = {64, 128, 256, 512, 1024, 2048};
                    char bufLbl[64];
                    std::snprintf(bufLbl, sizeof(bufLbl), "%d frames (%.1f ms)", cfg.bufferFrames, 1000.0 * cfg.bufferFrames / std::max(1, cfg.sampleRate));
                    if (ImGui::BeginCombo("Buffer Size", bufLbl)) {
                        for (int b : bufs) {
                            char opt[64];
                            std::snprintf(opt, sizeof(opt), "%d frames (%.1f ms)", b, 1000.0 * b / std::max(1, cfg.sampleRate));
                            if (ImGui::Selectable(opt, cfg.bufferFrames == b)) cfg.bufferFrames = b;
                        }
                        ImGui::EndCombo();
                    }
                    if (fonts.uiTabular) ImGui::PopFont();

                    const char* interpNames[] = {"Nearest (No Interpolation)", "Linear", "Cubic Spline", "8-tap Windowed Sinc"};
                    int interpIdx = (cfg.interpolationFilter <= 1) ? 0 : (cfg.interpolationFilter <= 2 ? 1 : (cfg.interpolationFilter <= 4 ? 2 : 3));
                    if (ImGui::Combo("Resampling", &interpIdx, interpNames, 4)) {
                        const int map[] = {1, 2, 4, 8};
                        cfg.interpolationFilter = map[interpIdx];
                    }

                    ImGui::SliderInt("Stereo Separation (%)", &cfg.stereoSeparation, 0, 200);
                    ImGui::Separator();
                    ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Active Driver: %s (%s)",
                                       audio.ActiveDriverName().c_str(), audio.IsRunning() ? "Running" : "Stopped");
                    if (!audio.LastError().empty()) {
                        ImGui::TextColored(theme::Hex(theme::HEX_CLIP_ERROR), "Notice: %s", audio.LastError().c_str());
                    }

                    if (ImGui::Button("Apply & Restart Audio")) {
                        AudioSettings as{cfg.audioBackend, cfg.audioDevice, cfg.sampleRate, cfg.bufferFrames};
                        bool ok = audio.Restart(as);
                        doc.SetMixerOptions(audio.CurrentSettings().sampleRate, cfg.interpolationFilter, cfg.stereoSeparation);
                        AppPaths::SaveConfig(cfg);
                        ds.cachedAudioBackend.clear();
                        onNotify(ok ? ("Audio active on " + audio.ActiveDriverName()) : ("Audio error: " + audio.LastError()));
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("MIDI")) {
                    const char* midiBackends[] = {"ALSA Sequencer", "PipeWire MIDI", "JACK MIDI"};
                    if (ImGui::BeginCombo("Preferred Subsystem", cfg.midiBackend.c_str())) {
                        for (const char* mb : midiBackends) {
                            if (ImGui::Selectable(mb, cfg.midiBackend == mb)) cfg.midiBackend = mb;
                        }
                        ImGui::EndCombo();
                    }

                    if (ImGui::Button("Rescan Ports")) {
                        midi.RefreshPorts();
                    }
                    ImGui::SameLine();
                    ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", midi.StatusText().c_str());

                    if (ImGui::BeginCombo("MIDI Input", cfg.midiInputPort.c_str())) {
                        if (ImGui::Selectable("None", cfg.midiInputPort == "None")) {
                            cfg.midiInputPort = "None";
                            midi.Close();
                            AppPaths::SaveConfig(cfg);
                        }
                        for (const auto& p : midi.InputPorts()) {
                            std::string label = "[" + p.backend + "] " + p.name;
                            if (ImGui::Selectable(label.c_str(), cfg.midiInputPort == p.name)) {
                                cfg.midiInputPort = p.name;
                                cfg.midiBackend = p.backend;
                                midi.OpenInput(p.backend, p.name);
                                AppPaths::SaveConfig(cfg);
                            }
                        }
                        ImGui::EndCombo();
                    }

                    ImGui::Separator();
                    ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Detected MIDI Outputs (%u)", unsigned(midi.OutputPorts().size()));
                    for (const auto& p : midi.OutputPorts()) {
                        ImGui::BulletText("[%s] %s", p.backend.c_str(), p.name.c_str());
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Appearance")) {
                    ImGui::Text("Color Palette: Catppuccin Mocha Blue");
                    ImGui::Text("Interface Font: Google Sans Flex");
                    ImGui::Separator();
                    ImGui::Text("Display Server: %s", displayDriver.c_str());
                    ImGui::Text("UI Scale: %.0f%%", dpiScale * 100.0f);
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Directories")) {
                    ImGui::Text("Configuration:  %s", AppPaths::ConfigDir().c_str());
                    ImGui::Text("User Data:      %s", AppPaths::DataDir().c_str());
                    ImGui::Text("Cache:          %s", AppPaths::CacheDir().c_str());
                    ImGui::Separator();
                    ImGui::Text("Example Songs:  %s", AppPaths::ExampleSongsDir().c_str());
                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }
        }
        ImGui::End();
    }

    // 3. Stream Export Dialog (with properly applied status text color!)
    if (ds.showStreamExport) {
        CenterDialogInViewport(560, 355);
        if (ImGui::Begin("Export Audio", &ds.showStreamExport, ImGuiWindowFlags_NoCollapse)) {
            bool busy = doc.IsExporting();
            if (busy) ImGui::BeginDisabled();

            const char* fmtNames[] = {
                "WAV (16-bit PCM)",
                "WAV (24-bit PCM)",
                "WAV (32-bit IEEE Float)",
                "FLAC (16-bit Lossless)",
                "OGG Vorbis",
                "Opus (OggOpus)"
            };
            const char* fmtExts[] = {".wav", ".wav", ".wav", ".flac", ".ogg", ".opus"};
            int fmtIdx = static_cast<int>(ds.exportOpts.format);
            if (ImGui::Combo("Format", &fmtIdx, fmtNames, 6)) {
                ds.exportOpts.format = static_cast<ExportFormat>(fmtIdx);
                fs::path p(ds.exportPathBuf);
                if (!p.empty()) {
                    p.replace_extension(fmtExts[fmtIdx]);
                    std::snprintf(ds.exportPathBuf, sizeof(ds.exportPathBuf), "%s", p.string().c_str());
                }
            }

            if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
            const int rates[] = {44100, 48000, 96000};
            char rl[32]; std::snprintf(rl, sizeof(rl), "%d Hz", ds.exportOpts.sampleRate);
            if (ImGui::BeginCombo("Sample Rate", rl)) {
                for (int r : rates) {
                    char o[32]; std::snprintf(o, sizeof(o), "%d Hz", r);
                    if (ImGui::Selectable(o, ds.exportOpts.sampleRate == r)) ds.exportOpts.sampleRate = r;
                }
                ImGui::EndCombo();
            }
            ImGui::InputInt("Loop Count", &ds.exportOpts.loopCount);
            ds.exportOpts.loopCount = std::clamp(ds.exportOpts.loopCount, 0, 8);
            if (ds.exportOpts.format == ExportFormat::OGG_VORBIS || ds.exportOpts.format == ExportFormat::OPUS) {
                ImGui::SliderInt("Bitrate (kbps)", &ds.exportOpts.bitrateKbps, 64, 320);
            }
            if (fonts.uiTabular) ImGui::PopFont();

            ImGui::Checkbox("Normalize Peak Output", &ds.exportOpts.normalize);
            ImGui::InputText("Output File", ds.exportPathBuf, sizeof(ds.exportPathBuf));

            if (busy) ImGui::EndDisabled();

            if (busy) {
                float prog = doc.ExportProgress();
                char progLbl[32];
                std::snprintf(progLbl, sizeof(progLbl), "%.0f%%", prog * 100.0f);
                ImGui::ProgressBar(prog, ImVec2(-1, 20), progLbl);
            } else {
                std::string st = doc.ExportStatusMessage();
                if (!st.empty()) {
                    ImVec4 col = doc.ExportLastSucceeded() ? theme::Hex(theme::HEX_COL_INST) : theme::Hex(theme::HEX_CLIP_ERROR);
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    ImGui::TextWrapped("%s", st.c_str());
                    ImGui::PopStyleColor();
                }
            }

            ImGui::Separator();
            if (!busy) {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.30f));
                if (ImGui::Button("Export", ImVec2(120, 0))) {
                    doc.StartAsyncExport(ds.exportPathBuf, ds.exportOpts);
                }
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_CLIP_ERROR, 0.35f));
                if (ImGui::Button("Cancel Export", ImVec2(140, 0))) {
                    doc.CancelAsyncExport();
                }
                ImGui::PopStyleColor();
            }
            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showStreamExport = false;
        }
        ImGui::End();
    }

    // 4. Plugin Manager Dialog (direct load into FX slots + parameter UI launch!)
    if (ds.showPluginInspector) {
        CenterDialogInViewport(760, 490);
        if (ImGui::Begin("Plugin Manager", &ds.showPluginInspector, ImGuiWindowFlags_NoCollapse)) {
            bool scanning = plugins.IsScanning();
            if (scanning) ImGui::BeginDisabled();
            if (ImGui::Button("Rescan Plugins")) {
                plugins.StartAsyncScan();
            }
            if (scanning) ImGui::EndDisabled();

            auto discovered = plugins.DiscoveredPlugins();
            ImGui::SameLine();
            if (scanning) {
                ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Scanning CLAP / LV2 / VST3 paths in background...");
            } else {
                ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%u installed native plugin(s) + %u built-in OpenMPT DSPs",
                                   unsigned(discovered.size()), unsigned(PluginHost::BuiltInDspCatalog().size()));
            }
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_SUBTEXT0));
            ImGui::TextWrapped("Native Linux CLAP, LV2, and VST3 synthesizers/effects and OpenMPT built-in DSPs can be loaded directly into FX01..FX50.");
            ImGui::PopStyleColor();

            auto slots = doc.InspectPluginSlots();
            if (!slots.empty()) {
                ImGui::Separator();
                if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
                ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Active Module Effect Slots");
                if (fonts.uiBold) ImGui::PopFont();
                for (const auto& s : slots) {
                    ImGui::PushID(s.slotIndex);
                    ImVec4 col = s.isWindowsOnly ? theme::Hex(theme::HEX_COL_EFFECT) : theme::Hex(theme::HEX_COL_INST);
                    if (ImGui::SmallButton("Edit")) {
                        if (onOpenPluginSlot) onOpenPluginSlot(s.slotIndex);
                        ds.showPluginInspector = false;
                    }
                    ImGui::SameLine(0, 6);
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    ImGui::TextWrapped("FX%02d [%s]: %s — %s",
                                       s.slotIndex, PluginHost::FormatName(s.format),
                                       (s.name.empty() ? s.libraryName : s.name).c_str(), s.statusNote.c_str());
                    ImGui::PopStyleColor();
                    ImGui::PopID();
                }
            }

            ImGui::Separator();
            ImGui::BeginChild("PluginTableArea", ImVec2(0, -34), true);
            if (ImGui::BeginTable("PluginsTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
                ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthFixed, 60);
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Vendor");
                ImGui::TableSetupColumn("Path");
                ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 64);
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < discovered.size(); ++i) {
                    const auto& p = discovered[i];
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::TableNextColumn(); ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%s", PluginHost::FormatName(p.format));
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(p.name.c_str());
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(p.vendor.c_str());
                    ImGui::TableNextColumn(); ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", p.path.c_str());
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("Load")) {
                        int freeSlot = doc.FindFreePluginSlot();
                        std::string err;
                        if (freeSlot > 0 && doc.LoadNativePluginIntoSlot(freeSlot, p, err)) {
                            onNotify("Loaded " + p.name + " into FX" + std::to_string(freeSlot));
                            if (onOpenPluginSlot) onOpenPluginSlot(freeSlot);
                            ds.showPluginInspector = false;
                        } else {
                            onNotify(freeSlot <= 0 ? "All plugin slots full" : ("Load failed: " + err));
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (discovered.empty() && !scanning) {
                ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_SUBTEXT0));
                ImGui::TextWrapped("No CLAP, LV2, or VST3 plugins detected in standard Linux directories (~/.clap, /usr/lib/clap, ~/.lv2, /usr/lib/lv2, ~/.vst3, /usr/lib/vst3). Open the Plugins tab to load built-in OpenMPT DSP effects or scan a custom plugin folder.");
                ImGui::PopStyleColor();
            }
            ImGui::EndChild();
            if (ImGui::Button("Open Plugins Tab")) {
                if (onOpenPluginSlot) onOpenPluginSlot(0);
                ds.showPluginInspector = false;
            }
            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showPluginInspector = false;
        }
        ImGui::End();
    }

    // 5. Channel Manager Dialog (with Solo + FX Slot routing!)
    if (ds.showChannelManager) {
        CenterDialogInViewport(720, 430);
        if (ImGui::Begin("Channel Manager", &ds.showChannelManager, ImGuiWindowFlags_NoCollapse)) {
            GeneralViewData gv = doc.GetGeneralSnapshot();
            auto plugSlots = doc.InspectPluginSlots();
            if (gv.valid) {
                if (ImGui::Button("Unmute All")) doc.UnmuteAllChannels();
                ImGui::Separator();
                if (ImGui::BeginTable("ChnMgrTbl", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
                    ImGui::TableSetupColumn("Ch", ImGuiTableColumnFlags_WidthFixed, 38);
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 130);
                    ImGui::TableSetupColumn("M / S", ImGuiTableColumnFlags_WidthFixed, 72);
                    ImGui::TableSetupColumn("Volume");
                    ImGui::TableSetupColumn("Panning");
                    ImGui::TableSetupColumn("FX Slot", ImGuiTableColumnFlags_WidthFixed, 108);
                    ImGui::TableHeadersRow();
                    for (int c = 0; c < gv.numChannels; ++c) {
                        ImGui::TableNextRow();
                        ImGui::PushID(c);
                        ImGui::TableNextColumn();
                        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
                        ImGui::Text("%02d", c + 1);
                        if (fonts.uiTabular) ImGui::PopFont();
                        ImGui::TableNextColumn();
                        char nbuf[32] = {};
                        std::snprintf(nbuf, sizeof(nbuf), "%s", gv.channels[c].name.c_str());
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::InputText("##cn", nbuf, sizeof(nbuf))) doc.SetChannelName(c, nbuf);
                        ImGui::TableNextColumn();
                        bool m = gv.channels[c].muted;
                        if (ImGui::Checkbox("##cm", &m)) doc.SetChannelMute(c, m);
                        ImGui::SameLine(0, 4);
                        if (ImGui::SmallButton("S")) doc.SoloChannel(c);
                        ImGui::TableNextColumn();
                        int vol = gv.channels[c].volume;
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::SliderInt("##cv", &vol, 0, 64)) doc.SetChannelVolume(c, vol);
                        ImGui::TableNextColumn();
                        int pan = gv.channels[c].panning;
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::SliderInt("##cp", &pan, 0, 256)) doc.SetChannelPanning(c, pan);
                        ImGui::TableNextColumn();
                        int curFx = gv.channels[c].mixPlugin;
                        char fxLbl[24];
                        if (curFx == 0) std::snprintf(fxLbl, sizeof(fxLbl), "None");
                        else std::snprintf(fxLbl, sizeof(fxLbl), "FX%02d", curFx);
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::BeginCombo("##cfx", fxLbl)) {
                            if (ImGui::Selectable("None", curFx == 0)) doc.SetChannelMixPlugin(c, 0);
                            for (const auto& sl : plugSlots) {
                                char opt[64];
                                std::snprintf(opt, sizeof(opt), "FX%02d: %s", sl.slotIndex,
                                              (sl.name.empty() ? sl.libraryName : sl.name).c_str());
                                if (ImGui::Selectable(opt, curFx == sl.slotIndex)) doc.SetChannelMixPlugin(c, sl.slotIndex);
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }
        }
        ImGui::End();
    }

    // 6. File Open / Save Dialog (Modules AND Samples, with post-save continuation!)
    if (ds.showFileDialog) {
        if (ds.fileDialogDir.empty()) {
            const char* h = std::getenv("HOME");
            ds.fileDialogDir = (h && h[0]) ? std::string(h) : "/tmp";
            std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
        }
        bool isSaveMode = (ds.fileDialogMode == FileDialogMode::SaveModule || ds.fileDialogMode == FileDialogMode::SaveSampleWav);
        bool isSampleMode = (ds.fileDialogMode == FileDialogMode::LoadSample || ds.fileDialogMode == FileDialogMode::SaveSampleWav);
        const char* title = "Open Module";
        if (ds.fileDialogMode == FileDialogMode::SaveModule) title = "Save Module";
        else if (ds.fileDialogMode == FileDialogMode::LoadSample) title = "Load Sample";
        else if (ds.fileDialogMode == FileDialogMode::SaveSampleWav) title = "Save Sample as WAV";

        CenterDialogInViewport(680, 470);
        bool openFlag = ds.showFileDialog;
        if (ImGui::Begin(title, &openFlag, ImGuiWindowFlags_NoCollapse)) {
            bool isFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
            if (isFocused && ImGui::IsKeyPressed(ImGuiKey_Escape) && !ds.showOverwriteConfirm) {
                openFlag = false;
            }
            if (isFocused && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
                fs::path p(ds.fileDialogDir);
                if (p.has_parent_path()) {
                    ds.fileDialogDir = p.parent_path().string();
                    std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
                }
            }

            if (ImGui::Button("Up")) {
                fs::path p(ds.fileDialogDir);
                if (p.has_parent_path()) {
                    ds.fileDialogDir = p.parent_path().string();
                    std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Home")) {
                const char* h = std::getenv("HOME");
                if (h) {
                    ds.fileDialogDir = h;
                    std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
                }
            }
            ImGui::SameLine();
            if (!isSaveMode && ImGui::Button(isSampleMode ? "Example Samples" : "Examples")) {
                ds.fileDialogDir = isSampleMode ? (AppPaths::ExampleSongsDir() + "/Samples") : AppPaths::ExampleSongsDir();
                std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##PathBar", ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                std::error_code ec;
                if (fs::is_directory(ds.fileDialogDirBuf, ec)) {
                    ds.fileDialogDir = ds.fileDialogDirBuf;
                }
            }

            auto commitFile = [&](const std::string& full) {
                std::string err;
                if (ds.fileDialogMode == FileDialogMode::SaveModule) {
                    if (doc.SaveToFile(full, ds.fileDialogCompatExport, err)) {
                        onNotify("Saved: " + fs::path(full).filename().string());
                        openFlag = false;
                        auto post = std::move(ds.pendingPostSaveAction);
                        ds.pendingPostSaveAction = nullptr;
                        if (post) post();
                    } else {
                        onNotify("Save failed: " + err);
                    }
                } else if (ds.fileDialogMode == FileDialogMode::OpenModule) {
                    openFlag = false;
                    if (onOpenModuleDirect) onOpenModuleDirect(full);
                } else if (ds.fileDialogMode == FileDialogMode::LoadSample) {
                    if (doc.LoadSampleFromFile(ds.fileDialogTargetSample, full, err)) {
                        onNotify("Loaded sample: " + fs::path(full).filename().string());
                        openFlag = false;
                    } else {
                        onNotify("Sample load failed: " + err);
                    }
                } else if (ds.fileDialogMode == FileDialogMode::SaveSampleWav) {
                    if (doc.SaveSampleToWav(ds.fileDialogTargetSample, full, err)) {
                        onNotify("Saved sample WAV: " + fs::path(full).filename().string());
                        openFlag = false;
                    } else {
                        onNotify("Sample save failed: " + err);
                    }
                }
            };

            auto executeFileAction = [&]() {
                if (ds.fileDialogNameBuf[0] == '\0') return;
                std::string full = (fs::path(ds.fileDialogDir) / ds.fileDialogNameBuf).string();
                if (isSaveMode) {
                    std::error_code fsec;
                    if (fs::exists(full, fsec)) {
                        ds.pendingOverwritePath = full;
                        ds.showOverwriteConfirm = true;
                        ImGui::OpenPopup("Confirm Overwrite");
                    } else {
                        commitFile(full);
                    }
                } else {
                    commitFile(full);
                }
            };

            ImGui::BeginChild("DirListing", ImVec2(0, -96), true);
            std::error_code ec;
            std::vector<fs::directory_entry> dirs, files;
            for (const auto& e : fs::directory_iterator(ds.fileDialogDir, fs::directory_options::skip_permission_denied, ec)) {
                std::string fn = e.path().filename().string();
                if (!fn.empty() && fn[0] == '.') continue;
                if (e.is_directory(ec)) dirs.push_back(e);
                else if (e.is_regular_file(ec)) {
                    std::string ext = ToLowerStr(e.path().extension().string());
                    bool match = isSampleMode ? MatchesSampleFilter(ext, ds.fileDialogFilterIdx)
                                              : MatchesModuleFilter(ext, ds.fileDialogFilterIdx);
                    if (match) files.push_back(e);
                }
            }
            std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });
            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });

            for (const auto& d : dirs) {
                std::string lbl = "[DIR] " + d.path().filename().string();
                if (ImGui::Selectable(lbl.c_str())) {
                    ds.fileDialogDir = d.path().string();
                    std::snprintf(ds.fileDialogDirBuf, sizeof(ds.fileDialogDirBuf), "%s", ds.fileDialogDir.c_str());
                }
            }
            for (const auto& f : files) {
                std::string fn = f.path().filename().string();
                bool sel = (fn == ds.fileDialogNameBuf);
                if (ImGui::Selectable(fn.c_str(), sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                    std::snprintf(ds.fileDialogNameBuf, sizeof(ds.fileDialogNameBuf), "%s", fn.c_str());
                    if (!isSaveMode && ImGui::IsMouseDoubleClicked(0)) {
                        commitFile(f.path().string());
                    }
                }
            }
            ImGui::EndChild();

            if (isSampleMode) {
                const char* sFilters[] = {
                    "Audio Samples (*.wav, *.flac, *.ogg, *.opus, *.aiff, *.its)",
                    "WAV (*.wav)",
                    "FLAC (*.flac)",
                    "OGG / Opus (*.ogg, *.opus)",
                    "All Files (*)"
                };
                ds.fileDialogFilterIdx = std::clamp(ds.fileDialogFilterIdx, 0, 4);
                ImGui::SetNextItemWidth(300);
                ImGui::Combo("Filter", &ds.fileDialogFilterIdx, sFilters, 5);
            } else {
                const char* mFilters[] = {
                    "All Modules (*.mptm, *.it, *.xm, *.s3m, *.mod)",
                    "OpenMPT (*.mptm)",
                    "Impulse Tracker (*.it)",
                    "FastTracker II (*.xm)",
                    "Scream Tracker 3 (*.s3m)",
                    "ProTracker (*.mod)",
                    "All Files (*)"
                };
                ds.fileDialogFilterIdx = std::clamp(ds.fileDialogFilterIdx, 0, 6);
                ImGui::SetNextItemWidth(300);
                ImGui::Combo("Filter", &ds.fileDialogFilterIdx, mFilters, 7);
            }

            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("File name", ds.fileDialogNameBuf, sizeof(ds.fileDialogNameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                executeFileAction();
            }

            if (ImGui::Button(isSaveMode ? "Save" : "Open", ImVec2(110, 0))) {
                executeFileAction();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0))) {
                openFlag = false;
                ds.pendingPostSaveAction = nullptr;
            }

            if (ImGui::BeginPopupModal("Confirm Overwrite", &ds.showOverwriteConfirm, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::Text("File already exists:");
                ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%s", ds.pendingOverwritePath.c_str());
                ImGui::Text("Overwrite this file?");
                ImGui::Separator();
                if (ImGui::Button("Overwrite", ImVec2(110, 0))) {
                    ds.showOverwriteConfirm = false;
                    ImGui::CloseCurrentPopup();
                    commitFile(ds.pendingOverwritePath);
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(100, 0))) {
                    ds.showOverwriteConfirm = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
        ImGui::End();
        if (!openFlag) {
            ds.showFileDialog = false;
            ds.pendingPostSaveAction = nullptr;
        }
    }

    // 7. System Information Dialog
    if (ds.showSystemInfo) {
        CenterDialogInViewport(540, 320);
        if (ImGui::Begin("System Information", &ds.showSystemInfo, ImGuiWindowFlags_NoCollapse)) {
            if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
            ImGui::Text("Audio Driver:     %s (%d Hz, %d frames)",
                        audio.ActiveDriverName().c_str(),
                        audio.CurrentSettings().sampleRate,
                        audio.CurrentSettings().bufferFrames);
            ImGui::Text("MIDI Status:      %s", midi.StatusText().c_str());
            ImGui::Text("Display Server:   %s (%.0f%% scale)", displayDriver.c_str(), dpiScale * 100.0f);
            ImGui::Text("Typography:       Google Sans Flex (%s, tabular figures %s)",
                        fonts.loadedGoogleSansFlex ? "bundled" : "unavailable",
                        fonts.tnumActive ? "active" : "inactive");
            ImGui::Text("Pattern Cell:     %.0f x %.0f px", fonts.cellWidth, fonts.cellHeight);
            if (fonts.uiTabular) ImGui::PopFont();
            ImGui::Separator();
            ImGui::Text("Config Directory: %s", AppPaths::ConfigDir().c_str());
            ImGui::Text("Cache Directory:  %s", AppPaths::CacheDir().c_str());
            ImGui::Text("Assets Directory: %s", AppPaths::ResourceDir().c_str());
            ImGui::Separator();
            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showSystemInfo = false;
        }
        ImGui::End();
    }

    // 8. Unsaved Changes Confirmation Modal (Save continues the pending action automatically!)
    if (ds.showUnsavedConfirm) {
        ImGui::OpenPopup("Unsaved Changes");
        ds.showUnsavedConfirm = false;
    }
    if (ImGui::BeginPopupModal("Unsaved Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("The current module has unsaved changes.");
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Save changes to %s before continuing?", doc.DisplayFileName().c_str());
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.30f));
        if (ImGui::Button("Save", ImVec2(100, 0))) {
            auto cont = std::move(ds.pendingDiscardAction);
            ds.pendingDiscardAction = nullptr;
            ImGui::CloseCurrentPopup();
            if (onSaveThen) onSaveThen(std::move(cont));
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Don't Save", ImVec2(110, 0))) {
            auto act = std::move(ds.pendingDiscardAction);
            ds.pendingDiscardAction = nullptr;
            ImGui::CloseCurrentPopup();
            if (act) act();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) {
            ds.pendingDiscardAction = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 9. Keyboard Shortcuts Reference Dialog (F1)
    if (ds.showShortcuts) {
        CenterDialogInViewport(600, 440);
        if (ImGui::Begin("Keyboard Shortcuts", &ds.showShortcuts, ImGuiWindowFlags_NoCollapse)) {
            if (ImGui::BeginTable("ShortcutsTbl", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, -34))) {
                ImGui::TableSetupColumn("Shortcut", ImGuiTableColumnFlags_WidthFixed, 175);
                ImGui::TableSetupColumn("Action");
                ImGui::TableHeadersRow();
                const std::pair<const char*, const char*> rows[] = {
                    {"F5 / F8", "Play / Pause"},
                    {"F6", "Play from Start"},
                    {"Esc", "Stop Playback & All Notes Off"},
                    {"F9", "Toggle MIDI Record"},
                    {"Ctrl+N / Ctrl+O / Ctrl+S", "New / Open / Save Module"},
                    {"Shift+Ctrl+S", "Save As..."},
                    {"Ctrl+Z / Ctrl+Y", "Undo / Redo Pattern Edit"},
                    {"Ctrl+X / Ctrl+C / Ctrl+V", "Cut / Copy / Paste Block"},
                    {"Ctrl+A / Del", "Select All / Clear Selection"},
                    {"Alt+Q / Alt+A", "Transpose Selection +1 / -1 Semitone"},
                    {"Shift+Alt+Q / Shift+Alt+A", "Transpose Selection +1 / -1 Octave"},
                    {"Insert / Ctrl+Backspace", "Insert / Delete Row in Channel"},
                    {"Z..M / Q..P", "2-Octave Tracker Piano Entry"},
                    {"= / ` / Shift+`", "Key Off (===) / Note Cut (^^^) / Fade (~~~)"},
                    {"Alt+G / Alt+P / Alt+S / Alt+N", "General / Patterns / Samples / Instruments Tab"},
                    {"Alt+X / Shift+F9", "Plugins Tab / Comments Tab"},
                    {"Ctrl+F1 / Ctrl+F2 / F1", "Preferences / Toggle Explorer / Shortcuts"},
                    {"Header L-Click / R-Click", "Mute / Solo Channel"},
                    {"Grid R-Click", "Pattern Context Menu (Interpolate, Amplify, Clone)"},
                };
                for (const auto& [k, v] : rows) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
                    ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%s", k);
                    if (fonts.uiTabular) ImGui::PopFont();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(v);
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showShortcuts = false;
        }
        ImGui::End();
    }

    // 10. About Kobaltrak Dialog
    if (ds.showAbout) {
        if (ds.licenseText.empty()) ds.licenseText = ReadWholeFile(AppPaths::LicensePath());
        if (ds.oflText.empty()) ds.oflText = ReadWholeFile(AppPaths::FontLicensePath());

        CenterDialogInViewport(620, 500, true);
        if (ImGui::Begin("About Kobaltrak", &ds.showAbout, ImGuiWindowFlags_NoCollapse)) {
            if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Kobaltrak 1.32.12.00");
            if (fonts.uiBold) ImGui::PopFont();
            ImGui::TextWrapped("Native Linux x86-64 music tracker built with OpenMPT 1.32.12.00 soundlib under the BSD 3-Clause License. Kobaltrak is an independent project and is not affiliated with or endorsed by the OpenMPT team.");
            ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "org.kobaltrak.Kobaltrak  |  BSD 3-Clause License");
            ImGui::Separator();

            if (ImGui::BeginTabBar("AboutLicenseTabs")) {
                if (ImGui::BeginTabItem("LICENSE (BSD 3-Clause & Attributions)")) {
                    ImGui::BeginChild("LicScroll", ImVec2(0, -34), true);
                    ImGui::TextWrapped("%s", ds.licenseText.empty() ? "BSD 3-Clause License — see bundled LICENSE file." : ds.licenseText.c_str());
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Google Sans Flex (SIL OFL 1.1)")) {
                    ImGui::BeginChild("OflScroll", ImVec2(0, -34), true);
                    ImGui::TextWrapped("%s", ds.oflText.empty() ? "SIL Open Font License 1.1 — see bundled OFL.txt." : ds.oflText.c_str());
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }

            if (ImGui::Button("Close", ImVec2(100, 0))) ds.showAbout = false;
        }
        ImGui::End();
    }
}

} // namespace kobaltrak
