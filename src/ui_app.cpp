#include "ui_app.h"
#include "theme.h"

#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace kobaltrak {

namespace {

constexpr uint8_t kNoteMin = 1;
constexpr uint8_t kNoteMax = 120;
constexpr uint8_t kVolCmdVolume = 1;

enum class ToolbarGlyph {
    Play,
    Pause,
    Start,
    Stop,
    Record,
    Speaker,
    Muted
};

// Crisp vector transport icon button drawn directly with ImDrawList
bool VectorIconButton(const char* id, ToolbarGlyph glyph, const char* label,
                      ImU32 iconCol, ImVec4 btnBg, ImVec4 btnHover, ImVec4 borderCol,
                      const char* tooltip) {
    ImGui::PushStyleColor(ImGuiCol_Button, btnBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, btnHover);
    ImGui::PushStyleColor(ImGuiCol_Border, borderCol);

    float h = ImGui::GetFrameHeight();
    float textW = (label && label[0]) ? ImGui::CalcTextSize(label).x : 0.0f;
    float iconW = 14.0f;
    float padX = 8.0f;
    float gap = (textW > 0.0f) ? 5.0f : 0.0f;
    float totalW = padX * 2.0f + iconW + gap + textW;

    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::Button(id, ImVec2(totalW, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    float cx = p.x + padX + iconW * 0.5f;
    float cy = p.y + h * 0.5f;

    switch (glyph) {
        case ToolbarGlyph::Play:
            dl->AddTriangleFilled(ImVec2(cx - 4.0f, cy - 5.5f),
                                  ImVec2(cx - 4.0f, cy + 5.5f),
                                  ImVec2(cx + 5.5f, cy), iconCol);
            break;
        case ToolbarGlyph::Pause:
            dl->AddRectFilled(ImVec2(cx - 4.5f, cy - 5.0f), ImVec2(cx - 1.5f, cy + 5.0f), iconCol, 1.0f);
            dl->AddRectFilled(ImVec2(cx + 1.5f, cy - 5.0f), ImVec2(cx + 4.5f, cy + 5.0f), iconCol, 1.0f);
            break;
        case ToolbarGlyph::Start:
            dl->AddRectFilled(ImVec2(cx - 5.0f, cy - 5.0f), ImVec2(cx - 3.0f, cy + 5.0f), iconCol, 0.5f);
            dl->AddTriangleFilled(ImVec2(cx + 5.0f, cy - 5.0f),
                                  ImVec2(cx + 5.0f, cy + 5.0f),
                                  ImVec2(cx - 2.0f, cy), iconCol);
            break;
        case ToolbarGlyph::Stop:
            dl->AddRectFilled(ImVec2(cx - 4.5f, cy - 4.5f), ImVec2(cx + 4.5f, cy + 4.5f), iconCol, 1.5f);
            break;
        case ToolbarGlyph::Record:
            dl->AddCircleFilled(ImVec2(cx, cy), 4.8f, iconCol, 16);
            break;
        case ToolbarGlyph::Speaker:
        case ToolbarGlyph::Muted: {
            dl->AddRectFilled(ImVec2(cx - 5.5f, cy - 2.5f), ImVec2(cx - 2.5f, cy + 2.5f), iconCol);
            dl->AddTriangleFilled(ImVec2(cx - 2.5f, cy - 2.5f),
                                  ImVec2(cx - 2.5f, cy + 2.5f),
                                  ImVec2(cx + 2.0f, cy - 5.5f), iconCol);
            dl->AddTriangleFilled(ImVec2(cx - 2.5f, cy + 2.5f),
                                  ImVec2(cx + 2.0f, cy - 5.5f),
                                  ImVec2(cx + 2.0f, cy + 5.5f), iconCol);
            if (glyph == ToolbarGlyph::Muted) {
                dl->AddLine(ImVec2(cx + 3.0f, cy - 3.5f), ImVec2(cx + 7.0f, cy + 3.5f), iconCol, 1.6f);
                dl->AddLine(ImVec2(cx + 7.0f, cy - 3.5f), ImVec2(cx + 3.0f, cy + 3.5f), iconCol, 1.6f);
            } else {
                dl->AddLine(ImVec2(cx + 4.0f, cy - 2.5f), ImVec2(cx + 5.2f, cy), iconCol, 1.4f);
                dl->AddLine(ImVec2(cx + 5.2f, cy), ImVec2(cx + 4.0f, cy + 2.5f), iconCol, 1.4f);
            }
            break;
        }
    }

    if (label && label[0]) {
        ImVec2 tsz = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(p.x + padX + iconW + gap, p.y + std::floor((h - tsz.y) * 0.5f)),
                    theme::HexU32(theme::HEX_TEXT), label);
    }

    ImGui::PopStyleColor(3);
    if (tooltip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

} // namespace

KobaltrakUI::KobaltrakUI(ModuleDoc& doc, AudioEngine& audio, MidiIO& midi, PluginHost& plugins,
                         AppConfig& cfg, FontSet& fonts, const std::string& displayDriver, float dpiScale)
    : m_doc(doc), m_audio(audio), m_midi(midi), m_plugins(plugins),
      m_cfg(cfg), m_fonts(fonts), m_displayDriver(displayDriver), m_dpiScale(dpiScale) {
    m_examples = DialogsUI::ListBundledExamples();
    m_patState.editStep = m_cfg.editStep;
    m_patState.baseOctave = m_cfg.baseOctave;
    m_patState.followSong = m_cfg.followSong;
    m_treeWidth = std::clamp(m_cfg.treeWidth, 170.0f, 420.0f);
    m_doc.SetLoopSong(m_cfg.loopSong);

    const char* home = std::getenv("HOME");
    std::string outDef = (home && home[0]) ? (std::string(home) + "/kobaltrak_export.wav") : "/tmp/kobaltrak_export.wav";
    std::snprintf(m_dialogs.exportPathBuf, sizeof(m_dialogs.exportPathBuf), "%s", outDef.c_str());
    m_statusNotice = "Ready";
}

void KobaltrakUI::OpenDialogByName(const std::string& name) {
    if (name == "about") m_dialogs.showAbout = true;
    else if (name == "setup" || name == "preferences") m_dialogs.showSetup = true;
    else if (name == "export") m_dialogs.showStreamExport = true;
    else if (name == "plugins") m_dialogs.showPluginInspector = true;
    else if (name == "channels") m_dialogs.showChannelManager = true;
    else if (name == "sysinfo") m_dialogs.showSystemInfo = true;
    else if (name == "shortcuts") m_dialogs.showShortcuts = true;
    else if (name == "examples") m_dialogs.showQuickStart = true;
    else if (name == "open") {
        m_dialogs.showFileDialog = true;
        m_dialogs.fileDialogMode = FileDialogMode::OpenModule;
        m_dialogs.fileDialogFilterIdx = 0;
    }
}

void KobaltrakUI::OpenPluginSlot(int slotIdx, bool floating) {
    if (slotIdx > 0) {
        m_pluginsUI.selectedSlot = slotIdx;
        if (floating) m_pluginsUI.floatingEditorSlots.insert(slotIdx);
    }
    if (!floating) m_pendingTab = 5;
}

void KobaltrakUI::RequestOpenModule(const std::string& pathOrEmptyForDialog) {
    if (pathOrEmptyForDialog.empty()) {
        ConfirmDiscardThen([this]() {
            m_dialogs.showFileDialog = true;
            m_dialogs.fileDialogMode = FileDialogMode::OpenModule;
            m_dialogs.fileDialogFilterIdx = 0;
        });
    } else {
        std::string target = pathOrEmptyForDialog;
        ConfirmDiscardThen([this, target]() { OpenModule(target); });
    }
}

void KobaltrakUI::RequestNewModule(const std::string& typeExt) {
    std::string ext = typeExt;
    ConfirmDiscardThen([this, ext]() {
        m_doc.NewModule(ext);
        m_patState.ClearSelection();
        m_patState.selectedPattern = 0;
        m_patState.cursorRow = 0;
        m_smpState.selectedSample = 1;
        m_insState.selectedInstrument = 1;
        m_statusNotice = "Created new ." + ext + " module";
    });
}

void KobaltrakUI::RequestClose() {
    ConfirmDiscardThen([this]() { m_requestExit = true; });
}

std::string KobaltrakUI::DesiredWindowTitle() const {
    std::string name = m_doc.DisplayFileName();
    std::string title = m_doc.InternalTitle();
    std::string out;
    if (m_doc.IsModified()) out += "*";
    out += name;
    if (!title.empty() && title != name && title != "Untitled") {
        out += " — " + title;
    }
    out += " — Kobaltrak";
    return out;
}

void KobaltrakUI::ConfirmDiscardThen(std::function<void()> action) {
    if (!m_doc.IsModified()) {
        if (action) action();
        return;
    }
    m_dialogs.pendingDiscardAction = std::move(action);
    m_dialogs.showUnsavedConfirm = true;
}

void KobaltrakUI::TriggerSave(bool saveAs, bool compatExport, std::function<void()> postSaveAction) {
    if (!saveAs && !compatExport && !m_doc.FilePath().empty() && !m_doc.IsReadOnlySource()) {
        std::string err;
        if (m_doc.SaveToFile(m_doc.FilePath(), false, err)) {
            m_statusNotice = "Saved: " + m_doc.DisplayFileName();
            if (postSaveAction) postSaveAction();
        } else {
            m_statusNotice = "Save failed: " + err;
        }
        return;
    }
    m_dialogs.showFileDialog = true;
    m_dialogs.fileDialogMode = FileDialogMode::SaveModule;
    m_dialogs.fileDialogCompatExport = compatExport;
    m_dialogs.fileDialogFilterIdx = 0;
    m_dialogs.pendingPostSaveAction = std::move(postSaveAction);
    std::snprintf(m_dialogs.fileDialogNameBuf, sizeof(m_dialogs.fileDialogNameBuf), "%s", m_doc.DisplayFileName().c_str());
}

void KobaltrakUI::LoadInitialModule(const std::string& pathOrEmpty) {
    if (!pathOrEmpty.empty()) {
        if (OpenModule(pathOrEmpty)) return;
    }
    for (const auto& ex : m_examples) {
        if (ex.filename.find("Flourishing Magic") != std::string::npos) {
            if (OpenModule(ex.fullPath)) return;
        }
    }
    if (!m_examples.empty()) {
        OpenModule(m_examples.front().fullPath);
    }
}

bool KobaltrakUI::OpenModule(const std::string& path) {
    std::string err;
    if (!m_doc.LoadFromFile(path, err)) {
        m_statusNotice = "Load failed: " + err;
        return false;
    }
    m_patState.selectedOrder = 0;
    m_patState.cursorRow = 0;
    m_patState.cursorChn = 0;
    m_patState.ClearSelection();
    m_patState.selectedPattern = m_doc.FirstValidPattern();
    m_smpState.selectedSample = 1;
    m_insState.selectedInstrument = 1;

    auto it = std::find(m_cfg.recentFiles.begin(), m_cfg.recentFiles.end(), path);
    if (it != m_cfg.recentFiles.end()) m_cfg.recentFiles.erase(it);
    m_cfg.recentFiles.insert(m_cfg.recentFiles.begin(), path);
    if (m_cfg.recentFiles.size() > 10) m_cfg.recentFiles.resize(10);
    AppPaths::SaveConfig(m_cfg);

    const char* home = std::getenv("HOME");
    std::string base = fs::path(path).stem().string();
    std::string expPath = ((home && home[0]) ? std::string(home) : "/tmp") + "/" + base + ".wav";
    std::snprintf(m_dialogs.exportPathBuf, sizeof(m_dialogs.exportPathBuf), "%s", expPath.c_str());

    m_statusNotice = "Loaded " + m_doc.DisplayFileName();
    if (m_doc.HasUnsupportedWindowsPlugins()) {
        m_statusNotice += " (" + std::to_string(m_doc.WindowsPluginWarnings().size()) + " Windows plugin(s) skipped)";
    }
    return true;
}

void KobaltrakUI::ProcessIncomingMidi() {
    MidiEvent ev;
    while (m_midi.PopEvent(ev)) {
        if (ev.type == MidiEvent::NoteOn) {
            int note = std::clamp(int(kNoteMin) + int(ev.data1), int(kNoteMin), int(kNoteMax));
            m_doc.PreviewNote(note, m_patState.activeInstrument, true);
            if (m_patState.midiRecord && m_activeTab == 1) {
                int patIdx = m_patState.selectedPattern;
                PatternViewData pv = m_doc.GetPatternSnapshot(patIdx);
                if (pv.valid && m_patState.cursorRow < pv.numRows && m_patState.cursorChn < pv.numChannels) {
                    PatternCellData cell = pv.cells[static_cast<size_t>(m_patState.cursorRow) * pv.numChannels + m_patState.cursorChn];
                    cell.note = static_cast<uint8_t>(note);
                    cell.instr = static_cast<uint8_t>(m_patState.activeInstrument);
                    cell.volCmd = kVolCmdVolume;
                    cell.vol = static_cast<uint8_t>(std::clamp(int(ev.data2) / 2, 0, 64));
                    m_doc.EditCell(patIdx, m_patState.cursorRow, m_patState.cursorChn, cell);
                    m_patState.cursorRow = (m_patState.cursorRow + m_patState.editStep) % std::max(1, pv.numRows);
                }
            }
        }
    }
}

void KobaltrakUI::ProcessGlobalShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;

    if (ImGui::IsKeyPressed(ImGuiKey_F5)) m_doc.PauseToggle();
    if (ImGui::IsKeyPressed(ImGuiKey_F6)) m_doc.PlayFromStart();
    if (ImGui::IsKeyPressed(ImGuiKey_F8)) m_doc.PauseToggle();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !m_dialogs.showFileDialog) m_doc.Stop();
    if (ImGui::IsKeyPressed(ImGuiKey_F9)) {
        if (io.KeyShift) m_pendingTab = 4;
        else m_patState.midiRecord = !m_patState.midiRecord;
    }
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_G)) m_pendingTab = 0;
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_P)) m_pendingTab = 1;
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_S)) m_pendingTab = 2;
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_N)) m_pendingTab = 3;
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_X)) m_pendingTab = 5;

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) m_doc.Undo();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) m_doc.Redo();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O)) {
        RequestOpenModule("");
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
        TriggerSave(io.KeyShift, false);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_N)) {
        RequestNewModule("mptm");
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F2)) m_cfg.showTreeView = !m_cfg.showTreeView;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F1)) m_dialogs.showSetup = true;
    else if (!io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F1)) m_dialogs.showShortcuts = true;
}

