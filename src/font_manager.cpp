#include "font_manager.h"
#include "app_paths.h"

#include "misc/freetype/imgui_freetype.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include FT_MULTIPLE_MASTERS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace kobaltrak {

namespace {

constexpr unsigned int EncodeVarWeight(unsigned int wght) {
    return (wght & 0x3FFu) << 20;
}

uint16_t ReadBE16(const uint8_t* p) {
    return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}
uint32_t ReadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
void WriteBE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}
void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

// Parse OpenType GSUB 'tnum' SingleSubst lookup directly from the TTF binary.
std::unordered_map<uint16_t, uint16_t> ExtractTnumSubstitutions(const std::vector<uint8_t>& ttf) {
    std::unordered_map<uint16_t, uint16_t> subst;
    if (ttf.size() < 12) return subst;
    uint16_t nTables = ReadBE16(ttf.data() + 4);
    uint32_t gsubOff = 0, gsubLen = 0;
    for (uint16_t i = 0; i < nTables; ++i) {
        size_t rec = 12 + i * 16;
        if (rec + 16 > ttf.size()) break;
        if (std::memcmp(ttf.data() + rec, "GSUB", 4) == 0) {
            gsubOff = ReadBE32(ttf.data() + rec + 8);
            gsubLen = ReadBE32(ttf.data() + rec + 12);
            break;
        }
    }
    if (!gsubOff || gsubOff + gsubLen > ttf.size() || gsubLen < 10) return subst;

    const uint8_t* gsub = ttf.data() + gsubOff;
    uint16_t featOff = ReadBE16(gsub + 6);
    uint16_t lookupOff = ReadBE16(gsub + 8);
    if (featOff + 2 > gsubLen || lookupOff + 2 > gsubLen) return subst;

    uint16_t fcnt = ReadBE16(gsub + featOff);
    std::vector<uint16_t> tnumLookups;
    for (uint16_t i = 0; i < fcnt; ++i) {
        size_t fpos = featOff + 2 + i * 6;
        if (fpos + 6 > gsubLen) break;
        if (std::memcmp(gsub + fpos, "tnum", 4) == 0) {
            uint16_t ftable = featOff + ReadBE16(gsub + fpos + 4);
            if (ftable + 4 <= gsubLen) {
                uint16_t lcnt = ReadBE16(gsub + ftable + 2);
                for (uint16_t j = 0; j < lcnt; ++j) {
                    if (ftable + 4 + j * 2 + 2 <= gsubLen) {
                        tnumLookups.push_back(ReadBE16(gsub + ftable + 4 + j * 2));
                    }
                }
            }
        }
    }

    auto parseCoverage = [&](uint32_t base) -> std::vector<uint16_t> {
        std::vector<uint16_t> out;
        if (base + 4 > gsubLen) return out;
        uint16_t fmt = ReadBE16(gsub + base);
        uint16_t cnt = ReadBE16(gsub + base + 2);
        if (fmt == 1) {
            for (uint16_t k = 0; k < cnt && base + 4 + k * 2 + 2 <= gsubLen; ++k) {
                out.push_back(ReadBE16(gsub + base + 4 + k * 2));
            }
        } else if (fmt == 2) {
            for (uint16_t k = 0; k < cnt && base + 4 + k * 6 + 6 <= gsubLen; ++k) {
                uint16_t s = ReadBE16(gsub + base + 4 + k * 6);
                uint16_t e = ReadBE16(gsub + base + 4 + k * 6 + 2);
                for (uint32_t g = s; g <= e; ++g) out.push_back(static_cast<uint16_t>(g));
            }
        }
        return out;
    };

    uint16_t totalLookups = ReadBE16(gsub + lookupOff);
    for (uint16_t li : tnumLookups) {
        if (li >= totalLookups) continue;
        uint32_t lb = lookupOff + ReadBE16(gsub + lookupOff + 2 + li * 2);
        if (lb + 6 > gsubLen) continue;
        uint16_t ltype = ReadBE16(gsub + lb);
        uint16_t scnt = ReadBE16(gsub + lb + 4);
        if (ltype != 1) continue;
        for (uint16_t si = 0; si < scnt; ++si) {
            uint32_t sb = lb + ReadBE16(gsub + lb + 6 + si * 2);
            if (sb + 6 > gsubLen) continue;
            uint16_t sfmt = ReadBE16(gsub + sb);
            uint16_t covOff = ReadBE16(gsub + sb + 2);
            auto cov = parseCoverage(sb + covOff);
            if (sfmt == 1) {
                int16_t delta = static_cast<int16_t>(ReadBE16(gsub + sb + 4));
                for (uint16_t g : cov) subst[g] = static_cast<uint16_t>(g + delta);
            } else if (sfmt == 2) {
                uint16_t cnt = ReadBE16(gsub + sb + 4);
                for (size_t k = 0; k < cov.size() && k < cnt && sb + 6 + k * 2 + 2 <= gsubLen; ++k) {
                    subst[cov[k]] = ReadBE16(gsub + sb + 6 + k * 2);
                }
            }
        }
    }
    return subst;
}

