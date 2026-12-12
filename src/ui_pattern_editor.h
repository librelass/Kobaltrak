#pragma once

#include "font_manager.h"
#include "module_doc.h"

namespace kobaltrak {

struct PatternEditorState {
    int selectedOrder = 0;
    int selectedPattern = 0;
    int cursorRow = 0;
    int cursorChn = 0;
    int cursorSubCol = 0; // 0=Note, 1=InstHi, 2=InstLo, 3=VolCmd, 4=VolHi, 5=VolLo, 6=Eff, 7=ParHi, 8=ParLo
    int editStep = 1;
    int baseOctave = 4;
    int activeInstrument = 1;
    bool followSong = true;
    bool loopPattern = false;
    bool midiRecord = false;
    bool recordEdit = true;

    // Rectangular block selection
    bool hasSelection = false;
    bool draggingSelection = false;
    int selStartRow = 0;
    int selStartChn = 0;
    int selEndRow = 0;
    int selEndChn = 0;

    PatternClipboard clipboard;

    void ClearSelection() {
        hasSelection = false;
        draggingSelection = false;
    }

    void GetNormalizedSelection(int& r0, int& c0, int& r1, int& c1) const {
        if (!hasSelection) {
            r0 = r1 = cursorRow;
            c0 = c1 = cursorChn;
            return;
        }
        r0 = (selStartRow < selEndRow) ? selStartRow : selEndRow;
        r1 = (selStartRow > selEndRow) ? selStartRow : selEndRow;
        c0 = (selStartChn < selEndChn) ? selStartChn : selEndChn;
        c1 = (selStartChn > selEndChn) ? selStartChn : selEndChn;
    }
};

class PatternEditorUI {
public:
    static void Draw(ModuleDoc& doc, const FontSet& fonts, PatternEditorState& state,
                     const PlaybackSnapshot& snap, bool allowKeyboardInput);
};

} // namespace kobaltrak