void KobaltrakUI::DrawMenuBar() {
    if (!ImGui::BeginMainMenuBar()) return;

    auto newWithGuard = [&](const char* ext, const char* label) {
        ConfirmDiscardThen([this, ext, label]() {
            m_doc.NewModule(ext);
            m_patState.ClearSelection();
            m_patState.selectedPattern = 0;
            m_patState.cursorRow = 0;
            m_statusNotice = label;
        });
    };

    if (ImGui::BeginMenu("File")) {
        if (ImGui::BeginMenu("New")) {
            if (ImGui::MenuItem("OpenMPT Module (.mptm)", "Ctrl+N")) newWithGuard("mptm", "New .mptm module");
            if (ImGui::MenuItem("Impulse Tracker (.it)"))  newWithGuard("it", "New .it module");
            if (ImGui::MenuItem("FastTracker II (.xm)"))   newWithGuard("xm", "New .xm module");
            if (ImGui::MenuItem("Scream Tracker 3 (.s3m)")) newWithGuard("s3m", "New .s3m module");
            if (ImGui::MenuItem("ProTracker MOD (Amiga)")) newWithGuard("mod", "New Amiga .mod module");
            if (ImGui::MenuItem("MOD (PC 8-Channel)"))     newWithGuard("mod_pc", "New PC .mod module");
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Open...", "Ctrl+O")) {
            RequestOpenModule("");
        }
        if (ImGui::BeginMenu("Example Songs")) {
            for (const auto& ex : m_examples) {
                if (ImGui::MenuItem(ex.filename.c_str())) {
                    RequestOpenModule(ex.fullPath);
                }
            }
            if (m_examples.empty()) {
                ImGui::MenuItem("(No Example Songs found)", nullptr, false, false);
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S")) TriggerSave(false, false);
        if (ImGui::MenuItem("Save As...", "Shift+Ctrl+S")) TriggerSave(true, false);
        if (ImGui::MenuItem("Compatibility Export...")) TriggerSave(true, true);
        if (ImGui::MenuItem("Export Audio (WAV / FLAC / OGG / Opus)...")) {
            m_dialogs.showStreamExport = true;
            m_doc.ClearExportStatus();
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Recent Files")) {
            for (const auto& rf : m_cfg.recentFiles) {
                if (ImGui::MenuItem(fs::path(rf).filename().string().c_str())) {
                    std::string target = rf;
                    ConfirmDiscardThen([this, target]() { OpenModule(target); });
                }
            }
            if (m_cfg.recentFiles.empty()) ImGui::MenuItem("(Empty)", nullptr, false, false);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", "Alt+F4")) RequestClose();
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Player")) {
        if (ImGui::MenuItem("Play / Pause", "F5")) m_doc.PauseToggle();
        if (ImGui::MenuItem("Play from Start", "F6")) m_doc.PlayFromStart();
        if (ImGui::MenuItem("Stop", "Esc")) m_doc.Stop();
        if (ImGui::MenuItem("Pause", "F8")) m_doc.PauseToggle();
        if (ImGui::MenuItem("MIDI Record", "F9", &m_patState.midiRecord)) {}
        ImGui::Separator();
        if (ImGui::MenuItem("Estimate Song Length")) {
            double dur = m_doc.EstimateDurationSeconds();
            char b[96];
            std::snprintf(b, sizeof(b), "Estimated song length: %02d:%02d.%d", int(dur) / 60, int(dur) % 60, int(dur * 10) % 10);
            m_statusNotice = b;
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_doc.CanUndo())) m_doc.Undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_doc.CanRedo())) m_doc.Redo();
        ImGui::Separator();
        if (ImGui::MenuItem("Cut", "Ctrl+X")) {
            int r0, c0, r1, c1;
            m_patState.GetNormalizedSelection(r0, c0, r1, c1);
            m_patState.clipboard = m_doc.CutBlock(m_patState.selectedPattern, r0, c0, r1, c1);
        }
        if (ImGui::MenuItem("Copy", "Ctrl+C")) {
            int r0, c0, r1, c1;
            m_patState.GetNormalizedSelection(r0, c0, r1, c1);
            m_patState.clipboard = m_doc.CopyBlock(m_patState.selectedPattern, r0, c0, r1, c1);
        }
        if (ImGui::MenuItem("Paste", "Ctrl+V", false, !m_patState.clipboard.empty())) {
            m_doc.PasteBlock(m_patState.selectedPattern, m_patState.cursorRow, m_patState.cursorChn, m_patState.clipboard);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Clear Selection / Cell", "Del")) {
            int r0, c0, r1, c1;
            m_patState.GetNormalizedSelection(r0, c0, r1, c1);
            m_doc.ClearBlock(m_patState.selectedPattern, r0, c0, r1, c1);
            m_patState.ClearSelection();
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Transpose")) {
            int r0, c0, r1, c1;
            m_patState.GetNormalizedSelection(r0, c0, r1, c1);
            if (ImGui::MenuItem("+1 Semitone", "Alt+Q")) m_doc.TransposeBlock(m_patState.selectedPattern, r0, c0, r1, c1, 1);
            if (ImGui::MenuItem("-1 Semitone", "Alt+A")) m_doc.TransposeBlock(m_patState.selectedPattern, r0, c0, r1, c1, -1);
            if (ImGui::MenuItem("+1 Octave", "Shift+Alt+Q")) m_doc.TransposeBlock(m_patState.selectedPattern, r0, c0, r1, c1, 12);
            if (ImGui::MenuItem("-1 Octave", "Shift+Alt+A")) m_doc.TransposeBlock(m_patState.selectedPattern, r0, c0, r1, c1, -12);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Interpolate")) {
            int r0, c0, r1, c1;
            m_patState.GetNormalizedSelection(r0, c0, r1, c1);
            bool canI = (r1 - r0 >= 2);
            if (ImGui::MenuItem("Volume Column", nullptr, false, canI)) m_doc.InterpolateBlock(m_patState.selectedPattern, r0, c0, r1, c1, true, false);
            if (ImGui::MenuItem("Effect Column", nullptr, false, canI)) m_doc.InterpolateBlock(m_patState.selectedPattern, r0, c0, r1, c1, false, true);
            if (ImGui::MenuItem("Both Columns", nullptr, false, canI)) m_doc.InterpolateBlock(m_patState.selectedPattern, r0, c0, r1, c1, true, true);
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("General", "Alt+G", m_activeTab == 0)) m_pendingTab = 0;
        if (ImGui::MenuItem("Patterns", "Alt+P", m_activeTab == 1)) m_pendingTab = 1;
        if (ImGui::MenuItem("Samples", "Alt+S", m_activeTab == 2)) m_pendingTab = 2;
        if (ImGui::MenuItem("Instruments", "Alt+N", m_activeTab == 3)) m_pendingTab = 3;
        if (ImGui::MenuItem("Comments", "Shift+F9", m_activeTab == 4)) m_pendingTab = 4;
        if (ImGui::MenuItem("Plugins & Effects", "Alt+X", m_activeTab == 5)) m_pendingTab = 5;
        ImGui::Separator();
        if (ImGui::BeginMenu("Toolbars")) {
            ImGui::MenuItem("Transport Toolbar", nullptr, &m_cfg.showMainToolbar);
            ImGui::MenuItem("Module Explorer", "Ctrl+F2", &m_cfg.showTreeView);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Preferences...", "Ctrl+F1")) m_dialogs.showSetup = true;
        if (ImGui::MenuItem("Plugin Manager...")) m_dialogs.showPluginInspector = true;
        if (ImGui::MenuItem("Channel Manager...")) m_dialogs.showChannelManager = true;
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Window")) {
        ImGui::MenuItem("Module Explorer", "Ctrl+F2", &m_cfg.showTreeView);
        ImGui::MenuItem("Transport Toolbar", nullptr, &m_cfg.showMainToolbar);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Example Songs...")) m_dialogs.showQuickStart = true;
        if (ImGui::MenuItem("Keyboard Shortcuts...", "F1")) m_dialogs.showShortcuts = true;
        if (ImGui::MenuItem("System Information...")) m_dialogs.showSystemInfo = true;
        ImGui::Separator();
        if (ImGui::MenuItem("About Kobaltrak...")) m_dialogs.showAbout = true;
        ImGui::EndMenu();
    }

    // Right-aligned module title with clean ellipsis truncation
    std::string titleRight = m_doc.DisplayFileName();
    std::string ititle = m_doc.InternalTitle();
    if (!ititle.empty() && ititle != titleRight) titleRight += " — " + ititle;
    if (m_doc.IsModified()) titleRight += " *";

    float avail = ImGui::GetContentRegionAvail().x;
    if (avail > 60.0f) {
        ImFont* curF = ImGui::GetFont();
        float fSz = curF->FontSize * ImGui::GetIO().FontGlobalScale;
        std::string clipped = FontManager::TruncateWithEllipsis(curF, fSz, titleRight, avail - 16.0f);
        float tw = ImGui::CalcTextSize(clipped.c_str()).x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(8.0f, avail - tw - 8.0f));
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", clipped.c_str());
    }

    ImGui::EndMainMenuBar();
}

