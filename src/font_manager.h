#pragma once

#include "imgui.h"
#include <string>

namespace kobaltrak {

struct FontSet {
    ImFont* uiRegular = nullptr;   // Google Sans Flex variable font (wght=440)
    ImFont* uiBold = nullptr;      // Google Sans Flex variable font (wght=620, genuine SemiBold)
    ImFont* uiTabular = nullptr;   // Google Sans Flex with OpenType tnum tabular numerals
    ImFont* trackerGrid = nullptr; // Google Sans Flex with OpenType tnum (wght=480) for pattern editor
    float cellWidth = 8.0f;        // Strict fixed-width character cell advance for pattern editor
    float cellHeight = 18.0f;
    float loadedDpiScale = 1.0f;
    bool loadedGoogleSansFlex = false;
    bool tnumActive = false;
};

class FontManager {
public:
    static bool LoadBundledGoogleSansFlex(float dpiScale, FontSet& out);

    // Draw text using strict fixed-width character cell positioning (monospaced grid alignment)
    // so proportional Google Sans Flex aligns strictly vertically in the Pattern Editor.
    static void DrawFixedCellText(ImDrawList* dl, ImFont* font, float fontSize,
                                  ImVec2 origin, float cellW, ImU32 color,
                                  const char* text, int count = -1);

    // Truncate a string with "..." so it fits cleanly within maxWidth without mid-character clipping.
    static std::string TruncateWithEllipsis(ImFont* font, float fontSize,
                                            const std::string& text, float maxWidth);
};

} // namespace kobaltrak
