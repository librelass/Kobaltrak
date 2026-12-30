#include "ui_plugins.h"
#include "theme.h"

#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kobaltrak {

namespace {

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

ImVec4 FormatBadgeColor(PluginInfo::Format fmt) {
    switch (fmt) {
        case PluginInfo::CLAP: return theme::Hex(theme::HEX_BLUE);
        case PluginInfo::LV2:  return theme::Hex(theme::HEX_COL_INST);
        case PluginInfo::VST3: return theme::Hex(theme::HEX_LAVENDER);
        case PluginInfo::BuiltInDsp: return theme::Hex(theme::HEX_COL_VOL);
        case PluginInfo::WindowsUnsupported: return theme::Hex(theme::HEX_COL_EFFECT);
    }
    return theme::Hex(theme::HEX_SUBTEXT0);
}

void DrawFormatBadge(PluginInfo::Format fmt) {
    const char* label = PluginHost::FormatName(fmt);
    ImVec4 col = FormatBadgeColor(fmt);
    ImVec2 textSz = ImGui::CalcTextSize(label);
    const float padX = 6.0f;
    const float padY = 2.0f;
    ImVec2 sz(textSz.x + padX * 2.0f, textSz.y + padY * 2.0f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 bgCol = ImGui::GetColorU32(ImVec4(col.x, col.y, col.z, 0.20f));
    ImU32 brdCol = ImGui::GetColorU32(ImVec4(col.x, col.y, col.z, 0.65f));
    ImU32 txtCol = ImGui::GetColorU32(col);
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), bgCol, 3.0f);
    dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), brdCol, 3.0f);
    dl->AddText(ImVec2(p.x + padX, p.y + padY), txtCol, label);
    ImGui::Dummy(sz);
}

void DrawAuditionKeyboard(ModuleDoc& doc, const FontSet& fonts, PluginsUIState& state, int slotIdx) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Audition");
    ImGui::SameLine(0, 8);
    if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
    if (ImGui::SmallButton("-##aoctm")) state.auditionOctave = std::max(1, state.auditionOctave - 1);
    ImGui::SameLine(0, 4);
    ImGui::Text("Oct %d", state.auditionOctave);
    ImGui::SameLine(0, 4);
    if (ImGui::SmallButton("+##aoctp")) state.auditionOctave = std::min(7, state.auditionOctave + 1);
    if (fonts.uiTabular) ImGui::PopFont();
    ImGui::SameLine(0, 12);
    if (ImGui::SmallButton("All Notes Off")) {
        doc.StopPluginNotes(slotIdx);
        state.heldAuditionNote = -1;
    }

    ImVec2 p0 = ImGui::GetCursorScreenPos();
    float availW = std::max(180.0f, ImGui::GetContentRegionAvail().x - 4.0f);
    float kbW = std::min(availW, 460.0f);
    float kbH = 50.0f;
    ImGui::InvisibleButton("##AuditionKb", ImVec2(kbW, kbH));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    static constexpr int kWhiteOffsets[14] = {0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23};
    static constexpr int kBlackAfterWhite[14] = {1, 3, -1, 6, 8, 10, -1, 13, 15, -1, 18, 20, 22, -1};
    int baseNote = state.auditionOctave * 12;
    float wKeyW = kbW / 14.0f;
    float bKeyW = wKeyW * 0.62f;
    float bKeyH = kbH * 0.60f;

    int hoveredNote = -1;
    if (ImGui::IsItemHovered()) {
        ImVec2 mp = ImGui::GetMousePos();
        // Check black keys first (on top)
        for (int i = 0; i < 14; ++i) {
            if (kBlackAfterWhite[i] < 0) continue;
            float bx = p0.x + (i + 1) * wKeyW - bKeyW * 0.5f;
            if (mp.x >= bx && mp.x <= bx + bKeyW && mp.y >= p0.y && mp.y <= p0.y + bKeyH) {
                hoveredNote = baseNote + kBlackAfterWhite[i];
                break;
            }
        }
        if (hoveredNote < 0) {
            int wi = std::clamp(static_cast<int>((mp.x - p0.x) / wKeyW), 0, 13);
            hoveredNote = baseNote + kWhiteOffsets[wi];
        }
    }

    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoveredNote >= 0) {
        if (state.heldAuditionNote >= 0) {
            doc.PreviewPluginNote(slotIdx, state.heldAuditionNote, 0, false);
        }
        doc.PreviewPluginNote(slotIdx, hoveredNote, 112, true);
        state.heldAuditionNote = hoveredNote;
        state.heldAuditionSlot = slotIdx;
    } else if (state.heldAuditionNote >= 0 && state.heldAuditionSlot == slotIdx &&
               !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        doc.PreviewPluginNote(slotIdx, state.heldAuditionNote, 0, false);
        state.heldAuditionNote = -1;
    }

    // Draw white keys
    for (int i = 0; i < 14; ++i) {
        int note = baseNote + kWhiteOffsets[i];
        bool active = (state.heldAuditionNote == note && state.heldAuditionSlot == slotIdx);
        bool hov = (hoveredNote == note);
        float x0 = p0.x + i * wKeyW;
        ImU32 fill = active ? theme::HexU32(theme::HEX_BLUE)
                   : (hov ? theme::HexU32(theme::HEX_SURFACE2) : theme::HexU32(theme::HEX_TEXT, 220));
        dl->AddRectFilled(ImVec2(x0 + 0.5f, p0.y), ImVec2(x0 + wKeyW - 0.5f, p0.y + kbH), fill, 2.0f);
        dl->AddRect(ImVec2(x0 + 0.5f, p0.y), ImVec2(x0 + wKeyW - 0.5f, p0.y + kbH), theme::HexU32(theme::HEX_CRUST), 2.0f);
        if (i % 7 == 0) {
            char cLbl[8];
            std::snprintf(cLbl, sizeof(cLbl), "C%d", state.auditionOctave + i / 7);
            dl->AddText(ImVec2(x0 + 3.0f, p0.y + kbH - 16.0f), theme::HexU32(theme::HEX_CRUST), cLbl);
        }
    }
    // Draw black keys
    for (int i = 0; i < 14; ++i) {
        if (kBlackAfterWhite[i] < 0) continue;
        int note = baseNote + kBlackAfterWhite[i];
        bool active = (state.heldAuditionNote == note && state.heldAuditionSlot == slotIdx);
        bool hov = (hoveredNote == note);
        float bx = p0.x + (i + 1) * wKeyW - bKeyW * 0.5f;
        ImU32 fill = active ? theme::HexU32(theme::HEX_LAVENDER)
                   : (hov ? theme::HexU32(theme::HEX_SURFACE1) : theme::HexU32(theme::HEX_CRUST));
        dl->AddRectFilled(ImVec2(bx, p0.y), ImVec2(bx + bKeyW, p0.y + bKeyH), fill, 2.0f);
        dl->AddRect(ImVec2(bx, p0.y), ImVec2(bx + bKeyW, p0.y + bKeyH), theme::HexU32(theme::HEX_SURFACE0), 2.0f);
    }
}