void KobaltrakUI::DrawMainToolbar(const PlaybackSnapshot& snap) {
    bool compact = ImGui::GetContentRegionAvail().x < 1100.0f;
    float barH = compact ? 74.0f : 44.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("MainToolbar", ImVec2(0, barH), true, ImGuiWindowFlags_NoScrollbar);
    {
        // Group 1: File actions
        if (ImGui::Button("New")) RequestNewModule("mptm");
        ImGui::SameLine(0, 4);
        if (ImGui::Button("Open")) RequestOpenModule("");
        ImGui::SameLine(0, 4);
        if (ImGui::Button("Examples")) m_dialogs.showQuickStart = true;
        ImGui::SameLine(0, 4);
        if (ImGui::Button("Export")) { m_dialogs.showStreamExport = true; m_doc.ClearExportStatus(); }
        ImGui::SameLine(0, 4);
        auto plugCount = m_doc.InspectPluginSlots().size();
        char fxBtn[32];
        if (plugCount > 0) std::snprintf(fxBtn, sizeof(fxBtn), "FX (%u)##tb_fx", unsigned(plugCount));
        else std::snprintf(fxBtn, sizeof(fxBtn), "Plugins##tb_fx");
        bool onPlugTab = (m_activeTab == 5);
        if (onPlugTab) ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.30f));
        if (ImGui::Button(fxBtn)) m_pendingTab = 5;
        if (onPlugTab) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Plugin Rack & Parameter Editors (Alt+X)");

        // Subtle vertical divider
        ImGui::SameLine(0, 10);
        ImVec2 divP = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(divP.x, divP.y + 2), ImVec2(divP.x, divP.y + 22), theme::HexU32(theme::HEX_SURFACE1));
        ImGui::Dummy(ImVec2(2, 20));
        ImGui::SameLine(0, 8);

        // Group 2: Vector Transport Controls
        bool activePlay = snap.playing && !snap.paused;
        if (VectorIconButton("##BtnPlay",
                             activePlay ? ToolbarGlyph::Pause : ToolbarGlyph::Play,
                             activePlay ? "Pause" : "Play",
                             theme::HexU32(theme::HEX_BLUE),
                             activePlay ? theme::Hex(theme::HEX_BLUE, 0.40f) : theme::Hex(theme::HEX_BLUE, 0.20f),
                             theme::Hex(theme::HEX_BLUE, 0.36f),
                             theme::Hex(theme::HEX_BLUE, 0.75f),
                             "Play / Pause (F5)")) {
            m_doc.PauseToggle();
        }

        ImGui::SameLine(0, 4);
        if (VectorIconButton("##BtnStart", ToolbarGlyph::Start, nullptr,
                             theme::HexU32(theme::HEX_TEXT),
                             theme::Hex(theme::HEX_SURFACE0),
                             theme::Hex(theme::HEX_SURFACE1),
                             theme::Hex(theme::HEX_SURFACE1),
                             "Play from Start (F6)")) {
            m_doc.PlayFromStart();
        }

        ImGui::SameLine(0, 4);
        if (VectorIconButton("##BtnStop", ToolbarGlyph::Stop, nullptr,
                             theme::HexU32(theme::HEX_TEXT),
                             theme::Hex(theme::HEX_SURFACE0),
                             theme::Hex(theme::HEX_SURFACE1),
                             theme::Hex(theme::HEX_SURFACE1),
                             "Stop (Esc)")) {
            m_doc.Stop();
        }

        ImGui::SameLine(0, 4);
        if (VectorIconButton("##BtnRec", ToolbarGlyph::Record, nullptr,
                             m_patState.midiRecord ? theme::HexU32(theme::HEX_CLIP_ERROR) : theme::HexU32(theme::HEX_SUBTEXT0),
                             m_patState.midiRecord ? theme::Hex(theme::HEX_CLIP_ERROR, 0.28f) : theme::Hex(theme::HEX_SURFACE0),
                             theme::Hex(theme::HEX_SURFACE1),
                             m_patState.midiRecord ? theme::Hex(theme::HEX_CLIP_ERROR, 0.80f) : theme::Hex(theme::HEX_SURFACE1),
                             "Toggle MIDI Record (F9)")) {
            m_patState.midiRecord = !m_patState.midiRecord;
        }

        ImGui::SameLine(0, 4);
        bool muted = m_audio.IsMuted();
        if (VectorIconButton("##BtnMute",
                             muted ? ToolbarGlyph::Muted : ToolbarGlyph::Speaker,
                             nullptr,
                             muted ? theme::HexU32(theme::HEX_CLIP_ERROR) : theme::HexU32(theme::HEX_TEXT),
                             muted ? theme::Hex(theme::HEX_CLIP_ERROR, 0.30f) : theme::Hex(theme::HEX_SURFACE0),
                             theme::Hex(theme::HEX_SURFACE1),
                             muted ? theme::Hex(theme::HEX_CLIP_ERROR, 0.80f) : theme::Hex(theme::HEX_SURFACE1),
                             muted ? "Unmute Audio Output" : "Mute Audio Output")) {
            m_audio.SetMuted(!muted);
        }

        // Group 3: Live Tabular Numeric Readouts + Segmented LED Stereo VU Meter
        if (!compact) ImGui::SameLine(0, 14);
        if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Oct");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Base keyboard octave for note entry in Pattern Editor");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("-##octm")) m_patState.baseOctave = std::max(0, m_patState.baseOctave - 1);
        ImGui::SameLine(0, 3);
        ImGui::Text("%d", m_patState.baseOctave);
        ImGui::SameLine(0, 3);
        if (ImGui::SmallButton("+##octp")) m_patState.baseOctave = std::min(8, m_patState.baseOctave + 1);

        ImGui::SameLine(0, 12);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "BPM %06.2f", snap.currentBpm);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Current playback tempo in Beats Per Minute");
        ImGui::SameLine(0, 10);
        ImGui::TextColored(theme::Hex(theme::HEX_COL_INST), "SPD %02d", snap.currentSpeed);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Speed: ticks per pattern row (lower = faster rows)");
        ImGui::SameLine(0, 10);
        ImGui::TextColored(theme::Hex(theme::HEX_TEXT), "ORD %02d/%02d  PAT %02d  ROW %03d",
                           snap.currentOrder, std::max(0, snap.numOrders - 1),
                           snap.currentPattern, snap.currentRow);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Playback position: Order / Total Orders, Pattern number, and Row");

        ImGui::SameLine(0, 10);
        int elM = static_cast<int>(snap.elapsedSeconds) / 60;
        int elS = static_cast<int>(snap.elapsedSeconds) % 60;
        int elD = static_cast<int>(snap.elapsedSeconds * 10.0) % 10;
        int totM = static_cast<int>(snap.totalSeconds) / 60;
        int totS = static_cast<int>(snap.totalSeconds) % 60;
        ImGui::TextColored(theme::Hex(theme::HEX_LAVENDER), "%02d:%02d.%d/%02d:%02d", elM, elS, elD, totM, totS);

        // Segmented LED Stereo VU Meter
        ImGui::SameLine(0, 10);
        VuMeters vu = m_audio.GetVuMeters();
        ImVec2 vuPos = ImGui::GetCursorScreenPos();
        float vuW = std::clamp(ImGui::GetContentRegionAvail().x - 4.0f, 76.0f, 128.0f);
        float vuH = 22.0f;
        ImGui::InvisibleButton("##MasterVU", ImVec2(vuW, vuH));
        if (ImGui::IsItemClicked()) m_audio.ClearClipIndicators();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Master Stereo VU (L: %.1f dB | R: %.1f dB)\nClick to clear clip", vu.leftDb, vu.rightDb);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(vuPos, ImVec2(vuPos.x + vuW, vuPos.y + vuH), theme::HexU32(theme::HEX_CRUST), 4.0f);
        dl->AddRect(vuPos, ImVec2(vuPos.x + vuW, vuPos.y + vuH), theme::HexU32(theme::HEX_SURFACE0), 4.0f);

        auto drawSegBar = [&](float y, float h, float peak, bool clip) {
            float norm = std::clamp((peak > 0.0001f ? (20.0f * std::log10(peak) + 48.0f) / 48.0f : 0.0f), 0.0f, 1.0f);
            const int segs = 14;
            float usableW = vuW - 14.0f;
            float segW = (usableW - (segs - 1) * 2.0f) / float(segs);
            for (int i = 0; i < segs; ++i) {
                float frac = float(i + 1) / float(segs);
                bool lit = (norm >= frac - (0.5f / float(segs)));
                ImU32 onCol = (i >= segs - 2) ? theme::HexU32(theme::HEX_CLIP_ERROR)
                            : (i >= segs - 5 ? theme::HexU32(theme::HEX_COL_PARAM) : theme::HexU32(theme::HEX_BLUE));
                ImU32 offCol = theme::HexU32(theme::HEX_SURFACE0, 110);
                float sx = vuPos.x + 4.0f + i * (segW + 2.0f);
                dl->AddRectFilled(ImVec2(sx, y), ImVec2(sx + segW, y + h), lit ? onCol : offCol, 1.5f);
            }
            dl->AddRectFilled(ImVec2(vuPos.x + vuW - 8, y), ImVec2(vuPos.x + vuW - 3, y + h),
                              clip ? theme::HexU32(theme::HEX_CLIP_ERROR) : theme::HexU32(theme::HEX_SURFACE0, 140), 1.5f);
        };
        drawSegBar(vuPos.y + 4.0f, 6.0f, vu.leftPeak, vu.clipLeft);
        drawSegBar(vuPos.y + 12.0f, 6.0f, vu.rightPeak, vu.clipRight);

        if (m_fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void KobaltrakUI::DrawTreeBrowser(const PlaybackSnapshot& snap) {
    TreeViewData tv = m_doc.GetTreeSnapshot();
    ImFont* curF = ImGui::GetFont();
    float fSz = curF->FontSize * ImGui::GetIO().FontGlobalScale;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("TreeViewPane", ImVec2(m_treeWidth, 0), true);
    {
        float totalH = ImGui::GetContentRegionAvail().y;
        float topH = std::max(150.0f, totalH * 0.54f);
        float itemMaxW = std::max(80.0f, ImGui::GetContentRegionAvail().x - 24.0f);

        // Upper half: Active Module Tree
        ImGui::BeginChild("ModuleTreeScroll", ImVec2(0, topH), false);
        {
            if (m_fonts.uiBold) ImGui::PushFont(m_fonts.uiBold);
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Module Explorer");
            if (m_fonts.uiBold) ImGui::PopFont();
            ImGui::Separator();

            if (tv.valid) {
                std::string rawRoot = (tv.title.empty() ? tv.displayFileName : tv.title) + " [" + tv.formatLabel + "]";
                std::string rootDisp = FontManager::TruncateWithEllipsis(curF, fSz, rawRoot, itemMaxW - 14.0f) + "##modroot";
                if (ImGui::TreeNodeEx(rootDisp.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    if (ImGui::Selectable("General Settings", m_activeTab == 0)) m_pendingTab = 0;

                    char patHdr[48];
                    std::snprintf(patHdr, sizeof(patHdr), "Patterns (%u)##patnode", unsigned(tv.patterns.size()));
                    if (ImGui::TreeNode(patHdr)) {
                        for (const auto& pe : tv.patterns) {
                            char raw[80];
                            if (pe.name.empty()) std::snprintf(raw, sizeof(raw), "Pattern %02d (%d rows)", pe.index, pe.rows);
                            else std::snprintf(raw, sizeof(raw), "%02d: %s", pe.index, pe.name.c_str());
                            std::string disp = FontManager::TruncateWithEllipsis(curF, fSz, raw, itemMaxW - 22.0f) + "##p" + std::to_string(pe.index);
                            if (ImGui::Selectable(disp.c_str(), m_activeTab == 1 && m_patState.selectedPattern == pe.index)) {
                                m_patState.selectedPattern = pe.index;
                                m_patState.cursorRow = 0;
                                m_patState.ClearSelection();
                                m_pendingTab = 1;
                            }
                        }
                        ImGui::TreePop();
                    }

                    char smpHdr[48];
                    std::snprintf(smpHdr, sizeof(smpHdr), "Samples (%u)##smpnode", unsigned(tv.samples.size()));
                    if (ImGui::TreeNode(smpHdr)) {
                        for (size_t i = 0; i < tv.samples.size(); ++i) {
                            char raw[96];
                            std::snprintf(raw, sizeof(raw), "%02u: %s", unsigned(i + 1), tv.samples[i].c_str());
                            std::string disp = FontManager::TruncateWithEllipsis(curF, fSz, raw, itemMaxW - 22.0f) + "##s" + std::to_string(i + 1);
                            if (ImGui::Selectable(disp.c_str(), m_activeTab == 2 && m_smpState.selectedSample == static_cast<int>(i + 1))) {
                                m_smpState.selectedSample = static_cast<int>(i + 1);
                                m_pendingTab = 2;
                            }
                        }
                        ImGui::TreePop();
                    }

                    char insHdr[48];
                    std::snprintf(insHdr, sizeof(insHdr), "Instruments (%u)##insnode", unsigned(tv.instruments.size()));
                    if (ImGui::TreeNode(insHdr)) {
                        for (size_t i = 0; i < tv.instruments.size(); ++i) {
                            char raw[96];
                            std::snprintf(raw, sizeof(raw), "%02u: %s", unsigned(i + 1), tv.instruments[i].c_str());
                            std::string disp = FontManager::TruncateWithEllipsis(curF, fSz, raw, itemMaxW - 22.0f) + "##i" + std::to_string(i + 1);
                            if (ImGui::Selectable(disp.c_str(), m_activeTab == 3 && m_insState.selectedInstrument == static_cast<int>(i + 1))) {
                                m_insState.selectedInstrument = static_cast<int>(i + 1);
                                m_pendingTab = 3;
                            }
                        }
                        if (tv.instruments.empty()) ImGui::TextColored(theme::Hex(theme::HEX_OVERLAY0), "(Sample mode)");
                        ImGui::TreePop();
                    }

                    char plugHdr[48];
                    std::snprintf(plugHdr, sizeof(plugHdr), "Effects / Plugins (%u)##plugnode", unsigned(tv.plugins.size()));
                    if (ImGui::TreeNode(plugHdr)) {
                        for (const auto& sl : tv.plugins) {
                            ImVec4 c = sl.isWindowsOnly ? theme::Hex(theme::HEX_COL_EFFECT)
                                     : (sl.bypassed ? theme::Hex(theme::HEX_OVERLAY0)
                                                    : (sl.isNativeActive ? theme::Hex(theme::HEX_BLUE) : theme::Hex(theme::HEX_COL_INST)));
                            std::string raw = "FX" + std::to_string(sl.slotIndex) + " [" + PluginHost::FormatName(sl.format) + "] " +
                                              (sl.name.empty() ? sl.libraryName : sl.name);
                            std::string disp = FontManager::TruncateWithEllipsis(curF, fSz, raw, itemMaxW - 22.0f) + "##fx" + std::to_string(sl.slotIndex);
                            ImGui::PushStyleColor(ImGuiCol_Text, c);
                            bool selFx = (m_activeTab == 5 && m_pluginsUI.selectedSlot == sl.slotIndex);
                            if (ImGui::Selectable(disp.c_str(), selFx, ImGuiSelectableFlags_AllowDoubleClick)) {
                                if (ImGui::IsMouseDoubleClicked(0)) {
                                    OpenPluginSlot(sl.slotIndex, true);
                                } else {
                                    OpenPluginSlot(sl.slotIndex, false);
                                }
                            }
                            ImGui::PopStyleColor();
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: open in Plugins tab\nDouble-click: pop out Parameter Editor");
                        }
                        if (tv.plugins.empty()) ImGui::TextColored(theme::Hex(theme::HEX_OVERLAY0), "(No plugin slots)");
                        if (ImGui::SmallButton("+ Add Plugin")) {
                            m_pluginsUI.pickerTargetSlot = 0;
                            m_pluginsUI.showAddPicker = true;
                            m_pendingTab = 5;
                        }
                        ImGui::TreePop();
                    }

                    if (ImGui::Selectable("Comments / Message", m_activeTab == 4)) m_pendingTab = 4;
                    ImGui::TreePop();
                }
            }
        }
        ImGui::EndChild();

        ImGui::Separator();

        // Lower half: Bundled Example Songs with clean ellipsis truncation & full-name tooltip
        if (m_fonts.uiBold) ImGui::PushFont(m_fonts.uiBold);
        ImGui::TextColored(theme::Hex(theme::HEX_LAVENDER), "Example Songs (%u)", unsigned(m_examples.size()));
        if (m_fonts.uiBold) ImGui::PopFont();
        ImGui::BeginChild("ExampleSongsQuickList", ImVec2(0, 0), false);
        {
            std::string curPath = m_doc.FilePath();
            float listW = std::max(80.0f, ImGui::GetContentRegionAvail().x - 8.0f);
            for (size_t idx = 0; idx < m_examples.size(); ++idx) {
                const auto& ex = m_examples[idx];
                bool isCur = (curPath == ex.fullPath);
                if (isCur) ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_BLUE));
                std::string disp = FontManager::TruncateWithEllipsis(curF, fSz, ex.filename, listW) + "##ex" + std::to_string(idx);
                if (ImGui::Selectable(disp.c_str(), isCur)) {
                    std::string target = ex.fullPath;
                    ConfirmDiscardThen([this, target]() { OpenModule(target); });
                }
                if (isCur) ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ex.filename.c_str());
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    (void)snap;
}

void KobaltrakUI::DrawGeneralTab(const PlaybackSnapshot& snap) {
    GeneralViewData gv = m_doc.GetGeneralSnapshot();
    if (!gv.valid) return;

    bool wideGen = ImGui::GetContentRegionAvail().x >= 760.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("GeneralTopPanel", ImVec2(0, wideGen ? 186.0f : 275.0f), true);
    {
        char titleBuf[128] = {};
        std::snprintf(titleBuf, sizeof(titleBuf), "%s", gv.title.c_str());
        char artistBuf[128] = {};
        std::snprintf(artistBuf, sizeof(artistBuf), "%s", gv.artist.c_str());

        if (wideGen) {
            ImGui::Columns(2, "GenCols", false);
            ImGui::SetColumnWidth(0, 410);
        }

        float fieldW = wideGen ? 260.0f : std::max(140.0f, ImGui::GetContentRegionAvail().x - 120.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Song Name:");
        ImGui::SameLine(108);
        ImGui::SetNextItemWidth(fieldW);
        if (ImGui::InputText("##SongTitle", titleBuf, sizeof(titleBuf))) m_doc.SetInternalTitle(titleBuf);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Artist:");
        ImGui::SameLine(108);
        ImGui::SetNextItemWidth(fieldW);
        if (ImGui::InputText("##SongArtist", artistBuf, sizeof(artistBuf))) m_doc.SetArtist(artistBuf);

        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Format:");
        ImGui::SameLine(108);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%s | %d ch | %d pat | %d smp | %d ins",
                           gv.formatLabel.c_str(), gv.numChannels, gv.numPatterns, gv.numSamples, gv.numInstruments);

        if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Tempo:");
        ImGui::SameLine(108);
        ImGui::SetNextItemWidth(104);
        float bpmF = static_cast<float>(gv.defaultTempo);
        if (ImGui::DragFloat("##InitBPM", &bpmF, 0.5f, 32.0f, 512.0f, "%.2f BPM")) {
            m_doc.SetDefaultTempo(double(bpmF));
        }
        ImGui::SameLine(0, 6);
        if (ImGui::Button("Tap")) {
            double now = ImGui::GetTime();
            if (m_lastTapTime > 0.0 && (now - m_lastTapTime) > 0.15 && (now - m_lastTapTime) < 2.0) {
                m_doc.SetDefaultTempo(60.0 / (now - m_lastTapTime));
            }
            m_lastTapTime = now;
        }
        ImGui::SameLine(0, 12);
        int spd = gv.defaultSpeed;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Speed:");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ticks per pattern row (default 6; lower = faster playback)");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("-##spdm")) m_doc.SetDefaultSpeed(spd - 1);
        ImGui::SameLine(0, 4);
        ImGui::Text("%02d", spd);
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("+##spdp")) m_doc.SetDefaultSpeed(spd + 1);
        if (m_fonts.uiTabular) ImGui::PopFont();

        if (wideGen) ImGui::NextColumn();
        else ImGui::Separator();

        if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);
        float sldW = wideGen ? 180.0f : std::max(140.0f, ImGui::GetContentRegionAvail().x - 130.0f);
        int gvol = gv.globalVolume;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Global Vol:");
        ImGui::SameLine(118);
        ImGui::SetNextItemWidth(sldW);
        if (ImGui::SliderInt("##GenGVol", &gvol, 0, 256)) m_doc.SetGlobalVolume(gvol);

        int preAmp = gv.samplePreAmp;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Sample Vol:");
        ImGui::SameLine(118);
        ImGui::SetNextItemWidth(sldW);
        if (ImGui::SliderInt("##GenPreAmp", &preAmp, 16, 128)) m_doc.SetSamplePreAmp(preAmp);

        int vstiVol = gv.vstiVolume;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Synth Vol:");
        ImGui::SameLine(118);
        ImGui::SetNextItemWidth(sldW);
        if (ImGui::SliderInt("##GenSynthVol", &vstiVol, 0, 128)) m_doc.SetVstiVolume(vstiVol);

        int rpb = gv.rowsPerBeat;
        int rpm = gv.rowsPerMeasure;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Beat / Meas:");
        ImGui::SameLine(118);
        if (ImGui::SmallButton("-##rpbm")) m_doc.SetRowsPerBeatMeasure(rpb - 1, rpm);
        ImGui::SameLine(0, 4); ImGui::Text("%02d", rpb); ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("+##rpbp")) m_doc.SetRowsPerBeatMeasure(rpb + 1, rpm);
        ImGui::SameLine(0, 6); ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "/"); ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("-##rpmm")) m_doc.SetRowsPerBeatMeasure(rpb, rpm - 4);
        ImGui::SameLine(0, 4); ImGui::Text("%02d", rpm); ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("+##rpmp")) m_doc.SetRowsPerBeatMeasure(rpb, rpm + 4);
        ImGui::SameLine(0, 8);
        if (ImGui::Checkbox(wideGen ? "Loop Song" : "Loop", &m_cfg.loopSong)) m_doc.SetLoopSong(m_cfg.loopSong);
        if (m_fonts.uiTabular) ImGui::PopFont();

        if (wideGen) ImGui::Columns(1);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    if (m_doc.HasUnsupportedWindowsPlugins()) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_SURFACE0));
        ImGui::BeginChild("WinPlugWarn", ImVec2(0, 34), true);
        ImGui::TextColored(theme::Hex(theme::HEX_COL_EFFECT),
                           "Notice: %u Windows-only VST/DMO plugin(s) in this module were skipped cleanly.",
                           unsigned(m_doc.WindowsPluginWarnings().size()));
        ImGui::SameLine();
        if (ImGui::SmallButton("Plugin Inspector")) m_dialogs.showPluginInspector = true;
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // Channel Mixer Strips (with Solo + FX Slot routing!)
    auto plugSlots = m_doc.InspectPluginSlots();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_BASE));
    ImGui::BeginChild("ChannelMixerStrips", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
    {
        for (int c = 0; c < gv.numChannels; ++c) {
            if (c > 0) ImGui::SameLine(0, 6);
            ImGui::PushID(c);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
            ImGui::BeginChild("Strip", ImVec2(154, 294), true);
            {
                if (m_fonts.uiBold) ImGui::PushFont(m_fonts.uiBold);
                ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Channel %02d", c + 1);
                if (m_fonts.uiBold) ImGui::PopFont();
                ImGui::SameLine();
                if (ImGui::SmallButton("S")) m_doc.SoloChannel(c);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo Channel %02d", c + 1);

                char chName[32] = {};
                std::snprintf(chName, sizeof(chName), "%s", gv.channels[c].name.c_str());
                ImGui::SetNextItemWidth(-1);
                if (ImGui::InputTextWithHint("##cn", "Name...", chName, sizeof(chName))) m_doc.SetChannelName(c, chName);

                bool muted = gv.channels[c].muted;
                if (ImGui::Checkbox("Mute", &muted)) m_doc.SetChannelMute(c, muted);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mute Channel %02d", c + 1);
                ImGui::SameLine(0, 6);
                bool sur = gv.channels[c].surround;
                if (ImGui::Checkbox("Surround", &sur)) m_doc.SetChannelSurround(c, sur);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Surround sound: phase-inverts one stereo side for a wide effect (cancels when summed to mono)");

                if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);
                int vol = gv.channels[c].volume;
                ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Vol: %02d", vol);
                ImGui::SetNextItemWidth(-1);
                if (ImGui::SliderInt("##v", &vol, 0, 64, "")) m_doc.SetChannelVolume(c, vol);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Channel initial volume (0..64)");

                int pan = gv.channels[c].panning;
                ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Pan: %03d", pan);
                ImGui::SetNextItemWidth(-1);
                if (ImGui::SliderInt("##p", &pan, 0, 256, "")) m_doc.SetChannelPanning(c, pan);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Channel initial stereo panning (0=Left, 128=Center, 256=Right)");

                // FX Slot assignment
                int curFx = gv.channels[c].mixPlugin;
                char fxLbl[24];
                if (curFx == 0) std::snprintf(fxLbl, sizeof(fxLbl), "FX: None");
                else std::snprintf(fxLbl, sizeof(fxLbl), "FX%02d", curFx);
                ImGui::SetNextItemWidth(-1);
                if (ImGui::BeginCombo("##chfx", fxLbl)) {
                    if (ImGui::Selectable("None", curFx == 0)) m_doc.SetChannelMixPlugin(c, 0);
                    for (const auto& sl : plugSlots) {
                        char opt[64];
                        std::snprintf(opt, sizeof(opt), "FX%02d: %s", sl.slotIndex,
                                      (sl.name.empty() ? sl.libraryName : sl.name).c_str());
                        if (ImGui::Selectable(opt, curFx == sl.slotIndex)) m_doc.SetChannelMixPlugin(c, sl.slotIndex);
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Route this channel's audio into an FX plugin slot");

                float vu = (c < static_cast<int>(snap.channelVu.size())) ? snap.channelVu[c] : 0.0f;
                ImGui::ProgressBar(muted ? 0.0f : vu, ImVec2(-1, 10), "");
                if (m_fonts.uiTabular) ImGui::PopFont();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void KobaltrakUI::DrawCommentsTab() {
    std::string msg = m_doc.SongMessage();
    static std::string lastKey;
    static std::vector<char> msgBuf(16384, '\0');
    std::string curKey = m_doc.FilePath() + "|" + m_doc.InternalTitle();
    if (lastKey != curKey) {
        lastKey = curKey;
        std::memset(msgBuf.data(), 0, msgBuf.size());
        std::snprintf(msgBuf.data(), msgBuf.size(), "%s", msg.c_str());
    }

    if (m_fonts.uiBold) ImGui::PushFont(m_fonts.uiBold);
    ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Song Message / Comments");
    if (m_fonts.uiBold) ImGui::PopFont();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (m_fonts.trackerGrid) ImGui::PushFont(m_fonts.trackerGrid);
    if (ImGui::InputTextMultiline("##SongMsgEdit", msgBuf.data(), msgBuf.size(), ImVec2(avail.x, avail.y * 0.62f))) {
        m_doc.SetSongMessage(msgBuf.data());
    }
    if (m_fonts.trackerGrid) ImGui::PopFont();

    ImGui::Separator();
    TreeViewData tv = m_doc.GetTreeSnapshot();
    ImGui::BeginChild("CommentsMetaSummary", ImVec2(0, 0), true);
    {
        ImGui::Columns(2, "CmtCols", true);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Samples (%u)", unsigned(tv.samples.size()));
        for (size_t s = 0; s < tv.samples.size(); ++s) {
            ImGui::Text("%02u: %s", unsigned(s + 1), tv.samples[s].c_str());
        }
        ImGui::NextColumn();
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Instruments (%u)", unsigned(tv.instruments.size()));
        for (size_t i = 0; i < tv.instruments.size(); ++i) {
            ImGui::Text("%02u: %s", unsigned(i + 1), tv.instruments[i].c_str());
        }
        ImGui::Columns(1);
    }
    ImGui::EndChild();
}

void KobaltrakUI::DrawStatusBar(const PlaybackSnapshot& snap) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_CRUST));
    ImGui::BeginChild("StatusBar", ImVec2(0, 26), true, ImGuiWindowFlags_NoScrollbar);
    {
        float w = ImGui::GetWindowWidth();
        if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);
        char right[192];
        if (w < 780.0f) {
            std::snprintf(right, sizeof(right),
                          "Ch %02d R%03d  |  %s %d Hz",
                          m_patState.cursorChn + 1,
                          m_patState.cursorRow,
                          m_audio.ActiveDriverName().c_str(),
                          m_audio.CurrentSettings().sampleRate);
        } else {
            std::snprintf(right, sizeof(right),
                          "Ch %02d Row %03d  |  Voices: %02d  |  %s %d Hz / %d f",
                          m_patState.cursorChn + 1,
                          m_patState.cursorRow,
                          snap.activeVoices,
                          m_audio.ActiveDriverName().c_str(),
                          m_audio.CurrentSettings().sampleRate,
                          m_audio.CurrentSettings().bufferFrames);
        }
        float rw = ImGui::CalcTextSize(right).x;
        if (m_fonts.uiTabular) ImGui::PopFont();

        float leftMaxW = std::max(80.0f, w - rw - 28.0f);
        ImFont* curF = ImGui::GetFont();
        float fSz = curF->FontSize * ImGui::GetIO().FontGlobalScale;

        // On Patterns tab, show live plain-English Volume/Effect description for the cursor cell (like OpenMPT)
        std::string leftRaw = m_statusNotice;
        if (m_activeTab == 1) {
            PatternViewData pv = m_doc.GetPatternSnapshot(m_patState.selectedPattern);
            if (pv.valid && m_patState.cursorRow >= 0 && m_patState.cursorRow < pv.numRows &&
                m_patState.cursorChn >= 0 && m_patState.cursorChn < pv.numChannels) {
                const auto& cell = pv.cells[static_cast<size_t>(m_patState.cursorRow) * pv.numChannels + m_patState.cursorChn];
                std::string vd = ModuleDoc::DescribeVolCmd(cell.volCmd, cell.vol);
                std::string ed = ModuleDoc::DescribeEffect(cell.cmd, cell.param, pv.isXMMod);
                if (!vd.empty() && !ed.empty()) leftRaw = vd + "  |  " + ed;
                else if (!ed.empty()) leftRaw = ed;
                else if (!vd.empty()) leftRaw = vd;
            }
        }

        std::string leftText = FontManager::TruncateWithEllipsis(curF, fSz, leftRaw, leftMaxW);
        ImGui::TextColored(theme::Hex(theme::HEX_TEXT), "%s", leftText.c_str());

        if (w - rw - 14.0f > 80.0f) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(w - rw - 14.0f);
            if (m_fonts.uiTabular) ImGui::PushFont(m_fonts.uiTabular);
            ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", right);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Click to open Audio & MIDI Preferences (Ctrl+F1)");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_dialogs.showSetup = true;
            }
            if (m_fonts.uiTabular) ImGui::PopFont();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

bool KobaltrakUI::DrawFrame(int windowW, int windowH) {
    m_doc.IdlePlugins();
    ProcessIncomingMidi();
    ProcessGlobalShortcuts();
    PlaybackSnapshot snap = m_doc.GetSnapshot();

    DrawMenuBar();

    float menuH = ImGui::GetFrameHeight();
    ImGui::SetNextWindowPos(ImVec2(0, menuH));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(windowW), std::max(100.0f, static_cast<float>(windowH) - menuH)));
    ImGuiWindowFlags rootFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 5));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##KobaltrakRoot", nullptr, rootFlags);
    {
        if (m_cfg.showMainToolbar) {
            DrawMainToolbar(snap);
        }

        float bodyH = std::max(120.0f, ImGui::GetContentRegionAvail().y - 31.0f);
        ImGui::BeginChild("WorkspaceBody", ImVec2(0, bodyH), false, ImGuiWindowFlags_NoScrollbar);
        {
            if (m_cfg.showTreeView) {
                float maxTree = std::max(170.0f, static_cast<float>(windowW) * (windowW < 820 ? 0.30f : 0.42f));
                m_treeWidth = std::clamp(m_treeWidth, 170.0f, maxTree);
                DrawTreeBrowser(snap);

                // Draggable vertical splitter between Module Explorer and Editor pane
                ImGui::SameLine(0, 0);
                ImVec2 spPos = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##SidebarSplitter", ImVec2(6.0f, bodyH));
                bool hovered = ImGui::IsItemHovered();
                bool active = ImGui::IsItemActive();
                if (hovered || active) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (active) {
                    m_treeWidth = std::clamp(m_treeWidth + ImGui::GetIO().MouseDelta.x, 170.0f, maxTree);
                    m_cfg.treeWidth = m_treeWidth;
                }
                ImU32 spCol = active ? theme::HexU32(theme::HEX_BLUE, 210)
                            : (hovered ? theme::HexU32(theme::HEX_BLUE, 110) : theme::HexU32(theme::HEX_SURFACE0, 90));
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(spPos.x + 2.0f, spPos.y + 4.0f),
                    ImVec2(spPos.x + 4.0f, spPos.y + bodyH - 4.0f),
                    spCol, 1.0f
                );
                ImGui::SameLine(0, 0);
            }

            // Right Tabbed Document Area
            ImGui::BeginChild("EditorTabsPane", ImVec2(0, 0), false, ImGuiWindowFlags_NoScrollbar);
            {
                if (ImGui::BeginTabBar("ModuleEditorTabs", ImGuiTabBarFlags_None)) {
                    auto tabFlags = [&](int idx) -> ImGuiTabItemFlags {
                        return (m_pendingTab == idx) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                    };

                    if (ImGui::BeginTabItem("General", nullptr, tabFlags(0))) {
                        m_activeTab = 0;
                        DrawGeneralTab(snap);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Patterns", nullptr, tabFlags(1))) {
                        m_activeTab = 1;
                        bool allowKb = !m_dialogs.showFileDialog && !m_dialogs.showQuickStart &&
                                       !m_dialogs.showSetup && !m_dialogs.showStreamExport &&
                                       !m_dialogs.showPluginInspector && !m_dialogs.showShortcuts &&
                                       !m_dialogs.showAbout && !m_pluginsUI.showAddPicker;
                        PatternEditorUI::Draw(m_doc, m_fonts, m_patState, snap, allowKb);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Samples", nullptr, tabFlags(2))) {
                        m_activeTab = 2;
                        SampleInstUI::DrawSamplesTab(
                            m_doc, m_fonts, m_smpState,
                            [this](int smpIdx) {
                                m_dialogs.showFileDialog = true;
                                m_dialogs.fileDialogMode = FileDialogMode::LoadSample;
                                m_dialogs.fileDialogTargetSample = smpIdx;
                                m_dialogs.fileDialogFilterIdx = 0;
                                m_dialogs.fileDialogNameBuf[0] = '\0';
                            },
                            [this](int smpIdx) {
                                m_dialogs.showFileDialog = true;
                                m_dialogs.fileDialogMode = FileDialogMode::SaveSampleWav;
                                m_dialogs.fileDialogTargetSample = smpIdx;
                                m_dialogs.fileDialogFilterIdx = 1;
                                std::snprintf(m_dialogs.fileDialogNameBuf, sizeof(m_dialogs.fileDialogNameBuf), "sample_%02d.wav", smpIdx);
                            }
                        );
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Instruments", nullptr, tabFlags(3))) {
                        m_activeTab = 3;
                        SampleInstUI::DrawInstrumentsTab(m_doc, m_fonts, m_insState,
                                                         [this](int slotIdx) { OpenPluginSlot(slotIdx, false); });
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Comments", nullptr, tabFlags(4))) {
                        m_activeTab = 4;
                        DrawCommentsTab();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Plugins", nullptr, tabFlags(5))) {
                        m_activeTab = 5;
                        PluginsUI::DrawPluginsTab(m_doc, m_plugins, m_fonts, m_pluginsUI,
                                                  [this](const std::string& msg) { m_statusNotice = msg; });
                        ImGui::EndTabItem();
                    }
                    m_pendingTab = -1;
                    ImGui::EndTabBar();
                }
            }
            ImGui::EndChild();
        }
        ImGui::EndChild();

        DrawStatusBar(snap);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    PluginsUI::DrawFloatingEditors(m_doc, m_plugins, m_fonts, m_pluginsUI,
                                   [this](const std::string& msg) { m_statusNotice = msg; });
    PluginsUI::DrawPluginPickerModal(m_doc, m_plugins, m_fonts, m_pluginsUI,
                                     [this](const std::string& msg) { m_statusNotice = msg; });

    DialogsUI::DrawAll(
        m_dialogs, m_doc, m_audio, m_midi, m_plugins, m_cfg, m_fonts, m_examples,
        m_displayDriver, m_dpiScale,
        [this](const std::string& p) { RequestOpenModule(p); },
        [this](const std::string& p) { OpenModule(p); },
        [this](const std::string& ext) { RequestNewModule(ext); },
        [this](std::function<void()> cont) { TriggerSave(false, false, std::move(cont)); },
        [this](int slotIdx) { OpenPluginSlot(slotIdx, false); },
        [this](const std::string& msg) { m_statusNotice = msg; }
    );

    return !m_requestExit;
}

} // namespace kobaltrak