// Create an in-memory TTF copy where 'cmap' maps ASCII digits & tabular punctuation
// directly to Google Sans Flex's authentic OpenType 'tnum' glyphs.
std::vector<uint8_t> BuildTnumGoogleSansFlex(const std::vector<uint8_t>& orig) {
    std::vector<uint8_t> out = orig;
    if (out.size() < 12) return out;
    uint16_t nTables = ReadBE16(out.data() + 4);

    auto subst = ExtractTnumSubstitutions(orig);
    if (subst.empty()) return out;

    uint32_t cmapOff = 0, cmapLen = 0;
    size_t cmapRec = 0;
    for (uint16_t i = 0; i < nTables; ++i) {
        size_t rec = 12 + i * 16;
        if (rec + 16 > out.size()) break;
        if (std::memcmp(out.data() + rec, "cmap", 4) == 0) {
            cmapRec = rec;
            cmapOff = ReadBE32(out.data() + rec + 8);
            cmapLen = ReadBE32(out.data() + rec + 12);
            break;
        }
    }
    if (!cmapOff || cmapOff + cmapLen > out.size()) return out;

    FT_Library ft = nullptr;
    FT_Face face = nullptr;
    if (FT_Init_FreeType(&ft) == 0 &&
        FT_New_Memory_Face(ft, orig.data(), static_cast<FT_Long>(orig.size()), 0, &face) == 0) {
        struct Pair { uint32_t cp; uint32_t gid; };
        std::vector<Pair> pairs;
        FT_UInt gidx = 0;
        FT_ULong ch = FT_Get_First_Char(face, &gidx);
        while (gidx != 0) {
            uint16_t mapped = static_cast<uint16_t>(gidx);
            auto it = subst.find(mapped);
            if (it != subst.end()) mapped = it->second;
            pairs.push_back({static_cast<uint32_t>(ch), mapped});
            ch = FT_Get_Next_Char(face, ch, &gidx);
        }
        FT_Done_Face(face);
        FT_Done_FreeType(ft);

        std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.cp < b.cp; });
        struct Group { uint32_t start; uint32_t end; uint32_t startGlyph; };
        std::vector<Group> groups;
        for (const auto& p : pairs) {
            if (!groups.empty() &&
                p.cp == groups.back().end + 1 &&
                p.gid == groups.back().startGlyph + (p.cp - groups.back().start)) {
                groups.back().end = p.cp;
            } else {
                groups.push_back({p.cp, p.cp, p.gid});
            }
        }

        uint32_t fmt12Len = 16 + static_cast<uint32_t>(groups.size()) * 12;
        uint32_t newCmapLen = 4 + 8 + fmt12Len;
        std::vector<uint8_t> newCmap(newCmapLen, 0);
        WriteBE16(newCmap.data() + 0, 0);
        WriteBE16(newCmap.data() + 2, 1);
        WriteBE16(newCmap.data() + 4, 3);
        WriteBE16(newCmap.data() + 6, 10);
        WriteBE32(newCmap.data() + 8, 12);

        uint8_t* f12 = newCmap.data() + 12;
        WriteBE16(f12 + 0, 12);
        WriteBE16(f12 + 2, 0);
        WriteBE32(f12 + 4, fmt12Len);
        WriteBE32(f12 + 8, 0);
        WriteBE32(f12 + 12, static_cast<uint32_t>(groups.size()));
        for (size_t i = 0; i < groups.size(); ++i) {
            uint8_t* g = f12 + 16 + i * 12;
            WriteBE32(g + 0, groups[i].start);
            WriteBE32(g + 4, groups[i].end);
            WriteBE32(g + 8, groups[i].startGlyph);
        }

        while (out.size() % 4 != 0) out.push_back(0);
        uint32_t newOff = static_cast<uint32_t>(out.size());
        out.insert(out.end(), newCmap.begin(), newCmap.end());
        while (out.size() % 4 != 0) out.push_back(0);
        WriteBE32(out.data() + cmapRec + 8, newOff);
        WriteBE32(out.data() + cmapRec + 12, newCmapLen);
    }
    return out;
}

} // namespace

