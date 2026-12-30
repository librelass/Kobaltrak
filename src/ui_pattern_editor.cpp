#include "ui_pattern_editor.h"
#include "theme.h"

#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kobaltrak {

namespace {

// OpenMPT note constants (exact values from soundlib/modcommand.h)
constexpr uint8_t kNoteNone    = 0;
constexpr uint8_t kNoteMin     = 1;
constexpr uint8_t kNoteMax     = 120;
constexpr uint8_t kNoteFade    = 253;
constexpr uint8_t kNoteCut     = 254;
constexpr uint8_t kNoteKeyOff  = 255;

constexpr uint8_t kVolCmdNone   = 0;
constexpr uint8_t kVolCmdVolume = 1;
constexpr uint8_t kVolCmdPan    = 2;

struct PianoKeyMap {
    ImGuiKey key;
    int semi;
};

constexpr PianoKeyMap kPianoKeys[] = {
    {ImGuiKey_Z, 0}, {ImGuiKey_S, 1}, {ImGuiKey_X, 2}, {ImGuiKey_D, 3},
    {ImGuiKey_C, 4}, {ImGuiKey_V, 5}, {ImGuiKey_G, 6}, {ImGuiKey_B, 7},
    {ImGuiKey_H, 8}, {ImGuiKey_N, 9}, {ImGuiKey_J, 10}, {ImGuiKey_M, 11},
    {ImGuiKey_Q, 12}, {ImGuiKey_2, 13}, {ImGuiKey_W, 14}, {ImGuiKey_3, 15},
    {ImGuiKey_E, 16}, {ImGuiKey_R, 17}, {ImGuiKey_5, 18}, {ImGuiKey_T, 19},
    {ImGuiKey_6, 20}, {ImGuiKey_Y, 21}, {ImGuiKey_7, 22}, {ImGuiKey_U, 23},
    {ImGuiKey_I, 24}, {ImGuiKey_9, 25}, {ImGuiKey_O, 26}, {ImGuiKey_0, 27},
    {ImGuiKey_P, 28},
};

int HexDigitPressed() {
    if (ImGui::IsKeyPressed(ImGuiKey_0) || ImGui::IsKeyPressed(ImGuiKey_Keypad0)) return 0;
    if (ImGui::IsKeyPressed(ImGuiKey_1) || ImGui::IsKeyPressed(ImGuiKey_Keypad1)) return 1;
    if (ImGui::IsKeyPressed(ImGuiKey_2) || ImGui::IsKeyPressed(ImGuiKey_Keypad2)) return 2;
    if (ImGui::IsKeyPressed(ImGuiKey_3) || ImGui::IsKeyPressed(ImGuiKey_Keypad3)) return 3;
    if (ImGui::IsKeyPressed(ImGuiKey_4) || ImGui::IsKeyPressed(ImGuiKey_Keypad4)) return 4;
    if (ImGui::IsKeyPressed(ImGuiKey_5) || ImGui::IsKeyPressed(ImGuiKey_Keypad5)) return 5;
    if (ImGui::IsKeyPressed(ImGuiKey_6) || ImGui::IsKeyPressed(ImGuiKey_Keypad6)) return 6;
    if (ImGui::IsKeyPressed(ImGuiKey_7) || ImGui::IsKeyPressed(ImGuiKey_Keypad7)) return 7;
    if (ImGui::IsKeyPressed(ImGuiKey_8) || ImGui::IsKeyPressed(ImGuiKey_Keypad8)) return 8;
    if (ImGui::IsKeyPressed(ImGuiKey_9) || ImGui::IsKeyPressed(ImGuiKey_Keypad9)) return 9;
    if (ImGui::IsKeyPressed(ImGuiKey_A)) return 10;
    if (ImGui::IsKeyPressed(ImGuiKey_B)) return 11;
    if (ImGui::IsKeyPressed(ImGuiKey_C)) return 12;
    if (ImGui::IsKeyPressed(ImGuiKey_D)) return 13;
    if (ImGui::IsKeyPressed(ImGuiKey_E)) return 14;
    if (ImGui::IsKeyPressed(ImGuiKey_F)) return 15;
    return -1;
}

char AlphaNumKeyPressed() {
    for (int i = 0; i < 26; ++i) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_A + i))) {
            return static_cast<char>('A' + i);
        }
    }
    for (int i = 0; i < 10; ++i) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + i)) ||
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_Keypad0 + i))) {
            return static_cast<char>('0' + i);
        }
    }
    return 0;
}

} // namespace

