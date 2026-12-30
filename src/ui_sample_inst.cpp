#include "ui_sample_inst.h"
#include "theme.h"

#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kobaltrak {

namespace {
constexpr uint8_t kNoteMin = 1;
constexpr uint8_t kNoteMiddleC = 61; // C-5 in OpenMPT
} // namespace

void SampleInstUI::DrawSamplesTab(ModuleDoc& doc, const FontSet& fonts, SampleEditorState& state,
                                  const std::function<void(int)>& onLoadSample,
                                  const std::function<void(int)>& onSaveSample) {
    int waveBins = std::clamp(static_cast<int>(ImGui::GetContentRegionAvail().x), 120, 1600);
    SampleViewData sv = doc.GetSampleSnapshot(state.selectedSample, waveBins, state.zoom);
    if (!sv.valid) return;

    int numSamples = std::max(1, sv.numSamples);
    state.selectedSample = std::clamp(sv.sampleIdx, 1, numSamples);

    bool narrowSmp = ImGui::GetContentRegionAvail().x < 560.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("SampleTopPanel", ImVec2(0, narrowSmp ? 228.0f : 196.0f), true, ImGuiWindowFlags_NoScrollbar);
    {
        // Row 1: Sample selector, Load/Save, and format readout
        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Sample");
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("-##smpm")) state.selectedSample = std::max(1, state.selectedSample - 1);
        ImGui::SameLine(0, 5);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%02d / %02d", state.selectedSample, numSamples);
        ImGui::SameLine(0, 5);
        if (ImGui::SmallButton("+##smpp")) state.selectedSample = std::min(numSamples, state.selectedSample + 1);
        if (fonts.uiTabular) ImGui::PopFont();

        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("New##newsmp")) {
            int ns = doc.AddNewSample();
            if (ns > 0) state.selectedSample = ns;
        }
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("Load...")) {
            if (onLoadSample) onLoadSample(state.selectedSample);
        }
        ImGui::SameLine(0, 4);
        if (!sv.hasData) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Save WAV...")) {
            if (onSaveSample) onSaveSample(state.selectedSample);
        }
        if (!sv.hasData) ImGui::EndDisabled();

        if (!narrowSmp) ImGui::SameLine(0, 12);
        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%u frames | %s | %s%s",
                           unsigned(sv.length),
                           sv.isAdlib ? "OPL3 FM" : (sv.is16Bit ? "16-bit" : "8-bit"),
                           sv.isStereo ? "Stereo" : "Mono",
                           sv.isExternal ? " | Ext" : "");
        if (fonts.uiTabular) ImGui::PopFont();

        // Row 2: DSP Action Buttons
        ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.22f));
        if (ImGui::SmallButton("Play C-5")) doc.PreviewNote(kNoteMiddleC, state.selectedSample, false);
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Normalize")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::Normalize);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Scale sample peak to 0 dBFS");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Amp +")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::AmplifyUp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Amplify sample level (+25%%)");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Amp -")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::AmplifyDown);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Attenuate sample level (-20%%)");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Reverse")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::Reverse);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reverse sample audio");
        if (!narrowSmp) ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Invert")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::Invert);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Invert sample waveform polarity (180 deg phase flip)");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("DC")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::DcOffset);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove DC offset (re-center waveform around zero)");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Trim")) doc.ApplySampleOp(state.selectedSample, ModuleDoc::SampleOp::Trim);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Trim leading and trailing silence");

        ImGui::Separator();

        // Row 3: Name, Vol, Glb, Pan checkbox + actual Panning slider
        char nameBuf[64] = {};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", sv.name.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Name");
        ImGui::SameLine(0, 5);
        ImGui::SetNextItemWidth(narrowSmp ? 104.0f : 148.0f);
        if (ImGui::InputText("##SmpName", nameBuf, sizeof(nameBuf))) {
            doc.SetSampleName(state.selectedSample, nameBuf);
        }

        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        ImGui::SameLine(0, 8);
        int defVol = sv.defaultVol;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Vol");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowSmp ? 50.0f : 62.0f);
        if (ImGui::SliderInt("##DefVol", &defVol, 0, 64)) doc.SetSampleDefVol(state.selectedSample, defVol);

        ImGui::SameLine(0, 8);
        int globVol = sv.globalVol;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Glb");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sample Global Volume multiplier (0..64)");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowSmp ? 50.0f : 60.0f);
        if (ImGui::SliderInt("##GlobVol", &globVol, 0, 64)) doc.SetSampleGlobalVol(state.selectedSample, globVol);

        if (!narrowSmp) ImGui::SameLine(0, 8);
        bool setPan = sv.setPan;
        if (ImGui::Checkbox("Pan", &setPan)) doc.SetSampleSetPan(state.selectedSample, setPan);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable sample default panning (overrides channel pan when note triggers)");
        ImGui::SameLine(0, 4);
        int panVal = sv.panning;
        ImGui::SetNextItemWidth(narrowSmp ? 68.0f : 76.0f);
        if (ImGui::SliderInt("##SmpPan", &panVal, 0, 256, "%d")) doc.SetSamplePanning(state.selectedSample, panVal);

        // Row 4: Base Freq, Zoom, Loop Mode, Loop Start & Loop End
        if (narrowSmp) ImGui::SameLine(0, 10);
        int c5 = static_cast<int>(sv.c5Speed);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Freq");
        ImGui::SameLine(0, 5);
        ImGui::SetNextItemWidth(78);
        if (ImGui::DragInt("##C5Freq", &c5, 100.0f, 1000, 192000, "%d Hz")) {
            doc.SetSampleC5Speed(state.selectedSample, static_cast<uint32_t>(std::clamp(c5, 1000, 192000)));
        }

        ImGui::SameLine(0, 8);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Zoom");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowSmp ? 54.0f : 70.0f);
        ImGui::SliderFloat("##SmpZoom", &state.zoom, 1.0f, 16.0f, "%.1fx");

        if (!narrowSmp) ImGui::SameLine(0, 8);
        int loopMode = sv.loopMode;
        const char* loopModes[] = {"Loop: Off", "Loop: Fwd", "Loop: PingPong"};
        ImGui::SetNextItemWidth(112);
        if (ImGui::Combo("##LoopMode", &loopMode, loopModes, 3)) {
            doc.SetSampleLoopMode(state.selectedSample, loopMode);
        }

        ImGui::SameLine(0, 8);
        int maxLen = std::max(1, static_cast<int>(sv.length));
        int lStart = static_cast<int>(sv.loopStart);
        int lEnd = static_cast<int>(sv.loopEnd);
        if (sv.length == 0) ImGui::BeginDisabled();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Start");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(68);
        if (ImGui::DragInt("##LoopStart", &lStart, 16.0f, 0, std::max(0, maxLen - 1))) {
            doc.SetSampleLoopPoints(state.selectedSample, static_cast<uint32_t>(std::max(0, lStart)),
                                    static_cast<uint32_t>(std::max(lStart + 1, lEnd)));
        }
        ImGui::SameLine(0, 6);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "End");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(68);
        if (ImGui::DragInt("##LoopEnd", &lEnd, 16.0f, 1, maxLen)) {
            doc.SetSampleLoopPoints(state.selectedSample, static_cast<uint32_t>(std::clamp(lStart, 0, std::max(0, lEnd - 1))),
                                    static_cast<uint32_t>(std::clamp(lEnd, 1, maxLen)));
        }
        if (sv.length == 0) ImGui::EndDisabled();

        if (fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Waveform Canvas or OPL3 FM Patch View
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_CRUST));
    ImGui::BeginChild("SampleWaveformArea", ImVec2(0, 0), true);
    {
        if (sv.isAdlib) {
            if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "OPL3 / AdLib FM Instrument Patch");
            if (fonts.uiBold) ImGui::PopFont();
            ImGui::Separator();
            if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
            ImGui::TextWrapped("Modulator — AM/Vib/EG/KSR: 0x%02X   KSL/Level: 0x%02X   AR/DR: 0x%02X   SL/RR: 0x%02X   Wave: %u",
                               sv.adlib[0], sv.adlib[2], sv.adlib[4], sv.adlib[6], sv.adlib[8] & 7);
            ImGui::Spacing();
            ImGui::TextWrapped("Carrier — AM/Vib/EG/KSR: 0x%02X   KSL/Level: 0x%02X   AR/DR: 0x%02X   SL/RR: 0x%02X   Wave: %u",
                               sv.adlib[1], sv.adlib[3], sv.adlib[5], sv.adlib[7], sv.adlib[9] & 7);
            ImGui::Spacing();
            ImGui::TextWrapped("Feedback / Connection: 0x%02X (%s Synthesis)",
                               sv.adlib[10], (sv.adlib[10] & 1) ? "Additive" : "FM");
            if (fonts.uiTabular) ImGui::PopFont();
        } else {
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImVec2 sz = ImGui::GetContentRegionAvail();
            sz.x = std::max(sz.x, 120.0f);
            sz.y = std::max(sz.y, 120.0f);
            ImDrawList* dl = ImGui::GetWindowDrawList();

            dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), theme::HexU32(theme::HEX_CRUST));
            float midY = p0.y + sz.y * 0.5f;
            dl->AddLine(ImVec2(p0.x, midY), ImVec2(p0.x + sz.x, midY), theme::HexU32(theme::HEX_SURFACE1));

            if (sv.hasData && !sv.waveMin.empty()) {
                size_t visibleLen = std::max<size_t>(1, static_cast<size_t>(double(sv.length) / std::max(1.0f, state.zoom)));

                if (sv.loopMode > 0 && sv.loopEnd > sv.loopStart && sv.loopStart < visibleLen) {
                    float lx0 = p0.x + sz.x * (float(sv.loopStart) / float(visibleLen));
                    float lx1 = p0.x + sz.x * std::min(1.0f, float(sv.loopEnd) / float(visibleLen));
                    dl->AddRectFilled(ImVec2(lx0, p0.y), ImVec2(lx1, p0.y + sz.y), theme::HexU32(theme::HEX_BLUE, 24));
                    dl->AddLine(ImVec2(lx0, p0.y), ImVec2(lx0, p0.y + sz.y), theme::HexU32(theme::HEX_COL_INST), 1.5f);
                    dl->AddLine(ImVec2(lx1, p0.y), ImVec2(lx1, p0.y + sz.y), theme::HexU32(theme::HEX_COL_EFFECT), 1.5f);
                }

                int cols = static_cast<int>(sz.x);
                int bins = static_cast<int>(sv.waveMin.size());
                ImU32 waveCol = theme::HexU32(theme::HEX_BLUE);
                ImU32 waveFill = theme::HexU32(theme::HEX_LAVENDER, 120);
                for (int px = 0; px < cols; ++px) {
                    int b = std::clamp((px * bins) / std::max(1, cols), 0, bins - 1);
                    float y0 = midY - sv.waveMax[b] * (sz.y * 0.44f);
                    float y1 = midY - sv.waveMin[b] * (sz.y * 0.44f);
                    dl->AddLine(ImVec2(p0.x + px, y0), ImVec2(p0.x + px, std::max(y0 + 1.0f, y1)), waveFill);
                    dl->AddRectFilled(ImVec2(p0.x + px, y0), ImVec2(p0.x + px + 1, y0 + 1.5f), waveCol);
                }
            } else {
                ImGui::SetCursorPos(ImVec2(20, 20));
                ImGui::TextColored(theme::Hex(theme::HEX_OVERLAY0), "Empty sample slot — click Load... to import WAV/FLAC/OGG/Opus.");
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void SampleInstUI::DrawInstrumentsTab(ModuleDoc& doc, const FontSet& fonts, InstrumentEditorState& state,
                                       const std::function<void(int)>& onOpenPluginSlot) {
    InstrumentViewData iv = doc.GetInstrumentSnapshot(state.selectedInstrument);
    if (iv.numInstruments == 0) {
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0),
                           "This module (%s) uses Sample Mode (0 instruments).", iv.formatLabel.c_str());
        if (ImGui::Button("Create Instrument 1")) {
            doc.CreateFirstInstrument();
            state.selectedInstrument = 1;
        }
        return;
    }

    state.selectedInstrument = std::clamp(state.selectedInstrument, 1, iv.numInstruments);
    if (!iv.valid) {
        ImGui::TextColored(theme::Hex(theme::HEX_OVERLAY0), "Instrument slot %d is empty.", state.selectedInstrument);
        return;
    }

    int maxSmp = std::max(1, iv.numSamples);
    state.mapTargetSample = std::clamp(state.mapTargetSample, 1, maxSmp);
    auto plugSlots = doc.InspectPluginSlots();

    // Top Instrument Properties Panel
    bool narrowIns = ImGui::GetContentRegionAvail().x < 560.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("InstTopPanel", ImVec2(0, narrowIns ? 228.0f : 172.0f), true, ImGuiWindowFlags_NoScrollbar);
    {
        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Inst");
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("-##insm")) state.selectedInstrument = std::max(1, state.selectedInstrument - 1);
        ImGui::SameLine(0, 5);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%02d / %02d", state.selectedInstrument, iv.numInstruments);
        ImGui::SameLine(0, 5);
        if (ImGui::SmallButton("+##insp")) state.selectedInstrument = std::min(iv.numInstruments, state.selectedInstrument + 1);
        if (fonts.uiTabular) ImGui::PopFont();

        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("New##newins")) {
            int ni = doc.AddNewInstrument();
            if (ni > 0) state.selectedInstrument = ni;
        }

        ImGui::SameLine(0, 6);
        char nameBuf[64] = {};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", iv.name.c_str());
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Name");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowIns ? 82.0f : 190.0f);
        if (ImGui::InputText("##InstName", nameBuf, sizeof(nameBuf))) {
            doc.SetInstrumentName(state.selectedInstrument, nameBuf);
        }
        ImGui::SameLine(0, 6);
        ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.22f));
        if (ImGui::Button(narrowIns ? "C-5" : "Play C-5")) {
            doc.PreviewNote(kNoteMiddleC, state.selectedInstrument, true);
        }
        ImGui::PopStyleColor();

        ImGui::Separator();
        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);

        int gvol = iv.globalVol;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Vol");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowIns ? 72.0f : 88.0f);
        if (ImGui::SliderInt("##IGVol", &gvol, 0, 64)) doc.SetInstrumentGlobalVol(state.selectedInstrument, gvol);

        ImGui::SameLine(0, 10);
        int fade = iv.fadeOut;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Fade");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Fade-out speed after Key-Off / Note-Fade (higher = faster fade)");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(108.0f);
        if (ImGui::InputInt("##IFade", &fade, 64, 256)) doc.SetInstrumentFadeOut(state.selectedInstrument, fade);

        if (!narrowIns) ImGui::SameLine(0, 10);
        int nna = iv.nna;
        const char* nnaItems[] = {"Cut", "Continue", "Note Off", "Note Fade"};
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "NNA");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Note Action: what happens to the previous note on the same channel when a new note plays");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(100);
        if (ImGui::Combo("##INNA", &nna, nnaItems, 4)) doc.SetInstrumentNNA(state.selectedInstrument, nna);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Note Action: Cut / Continue (polyphony) / Note Off / Note Fade");

        int cut = iv.cutoff;
        bool useCut = iv.cutoffEnabled;
        if (ImGui::Checkbox("Cutoff", &useCut)) doc.SetInstrumentCutoff(state.selectedInstrument, cut, useCut);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable resonant low-pass filter cutoff for this instrument");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowIns ? 76.0f : 96.0f);
        if (ImGui::SliderInt("##ICut", &cut, 0, 127)) doc.SetInstrumentCutoff(state.selectedInstrument, cut, true);

        ImGui::SameLine(0, 10);
        int reso = iv.resonance;
        bool useReso = iv.resonanceEnabled;
        if (ImGui::Checkbox("Reso", &useReso)) doc.SetInstrumentResonance(state.selectedInstrument, reso, useReso);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable filter resonance peak for this instrument");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(narrowIns ? 76.0f : 96.0f);
        if (ImGui::SliderInt("##IReso", &reso, 0, 127)) doc.SetInstrumentResonance(state.selectedInstrument, reso, true);

        // Plugin & MIDI Channel Routing Row
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Plugin");
        ImGui::SameLine(0, 6);
        std::string curPlugLbl = "None";
        if (iv.mixPlug > 0) {
            char b[64];
            std::snprintf(b, sizeof(b), "FX%02d", iv.mixPlug);
            curPlugLbl = b;
            for (const auto& s : plugSlots) {
                if (s.slotIndex == iv.mixPlug) {
                    curPlugLbl += ": " + (s.name.empty() ? s.libraryName : s.name);
                    break;
                }
            }
        }
        ImGui::SetNextItemWidth(narrowIns ? 116.0f : 210.0f);
        if (ImGui::BeginCombo("##InsMixPlug", curPlugLbl.c_str())) {
            if (ImGui::Selectable("None", iv.mixPlug == 0)) doc.SetInstrumentMixPlugin(state.selectedInstrument, 0);
            for (const auto& s : plugSlots) {
                char opt[96];
                std::snprintf(opt, sizeof(opt), "FX%02d: %s [%s]", s.slotIndex,
                              (s.name.empty() ? s.libraryName : s.name).c_str(),
                              PluginHost::FormatName(s.format));
                if (ImGui::Selectable(opt, iv.mixPlug == s.slotIndex)) {
                    doc.SetInstrumentMixPlugin(state.selectedInstrument, s.slotIndex);
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine(0, 6);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), narrowIns ? "Ch" : "MIDI Ch");
        ImGui::SameLine(0, 4);
        char midiLbl[24];
        if (iv.midiChannel == 0) std::snprintf(midiLbl, sizeof(midiLbl), "Off");
        else if (iv.midiChannel == 17) std::snprintf(midiLbl, sizeof(midiLbl), "Map");
        else std::snprintf(midiLbl, sizeof(midiLbl), "Ch %02d", iv.midiChannel);
        ImGui::SetNextItemWidth(narrowIns ? 68.0f : 82.0f);
        if (ImGui::BeginCombo("##InsMidiCh", midiLbl)) {
            if (ImGui::Selectable("Off", iv.midiChannel == 0)) doc.SetInstrumentMidiChannel(state.selectedInstrument, 0);
            for (int ch = 1; ch <= 16; ++ch) {
                char cl[16]; std::snprintf(cl, sizeof(cl), "Ch %02d", ch);
                if (ImGui::Selectable(cl, iv.midiChannel == ch)) doc.SetInstrumentMidiChannel(state.selectedInstrument, ch);
            }
            if (ImGui::Selectable("Mapped", iv.midiChannel == 17)) doc.SetInstrumentMidiChannel(state.selectedInstrument, 17);
            ImGui::EndCombo();
        }

        if (iv.mixPlug > 0 && onOpenPluginSlot) {
            ImGui::SameLine(0, 5);
            if (ImGui::SmallButton(narrowIns ? "FX" : "Edit FX")) onOpenPluginSlot(iv.mixPlug);
        }
        if (fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Bottom split: Interactive Envelope Editor (left) + Editable Note-Sample Map (right)
    float availW = ImGui::GetContentRegionAvail().x;
    float mapMinW = 166.0f;
    float envW = std::max(200.0f, std::min(availW * 0.68f, availW - mapMinW));

    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_CRUST));
    ImGui::BeginChild("EnvEditorPane", ImVec2(envW, 0), true);
    {
        if (ImGui::BeginTabBar("EnvTabs")) {
            if (ImGui::BeginTabItem("Volume")) { state.activeEnvTab = 0; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Panning")) { state.activeEnvTab = 1; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Pitch / Filter")) { state.activeEnvTab = 2; ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }

        const EnvData& env = (state.activeEnvTab == 0) ? iv.volEnv
                           : (state.activeEnvTab == 1 ? iv.panEnv : iv.pitchEnv);

        bool narrowEnv = ImGui::GetContentRegionAvail().x < 340.0f;
        bool enabled = env.enabled;
        bool loop = env.loop;
        bool sustain = env.sustain;
        bool carry = env.carry;
        if (ImGui::Checkbox("Enabled", &enabled)) doc.SetInstrumentEnvFlag(state.selectedInstrument, state.activeEnvTab, 0, enabled);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable this envelope");
        ImGui::SameLine(0, 6);
        if (ImGui::Checkbox("Loop", &loop)) doc.SetInstrumentEnvFlag(state.selectedInstrument, state.activeEnvTab, 1, loop);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Loop the envelope between its loop start and end points");
        if (!narrowEnv) ImGui::SameLine(0, 6);
        if (ImGui::Checkbox("Sustain", &sustain)) doc.SetInstrumentEnvFlag(state.selectedInstrument, state.activeEnvTab, 2, sustain);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hold/loop envelope at sustain points until Key-Off");
        ImGui::SameLine(0, 6);
        if (ImGui::Checkbox("Carry", &carry)) doc.SetInstrumentEnvFlag(state.selectedInstrument, state.activeEnvTab, 3, carry);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Envelope Carry: continue from previous note's envelope position instead of resetting to tick 0");

        if (!narrowEnv) ImGui::SameLine(0, 8);
        if (ImGui::SmallButton("+ Node")) {
            uint16_t nextT = env.nodes.empty() ? 0 : static_cast<uint16_t>(env.nodes.back().tick + 16);
            doc.AddInstrumentEnvNode(state.selectedInstrument, state.activeEnvTab, nextT, 32);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add envelope node (or double-click canvas)");
        ImGui::SameLine(0, 4);
        if (env.nodes.size() <= 2) ImGui::BeginDisabled();
        if (ImGui::SmallButton("- Node")) {
            doc.DeleteInstrumentEnvNode(state.selectedInstrument, state.activeEnvTab, static_cast<int>(env.nodes.size()) - 1);
        }
        if (env.nodes.size() <= 2) ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove last node (or right-click any node)");

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 sz = ImGui::GetContentRegionAvail();
        sz.x = std::max(sz.x, 120.0f);
        sz.y = std::max(sz.y, 100.0f);
        ImGui::InvisibleButton("##EnvCanvas", sz);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), theme::HexU32(theme::HEX_CRUST));
        for (int g = 0; g <= 4; ++g) {
            float gy = p0.y + sz.y * (float(g) / 4.0f);
            dl->AddLine(ImVec2(p0.x, gy), ImVec2(p0.x + sz.x, gy), theme::HexU32(theme::HEX_SURFACE0));
        }

        uint32_t maxTick = 64;
        for (const auto& pt : env.nodes) maxTick = std::max<uint32_t>(maxTick, pt.tick + 16);

        auto toScreen = [&](uint32_t tick, uint8_t val) -> ImVec2 {
            float x = p0.x + 12.0f + (sz.x - 24.0f) * (float(tick) / float(maxTick));
            float y = p0.y + sz.y - 12.0f - (sz.y - 24.0f) * (float(std::clamp<int>(val, 0, 64)) / 64.0f);
            return ImVec2(x, y);
        };

        ImU32 lineCol = enabled ? theme::HexU32(theme::HEX_BLUE) : theme::HexU32(theme::HEX_OVERLAY0);
        for (size_t i = 0; i + 1 < env.nodes.size(); ++i) {
            dl->AddLine(toScreen(env.nodes[i].tick, env.nodes[i].value),
                        toScreen(env.nodes[i + 1].tick, env.nodes[i + 1].value), lineCol, 2.2f);
        }

        ImVec2 mp = ImGui::GetMousePos();
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) state.draggingPoint = -1;

        bool hitNode = false;
        for (size_t i = 0; i < env.nodes.size(); ++i) {
            ImVec2 sp = toScreen(env.nodes[i].tick, env.nodes[i].value);
            float dist = std::hypot(mp.x - sp.x, mp.y - sp.y);
            if (dist < 10.0f) hitNode = true;

            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && dist < 10.0f) {
                state.draggingPoint = static_cast<int>(i);
            }
            // Right-click a node (> 0) to delete it
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && dist < 10.0f && i > 0) {
                doc.DeleteInstrumentEnvNode(state.selectedInstrument, state.activeEnvTab, static_cast<int>(i));
                state.draggingPoint = -1;
                break;
            }
            if (state.draggingPoint == static_cast<int>(i) && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                float normY = 1.0f - std::clamp((mp.y - (p0.y + 12.0f)) / std::max(1.0f, sz.y - 24.0f), 0.0f, 1.0f);
                uint8_t newVal = static_cast<uint8_t>(std::lround(normY * 64.0f));
                uint16_t newTick = env.nodes[i].tick;
                if (i > 0) {
                    float normX = std::clamp((mp.x - (p0.x + 12.0f)) / std::max(1.0f, sz.x - 24.0f), 0.0f, 1.0f);
                    uint16_t minT = static_cast<uint16_t>(env.nodes[i - 1].tick + 1);
                    uint16_t maxT = (i + 1 < env.nodes.size()) ? static_cast<uint16_t>(env.nodes[i + 1].tick - 1) : 2000;
                    newTick = static_cast<uint16_t>(std::clamp<int>(int(std::lround(normX * maxTick)), minT, std::max<int>(minT, maxT)));
                }
                doc.SetInstrumentEnvNode(state.selectedInstrument, state.activeEnvTab, static_cast<int>(i), newTick, newVal);
            }
            bool isDragging = (state.draggingPoint == static_cast<int>(i));
            dl->AddCircleFilled(sp, isDragging ? 6.0f : 4.5f,
                                isDragging ? theme::HexU32(theme::HEX_LAVENDER) : theme::HexU32(theme::HEX_BLUE));
            dl->AddCircle(sp, isDragging ? 6.0f : 4.5f, theme::HexU32(theme::HEX_TEXT), 12, 1.2f);
        }

        // Double-click empty canvas area to insert a new envelope node
        if (ImGui::IsItemHovered() && !hitNode && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            float normX = std::clamp((mp.x - (p0.x + 12.0f)) / std::max(1.0f, sz.x - 24.0f), 0.0f, 1.0f);
            float normY = 1.0f - std::clamp((mp.y - (p0.y + 12.0f)) / std::max(1.0f, sz.y - 24.0f), 0.0f, 1.0f);
            uint16_t newTick = static_cast<uint16_t>(std::max(1L, std::lround(normX * maxTick)));
            uint8_t newVal = static_cast<uint8_t>(std::lround(normY * 64.0f));
            doc.AddInstrumentEnvNode(state.selectedInstrument, state.activeEnvTab, newTick, newVal);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Right: Editable Note-Sample Map
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("NoteMapPane", ImVec2(0, 0), true);
    {
        if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Note-Sample Map");
        if (fonts.uiBold) ImGui::PopFont();

        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        if (ImGui::SmallButton("-##mapallm")) state.mapTargetSample = std::max(1, state.mapTargetSample - 1);
        ImGui::SameLine(0, 3);
        ImGui::Text("%02d", state.mapTargetSample);
        ImGui::SameLine(0, 3);
        if (ImGui::SmallButton("+##mapallp")) state.mapTargetSample = std::min(maxSmp, state.mapTargetSample + 1);
        ImGui::SameLine(0, 5);
        if (ImGui::SmallButton("All")) {
            doc.SetInstrumentAllNoteSample(state.selectedInstrument, static_cast<uint16_t>(state.mapTargetSample));
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Assign all notes to Sample %02d", state.mapTargetSample);
        ImGui::Separator();

        ImGui::BeginChild("NoteMapList", ImVec2(0, 0), false);
        for (int n = 36; n < 96; ++n) {
            ImGui::PushID(n);
            char nb[4];
            ModuleDoc::FormatNote(static_cast<uint8_t>(kNoteMin + n), nb);
            int curS = static_cast<int>(iv.keyboard[n]);
            ImGui::Text("%s", nb);
            ImGui::SameLine(0, 6);
            if (ImGui::SmallButton("-")) {
                doc.SetInstrumentNoteSample(state.selectedInstrument, n, static_cast<uint16_t>(std::max(0, curS - 1)));
            }
            ImGui::SameLine(0, 4);
            ImGui::TextColored(curS > 0 ? theme::Hex(theme::HEX_COL_INST) : theme::Hex(theme::HEX_OVERLAY0), "S%02d", curS);
            ImGui::SameLine(0, 4);
            if (ImGui::SmallButton("+")) {
                doc.SetInstrumentNoteSample(state.selectedInstrument, n, static_cast<uint16_t>(std::min(maxSmp, curS + 1)));
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace kobaltrak