void DrawParameterEditorBody(ModuleDoc& doc, const FontSet& fonts, PluginsUIState& state,
                             const PluginSlotDetail& det, bool isFloating,
                             const std::function<void(const std::string&)>& onNotify) {
    int slotIdx = det.slotIndex;
    float paneW = ImGui::GetContentRegionAvail().x;
    bool narrow = paneW < 520.0f;
    bool veryNarrow = paneW < 410.0f;

    // Header row: Badge, Name, Controls
    DrawFormatBadge(det.format);
    ImGui::SameLine(0, 8);
    if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
    {
        char hdrRaw[128];
        std::snprintf(hdrRaw, sizeof(hdrRaw), "FX%02d: %s", slotIdx,
                      det.name.empty() ? det.libraryName.c_str() : det.name.c_str());
        ImFont* cf = ImGui::GetFont();
        float fsz = cf->FontSize * ImGui::GetIO().FontGlobalScale;
        std::string hdrClip = FontManager::TruncateWithEllipsis(cf, fsz, hdrRaw, std::max(80.0f, ImGui::GetContentRegionAvail().x - 8.0f));
        ImGui::TextColored(theme::Hex(theme::HEX_TEXT), "%s", hdrClip.c_str());
    }
    if (fonts.uiBold) ImGui::PopFont();

    if (!det.vendor.empty() && !narrow) {
        ImGui::SameLine(0, 10);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "by %s", det.vendor.c_str());
    }

    if (det.isWindowsOnly) {
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_COL_EFFECT));
        ImGui::TextWrapped("This slot references a Windows-only plugin (%s) which is skipped cleanly on native Linux. You can replace it with a native Linux CLAP, LV2, VST3, or built-in OpenMPT DSP plugin.",
                           det.libraryName.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Replace with Native / DSP Plugin...")) {
            state.pickerTargetSlot = slotIdx;
            state.showAddPicker = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear Slot")) {
            doc.ClearPluginSlot(slotIdx);
            if (onNotify) onNotify("Cleared FX" + std::to_string(slotIdx));
        }
        return;
    }

    // Action bar (wraps cleanly on narrow windows with zero clipping)
    bool bypassed = det.bypassed;
    ImGui::PushStyleColor(ImGuiCol_Button, bypassed ? theme::Hex(theme::HEX_COL_EFFECT, 0.30f) : theme::Hex(theme::HEX_COL_INST, 0.22f));
    if (ImGui::SmallButton(bypassed ? "Bypassed##byp" : "Active##byp")) {
        doc.SetPluginBypass(slotIdx, !bypassed);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle plugin bypass (pass audio through unprocessed)");
    ImGui::PopStyleColor();
    ImGui::SameLine(0, 6);

    bool masterFx = det.masterEffect;
    if (ImGui::Checkbox("Master FX", &masterFx)) {
        doc.SetPluginMasterEffect(slotIdx, masterFx);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Process the entire song's Master output through this plugin");

    if (det.hasNativeGui) {
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton(det.nativeGuiOpen ? "Close GUI" : "Native GUI")) {
            if (det.nativeGuiOpen) {
                doc.ClosePluginNativeGui(slotIdx);
            } else if (!doc.OpenPluginNativeGui(slotIdx)) {
                if (onNotify) onNotify("Plugin does not provide a compatible Linux X11 GUI (or display unavailable); using built-in parameter UI.");
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open or close this plugin's native Linux X11 interface");
    }

    if (!isFloating) {
        if (!veryNarrow) ImGui::SameLine(0, 8);
        bool detached = state.floatingEditorSlots.count(slotIdx) > 0;
        if (ImGui::SmallButton(detached ? "Popout*" : "Popout")) {
            state.floatingEditorSlots.insert(slotIdx);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open this plugin's parameter editor in a floating window");
        ImGui::SameLine(0, 5);
        if (ImGui::SmallButton("Replace...")) {
            state.pickerTargetSlot = slotIdx;
            state.showAddPicker = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Replace this slot with another plugin");
        ImGui::SameLine(0, 5);
        ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_CLIP_ERROR, 0.24f));
        if (ImGui::SmallButton("Remove")) {
            state.floatingEditorSlots.erase(slotIdx);
            doc.ClearPluginSlot(slotIdx);
            if (onNotify) onNotify("Removed plugin from FX" + std::to_string(slotIdx));
            ImGui::PopStyleColor();
            return;
        }
        ImGui::PopStyleColor();
    }

    // Routing & Mix Controls Panel
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_CRUST));
    ImGui::BeginChild("##MixRoutingBox", ImVec2(0, narrow ? 96.0f : 66.0f), true, ImGuiWindowFlags_NoScrollbar);
    {
        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        float wetPct = (1.0f - det.dryRatio) * 100.0f;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Wet");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(veryNarrow ? 76.0f : (narrow ? 96.0f : 115.0f));
        if (ImGui::SliderFloat("##WetSlider", &wetPct, 0.0f, 100.0f, "%.0f%%")) {
            doc.SetPluginDryRatio(slotIdx, 1.0f - wetPct / 100.0f);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Wet / Dry balance (100%% = fully processed, 0%% = dry only)");

        ImGui::SameLine(0, 8);
        float gainMul = static_cast<float>(det.gain) * 0.1f;
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Gain");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(veryNarrow ? 68.0f : (narrow ? 82.0f : 94.0f));
        if (ImGui::SliderFloat("##GainSlider", &gainMul, 0.1f, 4.0f, "%.1fx")) {
            doc.SetPluginGain(slotIdx, static_cast<int>(std::lround(gainMul * 10.0f)));
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Plugin output gain multiplier (1.0x = unity)");

        if (!narrow) ImGui::SameLine(0, 10);
        const char* mixModes[] = {"Default", "Wet Sub", "Dry Sub", "Mix Sub", "Mid Sub", "L/R Bal", "Instrument"};
        int mm = std::clamp(det.mixMode, 0, 6);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Mode");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(veryNarrow ? 92.0f : 100.0f);
        if (ImGui::Combo("##MixMode", &mm, mixModes, 7)) {
            doc.SetPluginMixMode(slotIdx, mm);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("OpenMPT wet/dry mixing mode:\n"
                              "Default: standard wet/dry blend\n"
                              "Wet/Dry/Mix/Mid Sub: phase-subtraction modes\n"
                              "L/R Bal: stereo balance wet/dry\n"
                              "Instrument: full wet synth output");
        }

        ImGui::SameLine(0, 8);
        char outLbl[32];
        if (det.outputPlugin == 0) std::snprintf(outLbl, sizeof(outLbl), "Master");
        else std::snprintf(outLbl, sizeof(outLbl), "FX%02d", det.outputPlugin);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Out");
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(veryNarrow ? 76.0f : 86.0f);
        if (ImGui::BeginCombo("##OutRoute", outLbl)) {
            if (ImGui::Selectable("Master", det.outputPlugin == 0)) doc.SetPluginOutputPlugin(slotIdx, 0);
            for (int t = slotIdx + 1; t <= ModuleDoc::kMaxPluginSlots; ++t) {
                char opt[24];
                std::snprintf(opt, sizeof(opt), "FX%02d", t);
                if (ImGui::Selectable(opt, det.outputPlugin == t)) doc.SetPluginOutputPlugin(slotIdx, t);
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Route this plugin's output to Master or chain into a higher FX slot");

        // Second line: Routing summary + one-click assign + latency
        std::string routeInfo = "Inputs: ";
        if (det.masterEffect) routeInfo += "Master Bus";
        else if (det.routedChannels.empty() && det.routedInstruments.empty()) {
            routeInfo += "None";
        } else {
            bool first = true;
            for (int c : det.routedChannels) {
                if (!first) routeInfo += ", ";
                routeInfo += "Ch" + std::to_string(c);
                first = false;
            }
            for (int ins : det.routedInstruments) {
                if (!first) routeInfo += ", ";
                routeInfo += "Ins" + std::to_string(ins);
                first = false;
            }
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", routeInfo.c_str());

        if (det.isInstrument && det.routedInstruments.empty()) {
            ImGui::SameLine(0, 8);
            ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.28f));
            if (ImGui::SmallButton("+ Create Instrument")) {
                int newIns = doc.AssignPluginToNewInstrument(slotIdx);
                if (newIns > 0) {
                    if (onNotify) onNotify("Created Instrument " + std::to_string(newIns) + " routed to FX" + std::to_string(slotIdx));
                } else if (onNotify) {
                    onNotify("Current module format does not support instruments (use .mptm / .it / .xm).");
                }
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Create a dedicated Instrument routed to this synth on MIDI Ch 1 so you can sequence it in Patterns");
        } else if (!det.isInstrument && !det.masterEffect) {
            ImGui::SameLine(0, 8);
            GeneralViewData gv = doc.GetGeneralSnapshot();
            if (gv.valid && gv.numChannels > 0) {
                ImGui::SetNextItemWidth(92.0f);
                if (ImGui::BeginCombo("##QuickRouteCh", "+ Route Ch")) {
                    for (int c = 0; c < gv.numChannels; ++c) {
                        bool isRouted = (gv.channels[c].mixPlugin == slotIdx);
                        char cl[48];
                        std::snprintf(cl, sizeof(cl), "Ch %02d%s", c + 1, isRouted ? " (routed)" : "");
                        if (ImGui::Selectable(cl, isRouted)) {
                            doc.SetChannelMixPlugin(c, isRouted ? 0 : slotIdx);
                        }
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Assign or unassign tracker channels to feed audio into this effect");
            }
        }

        ImGui::SameLine(0, 10);
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "|  Latency: %u smp", unsigned(det.latencySamples));
        if (fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Audition keyboard for Instrument / MIDI-capable plugins
    if (det.isInstrument || det.format == PluginInfo::CLAP || det.format == PluginInfo::LV2 || det.format == PluginInfo::VST3) {
        if (det.isInstrument || state.showEffectAudition) {
            DrawAuditionKeyboard(doc, fonts, state, slotIdx);
            ImGui::Separator();
        }
    }

    // Parameter Filter Bar
    ImGui::AlignTextToFramePadding();
    if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
    ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Parameters (%u)", unsigned(det.params.size()));
    if (fonts.uiBold) ImGui::PopFont();
    ImGui::SameLine(0, 10);
    float filterRightReserve = (!det.isInstrument && det.format != PluginInfo::BuiltInDsp) ? 168.0f : 96.0f;
    ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x - filterRightReserve, 90.0f, 240.0f));
    ImGui::InputTextWithHint("##ParamFilter", "Filter parameters...", state.paramFilter, sizeof(state.paramFilter));
    ImGui::SameLine(0, 6);
    if (ImGui::SmallButton("Reset All")) {
        for (const auto& p : det.params) {
            if (!p.isReadOnly) doc.ResetPluginParameter(slotIdx, p.index);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset all editable parameters to plugin defaults");
    if (!det.isInstrument && det.format != PluginInfo::BuiltInDsp) {
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton(state.showEffectAudition ? "Hide Keys" : "MIDI Keys")) {
            state.showEffectAudition = !state.showEffectAudition;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show/hide MIDI audition keyboard (useful for synths/vocoders classified as effects)");
    }

    std::string flt = ToLowerAscii(state.paramFilter);

    // Parameter Controls Scrollable List
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_BASE));
    ImGui::BeginChild("##ParamScrollList", ImVec2(0, 0), true);
    {
        if (det.params.empty()) {
            ImGui::TextColored(theme::Hex(theme::HEX_OVERLAY0), "This plugin does not expose host-automatable parameters.");
        } else {
            if (ImGui::BeginTable("##ParamTbl", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Parameter", ImGuiTableColumnFlags_WidthStretch, 0.36f);
                ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, veryNarrow ? 68.0f : 92.0f);
                ImGui::TableSetupColumn("Rst", ImGuiTableColumnFlags_WidthFixed, 28.0f);

                for (const auto& p : det.params) {
                    if (!flt.empty() && ToLowerAscii(p.name).find(flt) == std::string::npos) continue;
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(p.index));

                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(p.isReadOnly ? theme::Hex(theme::HEX_OVERLAY0) : theme::Hex(theme::HEX_TEXT),
                                       "%s", p.name.c_str());

                    ImGui::TableNextColumn();
                    if (p.isReadOnly) ImGui::BeginDisabled();
                    if (p.isToggle) {
                        bool on = (p.normalizedValue >= 0.5f);
                        if (ImGui::Checkbox("##tog", &on)) {
                            doc.SetPluginParameter(slotIdx, p.index, on ? 1.0f : 0.0f);
                        }
                    } else {
                        float val = p.normalizedValue;
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::SliderFloat("##sld", &val, 0.0f, 1.0f, "")) {
                            doc.SetPluginParameter(slotIdx, p.index, val);
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            doc.ResetPluginParameter(slotIdx, p.index);
                        }
                    }
                    if (p.isReadOnly) ImGui::EndDisabled();

                    ImGui::TableNextColumn();
                    if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "%s", p.displayValue.c_str());
                    if (fonts.uiTabular) ImGui::PopFont();

                    ImGui::TableNextColumn();
                    if (!p.isReadOnly) {
                        if (ImGui::SmallButton("R")) {
                            doc.ResetPluginParameter(slotIdx, p.index);
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset to default");
                    }

                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace

void PluginsUI::DrawPluginsTab(ModuleDoc& doc, PluginHost& host, const FontSet& fonts,
                               PluginsUIState& state,
                               const std::function<void(const std::string&)>& onNotify) {
    auto slots = doc.InspectPluginSlots();
    float availW = ImGui::GetContentRegionAvail().x;
    bool stacked = availW < 620.0f;
    float rackW = stacked ? 0.0f : std::clamp(availW * 0.30f, 220.0f, 300.0f);
    float rackH = stacked ? 124.0f : 0.0f;

    // Ensure selectedSlot points to an occupied slot if any exist
    if (!slots.empty()) {
        bool foundSel = false;
        for (const auto& s : slots) {
            if (s.slotIndex == state.selectedSlot) { foundSel = true; break; }
        }
        if (!foundSel) state.selectedSlot = slots.front().slotIndex;
    }

    // Plugin Rack (top strip on narrow windows, left pane on wide windows)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("PluginRackPane", ImVec2(rackW, rackH), true, stacked ? ImGuiWindowFlags_NoScrollbar : 0);
    {
        if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
        ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Plugin Rack (%u)", unsigned(slots.size()));
        if (fonts.uiBold) ImGui::PopFont();

        if (stacked) {
            ImGui::SameLine(0, 8);
            ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.24f));
            if (ImGui::SmallButton("+ Add Plugin")) {
                state.pickerTargetSlot = 0;
                state.showAddPicker = true;
            }
            ImGui::PopStyleColor();
            ImGui::SameLine(0, 6);
            bool scanning = host.IsScanning();
            if (scanning) ImGui::BeginDisabled();
            if (ImGui::SmallButton(scanning ? "Scanning..." : "Rescan")) host.StartAsyncScan();
            if (scanning) ImGui::EndDisabled();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.24f));
            if (ImGui::Button("+ Add Plugin", ImVec2(-1, 0))) {
                state.pickerTargetSlot = 0;
                state.showAddPicker = true;
            }
            ImGui::PopStyleColor();
        }

        ImGui::Separator();

        ImGui::BeginChild("RackSlotList", ImVec2(0, stacked ? 0.0f : -30.0f), false,
                          stacked ? ImGuiWindowFlags_HorizontalScrollbar : 0);
        {
            ImFont* curF = ImGui::GetFont();
            float fSz = curF->FontSize * ImGui::GetIO().FontGlobalScale;

            for (size_t si = 0; si < slots.size(); ++si) {
                const auto& s = slots[si];
                if (stacked && si > 0) ImGui::SameLine(0, 6);
                ImGui::PushID(s.slotIndex);
                bool sel = (state.selectedSlot == s.slotIndex);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, sel ? theme::Hex(theme::HEX_SURFACE0) : theme::Hex(theme::HEX_CRUST));
                float cardW = stacked ? 186.0f : 0.0f;
                ImGui::BeginChild("SlotCard", ImVec2(cardW, 48), true, ImGuiWindowFlags_NoScrollbar);
                {
                    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        state.selectedSlot = s.slotIndex;
                    }
                    if (ImGui::IsWindowHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        state.selectedSlot = s.slotIndex;
                        state.floatingEditorSlots.insert(s.slotIndex);
                    }

                    float maxLblW = std::max(60.0f, ImGui::GetContentRegionAvail().x - 54.0f);
                    DrawFormatBadge(s.format);
                    ImGui::SameLine(0, 6);
                    if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
                    std::string dispName = s.name.empty() ? s.libraryName : s.name;
                    char line1[96];
                    std::snprintf(line1, sizeof(line1), "FX%02d %s", s.slotIndex, dispName.c_str());
                    std::string clipped = FontManager::TruncateWithEllipsis(curF, fSz, line1, maxLblW);
                    ImGui::TextColored(s.bypassed ? theme::Hex(theme::HEX_OVERLAY0) : theme::Hex(theme::HEX_TEXT),
                                       "%s", clipped.c_str());
                    if (fonts.uiTabular) ImGui::PopFont();

                    ImGui::TextColored(s.isWindowsOnly ? theme::Hex(theme::HEX_COL_EFFECT) : theme::Hex(theme::HEX_SUBTEXT0),
                                       "%s%s", s.bypassed ? "[Bypassed] " : "",
                                       s.isInstrument ? "Instrument" : (s.isWindowsOnly ? "Skipped (Win)" : "Effect"));
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopID();
            }

            if (slots.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_OVERLAY0));
                ImGui::TextWrapped("No plugins loaded yet. Click '+ Add Plugin' to load CLAP, LV2, VST3, or built-in DSP.");
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();

        if (!stacked) {
            bool scanning = host.IsScanning();
            if (scanning) ImGui::BeginDisabled();
            if (ImGui::Button(scanning ? "Scanning..." : "Rescan Native Plugins", ImVec2(-1, 0))) {
                host.StartAsyncScan();
            }
            if (scanning) ImGui::EndDisabled();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Parameter Editor & Routing (below rack on narrow windows, right pane on wide windows)
    if (!stacked) ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("PluginEditorPane", ImVec2(0, 0), true);
    {
        PluginSlotDetail det = doc.GetPluginSlotDetail(state.selectedSlot);
        if (!det.occupied) {
            if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Native Linux Plugin Hosting & Parameter UI");
            if (fonts.uiBold) ImGui::PopFont();
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_SUBTEXT0));
            ImGui::TextWrapped("Host native Linux CLAP, LV2, and VST3 synthesizers and effects alongside OpenMPT 1.32.12.00's 12 built-in DSP processors.");
            ImGui::Spacing();
            ImGui::BulletText("Insert Effects: Load an effect slot, then route Channels (General tab) or enable Master FX.");
            ImGui::BulletText("Synthesizers: Load a CLAP/LV2/VST3 instrument, then assign it to an Instrument (Instruments tab).");
            ImGui::BulletText("Parameter UI: Edit every parameter in real time, pop out floating editors, or launch native X11 plugin GUIs.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.28f));
            if (ImGui::Button("Add Your First Plugin...")) {
                state.pickerTargetSlot = 0;
                state.showAddPicker = true;
            }
            ImGui::PopStyleColor();
        } else {
            DrawParameterEditorBody(doc, fonts, state, det, false, onNotify);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void PluginsUI::DrawFloatingEditors(ModuleDoc& doc, PluginHost&, const FontSet& fonts,
                                    PluginsUIState& state,
                                    const std::function<void(const std::string&)>& onNotify) {
    std::vector<int> toClose;
    ImVec2 disp = ImGui::GetIO().DisplaySize;
    int offsetIdx = 0;
    for (int slotIdx : state.floatingEditorSlots) {
        PluginSlotDetail det = doc.GetPluginSlotDetail(slotIdx);
        if (!det.occupied) {
            toClose.push_back(slotIdx);
            continue;
        }
        char winTitle[128];
        std::snprintf(winTitle, sizeof(winTitle), "FX%02d: %s — Parameters###PlugFloat_%d",
                      slotIdx, det.name.empty() ? det.libraryName.c_str() : det.name.c_str(), slotIdx);

        ImVec2 maxSz(std::max(340.0f, disp.x - 40.0f), std::max(260.0f, disp.y - 60.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 240.0f), maxSz);
        ImGui::SetNextWindowSize(ImVec2(std::min(560.0f, maxSz.x), std::min(440.0f, maxSz.y)), ImGuiCond_Appearing);
        ImGui::SetNextWindowPos(ImVec2(std::min(disp.x * 0.5f + offsetIdx * 24.0f, disp.x - 200.0f),
                                       std::min(disp.y * 0.5f + offsetIdx * 24.0f, disp.y - 160.0f)),
                                ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        bool open = true;
        if (ImGui::Begin(winTitle, &open, ImGuiWindowFlags_NoCollapse)) {
            DrawParameterEditorBody(doc, fonts, state, det, true, onNotify);
        }
        ImGui::End();
        if (!open) toClose.push_back(slotIdx);
        ++offsetIdx;
    }
    for (int s : toClose) state.floatingEditorSlots.erase(s);
}

void PluginsUI::DrawPluginPickerModal(ModuleDoc& doc, PluginHost& host, const FontSet& fonts,
                                      PluginsUIState& state,
                                      const std::function<void(const std::string&)>& onNotify) {
    if (!state.showAddPicker) return;

    ImVec2 disp = ImGui::GetIO().DisplaySize;
    static ImVec2 s_lastPickerDisp(0, 0);
    bool dispChanged = (std::fabs(disp.x - s_lastPickerDisp.x) > 2.0f || std::fabs(disp.y - s_lastPickerDisp.y) > 2.0f);
    if (dispChanged) s_lastPickerDisp = disp;
    ImVec2 maxSz(std::max(360.0f, disp.x - 40.0f), std::max(280.0f, disp.y - 60.0f));
    ImGuiCond cond = dispChanged ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 240.0f), maxSz);
    ImGui::SetNextWindowSize(ImVec2(std::min(720.0f, maxSz.x), std::min(500.0f, maxSz.y)), cond);
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), cond, ImVec2(0.5f, 0.5f));

    if (ImGui::Begin("Add / Load Plugin", &state.showAddPicker, ImGuiWindowFlags_NoCollapse)) {
        int targetSlot = (state.pickerTargetSlot > 0) ? state.pickerTargetSlot : doc.FindFreePluginSlot();
        if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
        if (targetSlot > 0) {
            ImGui::TextColored(theme::Hex(theme::HEX_BLUE), "Target Slot: FX%02d", targetSlot);
        } else {
            ImGui::TextColored(theme::Hex(theme::HEX_CLIP_ERROR), "All 50 plugin slots are full!");
        }
        if (fonts.uiBold) ImGui::PopFont();

        ImGui::SameLine(0, 12);
        ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 108.0f));
        ImGui::InputTextWithHint("##PickFilter", "Search plugins by name, vendor, format...", state.pickerFilter, sizeof(state.pickerFilter));
        ImGui::SameLine(0, 6);
        bool scanning = host.IsScanning();
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button(scanning ? "Scanning" : "Rescan", ImVec2(92, 0))) host.StartAsyncScan();
        if (scanning) ImGui::EndDisabled();

        // Format filter tabs
        if (ImGui::BeginTabBar("PickerFmtTabs")) {
            if (ImGui::BeginTabItem("All"))          { state.pickerFormatTab = 0; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Built-in DSP")) { state.pickerFormatTab = 1; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("CLAP"))         { state.pickerFormatTab = 2; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("LV2"))          { state.pickerFormatTab = 3; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("VST3"))         { state.pickerFormatTab = 4; ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }

        std::string flt = ToLowerAscii(state.pickerFilter);
        auto discovered = host.DiscoveredPlugins();
        const auto& builtIns = PluginHost::BuiltInDspCatalog();

        ImGui::BeginChild("PickerTableWrap", ImVec2(0, -90), true);
        if (ImGui::BeginTable("PickerTbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthFixed, 58);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.36f);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 76);
            ImGui::TableSetupColumn("Vendor / Category", ImGuiTableColumnFlags_WidthStretch, 0.32f);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 64);
            ImGui::TableHeadersRow();

            // Built-in OpenMPT DSP effects
            if (state.pickerFormatTab == 0 || state.pickerFormatTab == 1) {
                for (size_t i = 0; i < builtIns.size(); ++i) {
                    const auto& d = builtIns[i];
                    if (!flt.empty()) {
                        std::string hay = ToLowerAscii(std::string(d.name) + " " + d.category + " dsp openmpt");
                        if (hay.find(flt) == std::string::npos) continue;
                    }
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(10000 + i));
                    ImGui::TableNextColumn(); DrawFormatBadge(PluginInfo::BuiltInDsp);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(d.name);
                    ImGui::TableNextColumn(); ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Effect");
                    ImGui::TableNextColumn(); ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "OpenMPT (%s)", d.category);
                    ImGui::TableNextColumn();
                    if (targetSlot <= 0) ImGui::BeginDisabled();
                    if (ImGui::SmallButton("Load")) {
                        std::string err;
                        if (doc.LoadBuiltInPluginIntoSlot(targetSlot, d, err)) {
                            if (state.autoRouteEffectMaster) doc.SetPluginMasterEffect(targetSlot, true);
                            state.selectedSlot = targetSlot;
                            state.showAddPicker = false;
                            if (onNotify) {
                                onNotify(std::string("Loaded ") + d.name + " into FX" + std::to_string(targetSlot) +
                                         (state.autoRouteEffectMaster ? " (Master FX)" : ""));
                            }
                        } else if (onNotify) {
                            onNotify("Plugin load failed: " + err);
                        }
                    }
                    if (targetSlot <= 0) ImGui::EndDisabled();
                    ImGui::PopID();
                }
            }

            // Discovered native Linux CLAP / LV2 / VST3 plugins
            for (size_t i = 0; i < discovered.size(); ++i) {
                const auto& p = discovered[i];
                if (state.pickerFormatTab == 1) continue;
                if (state.pickerFormatTab == 2 && p.format != PluginInfo::CLAP) continue;
                if (state.pickerFormatTab == 3 && p.format != PluginInfo::LV2) continue;
                if (state.pickerFormatTab == 4 && p.format != PluginInfo::VST3) continue;
                if (!flt.empty()) {
                    std::string hay = ToLowerAscii(p.name + " " + p.vendor + " " + PluginHost::FormatName(p.format));
                    if (hay.find(flt) == std::string::npos) continue;
                }
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextColumn(); DrawFormatBadge(p.format);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.name.c_str());
                ImGui::TableNextColumn(); ImGui::TextColored(p.isInstrument ? theme::Hex(theme::HEX_COL_INST) : theme::Hex(theme::HEX_SUBTEXT0),
                                                             "%s", p.isInstrument ? "Synth" : "Effect");
                ImGui::TableNextColumn(); ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", p.vendor.c_str());
                ImGui::TableNextColumn();
                if (targetSlot <= 0) ImGui::BeginDisabled();
                if (ImGui::SmallButton("Load")) {
                    std::string err;
                    if (doc.LoadNativePluginIntoSlot(targetSlot, p, err)) {
                        std::string extra;
                        if (p.isInstrument && state.autoAssignSynthInst) {
                            int newIns = doc.AssignPluginToNewInstrument(targetSlot);
                            if (newIns > 0) extra = " (assigned to Instrument " + std::to_string(newIns) + ")";
                        } else if (!p.isInstrument && state.autoRouteEffectMaster) {
                            doc.SetPluginMasterEffect(targetSlot, true);
                            extra = " (Master FX)";
                        }
                        state.selectedSlot = targetSlot;
                        state.showAddPicker = false;
                        if (onNotify) onNotify("Loaded " + p.name + " into FX" + std::to_string(targetSlot) + extra);
                    } else if (onNotify) {
                        onNotify("Plugin load failed: " + err);
                    }
                }
                if (targetSlot <= 0) ImGui::EndDisabled();
                ImGui::PopID();
            }

            ImGui::EndTable();
        }
        ImGui::EndChild();

        // Auto-routing options bar
        ImGui::Checkbox("Auto-assign Synths to new Instrument", &state.autoAssignSynthInst);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Automatically creates a dedicated Instrument (MIDI Ch 1, no sample bleed) when loading a Synth plugin");
        }
        ImGui::SameLine(0, 14);
        ImGui::Checkbox("Auto-enable Master FX for Effects", &state.autoRouteEffectMaster);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Automatically routes loaded Effects onto the Master output bus so you hear them right away");
        }

        // Custom directory scan bar (helpful for non-standard plugin folders!)
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Custom Folder:");
        ImGui::SameLine(0, 6);
        ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 210.0f));
        ImGui::InputTextWithHint("##CustomPlugDir", "/path/to/plugins (.clap / .lv2 / .vst3)",
                                 state.customScanDir, sizeof(state.customScanDir));
        ImGui::SameLine(0, 6);
        if (ImGui::Button("Scan Folder", ImVec2(96, 0)) && state.customScanDir[0] != '\0') {
            auto added = host.ScanDirectorySync(state.customScanDir);
            if (onNotify) onNotify("Scanned folder: found " + std::to_string(added.size()) + " native plugin(s)");
        }
        ImGui::SameLine(0, 6);
        if (ImGui::Button("Close", ImVec2(90, 0))) state.showAddPicker = false;
    }
    ImGui::End();
}

} // namespace kobaltrak