void PatternEditorUI::Draw(ModuleDoc& doc, const FontSet& fonts, PatternEditorState& state,
                           const PlaybackSnapshot& snap, bool allowKeyboardInput) {
    // Follow song playback if enabled
    if (snap.playing && state.followSong && doc.IsValidPattern(snap.currentPattern)) {
        state.selectedPattern = snap.currentPattern;
        state.selectedOrder = snap.currentOrder;
    }

    // Grab lightweight snapshot (zero mutex held across ImGui layout/rendering!)
    PatternViewData pv = doc.GetPatternSnapshot(state.selectedPattern);
    if (!pv.valid) return;

    const int numChn = pv.numChannels;
    const int numOrders = static_cast<int>(pv.orders.size());
    const int numPats = pv.numPatterns;
    int numRows = pv.numRows;

    state.selectedOrder = std::clamp(state.selectedOrder, 0, std::max(0, numOrders - 1));
    state.cursorRow = std::clamp(state.cursorRow, 0, numRows - 1);
    state.cursorChn = std::clamp(state.cursorChn, 0, numChn - 1);
    state.activeInstrument = std::clamp(state.activeInstrument, 1, pv.maxInstrument);

    // 1. Order List Strip (with order management: -, <, >, +)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("OrderListBar", ImVec2(0, 44), true, ImGuiWindowFlags_HorizontalScrollbar);
    {
        if (fonts.uiBold) ImGui::PushFont(fonts.uiBold);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "Orders");
        if (fonts.uiBold) ImGui::PopFont();
        ImGui::SameLine(0, 8);

        if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
        for (int ord = 0; ord < numOrders; ++ord) {
            int patIdx = pv.orders[ord];
            char lbl[24];
            if (patIdx == -1) std::snprintf(lbl, sizeof(lbl), "---##o%d", ord);
            else if (patIdx == -2) std::snprintf(lbl, sizeof(lbl), "+++##o%d", ord);
            else std::snprintf(lbl, sizeof(lbl), "%02d##o%d", patIdx, ord);

            bool isPlayingOrd = (snap.playing && ord == snap.currentOrder);
            bool isSelectedOrd = (ord == state.selectedOrder);
            if (isPlayingOrd) {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_BLUE, 0.35f));
                ImGui::PushStyleColor(ImGuiCol_Border, theme::Hex(theme::HEX_BLUE));
                ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_TEXT));
            } else if (isSelectedOrd) {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_SURFACE0));
                ImGui::PushStyleColor(ImGuiCol_Border, theme::Hex(theme::HEX_BLUE));
                ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_BLUE));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, theme::Hex(theme::HEX_CRUST));
                ImGui::PushStyleColor(ImGuiCol_Border, theme::Hex(theme::HEX_SURFACE0));
                ImGui::PushStyleColor(ImGuiCol_Text, theme::Hex(theme::HEX_SUBTEXT0));
            }

            if (ImGui::Button(lbl, ImVec2(32, 22))) {
                state.selectedOrder = ord;
                if (patIdx >= 0 && doc.IsValidPattern(patIdx)) {
                    state.selectedPattern = patIdx;
                    state.cursorRow = 0;
                    state.ClearSelection();
                    doc.SeekOrder(ord);
                }
            }
            if (ImGui::IsItemHovered()) {
                if (patIdx == -2) ImGui::SetTooltip("Order %02d: +++ (Skip)", ord);
                else if (patIdx == -1) ImGui::SetTooltip("Order %02d: --- (End)", ord);
                else ImGui::SetTooltip("Order %02d -> Pattern %02d", ord, patIdx);
            }
            ImGui::PopStyleColor(3);
            ImGui::SameLine(0, 3);
        }

        if (ImGui::Button("+##addord", ImVec2(24, 22))) {
            int inserted = state.selectedOrder + 1;
            doc.InsertOrder(inserted, state.selectedPattern);
            state.selectedOrder = inserted;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Insert current pattern after selected order");
        ImGui::SameLine(0, 2);

        if (ImGui::Button("-##delord", ImVec2(24, 22))) {
            if (doc.DeleteOrder(state.selectedOrder) && state.selectedOrder > 0) {
                --state.selectedOrder;
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove selected order entry");
        ImGui::SameLine(0, 2);

        if (ImGui::Button("<##mvordl", ImVec2(24, 22))) {
            if (doc.MoveOrder(state.selectedOrder, -1)) --state.selectedOrder;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move selected order left");
        ImGui::SameLine(0, 2);

        if (ImGui::Button(">##mvordr", ImVec2(24, 22))) {
            if (doc.MoveOrder(state.selectedOrder, +1)) ++state.selectedOrder;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move selected order right");

        if (fonts.uiTabular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // 2. Pattern Control Bar
    float ctrlAvail = ImGui::GetContentRegionAvail().x;
    bool narrowCtrl = ctrlAvail < 820.0f;
    bool veryNarrowCtrl = ctrlAvail < 480.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_MANTLE));
    ImGui::BeginChild("PatternControlBar", ImVec2(0, veryNarrowCtrl ? 94.0f : (narrowCtrl ? 68.0f : 38.0f)), true, ImGuiWindowFlags_NoScrollbar);
    {
        auto drawStepper = [&](const char* label, const char* id, int& val, int minV, int maxV, int step, const char* fmt) -> bool {
            bool changed = false;
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(theme::Hex(theme::HEX_SUBTEXT0), "%s", label);
            ImGui::SameLine(0, 4);
            if (fonts.uiTabular) ImGui::PushFont(fonts.uiTabular);
            std::string mId = std::string("-##m_") + id;
            std::string pId = std::string("+##p_") + id;
            if (ImGui::SmallButton(mId.c_str())) { val = std::clamp(val - step, minV, maxV); changed = true; }
            ImGui::SameLine(0, 4);
            ImGui::TextColored(theme::Hex(theme::HEX_TEXT), fmt, val);
            ImGui::SameLine(0, 4);
            if (ImGui::SmallButton(pId.c_str())) { val = std::clamp(val + step, minV, maxV); changed = true; }
            if (fonts.uiTabular) ImGui::PopFont();
            return changed;
        };

        float stepGap = veryNarrowCtrl ? 6.0f : 12.0f;

        int patSel = state.selectedPattern;
        if (drawStepper("Pat", "pat", patSel, 0, std::max(0, numPats - 1), 1, "%02d")) {
            if (doc.IsValidPattern(patSel)) {
                state.selectedPattern = patSel;
                state.cursorRow = 0;
                state.ClearSelection();
            }
        }
        ImGui::SameLine(0, stepGap);

        int rowsEdit = numRows;
        if (drawStepper("Rows", "rows", rowsEdit, 1, 512, 16, "%03d")) {
            doc.ResizePattern(state.selectedPattern, rowsEdit);
            numRows = rowsEdit;
        }
        ImGui::SameLine(0, stepGap);

        drawStepper("Step", "step", state.editStep, 0, 32, 1, "%02d");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rows to advance cursor automatically after entering a note/value");
        ImGui::SameLine(0, stepGap);

        drawStepper("Inst", "inst", state.activeInstrument, 1, pv.maxInstrument, 1, "%02d");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Active Sample/Instrument number written when entering notes");

        if (!narrowCtrl) ImGui::SameLine(0, 14);
        ImGui::Checkbox("Follow", &state.followSong);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Auto-scroll pattern editor to follow playback position");
        ImGui::SameLine(0, 8);
        if (ImGui::Checkbox("Loop", &state.loopPattern)) {
            doc.SetLoopPattern(state.loopPattern, state.selectedPattern);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Loop only the current pattern during playback");
        ImGui::SameLine(0, 8);
        ImGui::Checkbox("Edit", &state.recordEdit);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Enable pattern note & value editing from the keyboard");
        ImGui::SameLine(0, 8);
        if (ImGui::SmallButton("New##newpat")) {
            int np = doc.AddNewPattern(numRows);
            if (np >= 0) {
                state.selectedPattern = np;
                state.cursorRow = 0;
                state.ClearSelection();
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Create a new empty pattern");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton("Dup##duppat")) {
            int cp = doc.ClonePattern(state.selectedPattern);
            if (cp >= 0) {
                state.selectedPattern = cp;
                state.cursorRow = 0;
                state.ClearSelection();
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clone current pattern into a new pattern slot");

        if (!veryNarrowCtrl) ImGui::SameLine(0, 10);
        char patNameBuf[64] = {};
        std::snprintf(patNameBuf, sizeof(patNameBuf), "%s", pv.patternName.c_str());
        ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x));
        if (ImGui::InputTextWithHint("##PatName", "Pattern name...", patNameBuf, sizeof(patNameBuf))) {
            doc.RenamePattern(state.selectedPattern, patNameBuf);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // 3. Keyboard Navigation, Block Selection, Clipboard & Full 9-Subcolumn Tracker Entry
    bool cursorMovedByKb = false;
    if (allowKeyboardInput && !ImGui::GetIO().WantTextInput) {
        ImGuiIO& io = ImGui::GetIO();
        bool shift = io.KeyShift;
        bool ctrl = io.KeyCtrl;

        auto moveCursor = [&](int newRow, int newChn, int newSub) {
            cursorMovedByKb = true;
            if (shift) {
                if (!state.hasSelection) {
                    state.hasSelection = true;
                    state.selStartRow = state.cursorRow;
                    state.selStartChn = state.cursorChn;
                }
                state.cursorRow = newRow;
                state.cursorChn = newChn;
                state.cursorSubCol = newSub;
                state.selEndRow = newRow;
                state.selEndChn = newChn;
            } else {
                state.ClearSelection();
                state.cursorRow = newRow;
                state.cursorChn = newChn;
                state.cursorSubCol = newSub;
            }
        };

        if (io.KeyAlt && !ctrl) {
            // OpenMPT transpose hotkeys: Alt+Q (+1), Alt+A (-1), Shift+Alt+Q (+12), Shift+Alt+A (-12)
            if (ImGui::IsKeyPressed(ImGuiKey_Q)) {
                int r0, c0, r1, c1;
                state.GetNormalizedSelection(r0, c0, r1, c1);
                doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, shift ? 12 : 1);
            } else if (ImGui::IsKeyPressed(ImGuiKey_A)) {
                int r0, c0, r1, c1;
                state.GetNormalizedSelection(r0, c0, r1, c1);
                doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, shift ? -12 : -1);
            }
        } else if (ctrl && !io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_A)) {
                state.hasSelection = true;
                state.selStartRow = 0; state.selStartChn = 0;
                state.selEndRow = numRows - 1; state.selEndChn = numChn - 1;
            } else if (ImGui::IsKeyPressed(ImGuiKey_C)) {
                int r0, c0, r1, c1;
                state.GetNormalizedSelection(r0, c0, r1, c1);
                state.clipboard = doc.CopyBlock(state.selectedPattern, r0, c0, r1, c1);
            } else if (ImGui::IsKeyPressed(ImGuiKey_X)) {
                int r0, c0, r1, c1;
                state.GetNormalizedSelection(r0, c0, r1, c1);
                state.clipboard = doc.CutBlock(state.selectedPattern, r0, c0, r1, c1);
            } else if (ImGui::IsKeyPressed(ImGuiKey_V)) {
                if (!state.clipboard.empty()) {
                    doc.PasteBlock(state.selectedPattern, state.cursorRow, state.cursorChn, state.clipboard);
                }
            } else if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && state.recordEdit) {
                doc.DeleteRowInChannel(state.selectedPattern, state.cursorRow, state.cursorChn);
            }
        } else if (!io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Insert) && state.recordEdit) {
                doc.InsertRowInChannel(state.selectedPattern, state.cursorRow, state.cursorChn);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))    moveCursor((state.cursorRow + numRows - 1) % numRows, state.cursorChn, state.cursorSubCol);
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))  moveCursor((state.cursorRow + 1) % numRows, state.cursorChn, state.cursorSubCol);
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true))     moveCursor(std::max(0, state.cursorRow - 16), state.cursorChn, state.cursorSubCol);
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true))   moveCursor(std::min(numRows - 1, state.cursorRow + 16), state.cursorChn, state.cursorSubCol);
            if (ImGui::IsKeyPressed(ImGuiKey_Home))             moveCursor(0, state.cursorChn, state.cursorSubCol);
            if (ImGui::IsKeyPressed(ImGuiKey_End))              moveCursor(numRows - 1, state.cursorChn, state.cursorSubCol);

            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) {
                if (state.cursorSubCol > 0 && !shift) moveCursor(state.cursorRow, state.cursorChn, state.cursorSubCol - 1);
                else if (state.cursorChn > 0) moveCursor(state.cursorRow, state.cursorChn - 1, shift ? 0 : 8);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) {
                if (state.cursorSubCol < 8 && !shift) moveCursor(state.cursorRow, state.cursorChn, state.cursorSubCol + 1);
                else if (state.cursorChn + 1 < numChn) moveCursor(state.cursorRow, state.cursorChn + 1, 0);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Tab, true)) {
                int nextC = shift ? ((state.cursorChn + numChn - 1) % numChn) : ((state.cursorChn + 1) % numChn);
                state.ClearSelection();
                state.cursorChn = nextC;
                state.cursorSubCol = 0;
            }

            if (state.recordEdit) {
                PatternCellData cell = pv.cells[static_cast<size_t>(state.cursorRow) * numChn + state.cursorChn];

                if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
                    if (state.hasSelection) {
                        int r0, c0, r1, c1;
                        state.GetNormalizedSelection(r0, c0, r1, c1);
                        doc.ClearBlock(state.selectedPattern, r0, c0, r1, c1);
                        state.ClearSelection();
                    } else {
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, PatternCellData{});
                        state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                    }
                } else if (state.cursorSubCol == 0) {
                    // Note column: Piano keys, === (Key Off), ^^^ (Note Cut), ~~~ (Note Fade)
                    if (ImGui::IsKeyPressed(ImGuiKey_Equal)) {
                        cell.note = kNoteKeyOff;
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                    } else if (ImGui::IsKeyPressed(ImGuiKey_GraveAccent)) {
                        cell.note = shift ? kNoteFade : kNoteCut;
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                    } else if (ImGui::IsKeyPressed(ImGuiKey_1)) {
                        cell.note = kNoteCut;
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                    } else {
                        for (const auto& pk : kPianoKeys) {
                            if (ImGui::IsKeyPressed(pk.key)) {
                                int note = kNoteMin + state.baseOctave * 12 + pk.semi;
                                note = std::clamp(note, int(kNoteMin), int(kNoteMax));
                                cell.note = static_cast<uint8_t>(note);
                                cell.instr = static_cast<uint8_t>(state.activeInstrument);
                                doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                                doc.PreviewNote(note, state.activeInstrument, pv.hasInstruments);
                                state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                                break;
                            }
                        }
                    }
                } else if (state.cursorSubCol == 1 || state.cursorSubCol == 2) {
                    // Instrument digits (natural 2-digit entry: hi -> lo -> step row)
                    int d = HexDigitPressed();
                    if (d >= 0 && d <= 9) {
                        int val = cell.instr;
                        val = (state.cursorSubCol == 1) ? (d * 10 + (val % 10)) : ((val / 10) * 10 + d);
                        cell.instr = static_cast<uint8_t>(std::clamp(val, 0, 99));
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        if (state.cursorSubCol == 1) {
                            state.cursorSubCol = 2;
                        } else {
                            state.cursorSubCol = 1;
                            state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                        }
                    }
                } else if (state.cursorSubCol == 3) {
                    // Volume command letter (v, p, c, d, a, b, u, h, l, r, g, f, e, o)
                    char ch = AlphaNumKeyPressed();
                    if (ch != 0) {
                        uint8_t vc = ModuleDoc::ParseVolCmdChar(ch);
                        if (vc != kVolCmdNone) {
                            cell.volCmd = vc;
                            if (cell.vol == 0) {
                                if (vc == kVolCmdVolume) cell.vol = 64;
                                else if (vc == kVolCmdPan) cell.vol = 32;
                            }
                            doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                            state.cursorSubCol = 4;
                        }
                    }
                } else if (state.cursorSubCol == 4 || state.cursorSubCol == 5) {
                    // Volume value digits (00..64, natural 2-digit entry: hi -> lo -> step row)
                    int d = HexDigitPressed();
                    if (d >= 0 && d <= 9) {
                        if (cell.volCmd == kVolCmdNone) cell.volCmd = kVolCmdVolume;
                        int val = cell.vol;
                        val = (state.cursorSubCol == 4) ? (d * 10 + (val % 10)) : ((val / 10) * 10 + d);
                        cell.vol = static_cast<uint8_t>(std::clamp(val, 0, 64));
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        if (state.cursorSubCol == 4) {
                            state.cursorSubCol = 5;
                        } else {
                            state.cursorSubCol = 4;
                            state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                        }
                    }
                } else if (state.cursorSubCol == 6) {
                    // Effect command letter (A..Z or 0..F for XM/MOD)
                    char ch = AlphaNumKeyPressed();
                    if (ch != 0) {
                        uint8_t eff = ModuleDoc::ParseEffectChar(ch, pv.isXMMod);
                        if (eff != 0) {
                            cell.cmd = pv.isXMMod ? ModuleDoc::ResolveXmModEffectF(eff, cell.param) : eff;
                            doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                            state.cursorSubCol = 7;
                        }
                    }
                } else if (state.cursorSubCol == 7 || state.cursorSubCol == 8) {
                    // Effect parameter hex digits (00..FF, natural 2-digit entry: hi -> lo -> step row)
                    int d = HexDigitPressed();
                    if (d >= 0) {
                        uint8_t par = cell.param;
                        par = (state.cursorSubCol == 7) ? static_cast<uint8_t>((d << 4) | (par & 0x0F))
                                                        : static_cast<uint8_t>((par & 0xF0) | d);
                        cell.param = par;
                        if (pv.isXMMod) {
                            cell.cmd = ModuleDoc::ResolveXmModEffectF(cell.cmd, par);
                        }
                        doc.EditCell(state.selectedPattern, state.cursorRow, state.cursorChn, cell);
                        if (state.cursorSubCol == 7) {
                            state.cursorSubCol = 8;
                        } else {
                            state.cursorSubCol = 7;
                            state.cursorRow = (state.cursorRow + state.editStep) % numRows;
                        }
                    }
                }
            }
        }
    }

    // 4. Strict Fixed-Width Cell Pattern Grid (Google Sans Flex + tnum + pixel-exact column grid!)
    const float cellW = fonts.cellWidth;
    const float rowH = fonts.cellHeight + 1.0f;
    const float rowNumColW = cellW * 4.4f;
    const float chnColW = cellW * 14.2f;
    const float headerH = 32.0f;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Hex(theme::HEX_BASE));
    ImGui::BeginChild("PatternGridCanvas", ImVec2(0, 0), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    {
        ImFont* gridFont = fonts.trackerGrid ? fonts.trackerGrid : ImGui::GetFont();
        float fontSize = gridFont->FontSize * ImGui::GetIO().FontGlobalScale;

        float totalW = rowNumColW + numChn * chnColW + 16.0f;
        float totalH = headerH + numRows * rowH + 16.0f;

        if (snap.playing && state.followSong && snap.currentPattern == state.selectedPattern) {
            float targetY = headerH + snap.currentRow * rowH;
            float viewH = ImGui::GetWindowHeight();
            float desiredScroll = std::max(0.0f, targetY - viewH * 0.40f);
            ImGui::SetScrollY(desiredScroll);
        } else if (cursorMovedByKb) {
            // Keep keyboard cursor comfortably visible when navigating rows/channels
            float curY = headerH + state.cursorRow * rowH;
            float sy = ImGui::GetScrollY();
            float vh = ImGui::GetWindowHeight();
            if (curY < sy + headerH + rowH) {
                ImGui::SetScrollY(std::max(0.0f, curY - headerH - rowH));
            } else if (curY + rowH * 2.0f > sy + vh) {
                ImGui::SetScrollY(std::max(0.0f, curY + rowH * 2.5f - vh));
            }
            float curX = rowNumColW + state.cursorChn * chnColW;
            float sx = ImGui::GetScrollX();
            float vw = ImGui::GetWindowWidth();
            if (curX < sx + rowNumColW) {
                ImGui::SetScrollX(std::max(0.0f, curX - rowNumColW));
            } else if (curX + chnColW > sx + vw - 16.0f) {
                ImGui::SetScrollX(std::max(0.0f, curX + chnColW - vw + 24.0f));
            }
        }

        ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##GridArea", ImVec2(totalW, totalH));
        ImDrawList* dl = ImGui::GetWindowDrawList();

        float scrollY = ImGui::GetScrollY();
        float viewH = ImGui::GetWindowHeight();
        float scrollX = ImGui::GetScrollX();
        float viewW = ImGui::GetWindowWidth();

        // Mouse click & drag selection / channel header mute-solo
        if (ImGui::IsItemHovered() && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
            ImVec2 mp = ImGui::GetMousePos();
            float relX = mp.x - canvasPos.x;
            float relY = mp.y - canvasPos.y;
            int clickedChn = static_cast<int>((relX - rowNumColW) / chnColW);
            if (relY < headerH + scrollY && relY >= scrollY && clickedChn >= 0 && clickedChn < numChn) {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    doc.ToggleChannelMute(clickedChn);
                } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    doc.SoloChannel(clickedChn);
                }
            } else if (relY >= headerH && clickedChn >= 0 && clickedChn < numChn) {
                int clickedRow = static_cast<int>((relY - headerH) / rowH);
                if (clickedRow >= 0 && clickedRow < numRows) {
                    state.cursorRow = clickedRow;
                    state.cursorChn = clickedChn;
                    float inChn = (relX - rowNumColW) - clickedChn * chnColW;
                    int cellIdx = static_cast<int>(inChn / cellW);
                    if (cellIdx <= 3) state.cursorSubCol = 0;
                    else if (cellIdx == 4) state.cursorSubCol = 1;
                    else if (cellIdx == 5) state.cursorSubCol = 2;
                    else if (cellIdx == 7) state.cursorSubCol = 3;
                    else if (cellIdx == 8) state.cursorSubCol = 4;
                    else if (cellIdx == 9) state.cursorSubCol = 5;
                    else if (cellIdx == 11) state.cursorSubCol = 6;
                    else if (cellIdx == 12) state.cursorSubCol = 7;
                    else state.cursorSubCol = 8;

                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        state.selStartRow = state.selEndRow = clickedRow;
                        state.selStartChn = state.selEndChn = clickedChn;
                        state.hasSelection = false;
                        state.draggingSelection = true;
                    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        ImGui::OpenPopup("PatternGridCtx");
                    }
                }
            }
        }

        if (ImGui::BeginPopup("PatternGridCtx")) {
            int r0, c0, r1, c1;
            state.GetNormalizedSelection(r0, c0, r1, c1);
            if (ImGui::MenuItem("Cut", "Ctrl+X")) {
                state.clipboard = doc.CutBlock(state.selectedPattern, r0, c0, r1, c1);
            }
            if (ImGui::MenuItem("Copy", "Ctrl+C")) {
                state.clipboard = doc.CopyBlock(state.selectedPattern, r0, c0, r1, c1);
            }
            if (ImGui::MenuItem("Paste", "Ctrl+V", false, !state.clipboard.empty())) {
                doc.PasteBlock(state.selectedPattern, state.cursorRow, state.cursorChn, state.clipboard);
            }
            if (ImGui::MenuItem("Clear", "Del")) {
                doc.ClearBlock(state.selectedPattern, r0, c0, r1, c1);
                state.ClearSelection();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("Transpose")) {
                if (ImGui::MenuItem("+1 Semitone", "Alt+Q")) doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, 1);
                if (ImGui::MenuItem("-1 Semitone", "Alt+A")) doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, -1);
                if (ImGui::MenuItem("+1 Octave", "Shift+Alt+Q")) doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, 12);
                if (ImGui::MenuItem("-1 Octave", "Shift+Alt+A")) doc.TransposeBlock(state.selectedPattern, r0, c0, r1, c1, -12);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Interpolate / Amplify")) {
                bool canInterp = (r1 - r0 >= 2);
                if (ImGui::MenuItem("Interpolate Volume", nullptr, false, canInterp)) {
                    doc.InterpolateBlock(state.selectedPattern, r0, c0, r1, c1, true, false);
                }
                if (ImGui::MenuItem("Interpolate Effect", nullptr, false, canInterp)) {
                    doc.InterpolateBlock(state.selectedPattern, r0, c0, r1, c1, false, true);
                }
                if (ImGui::MenuItem("Interpolate Both", nullptr, false, canInterp)) {
                    doc.InterpolateBlock(state.selectedPattern, r0, c0, r1, c1, true, true);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Amplify 125%")) doc.AmplifyBlock(state.selectedPattern, r0, c0, r1, c1, 1.25f);
                if (ImGui::MenuItem("Attenuate 75%")) doc.AmplifyBlock(state.selectedPattern, r0, c0, r1, c1, 0.75f);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Insert Row in Channel", "Ins")) {
                doc.InsertRowInChannel(state.selectedPattern, state.cursorRow, state.cursorChn);
            }
            if (ImGui::MenuItem("Delete Row in Channel", "Ctrl+Bksp")) {
                doc.DeleteRowInChannel(state.selectedPattern, state.cursorRow, state.cursorChn);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clone Pattern")) {
                int cp = doc.ClonePattern(state.selectedPattern);
                if (cp >= 0) {
                    state.selectedPattern = cp;
                    state.cursorRow = 0;
                    state.ClearSelection();
                }
            }
            ImGui::EndPopup();
        }
        if (state.draggingSelection) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                ImVec2 mp = ImGui::GetMousePos();
                int dragChn = std::clamp(static_cast<int>((mp.x - canvasPos.x - rowNumColW) / chnColW), 0, numChn - 1);
                int dragRow = std::clamp(static_cast<int>((mp.y - canvasPos.y - headerH) / rowH), 0, numRows - 1);
                if (dragRow != state.selStartRow || dragChn != state.selStartChn) {
                    state.hasSelection = true;
                    state.selEndRow = dragRow;
                    state.selEndChn = dragChn;
                }
            } else {
                state.draggingSelection = false;
            }
        }

        int selR0 = 0, selC0 = 0, selR1 = -1, selC1 = -1;
        if (state.hasSelection) state.GetNormalizedSelection(selR0, selC0, selR1, selC1);

        // Visible row & channel culling
        int firstRow = std::max(0, static_cast<int>((scrollY - headerH) / rowH) - 1);
        int lastRow = std::min(numRows - 1, static_cast<int>((scrollY + viewH - headerH) / rowH) + 2);
        int firstChn = std::max(0, static_cast<int>((scrollX - rowNumColW) / chnColW) - 1);
        int lastChn = std::min(numChn - 1, static_cast<int>((scrollX + viewW - rowNumColW) / chnColW) + 1);

        int rpb = std::max(1, snap.rowsPerBeat);
        int rpm = std::max(rpb, snap.rowsPerMeasure);

        const ImU32 colBase      = theme::HexU32(theme::HEX_BASE);
        const ImU32 colBeat      = theme::HexU32(theme::HEX_BEAT_ROW);
        const ImU32 colMeasure   = theme::HexU32(theme::HEX_SURFACE0);
        const ImU32 colPlayhead  = theme::HexU32(theme::HEX_BLUE, 52);
        const ImU32 colSelBlock  = theme::HexU32(theme::HEX_BLUE, 44);
        const ImU32 colBlue      = theme::HexU32(theme::HEX_BLUE);
        const ImU32 colBorder    = theme::HexU32(theme::HEX_SURFACE1, 170);
        const ImU32 colRowNum    = theme::HexU32(theme::HEX_SUBTEXT0);
        const ImU32 colRowNumHi  = theme::HexU32(theme::HEX_BLUE);
        const ImU32 colNote      = theme::HexU32(theme::HEX_COL_NOTE);
        const ImU32 colInst      = theme::HexU32(theme::HEX_COL_INST);
        const ImU32 colVol       = theme::HexU32(theme::HEX_COL_VOL);
        const ImU32 colEff       = theme::HexU32(theme::HEX_COL_EFFECT);
        const ImU32 colParam     = theme::HexU32(theme::HEX_COL_PARAM);
        const ImU32 colEmpty     = theme::HexU32(theme::HEX_OVERLAY0, 105);

        for (int r = firstRow; r <= lastRow; ++r) {
            float y = canvasPos.y + headerH + r * rowH;
            bool isPlayRow = (snap.playing && snap.currentPattern == state.selectedPattern && r == snap.currentRow);
            bool isMeasure = (r % rpm == 0);
            bool isBeat = (r % rpb == 0);

            ImU32 rowBg = colBase;
            if (isMeasure) rowBg = colMeasure;
            else if (isBeat) rowBg = colBeat;

            dl->AddRectFilled(ImVec2(canvasPos.x, y), ImVec2(canvasPos.x + totalW, y + rowH), rowBg);
            if (isPlayRow) {
                dl->AddRectFilled(ImVec2(canvasPos.x, y), ImVec2(canvasPos.x + totalW, y + rowH), colPlayhead);
                dl->AddRectFilled(ImVec2(canvasPos.x, y), ImVec2(canvasPos.x + 3.0f, y + rowH), colBlue);
            }

            char rbuf[8];
            std::snprintf(rbuf, sizeof(rbuf), "%03d", r);
            FontManager::DrawFixedCellText(
                dl, gridFont, fontSize,
                ImVec2(canvasPos.x + cellW * 0.5f, y + 1.0f),
                cellW, isPlayRow ? colRowNumHi : (isMeasure ? colNote : colRowNum),
                rbuf, 3
            );

            for (int c = firstChn; c <= lastChn; ++c) {
                float cx = canvasPos.x + rowNumColW + c * chnColW;
                bool muted = pv.channelMuted[c];

                // Selection highlight
                if (state.hasSelection && r >= selR0 && r <= selR1 && c >= selC0 && c <= selC1) {
                    dl->AddRectFilled(ImVec2(cx, y), ImVec2(cx + chnColW - 1.0f, y + rowH), colSelBlock);
                }

                // Active cursor highlight box
                if (r == state.cursorRow && c == state.cursorChn) {
                    dl->AddRectFilled(ImVec2(cx, y), ImVec2(cx + chnColW - 2.0f, y + rowH),
                                      theme::HexU32(theme::HEX_BLUE, 38));
                    int subCellStart = 0, subCellLen = 3;
                    if (state.cursorSubCol == 0) { subCellStart = 0; subCellLen = 3; }
                    else if (state.cursorSubCol == 1) { subCellStart = 4; subCellLen = 1; }
                    else if (state.cursorSubCol == 2) { subCellStart = 5; subCellLen = 1; }
                    else if (state.cursorSubCol == 3) { subCellStart = 7; subCellLen = 1; }
                    else if (state.cursorSubCol == 4) { subCellStart = 8; subCellLen = 1; }
                    else if (state.cursorSubCol == 5) { subCellStart = 9; subCellLen = 1; }
                    else if (state.cursorSubCol == 6) { subCellStart = 11; subCellLen = 1; }
                    else if (state.cursorSubCol == 7) { subCellStart = 12; subCellLen = 1; }
                    else { subCellStart = 13; subCellLen = 1; }
                    float sx = cx + cellW * (0.4f + subCellStart);
                    dl->AddRectFilled(ImVec2(sx, y + 1), ImVec2(sx + subCellLen * cellW, y + rowH - 1),
                                      theme::HexU32(theme::HEX_BLUE, 100), 2.0f);
                    dl->AddRect(ImVec2(sx, y + 1), ImVec2(sx + subCellLen * cellW, y + rowH - 1),
                                colBlue, 2.0f);
                }

                const auto& mc = pv.cells[static_cast<size_t>(r) * numChn + c];
                char sNote[4], sInst[3], sVol[4], sEff[2], sPar[3];
                ModuleDoc::FormatNote(mc.note, sNote);
                ModuleDoc::FormatInstr(mc.instr, sInst);
                ModuleDoc::FormatVol(mc.volCmd, mc.vol, sVol);
                ModuleDoc::FormatEffect(mc.cmd, mc.param, pv.isXMMod, sEff, sPar);

                float x0 = cx + cellW * 0.4f;
                float ty = y + 1.0f;

                auto dimIfMuted = [&](ImU32 col) -> ImU32 {
                    if (!muted) return col;
                    return (col & 0x00FFFFFF) | 0x66000000;
                };

                ImU32 cNote = (mc.note == kNoteNone) ? colEmpty
                            : (mc.note == kNoteCut || mc.note == kNoteKeyOff || mc.note == kNoteFade)
                                ? theme::HexU32(theme::HEX_CLIP_ERROR) : colNote;
                FontManager::DrawFixedCellText(dl, gridFont, fontSize, ImVec2(x0, ty), cellW, dimIfMuted(cNote), sNote, 3);

                ImU32 cInst = (mc.instr == 0) ? colEmpty : colInst;
                FontManager::DrawFixedCellText(dl, gridFont, fontSize, ImVec2(x0 + cellW * 4.0f, ty), cellW, dimIfMuted(cInst), sInst, 2);

                ImU32 cVol = (mc.volCmd == kVolCmdNone) ? colEmpty : colVol;
                FontManager::DrawFixedCellText(dl, gridFont, fontSize, ImVec2(x0 + cellW * 7.0f, ty), cellW, dimIfMuted(cVol), sVol, 3);

                ImU32 cEff = (mc.cmd == 0) ? colEmpty : colEff;
                ImU32 cPar = (mc.cmd == 0) ? colEmpty : colParam;
                FontManager::DrawFixedCellText(dl, gridFont, fontSize, ImVec2(x0 + cellW * 11.0f, ty), cellW, dimIfMuted(cEff), sEff, 1);
                FontManager::DrawFixedCellText(dl, gridFont, fontSize, ImVec2(x0 + cellW * 12.0f, ty), cellW, dimIfMuted(cPar), sPar, 2);

                dl->AddLine(ImVec2(cx, y), ImVec2(cx, y + rowH), colBorder);
            }
        }

        // Sticky Channel Header Bar
        float hy = canvasPos.y + scrollY;
        dl->AddRectFilled(ImVec2(canvasPos.x, hy), ImVec2(canvasPos.x + totalW, hy + headerH),
                          theme::HexU32(theme::HEX_CRUST));
        dl->AddLine(ImVec2(canvasPos.x, hy + headerH - 1), ImVec2(canvasPos.x + totalW, hy + headerH - 1),
                    theme::HexU32(theme::HEX_SURFACE1));

        FontManager::DrawFixedCellText(dl, gridFont, fontSize,
                                       ImVec2(canvasPos.x + cellW * 0.5f, hy + 8.0f),
                                       cellW, colRowNum, "ROW", 3);

        ImFont* uiF = fonts.uiBold ? fonts.uiBold : gridFont;
        float uiSz = uiF->FontSize * ImGui::GetIO().FontGlobalScale * 0.88f;

        for (int c = firstChn; c <= lastChn; ++c) {
            float cx = canvasPos.x + rowNumColW + c * chnColW;
            bool muted = pv.channelMuted[c];
            dl->AddRectFilled(ImVec2(cx + 2, hy + 2), ImVec2(cx + chnColW - 2, hy + headerH - 3),
                              muted ? theme::HexU32(theme::HEX_CRUST) : theme::HexU32(theme::HEX_MANTLE), 4.0f);
            dl->AddRectFilled(ImVec2(cx + 2, hy + 2), ImVec2(cx + chnColW - 2, hy + 4),
                              muted ? theme::HexU32(theme::HEX_SURFACE0) : theme::HexU32(theme::HEX_BLUE, 180), 2.0f);
            dl->AddLine(ImVec2(cx, hy), ImVec2(cx, hy + headerH), colBorder);

            std::string rawHdr;
            if (!pv.channelNames[c].empty()) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "Ch%02d %s", c + 1, pv.channelNames[c].c_str());
                rawHdr = buf;
            } else {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "Channel %02d", c + 1);
                rawHdr = buf;
            }
            int fxSlot = (c < static_cast<int>(pv.channelMixPlug.size())) ? pv.channelMixPlug[c] : 0;
            if (fxSlot > 0) {
                char fxB[16];
                std::snprintf(fxB, sizeof(fxB), " [FX%02d]", fxSlot);
                rawHdr += fxB;
            }
            if (muted) rawHdr += " [M]";

            std::string hdr = FontManager::TruncateWithEllipsis(uiF, uiSz, rawHdr, chnColW - 14.0f);
            dl->AddText(uiF, uiSz, ImVec2(cx + 6, hy + 5),
                        muted ? theme::HexU32(theme::HEX_OVERLAY0) : theme::HexU32(theme::HEX_TEXT), hdr.c_str());

            float vu = (c < static_cast<int>(snap.channelVu.size())) ? snap.channelVu[c] : 0.0f;
            float barX0 = cx + 6.0f;
            float barX1 = cx + chnColW - 8.0f;
            float barY = hy + headerH - 8.0f;
            dl->AddRectFilled(ImVec2(barX0, barY), ImVec2(barX1, barY + 4.0f), theme::HexU32(theme::HEX_CRUST), 2.0f);
            if (vu > 0.01f && !muted) {
                ImU32 vuCol = (vu > 0.92f) ? theme::HexU32(theme::HEX_CLIP_ERROR)
                            : (vu > 0.7f ? theme::HexU32(theme::HEX_COL_PARAM) : theme::HexU32(theme::HEX_BLUE));
                dl->AddRectFilled(ImVec2(barX0, barY), ImVec2(barX0 + (barX1 - barX0) * vu, barY + 4.0f), vuCol, 2.0f);
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace kobaltrak
