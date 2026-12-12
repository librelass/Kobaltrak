#pragma once

#include "imgui.h"
#include <cstdint>

namespace kobaltrak::theme {

// Exact Catppuccin Mocha Blue hex colors (zero host-theme bleed)
constexpr uint32_t HEX_CRUST       = 0x11111b;
constexpr uint32_t HEX_MANTLE      = 0x181825;
constexpr uint32_t HEX_BASE        = 0x1e1e2e;
constexpr uint32_t HEX_BEAT_ROW    = 0x252538;
constexpr uint32_t HEX_SURFACE0    = 0x313244;
constexpr uint32_t HEX_SURFACE1    = 0x45475a;
constexpr uint32_t HEX_SURFACE2    = 0x585b70;
constexpr uint32_t HEX_OVERLAY0    = 0x6c7086;
constexpr uint32_t HEX_SUBTEXT0    = 0xa6adc8;
constexpr uint32_t HEX_TEXT        = 0xcdd6f4;
constexpr uint32_t HEX_BLUE        = 0x89b4fa;
constexpr uint32_t HEX_LAVENDER    = 0xb4befe;

// Tracker semantic column colors
constexpr uint32_t HEX_COL_NOTE    = 0xcdd6f4;
constexpr uint32_t HEX_COL_INST    = 0xa6e3a1; // Green
constexpr uint32_t HEX_COL_VOL     = 0x94e2d5; // Teal
constexpr uint32_t HEX_COL_EFFECT  = 0xfab387; // Peach
constexpr uint32_t HEX_COL_PARAM   = 0xf9e2af; // Yellow
constexpr uint32_t HEX_CLIP_ERROR  = 0xf38ba8; // Red

inline ImVec4 Hex(uint32_t rgb, float a = 1.0f) {
    return ImVec4(
        ((rgb >> 16) & 0xFF) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        a
    );
}

inline ImU32 HexU32(uint32_t rgb, uint8_t a = 255) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, a);
}

void ApplyCatppuccinMochaBlue();

} // namespace kobaltrak::theme