bool FontManager::LoadBundledGoogleSansFlex(float dpiScale, FontSet& out) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    io.Fonts->FontBuilderIO = ImGuiFreeType::GetBuilderForFreeType();
    io.Fonts->FontBuilderFlags = ImGuiFreeTypeBuilderFlags_LightHinting;

    std::string fontPath = AppPaths::FontPath();
    std::ifstream f(fontPath, std::ios::binary);
    if (!f.is_open()) {
        out.loadedGoogleSansFlex = false;
        return false;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.size() < 1024) {
        out.loadedGoogleSansFlex = false;
        return false;
    }

    auto tnumSubst = ExtractTnumSubstitutions(raw);
    out.tnumActive = !tnumSubst.empty();

    std::vector<uint8_t> tnumTtf = BuildTnumGoogleSansFlex(raw);

    static const ImWchar ranges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin Supplement
        0x2010, 0x205E, // Punctuation / dashes / bullets / ellipsis
        0x2190, 0x21FF, // Arrows
        0x25A0, 0x25FF, // Geometric shapes
        0,
    };

    float scale = std::clamp(dpiScale, 1.0f, 3.0f);
    float baseSize = std::round(15.5f * scale);
    float trackerSize = std::round(14.5f * scale);

    auto addFromVec = [&](const std::vector<uint8_t>& buf, float sz, unsigned int ftFlags) -> ImFont* {
        void* copy = IM_ALLOC(buf.size());
        std::memcpy(copy, buf.data(), buf.size());
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = true;
        cfg.OversampleH = 1;
        cfg.OversampleV = 1;
        cfg.PixelSnapH = true;
        cfg.FontBuilderFlags = ftFlags;
        return io.Fonts->AddFontFromMemoryTTF(copy, static_cast<int>(buf.size()), sz, &cfg, ranges);
    };

    // Genuine OpenType variable-font weights via FT_Set_Var_Design_Coordinates (no synthetic faux-bold!)
    out.uiRegular   = addFromVec(raw,     baseSize,    ImGuiFreeTypeBuilderFlags_LightHinting | EncodeVarWeight(430));
    out.uiBold      = addFromVec(raw,     baseSize,    ImGuiFreeTypeBuilderFlags_LightHinting | EncodeVarWeight(620));
    out.uiTabular   = addFromVec(tnumTtf, baseSize,    ImGuiFreeTypeBuilderFlags_LightHinting | EncodeVarWeight(450));
    out.trackerGrid = addFromVec(tnumTtf, trackerSize, ImGuiFreeTypeBuilderFlags_LightHinting | EncodeVarWeight(480));

    io.Fonts->Build();

    io.FontGlobalScale = 1.0f / scale;
    out.loadedDpiScale = scale;

    if (out.trackerGrid) {
        float digitW = out.trackerGrid->GetCharAdvance(static_cast<ImWchar>('0')) / scale;
        float sharpW = out.trackerGrid->GetCharAdvance(static_cast<ImWchar>('#')) / scale;
        float capW   = out.trackerGrid->GetCharAdvance(static_cast<ImWchar>('A')) / scale;
        float pitch  = std::max({digitW, capW * 0.96f, sharpW * 0.96f});
        out.cellWidth  = std::ceil(pitch);
        out.cellHeight = std::ceil((trackerSize / scale) + 4.0f);
    }

    out.loadedGoogleSansFlex = (out.uiRegular != nullptr && out.uiTabular != nullptr && out.trackerGrid != nullptr);
    return out.loadedGoogleSansFlex;
}

void FontManager::DrawFixedCellText(ImDrawList* dl, ImFont* font, float fontSize,
                                    ImVec2 origin, float cellW, ImU32 color,
                                    const char* text, int count) {
    if (!font || !text) return;
    int len = (count >= 0) ? count : static_cast<int>(std::strlen(text));
    float fontScale = fontSize / font->FontSize;
    for (int i = 0; i < len; ++i) {
        char ch = text[i];
        if (ch == ' ') continue;
        float glyphW = font->GetCharAdvance(static_cast<ImWchar>(static_cast<unsigned char>(ch))) * fontScale;
        float cx = origin.x + i * cellW + std::floor((cellW - glyphW) * 0.5f);
        char single[2] = { ch, '\0' };
        dl->AddText(font, fontSize, ImVec2(cx, origin.y), color, single, single + 1);
    }
}

std::string FontManager::TruncateWithEllipsis(ImFont* font, float fontSize,
                                              const std::string& text, float maxWidth) {
    if (!font || text.empty() || maxWidth <= 8.0f) return text;
    ImVec2 full = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
    if (full.x <= maxWidth) return text;

    const char* ell = "...";
    float ellW = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, ell).x;
    if (ellW >= maxWidth) return ".";

    // Binary search on UTF-8 character boundaries for clean truncation
    size_t lo = 0, hi = text.size();
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        while (mid > lo && (static_cast<unsigned char>(text[mid]) & 0xC0) == 0x80) --mid;
        if (mid == lo) break;
        float w = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str(), text.c_str() + mid).x;
        if (w + ellW <= maxWidth) lo = mid;
        else hi = mid - 1;
    }
    while (lo > 0 && text[lo - 1] == ' ') --lo;
    return text.substr(0, lo) + ell;
}

} // namespace kobaltrak
