// Al-Quran - The Uthmani text provider: real Arabic shaping for the kit.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/uthmani_text.hpp"

#include <GL/glcorearb.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace alquran
{

namespace
{

// Glyphs are rasterised once at this size and scaled at draw time (like the
// console fonts' distance fields): one atlas cell per glyph, sharp from 22 px
// translations to 68 px Quran at 4K. The SDF spread is 4 px at this size.
constexpr float kRasterSize = 96.0f;
constexpr float kRasterRange = 4.0f;
constexpr std::uint32_t kAtlasStart = 2048;
constexpr std::uint32_t kAtlasMax = 4096;
constexpr int kGutter = 1;

// The kit joins Arabic into Presentation Forms before handing a run over;
// Hafs shapes from base letters, so each form maps back to the letters it
// stands for. Generated from the kit's own kArabic table and its lam-alef
// ligatures: a form with no second letter has 0x0000 there.
struct ReverseForm
{
    char32_t form;
    char32_t first;
    char32_t second;
};

constexpr ReverseForm kReverseForms[] = {
    {0x0621, 0x0621, 0x0000},
    {0x0622, 0x0622, 0x0000},
    {0x0623, 0x0623, 0x0000},
    {0x0624, 0x0624, 0x0000},
    {0x0625, 0x0625, 0x0000},
    {0x0626, 0x0626, 0x0000},
    {0x0627, 0x0627, 0x0000},
    {0x0628, 0x0628, 0x0000},
    {0x0629, 0x0629, 0x0000},
    {0x062A, 0x062A, 0x0000},
    {0x062B, 0x062B, 0x0000},
    {0x062C, 0x062C, 0x0000},
    {0x062D, 0x062D, 0x0000},
    {0x062E, 0x062E, 0x0000},
    {0x062F, 0x062F, 0x0000},
    {0x0630, 0x0630, 0x0000},
    {0x0631, 0x0631, 0x0000},
    {0x0632, 0x0632, 0x0000},
    {0x0633, 0x0633, 0x0000},
    {0x0634, 0x0634, 0x0000},
    {0x0635, 0x0635, 0x0000},
    {0x0636, 0x0636, 0x0000},
    {0x0637, 0x0637, 0x0000},
    {0x0638, 0x0638, 0x0000},
    {0x0639, 0x0639, 0x0000},
    {0x063A, 0x063A, 0x0000},
    {0x063B, 0x063B, 0x0000},
    {0x063C, 0x063C, 0x0000},
    {0x063D, 0x063D, 0x0000},
    {0x063E, 0x063E, 0x0000},
    {0x063F, 0x063F, 0x0000},
    {0x0640, 0x0640, 0x0000},
    {0x0641, 0x0641, 0x0000},
    {0x0642, 0x0642, 0x0000},
    {0x0643, 0x0643, 0x0000},
    {0x0644, 0x0644, 0x0000},
    {0x0645, 0x0645, 0x0000},
    {0x0646, 0x0646, 0x0000},
    {0x0647, 0x0647, 0x0000},
    {0x0648, 0x0648, 0x0000},
    {0x0649, 0x0649, 0x0000},
    {0x064A, 0x064A, 0x0000},
    {0x064B, 0x064B, 0x0000},
    {0x064C, 0x064C, 0x0000},
    {0x064D, 0x064D, 0x0000},
    {0x064E, 0x064E, 0x0000},
    {0x064F, 0x064F, 0x0000},
    {0x0650, 0x0650, 0x0000},
    {0x0651, 0x0651, 0x0000},
    {0x0652, 0x0652, 0x0000},
    {0x0653, 0x0653, 0x0000},
    {0x0654, 0x0654, 0x0000},
    {0x0655, 0x0655, 0x0000},
    {0x0656, 0x0656, 0x0000},
    {0x0657, 0x0657, 0x0000},
    {0x0658, 0x0658, 0x0000},
    {0x0659, 0x0659, 0x0000},
    {0x065A, 0x065A, 0x0000},
    {0x065B, 0x065B, 0x0000},
    {0x065C, 0x065C, 0x0000},
    {0x065D, 0x065D, 0x0000},
    {0x065E, 0x065E, 0x0000},
    {0x065F, 0x065F, 0x0000},
    {0x0660, 0x0660, 0x0000},
    {0x0661, 0x0661, 0x0000},
    {0x0662, 0x0662, 0x0000},
    {0x0663, 0x0663, 0x0000},
    {0x0664, 0x0664, 0x0000},
    {0x0665, 0x0665, 0x0000},
    {0x0666, 0x0666, 0x0000},
    {0x0667, 0x0667, 0x0000},
    {0x0668, 0x0668, 0x0000},
    {0x0669, 0x0669, 0x0000},
    {0x066A, 0x066A, 0x0000},
    {0x066B, 0x066B, 0x0000},
    {0x066C, 0x066C, 0x0000},
    {0x066D, 0x066D, 0x0000},
    {0x066E, 0x066E, 0x0000},
    {0x066F, 0x066F, 0x0000},
    {0x0670, 0x0670, 0x0000},
    {0x0671, 0x0671, 0x0000},
    {0x0672, 0x0672, 0x0000},
    {0x0673, 0x0673, 0x0000},
    {0x0674, 0x0674, 0x0000},
    {0x0675, 0x0675, 0x0000},
    {0x0676, 0x0676, 0x0000},
    {0x0677, 0x0677, 0x0000},
    {0x0678, 0x0678, 0x0000},
    {0x0679, 0x0679, 0x0000},
    {0x067A, 0x067A, 0x0000},
    {0x067B, 0x067B, 0x0000},
    {0x067C, 0x067C, 0x0000},
    {0x067D, 0x067D, 0x0000},
    {0x067E, 0x067E, 0x0000},
    {0x067F, 0x067F, 0x0000},
    {0x0680, 0x0680, 0x0000},
    {0x0681, 0x0681, 0x0000},
    {0x0682, 0x0682, 0x0000},
    {0x0683, 0x0683, 0x0000},
    {0x0684, 0x0684, 0x0000},
    {0x0685, 0x0685, 0x0000},
    {0x0686, 0x0686, 0x0000},
    {0x0687, 0x0687, 0x0000},
    {0x0688, 0x0688, 0x0000},
    {0x0689, 0x0689, 0x0000},
    {0x068A, 0x068A, 0x0000},
    {0x068B, 0x068B, 0x0000},
    {0x068C, 0x068C, 0x0000},
    {0x068D, 0x068D, 0x0000},
    {0x068E, 0x068E, 0x0000},
    {0x068F, 0x068F, 0x0000},
    {0x0690, 0x0690, 0x0000},
    {0x0691, 0x0691, 0x0000},
    {0x0692, 0x0692, 0x0000},
    {0x0693, 0x0693, 0x0000},
    {0x0694, 0x0694, 0x0000},
    {0x0695, 0x0695, 0x0000},
    {0x0696, 0x0696, 0x0000},
    {0x0697, 0x0697, 0x0000},
    {0x0698, 0x0698, 0x0000},
    {0x0699, 0x0699, 0x0000},
    {0x069A, 0x069A, 0x0000},
    {0x069B, 0x069B, 0x0000},
    {0x069C, 0x069C, 0x0000},
    {0x069D, 0x069D, 0x0000},
    {0x069E, 0x069E, 0x0000},
    {0x069F, 0x069F, 0x0000},
    {0x06A0, 0x06A0, 0x0000},
    {0x06A1, 0x06A1, 0x0000},
    {0x06A2, 0x06A2, 0x0000},
    {0x06A3, 0x06A3, 0x0000},
    {0x06A4, 0x06A4, 0x0000},
    {0x06A5, 0x06A5, 0x0000},
    {0x06A6, 0x06A6, 0x0000},
    {0x06A7, 0x06A7, 0x0000},
    {0x06A8, 0x06A8, 0x0000},
    {0x06A9, 0x06A9, 0x0000},
    {0x06AA, 0x06AA, 0x0000},
    {0x06AB, 0x06AB, 0x0000},
    {0x06AC, 0x06AC, 0x0000},
    {0x06AD, 0x06AD, 0x0000},
    {0x06AE, 0x06AE, 0x0000},
    {0x06AF, 0x06AF, 0x0000},
    {0x06B0, 0x06B0, 0x0000},
    {0x06B1, 0x06B1, 0x0000},
    {0x06B2, 0x06B2, 0x0000},
    {0x06B3, 0x06B3, 0x0000},
    {0x06B4, 0x06B4, 0x0000},
    {0x06B5, 0x06B5, 0x0000},
    {0x06B6, 0x06B6, 0x0000},
    {0x06B7, 0x06B7, 0x0000},
    {0x06B8, 0x06B8, 0x0000},
    {0x06B9, 0x06B9, 0x0000},
    {0x06BA, 0x06BA, 0x0000},
    {0x06BB, 0x06BB, 0x0000},
    {0x06BC, 0x06BC, 0x0000},
    {0x06BD, 0x06BD, 0x0000},
    {0x06BE, 0x06BE, 0x0000},
    {0x06BF, 0x06BF, 0x0000},
    {0x06C0, 0x06C0, 0x0000},
    {0x06C1, 0x06C1, 0x0000},
    {0x06C2, 0x06C2, 0x0000},
    {0x06C3, 0x06C3, 0x0000},
    {0x06C4, 0x06C4, 0x0000},
    {0x06C5, 0x06C5, 0x0000},
    {0x06C6, 0x06C6, 0x0000},
    {0x06C7, 0x06C7, 0x0000},
    {0x06C8, 0x06C8, 0x0000},
    {0x06C9, 0x06C9, 0x0000},
    {0x06CA, 0x06CA, 0x0000},
    {0x06CB, 0x06CB, 0x0000},
    {0x06CC, 0x06CC, 0x0000},
    {0xFB56, 0x067E, 0x0000},
    {0xFB57, 0x067E, 0x0000},
    {0xFB58, 0x067E, 0x0000},
    {0xFB59, 0x067E, 0x0000},
    {0xFB7A, 0x0686, 0x0000},
    {0xFB7B, 0x0686, 0x0000},
    {0xFB7C, 0x0686, 0x0000},
    {0xFB7D, 0x0686, 0x0000},
    {0xFB8A, 0x0698, 0x0000},
    {0xFB8B, 0x0698, 0x0000},
    {0xFB8E, 0x06A9, 0x0000},
    {0xFB8F, 0x06A9, 0x0000},
    {0xFB90, 0x06A9, 0x0000},
    {0xFB91, 0x06A9, 0x0000},
    {0xFB92, 0x06AF, 0x0000},
    {0xFB93, 0x06AF, 0x0000},
    {0xFB94, 0x06AF, 0x0000},
    {0xFB95, 0x06AF, 0x0000},
    {0xFBFC, 0x06CC, 0x0000},
    {0xFBFD, 0x06CC, 0x0000},
    {0xFBFE, 0x06CC, 0x0000},
    {0xFBFF, 0x06CC, 0x0000},
    {0xFE80, 0x0621, 0x0000},
    {0xFE81, 0x0622, 0x0000},
    {0xFE82, 0x0622, 0x0000},
    {0xFE83, 0x0623, 0x0000},
    {0xFE84, 0x0623, 0x0000},
    {0xFE85, 0x0624, 0x0000},
    {0xFE86, 0x0624, 0x0000},
    {0xFE87, 0x0625, 0x0000},
    {0xFE88, 0x0625, 0x0000},
    {0xFE89, 0x0626, 0x0000},
    {0xFE8A, 0x0626, 0x0000},
    {0xFE8B, 0x0626, 0x0000},
    {0xFE8C, 0x0626, 0x0000},
    {0xFE8D, 0x0627, 0x0000},
    {0xFE8E, 0x0627, 0x0000},
    {0xFE8F, 0x0628, 0x0000},
    {0xFE90, 0x0628, 0x0000},
    {0xFE91, 0x0628, 0x0000},
    {0xFE92, 0x0628, 0x0000},
    {0xFE93, 0x0629, 0x0000},
    {0xFE94, 0x0629, 0x0000},
    {0xFE95, 0x062A, 0x0000},
    {0xFE96, 0x062A, 0x0000},
    {0xFE97, 0x062A, 0x0000},
    {0xFE98, 0x062A, 0x0000},
    {0xFE99, 0x062B, 0x0000},
    {0xFE9A, 0x062B, 0x0000},
    {0xFE9B, 0x062B, 0x0000},
    {0xFE9C, 0x062B, 0x0000},
    {0xFE9D, 0x062C, 0x0000},
    {0xFE9E, 0x062C, 0x0000},
    {0xFE9F, 0x062C, 0x0000},
    {0xFEA0, 0x062C, 0x0000},
    {0xFEA1, 0x062D, 0x0000},
    {0xFEA2, 0x062D, 0x0000},
    {0xFEA3, 0x062D, 0x0000},
    {0xFEA4, 0x062D, 0x0000},
    {0xFEA5, 0x062E, 0x0000},
    {0xFEA6, 0x062E, 0x0000},
    {0xFEA7, 0x062E, 0x0000},
    {0xFEA8, 0x062E, 0x0000},
    {0xFEA9, 0x062F, 0x0000},
    {0xFEAA, 0x062F, 0x0000},
    {0xFEAB, 0x0630, 0x0000},
    {0xFEAC, 0x0630, 0x0000},
    {0xFEAD, 0x0631, 0x0000},
    {0xFEAE, 0x0631, 0x0000},
    {0xFEAF, 0x0632, 0x0000},
    {0xFEB0, 0x0632, 0x0000},
    {0xFEB1, 0x0633, 0x0000},
    {0xFEB2, 0x0633, 0x0000},
    {0xFEB3, 0x0633, 0x0000},
    {0xFEB4, 0x0633, 0x0000},
    {0xFEB5, 0x0634, 0x0000},
    {0xFEB6, 0x0634, 0x0000},
    {0xFEB7, 0x0634, 0x0000},
    {0xFEB8, 0x0634, 0x0000},
    {0xFEB9, 0x0635, 0x0000},
    {0xFEBA, 0x0635, 0x0000},
    {0xFEBB, 0x0635, 0x0000},
    {0xFEBC, 0x0635, 0x0000},
    {0xFEBD, 0x0636, 0x0000},
    {0xFEBE, 0x0636, 0x0000},
    {0xFEBF, 0x0636, 0x0000},
    {0xFEC0, 0x0636, 0x0000},
    {0xFEC1, 0x0637, 0x0000},
    {0xFEC2, 0x0637, 0x0000},
    {0xFEC3, 0x0637, 0x0000},
    {0xFEC4, 0x0637, 0x0000},
    {0xFEC5, 0x0638, 0x0000},
    {0xFEC6, 0x0638, 0x0000},
    {0xFEC7, 0x0638, 0x0000},
    {0xFEC8, 0x0638, 0x0000},
    {0xFEC9, 0x0639, 0x0000},
    {0xFECA, 0x0639, 0x0000},
    {0xFECB, 0x0639, 0x0000},
    {0xFECC, 0x0639, 0x0000},
    {0xFECD, 0x063A, 0x0000},
    {0xFECE, 0x063A, 0x0000},
    {0xFECF, 0x063A, 0x0000},
    {0xFED0, 0x063A, 0x0000},
    {0xFED1, 0x0641, 0x0000},
    {0xFED2, 0x0641, 0x0000},
    {0xFED3, 0x0641, 0x0000},
    {0xFED4, 0x0641, 0x0000},
    {0xFED5, 0x0642, 0x0000},
    {0xFED6, 0x0642, 0x0000},
    {0xFED7, 0x0642, 0x0000},
    {0xFED8, 0x0642, 0x0000},
    {0xFED9, 0x0643, 0x0000},
    {0xFEDA, 0x0643, 0x0000},
    {0xFEDB, 0x0643, 0x0000},
    {0xFEDC, 0x0643, 0x0000},
    {0xFEDD, 0x0644, 0x0000},
    {0xFEDE, 0x0644, 0x0000},
    {0xFEDF, 0x0644, 0x0000},
    {0xFEE0, 0x0644, 0x0000},
    {0xFEE1, 0x0645, 0x0000},
    {0xFEE2, 0x0645, 0x0000},
    {0xFEE3, 0x0645, 0x0000},
    {0xFEE4, 0x0645, 0x0000},
    {0xFEE5, 0x0646, 0x0000},
    {0xFEE6, 0x0646, 0x0000},
    {0xFEE7, 0x0646, 0x0000},
    {0xFEE8, 0x0646, 0x0000},
    {0xFEE9, 0x0647, 0x0000},
    {0xFEEA, 0x0647, 0x0000},
    {0xFEEB, 0x0647, 0x0000},
    {0xFEEC, 0x0647, 0x0000},
    {0xFEED, 0x0648, 0x0000},
    {0xFEEE, 0x0648, 0x0000},
    {0xFEEF, 0x0649, 0x0000},
    {0xFEF0, 0x0649, 0x0000},
    {0xFEF1, 0x064A, 0x0000},
    {0xFEF2, 0x064A, 0x0000},
    {0xFEF3, 0x064A, 0x0000},
    {0xFEF4, 0x064A, 0x0000},
    {0xFEF5, 0x0644, 0x0622},
    {0xFEF6, 0x0644, 0x0622},
    {0xFEF7, 0x0644, 0x0623},
    {0xFEF8, 0x0644, 0x0623},
    {0xFEF9, 0x0644, 0x0625},
    {0xFEFA, 0x0644, 0x0625},
    {0xFEFB, 0x0644, 0x0627},
    {0xFEFC, 0x0644, 0x0627},
};

// The letters and marks this provider owns: everything Arabic, its
// presentation forms, and the Quranic signs (aya markers, sajdah, ...).
bool arabic_space(char32_t c)
{
    return (c >= 0x0600 && c <= 0x06FF) || (c >= 0x0750 && c <= 0x077F) ||
           (c >= 0x08A0 && c <= 0x08FF) || (c >= 0xFB50 && c <= 0xFDFF) ||
           (c >= 0xFE70 && c <= 0xFEFF);
}

const ReverseForm *reverse_form(char32_t form)
{
    const ReverseForm *hit = std::lower_bound(
        kReverseForms, kReverseForms + (sizeof(kReverseForms) / sizeof(kReverseForms[0])), form,
        [](const ReverseForm &entry, char32_t value) { return entry.form < value; });
    return hit != kReverseForms + (sizeof(kReverseForms) / sizeof(kReverseForms[0])) &&
                   hit->form == form
               ? hit
               : nullptr;
}

// A visual run (presentation forms in drawing order) back to logical letters,
// so HarfBuzz can shape and rejoin it as one word. The kit draws left to
// right, so its runs arrive in visual order; HarfBuzz wants logical order and
// reverses right-to-left runs itself, hence the backwards walk.
std::vector<char32_t> to_logical(std::u32string_view run)
{
    std::vector<char32_t> logical;
    logical.reserve(run.size());
    for (std::size_t i = run.size(); i-- > 0;)
    {
        const char32_t c = run[i];
        if (const ReverseForm *entry = reverse_form(c))
        {
            logical.push_back(entry->first);
            if (entry->second != 0)
                logical.push_back(entry->second);
        }
        else if (arabic_space(c))
            logical.push_back(c);
    }
    return logical;
}

} // namespace

UthmaniText::~UthmaniText()
{
    if (texture_ != 0)
        glDeleteTextures(1, &texture_);
}

bool UthmaniText::init(const std::string &font_path, std::string *error)
{
    path_ = font_path;
    fonts_.set({font_path}, "ar");
    // The first letter of the alphabet: whichever face carries it becomes
    // the face everything is shaped on. Hafs is the only file, so this is it.
    face_ = fonts_.face_for(0x0628);
    if (face_ < 0)
    {
        *error = "Uthmani font has no Arabic face: " + font_path;
        return false;
    }
    ready_ = true;
    return true;
}

bool UthmaniText::handles(char32_t codepoint) const
{
    return arabic_space(codepoint);
}

const std::vector<hui::gfx::RunGlyph> &UthmaniText::shaped(std::u32string_view run)
{
    const std::string key(reinterpret_cast<const char *>(run.data()),
                          run.size() * sizeof(char32_t));
    const auto found = shape_cache_.find(key);
    if (found != shape_cache_.end())
        return found->second;
    const std::vector<char32_t> logical = to_logical(run);
    std::vector<hui::gfx::RunGlyph> glyphs;
    fonts_.shape(face_, logical.data(), static_cast<int>(logical.size()), true, &glyphs);
    return shape_cache_.emplace(std::move(key), std::move(glyphs)).first->second;
}

float UthmaniText::measure(std::u32string_view run, float size)
{
    float width = 0.0f;
    for (const hui::gfx::RunGlyph &glyph : shaped(run))
        width += glyph.advance * size;
    return width;
}

float UthmaniText::layout(std::u32string_view run, float pen_x, float y, float size,
                          std::vector<hui::gfx::GlyphQuad> &quads)
{
    const std::vector<hui::gfx::RunGlyph> &glyphs = shaped(run);
    if (glyphs.empty())
        return 0.0f;

    const float scale = size / kRasterSize;
    const float inverse_w = 1.0f / static_cast<float>(atlas_w_);
    const float inverse_h = 1.0f / static_cast<float>(atlas_h_);
    float pen = pen_x;
    for (const hui::gfx::RunGlyph &glyph : glyphs)
    {
        const Cell *cell = this->cell(glyph.id);
        if (cell != nullptr && cell->w > 0)
        {
            // HB offsets are up from the baseline in em; the screen is y down.
            const float at_x = pen + glyph.x_offset * size;
            const float at_y = y - glyph.y_offset * size;
            hui::gfx::GlyphQuad quad;
            quad.x0 = at_x + cell->offset_x * scale;
            quad.y0 = at_y + cell->offset_y * scale;
            quad.x1 = quad.x0 + static_cast<float>(cell->w) * scale;
            quad.y1 = quad.y0 + static_cast<float>(cell->h) * scale;
            quad.u0 = static_cast<float>(cell->x) * inverse_w;
            quad.v0 = static_cast<float>(cell->y) * inverse_h;
            quad.u1 = static_cast<float>(cell->x + cell->w) * inverse_w;
            quad.v1 = static_cast<float>(cell->y + cell->h) * inverse_h;
            quad.complex = true;
            quads.push_back(quad);
        }
        pen += glyph.advance * size;
    }
    return pen - pen_x;
}

std::uint32_t UthmaniText::texture() const
{
    flush();
    return texture_;
}

float UthmaniText::sdf_range(float size) const
{
    return kRasterRange * size / kRasterSize;
}

const UthmaniText::Cell *UthmaniText::cell(std::uint32_t glyph)
{
    const auto found = cells_.find(glyph);
    if (found != cells_.end())
        return &found->second;

    hui::gfx::GlyphField field;
    Cell cell;
    if (!ready_ || !fonts_.field(face_, glyph, kRasterSize, kRasterRange, &field) || field.w == 0 ||
        !place(field, &cell))
        return nullptr;
    cell.offset_x = field.offset_x;
    cell.offset_y = field.offset_y;
    return &cells_.emplace(glyph, cell).first->second;
}

bool UthmaniText::place(const hui::gfx::GlyphField &field, Cell *cell)
{
    if (atlas_w_ == 0)
    {
        atlas_w_ = kAtlasStart;
        atlas_h_ = kAtlasStart;
        atlas_.assign(static_cast<std::size_t>(atlas_w_) * atlas_h_, 0);
        shelf_x_ = kGutter;
        shelf_y_ = kGutter;
        shelf_h_ = 0;
    }
    const std::uint32_t w = static_cast<std::uint32_t>(field.w);
    const std::uint32_t h = static_cast<std::uint32_t>(field.h);
    if (w + 2 * kGutter > atlas_w_ || h + 2 * kGutter > atlas_h_)
        return false; // a glyph wider than the whole atlas: nothing draws it
    if (shelf_x_ + w + kGutter > atlas_w_)
    {
        shelf_x_ = kGutter;
        shelf_y_ += shelf_h_ + kGutter;
        shelf_h_ = 0;
    }
    if (shelf_y_ + h + kGutter > atlas_h_)
    {
        grow();
        if (shelf_x_ + w + kGutter > atlas_w_)
            return false;
        if (shelf_y_ + h + kGutter > atlas_h_)
            return false;
    }

    for (std::uint32_t row = 0; row < h; ++row)
        std::memcpy(&atlas_[(static_cast<std::size_t>(shelf_y_ + row) * atlas_w_) + shelf_x_],
                    &field.pixels[static_cast<std::size_t>(row) * field.w], w);

    cell->x = static_cast<std::uint16_t>(shelf_x_);
    cell->y = static_cast<std::uint16_t>(shelf_y_);
    cell->w = static_cast<std::uint16_t>(w);
    cell->h = static_cast<std::uint16_t>(h);
    dirty_ = true;
    dirty_x0_ = std::min(dirty_x0_, shelf_x_);
    dirty_y0_ = std::min(dirty_y0_, shelf_y_);
    dirty_x1_ = std::max(dirty_x1_, shelf_x_ + w);
    dirty_y1_ = std::max(dirty_y1_, shelf_y_ + h);
    shelf_x_ += w + kGutter;
    shelf_h_ = std::max(shelf_h_, h);
    return true;
}

void UthmaniText::grow()
{
    const std::uint32_t old_w = atlas_w_;
    const std::uint32_t old_h = atlas_h_;
    const std::uint32_t next_w = std::min(atlas_w_ * 2, kAtlasMax);
    const std::uint32_t next_h = std::min(atlas_h_ * 2, kAtlasMax);
    if (next_w == old_w && next_h == old_h)
    {
        full_ = true;
        return;
    }
    atlas_w_ = next_w;
    atlas_h_ = next_h;
    std::vector<std::uint8_t> larger(static_cast<std::size_t>(atlas_w_) * atlas_h_, 0);
    for (std::uint32_t row = 0; row < old_h; ++row)
        std::memcpy(&larger[static_cast<std::size_t>(row) * atlas_w_],
                    &atlas_[static_cast<std::size_t>(row) * old_w],
                    static_cast<std::size_t>(old_w));
    atlas_.swap(larger);
    shelf_x_ = kGutter;
    shelf_y_ = kGutter;
    shelf_h_ = 0;
    full_upload_ = true;
}

void UthmaniText::flush() const
{
    if (!dirty_)
        return;
    dirty_ = false;
    if (texture_ == 0)
    {
        glGenTextures(1, &texture_);
        glBindTexture(GL_TEXTURE_2D, texture_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    else
        glBindTexture(GL_TEXTURE_2D, texture_);

    if (full_upload_ || dirty_x1_ == 0)
    {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, static_cast<GLsizei>(atlas_w_),
                     static_cast<GLsizei>(atlas_h_), 0, GL_RED, GL_UNSIGNED_BYTE, atlas_.data());
        full_upload_ = false;
        dirty_x0_ = dirty_y0_ = dirty_x1_ = dirty_y1_ = 0;
    }
    else
    {
        const GLsizei w = static_cast<GLsizei>(dirty_x1_ - dirty_x0_);
        const GLsizei h = static_cast<GLsizei>(dirty_y1_ - dirty_y0_);
        // The atlas rows are atlas_w_ apart but GL packs a sub-rect at w
        // bytes per row; without a contiguous copy every upload shears into
        // stripes. The kit's own atlases dodge this with UNPACK_ALIGNMENT 1
        // plus square widths, which a dirty cell rarely has.
        row_scratch_.resize(static_cast<std::size_t>(w) * h);
        for (GLsizei row = 0; row < h; ++row)
        {
            std::memcpy(&row_scratch_[static_cast<std::size_t>(row) * w],
                        &atlas_[static_cast<std::size_t>(dirty_y0_ + row) * atlas_w_ + dirty_x0_],
                        static_cast<std::size_t>(w));
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(dirty_x0_),
                        static_cast<GLint>(dirty_y0_), w, h, GL_RED, GL_UNSIGNED_BYTE,
                        row_scratch_.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        dirty_x0_ = dirty_y0_ = dirty_x1_ = dirty_y1_ = 0;
    }
}

} // namespace alquran
