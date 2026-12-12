#include "theme.h"

namespace kobaltrak::theme {

void ApplyCatppuccinMochaBlue() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding     = ImVec2(8.0f, 7.0f);
    s.FramePadding      = ImVec2(8.0f, 4.0f);
    s.CellPadding       = ImVec2(6.0f, 3.0f);
    s.ItemSpacing       = ImVec2(6.0f, 5.0f);
    s.ItemInnerSpacing  = ImVec2(5.0f, 4.0f);
    s.IndentSpacing     = 14.0f;
    s.ScrollbarSize     = 9.0f;
    s.GrabMinSize       = 10.0f;

    s.WindowBorderSize  = 1.0f;
    s.ChildBorderSize   = 1.0f;
    s.PopupBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.TabBorderSize     = 0.0f;
    s.TabBarBorderSize  = 1.0f;

    s.WindowRounding    = 8.0f;
    s.ChildRounding     = 6.0f;
    s.FrameRounding     = 5.0f;
    s.PopupRounding     = 6.0f;
    s.ScrollbarRounding = 5.0f;
    s.GrabRounding      = 4.0f;
    s.TabRounding       = 6.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                  = Hex(HEX_TEXT);
    c[ImGuiCol_TextDisabled]          = Hex(HEX_OVERLAY0);
    c[ImGuiCol_WindowBg]              = Hex(HEX_BASE);
    c[ImGuiCol_ChildBg]               = Hex(HEX_MANTLE);
    c[ImGuiCol_PopupBg]               = Hex(HEX_MANTLE, 0.98f);
    c[ImGuiCol_Border]                = Hex(HEX_SURFACE0);
    c[ImGuiCol_BorderShadow]          = Hex(HEX_CRUST, 0.0f);

    c[ImGuiCol_FrameBg]               = Hex(HEX_CRUST);
    c[ImGuiCol_FrameBgHovered]        = Hex(HEX_SURFACE0);
    c[ImGuiCol_FrameBgActive]         = Hex(HEX_SURFACE1);

    c[ImGuiCol_TitleBg]               = Hex(HEX_CRUST);
    c[ImGuiCol_TitleBgActive]         = Hex(HEX_MANTLE);
    c[ImGuiCol_TitleBgCollapsed]      = Hex(HEX_CRUST);
    c[ImGuiCol_MenuBarBg]             = Hex(HEX_CRUST);

    c[ImGuiCol_ScrollbarBg]           = Hex(HEX_CRUST);
    c[ImGuiCol_ScrollbarGrab]         = Hex(HEX_SURFACE1);
    c[ImGuiCol_ScrollbarGrabHovered]  = Hex(HEX_SURFACE2);
    c[ImGuiCol_ScrollbarGrabActive]   = Hex(HEX_BLUE);

    c[ImGuiCol_CheckMark]             = Hex(HEX_BLUE);
    c[ImGuiCol_SliderGrab]            = Hex(HEX_BLUE);
    c[ImGuiCol_SliderGrabActive]      = Hex(HEX_LAVENDER);

    c[ImGuiCol_Button]                = Hex(HEX_SURFACE0);
    c[ImGuiCol_ButtonHovered]         = Hex(HEX_SURFACE1);
    c[ImGuiCol_ButtonActive]          = Hex(HEX_BLUE, 0.35f);

    c[ImGuiCol_Header]                = Hex(HEX_SURFACE0);
    c[ImGuiCol_HeaderHovered]         = Hex(HEX_BLUE, 0.25f);
    c[ImGuiCol_HeaderActive]          = Hex(HEX_BLUE, 0.42f);

    c[ImGuiCol_Separator]             = Hex(HEX_SURFACE1);
    c[ImGuiCol_SeparatorHovered]      = Hex(HEX_BLUE);
    c[ImGuiCol_SeparatorActive]       = Hex(HEX_LAVENDER);

    c[ImGuiCol_ResizeGrip]            = Hex(HEX_SURFACE1, 0.4f);
    c[ImGuiCol_ResizeGripHovered]     = Hex(HEX_BLUE, 0.75f);
    c[ImGuiCol_ResizeGripActive]      = Hex(HEX_LAVENDER, 0.95f);

    c[ImGuiCol_Tab]                   = Hex(HEX_MANTLE);
    c[ImGuiCol_TabHovered]            = Hex(HEX_SURFACE1);
    c[ImGuiCol_TabSelected]           = Hex(HEX_SURFACE0);
    c[ImGuiCol_TabSelectedOverline]   = Hex(HEX_BLUE);
    c[ImGuiCol_TabDimmed]             = Hex(HEX_CRUST);
    c[ImGuiCol_TabDimmedSelected]     = Hex(HEX_SURFACE0);

    c[ImGuiCol_PlotLines]             = Hex(HEX_BLUE);
    c[ImGuiCol_PlotLinesHovered]      = Hex(HEX_LAVENDER);
    c[ImGuiCol_PlotHistogram]         = Hex(HEX_BLUE);
    c[ImGuiCol_PlotHistogramHovered]  = Hex(HEX_LAVENDER);

    c[ImGuiCol_TableHeaderBg]         = Hex(HEX_MANTLE);
    c[ImGuiCol_TableBorderStrong]     = Hex(HEX_SURFACE1);
    c[ImGuiCol_TableBorderLight]      = Hex(HEX_SURFACE0);
    c[ImGuiCol_TableRowBg]            = Hex(HEX_BASE);
    c[ImGuiCol_TableRowBgAlt]         = Hex(HEX_BEAT_ROW);

    c[ImGuiCol_TextSelectedBg]        = Hex(HEX_BLUE, 0.35f);
    c[ImGuiCol_DragDropTarget]        = Hex(HEX_LAVENDER);
    c[ImGuiCol_NavCursor]             = Hex(HEX_BLUE);
    c[ImGuiCol_NavWindowingHighlight] = Hex(HEX_LAVENDER, 0.70f);
    c[ImGuiCol_NavWindowingDimBg]     = Hex(HEX_CRUST, 0.55f);
    c[ImGuiCol_ModalWindowDimBg]      = Hex(HEX_CRUST, 0.65f);
}

} // namespace kobaltrak::theme
