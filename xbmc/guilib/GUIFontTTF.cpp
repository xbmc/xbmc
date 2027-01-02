/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIFontTTF.h"

#include "GUIFontManager.h"
#include "ServiceBroker.h"
#include "Texture.h"
#include "URL.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "rendering/RenderSystem.h"
#include "threads/SystemClock.h"
#include "utils/EmojiUtils.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <math.h>
#include <memory>
#include <mutex>
#include <utility>

// stuff for freetype
#include <ft2build.h>
#include <harfbuzz/hb-ft.h>
#if defined(HAS_GL) || defined(HAS_GLES)
#include "utils/GLUtils.h"

#include "system_gl.h"
#endif

#if defined(HAS_DX)
#include "guilib/D3DResource.h"
#endif

#ifdef TARGET_WINDOWS_STORE
#define generic GenericFromFreeTypeLibrary
#endif

#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_OUTLINE_H
#include FT_STROKER_H

namespace
{
constexpr int VERTEX_PER_GLYPH = 4; // number of vertex for each glyph
constexpr int CHARS_PER_TEXTURE_LINE = 20; // number characters to cache per texture line
constexpr int MAX_TRANSLATED_VERTEX = 32; // max number of structs CTranslatedVertices expect to use
constexpr unsigned int SPACING_BETWEEN_CHARACTERS_IN_TEXTURE = 1;
constexpr int CHAR_CHUNK = 64; // 64 chars allocated at a time (2048 bytes)
constexpr int GLYPH_STRENGTH_BOLD = 24;
constexpr int GLYPH_STRENGTH_LIGHT = -48;
constexpr int TAB_SPACE_LENGTH = 4;
constexpr const char* EMOJI_FONT = "special://xbmc/media/Fonts/TwemojiMozilla.ttf";
constexpr const char* SYMBOLS_FONT = "special://xbmc/media/Fonts/UnicodeSymbols.ttf";
constexpr const char* TEXT_FONT = "special://xbmc/media/Fonts/arial.ttf";
// face identity in Character::m_glyphAndStyle
constexpr character_t FONT_FACE_MASK = 3 << 24;
// set in Character::m_glyphAndStyle for glyphs cached in their own colors
constexpr character_t COLOR_GLYPH = 1 << 26;

// Code points displayed as emoji by default (Emoji_Presentation in Unicode 18.0 emoji-data.txt)
// clang-format off
constexpr std::array<std::pair<char32_t, char32_t>, 80> EMOJI_PRESENTATION = {{
    {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE},
    {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
    {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4},
    {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5}, {0x26FA, 0x26FA}, {0x26FD, 0x26FD},
    {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E},
    {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF},
    {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F1E6, 0x1F1FF}, {0x1F201, 0x1F201},
    {0x1F21A, 0x1F21A}, {0x1F22F, 0x1F22F}, {0x1F232, 0x1F236}, {0x1F238, 0x1F23A},
    {0x1F250, 0x1F251}, {0x1F300, 0x1F320}, {0x1F32D, 0x1F335}, {0x1F337, 0x1F37C},
    {0x1F37E, 0x1F393}, {0x1F3A0, 0x1F3CA}, {0x1F3CF, 0x1F3D3}, {0x1F3E0, 0x1F3F0},
    {0x1F3F4, 0x1F3F4}, {0x1F3F8, 0x1F43E}, {0x1F440, 0x1F440}, {0x1F442, 0x1F4FC},
    {0x1F4FF, 0x1F53D}, {0x1F54B, 0x1F54E}, {0x1F550, 0x1F567}, {0x1F57A, 0x1F57A},
    {0x1F595, 0x1F596}, {0x1F5A4, 0x1F5A4}, {0x1F5FB, 0x1F64F}, {0x1F680, 0x1F6C5},
    {0x1F6CC, 0x1F6CC}, {0x1F6D0, 0x1F6D2}, {0x1F6D5, 0x1F6D9}, {0x1F6DC, 0x1F6DF},
    {0x1F6EB, 0x1F6EC}, {0x1F6F4, 0x1F6FC}, {0x1F7E0, 0x1F7EB}, {0x1F7F0, 0x1F7F0},
    {0x1F90C, 0x1F93A}, {0x1F93C, 0x1F945}, {0x1F947, 0x1F9FF}, {0x1FA70, 0x1FA7C},
    {0x1FA80, 0x1FAC6}, {0x1FAC8, 0x1FAC8}, {0x1FACC, 0x1FADD}, {0x1FADF, 0x1FAEB},
    {0x1FAEF, 0x1FAFA},
}};
// clang-format on

bool HasEmojiPresentation(char32_t codepoint)
{
  if (codepoint < EMOJI_PRESENTATION.front().first)
    return false;

  const auto it = std::ranges::upper_bound(EMOJI_PRESENTATION, codepoint, {},
                                           &std::pair<char32_t, char32_t>::first);
  return it != EMOJI_PRESENTATION.begin() && codepoint <= std::prev(it)->second;
}

// Converts a gray or premultiplied BGRA glyph bitmap to straight RGBA. Without color, pixels are
// white with the coverage as alpha, so that the vertex color determines the color.
std::vector<uint8_t> ToRGBA(const FT_Bitmap& bitmap, bool color)
{
  std::vector<uint8_t> rgba(static_cast<size_t>(bitmap.width) * bitmap.rows * 4, 255);
  uint8_t* target = rgba.data();
  for (unsigned int y = 0; y < bitmap.rows; ++y)
  {
    const uint8_t* source = bitmap.buffer + y * bitmap.pitch;
    for (unsigned int x = 0; x < bitmap.width; ++x, target += 4)
    {
      if (bitmap.pixel_mode != FT_PIXEL_MODE_BGRA)
      {
        target[3] = source[x];
        continue;
      }

      const uint8_t* pixel = source + 4 * x;
      const uint8_t alpha = pixel[3];
      if (color && alpha)
      {
        target[0] = static_cast<uint8_t>(pixel[2] * 255 / alpha);
        target[1] = static_cast<uint8_t>(pixel[1] * 255 / alpha);
        target[2] = static_cast<uint8_t>(pixel[0] * 255 / alpha);
      }
      target[3] = alpha;
    }
  }
  return rgba;
}

// Grows white RGBA coverage by radius pixels on every side, to border glyphs without outlines
std::vector<uint8_t> GrowSilhouette(const std::vector<uint8_t>& rgba,
                                    int width,
                                    int height,
                                    int radius)
{
  const int grownWidth = width + 2 * radius;
  const int grownHeight = height + 2 * radius;
  std::vector<uint8_t> grown(static_cast<size_t>(grownWidth) * grownHeight * 4, 255);
  for (int y = 0; y < grownHeight; ++y)
  {
    for (int x = 0; x < grownWidth; ++x)
    {
      uint8_t alpha = 0;
      for (int dy = -radius; dy <= radius; ++dy)
      {
        for (int dx = -radius; dx <= radius; ++dx)
        {
          const int sourceX = x - radius + dx;
          const int sourceY = y - radius + dy;
          if (dx * dx + dy * dy > radius * radius || sourceX < 0 || sourceY < 0 ||
              sourceX >= width || sourceY >= height)
            continue;
          alpha = std::max(alpha, rgba[(static_cast<size_t>(sourceY) * width + sourceX) * 4 + 3]);
        }
      }
      grown[(static_cast<size_t>(y) * grownWidth + x) * 4 + 3] = alpha;
    }
  }
  return grown;
}

// \brief Check for conflicting alignments
void ValidateAlignments(uint32_t& aligns)
{
  // Validate the horizontal alignment (XBFONT_LEFT is implicit unless otherwise specified)
  {
    const uint32_t hAligns = XBFONT_RIGHT | XBFONT_CENTER_X | XBFONT_JUSTIFIED;
    const uint32_t commonFlags = hAligns & aligns;
    // Check if at least 2 bits are set, it means multiple aligns
    if ((commonFlags & (commonFlags - 1)) != 0)
    {
      CLog::LogF(LOGERROR, "Text with invalid multiple horizontal alignments");
      aligns &= ~commonFlags;
    }
  }

  // Validate truncate alignment
  {
    const uint32_t truncateAligns = XBFONT_TRUNCATED | XBFONT_TRUNCATED_LEFT;
    const uint32_t commonFlags = truncateAligns & aligns;
    // Check if at least 2 bits are set, it means multiple aligns
    if ((commonFlags & (commonFlags - 1)) != 0)
    {
      CLog::LogF(LOGERROR, "Text with invalid multiple truncate alignments");
      aligns &= ~commonFlags;
      aligns |= XBFONT_TRUNCATED;
    }
  }
}

} /* namespace */

class CFreeTypeLibrary
{
  struct FallbackFont
  {
    const char* filename;
    std::vector<uint8_t> data{};
    bool missing{false};
  };

public:
  CFreeTypeLibrary() = default;
  virtual ~CFreeTypeLibrary()
  {
    if (m_library)
      FT_Done_FreeType(m_library);
  }

  FT_Face GetFont(const std::string& filename,
                  float size,
                  float aspect,
                  std::vector<uint8_t>& memoryBuf)
  {
    if (!Init())
      return nullptr;

    FT_Face face;

    // ok, now load the font face
    CURL realFile(CSpecialProtocol::TranslatePath(filename));
    if (realFile.GetFileName().empty())
      return nullptr;

    memoryBuf.clear();
#ifndef TARGET_WINDOWS
    if (!realFile.GetProtocol().empty())
#endif // ! TARGET_WINDOWS
    {
      // load file into memory if it is not on local drive
      // in case of win32: always load file into memory as filename is in UTF-8,
      //                   but freetype expect filename in ANSI encoding
      XFILE::CFile f;
      if (f.LoadFile(realFile, memoryBuf) <= 0)
        return nullptr;

      if (FT_New_Memory_Face(m_library, reinterpret_cast<const FT_Byte*>(memoryBuf.data()),
                             memoryBuf.size(), 0, &face) != 0)
        return nullptr;
    }
#ifndef TARGET_WINDOWS
    else if (FT_New_Face(m_library, realFile.GetFileName().c_str(), 0, &face))
      return nullptr;
#endif // ! TARGET_WINDOWS

    return SetFontSize(face, size, aspect);
  };

  FT_Face GetEmojiFont(float size, float aspect)
  {
    return GetFallbackFont(m_emojiFontFile, size, aspect);
  }

  FT_Face GetSymbolsFont(float size, float aspect)
  {
    return GetFallbackFont(m_symbolsFontFile, size, aspect);
  }

  FT_Face GetTextFont(float size, float aspect)
  {
    return GetFallbackFont(m_textFontFile, size, aspect);
  }

  FT_Stroker GetStroker()
  {
    if (!m_library)
      return nullptr;

    FT_Stroker stroker;
    if (FT_Stroker_New(m_library, &stroker))
      return nullptr;

    return stroker;
  };

  static void ReleaseFont(FT_Face face)
  {
    assert(face);
    FT_Done_Face(face);
  };

  static void ReleaseStroker(FT_Stroker stroker)
  {
    assert(stroker);
    FT_Stroker_Done(stroker);
  }

private:
  FT_Face GetFallbackFont(FallbackFont& font, float size, float aspect)
  {
    if (!Init())
      return nullptr;

    // loaded once, shared by the fallback faces of all fonts
    if (font.data.empty())
    {
      if (font.missing)
        return nullptr;

      XFILE::CFile file;
      if (file.LoadFile(font.filename, font.data) <= 0)
      {
        CLog::LogF(LOGERROR, "Unable to load fallback font {}", font.filename);
        font.missing = true;
        return nullptr;
      }
    }

    FT_Face face;
    if (FT_New_Memory_Face(m_library, reinterpret_cast<const FT_Byte*>(font.data.data()),
                           font.data.size(), 0, &face) != 0)
      return nullptr;

    return SetFontSize(face, size, aspect);
  }

  bool Init()
  {
    // don't have it yet - create it
    if (!m_library)
      FT_Init_FreeType(&m_library);
    if (!m_library)
    {
      CLog::LogF(LOGERROR, "Unable to initialize freetype library");
      return false;
    }
    return true;
  }

  static FT_Face SetFontSize(FT_Face face, float size, float aspect)
  {
    unsigned int ydpi = 72; // 72 points to the inch is the freetype default
    unsigned int xdpi =
        static_cast<unsigned int>(MathUtils::round_int(static_cast<double>(ydpi * aspect)));

    // we set our screen res currently to 96dpi in both directions (windows default)
    // we cache our characters (for rendering speed) so it's probably
    // not a good idea to allow free scaling of fonts - rather, just
    // scaling to pixel ratio on screen perhaps?
    if (FT_Set_Char_Size(face, 0, static_cast<int>(size * 64 + 0.5f), xdpi, ydpi))
    {
      FT_Done_Face(face);
      return nullptr;
    }

    return face;
  }

  FT_Library m_library{nullptr};
  FallbackFont m_emojiFontFile{EMOJI_FONT};
  FallbackFont m_symbolsFontFile{SYMBOLS_FONT};
  FallbackFont m_textFontFile{TEXT_FONT};
};

XBMC_GLOBAL_REF(CFreeTypeLibrary, g_freeTypeLibrary); // our freetype library
#define g_freeTypeLibrary XBMC_GLOBAL_USE(CFreeTypeLibrary)

CGUIFontTTF::CGUIFontTTF(const std::string& fontIdent)
  : m_fontIdent(fontIdent),
    m_staticCache(*this),
    m_dynamicCache(*this),
    m_renderSystem(CServiceBroker::GetRenderSystem())
{
}

CGUIFontTTF::~CGUIFontTTF(void)
{
  Clear();
}

void CGUIFontTTF::AddReference()
{
  m_referenceCount++;
}

void CGUIFontTTF::RemoveReference()
{
  // delete this object when it's reference count hits zero
  m_referenceCount--;
  if (!m_referenceCount)
    g_fontManager.FreeFontFile(this);
}


void CGUIFontTTF::ClearCharacterCache()
{
  m_texture.reset();

  DeleteHardwareTexture();

  m_texture = nullptr;
  m_char.clear();
  m_char.reserve(CHAR_CHUNK);
  for (auto& table : m_charquick)
    table.reset();
  m_colorTexture = false;
  // set the posX and posY so that our texture will be created on first character write.
  m_posX = m_textureWidth;
  m_posY = -static_cast<int>(GetTextureLineHeight());
  m_textureHeight = 0;
  m_maxFontHeight = 0;
}

void CGUIFontTTF::Clear()
{
  m_texture.reset();
  m_texture = nullptr;
  for (auto& table : m_charquick)
    table.reset();
  m_colorTexture = false;
  m_posX = 0;
  m_posY = 0;
  m_nestedBeginCount = 0;

  if (m_hbBuffer)
    hb_buffer_destroy(m_hbBuffer);
  m_hbBuffer = nullptr;
  if (m_hbFont)
    hb_font_destroy(m_hbFont);
  m_hbFont = nullptr;
  if (m_face)
    g_freeTypeLibrary.ReleaseFont(m_face);
  m_face = nullptr;
  if (m_hbEmojiFont)
    hb_font_destroy(m_hbEmojiFont);
  m_hbEmojiFont = nullptr;
  if (m_emojiFace)
    g_freeTypeLibrary.ReleaseFont(m_emojiFace);
  m_emojiFace = nullptr;
  if (m_hbSymbolsFont)
    hb_font_destroy(m_hbSymbolsFont);
  m_hbSymbolsFont = nullptr;
  if (m_symbolsFace)
    g_freeTypeLibrary.ReleaseFont(m_symbolsFace);
  m_symbolsFace = nullptr;
  if (m_hbTextFont)
    hb_font_destroy(m_hbTextFont);
  m_hbTextFont = nullptr;
  if (m_textFace)
    g_freeTypeLibrary.ReleaseFont(m_textFace);
  m_textFace = nullptr;
  if (m_stroker)
    g_freeTypeLibrary.ReleaseStroker(m_stroker);
  m_stroker = nullptr;

  m_vertexTrans.clear();
  m_vertex.clear();

  m_fontFileInMemory.clear();
}

bool CGUIFontTTF::Load(
    const std::string& strFilename, float height, float aspect, float lineSpacing, bool border)
{
  // we now know that this object is unique - only the GUIFont objects are non-unique, so no need
  // for reference tracking these fonts
  m_face = g_freeTypeLibrary.GetFont(strFilename, height, aspect, m_fontFileInMemory);
  if (!m_face)
    return false;

  m_hbFont = hb_ft_font_create(m_face, 0);
  if (!m_hbFont)
    return false;

  m_emojiFace = g_freeTypeLibrary.GetEmojiFont(height, aspect);
  if (m_emojiFace)
    m_hbEmojiFont = hb_ft_font_create(m_emojiFace, 0);
  m_symbolsFace = g_freeTypeLibrary.GetSymbolsFont(height, aspect);
  if (m_symbolsFace)
    m_hbSymbolsFont = hb_ft_font_create(m_symbolsFace, 0);
  m_textFace = g_freeTypeLibrary.GetTextFont(height, aspect);
  if (m_textFace)
    m_hbTextFont = hb_ft_font_create(m_textFace, 0);
  /*
   the values used are described below

      XBMC coords                                     Freetype coords

                0  _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _  bbox.yMax, ascender
                        A                 \
                       A A                |
                      A   A               |
                      AAAAA  pppp   cellAscender
                      A   A  p   p        |
                      A   A  p   p        |
   m_cellBaseLine  _ _A_ _A_ pppp_ _ _ _ _/_ _ _ _ _  0, base line.
                             p            \
                             p      cellDescender
     m_cellHeight  _ _ _ _ _ p _ _ _ _ _ _/_ _ _ _ _  bbox.yMin, descender

   */
  int cellDescender = std::min<int>(m_face->bbox.yMin, m_face->descender);
  int cellAscender = std::max<int>(m_face->bbox.yMax, m_face->ascender);

  if (border)
  {
    /*
     add on the strength of any border - the non-bordered font needs
     aligning with the bordered font by utilising GetTextBaseLine()
     */
    FT_Pos strength = FT_MulFix(m_face->units_per_EM, m_face->size->metrics.y_scale) / 12;
    if (strength < 128)
      strength = 128;

    cellDescender -= strength;
    cellAscender += strength;

    m_stroker = g_freeTypeLibrary.GetStroker();
    if (m_stroker)
      FT_Stroker_Set(m_stroker, strength, FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
    m_borderRadius = static_cast<int>((strength + 32) / 64);
  }

  // scale to pixel sizing, rounding so that maximal extent is obtained
  float scaler = height / m_face->units_per_EM;
  cellDescender =
      MathUtils::round_int(cellDescender * static_cast<double>(scaler) - 0.5); // round down
  cellAscender = MathUtils::round_int(cellAscender * static_cast<double>(scaler) + 0.5); // round up

  m_cellBaseLine = cellAscender;
  m_cellHeight = cellAscender - cellDescender;

  m_height = height;

  m_texture.reset();
  m_texture = nullptr;

  m_textureHeight = 0;
  m_textureWidth = ((m_cellHeight * CHARS_PER_TEXTURE_LINE) & ~63) + 64;

  m_textureWidth = CTexture::PadPow2(m_textureWidth);

  if (m_textureWidth > m_renderSystem->GetMaxTextureSize())
    m_textureWidth = m_renderSystem->GetMaxTextureSize();
  m_textureScaleX = 1.0f / m_textureWidth;

  // set the posX and posY so that our texture will be created on first character write.
  m_posX = m_textureWidth;
  m_posY = -static_cast<int>(GetTextureLineHeight());

  return true;
}

void CGUIFontTTF::Begin()
{
  if (m_nestedBeginCount == 0 && m_texture && FirstBegin())
  {
    m_vertexTrans.clear();
    m_vertex.clear();
  }
  // Keep track of the nested begin/end calls.
  m_nestedBeginCount++;
}

void CGUIFontTTF::End()
{
  if (m_nestedBeginCount == 0)
    return;

  if (--m_nestedBeginCount > 0)
    return;

  LastEnd();
}

void CGUIFontTTF::DrawTextInternal(CGraphicContext& context,
                                   float x,
                                   float y,
                                   std::span<const KODI::UTILS::COLOR::Color> colors,
                                   std::span<const character_t> text,
                                   uint32_t alignment,
                                   float maxPixelWidth,
                                   bool hScrolling,
                                   bool vScrolling,
                                   float dx,
                                   float dy,
                                   bool shadow)
{
  if (text.empty())
  {
    return;
  }

  // shadows and borders are drawn in a single color
  const bool silhouette = shadow || m_stroker;

  Begin();
  uint32_t rawAlignment = alignment;
  bool dirtyCache(false);

  // round coordinates to the pixel grid. otherwise, we might sample at the wrong positions.
  if (!hScrolling)
    x = std::round(x);
  if (!vScrolling)
    y = std::round(y);

  // GL, GLES and DX can scissor and shader clip
  // FIXME: remove positional stuff once GLES/DX are brought up to date
  // dummy positions for the time being
  CGUIFontCacheDynamicPosition dynamicPos(0.0f, 0.0f, 0.0f);
  CVertexBuffer* vertexBuffer =
      &m_dynamicCache.Lookup(context, dynamicPos, colors, text, alignment, maxPixelWidth,
                             hScrolling, shadow, std::chrono::steady_clock::now(), dirtyCache);

  // reserves vertex vector capacity, only the ones that are going to be used
  if (m_vertexTrans.capacity() == 0)
    m_vertexTrans.reserve(MAX_TRANSLATED_VERTEX);

  if (dirtyCache)
  {

    // Try to validate any conflicting alignments
    //! @todo: This validate is the last resort and can result in a bad rendered text
    //! because the alignment it is used also by caller components for other operations
    //! this inform the problem on the log, potentially can be improved
    //! by add validating alignments from each parent caller component
    ValidateAlignments(alignment);

    std::unique_lock lock(context);
    const std::vector<Glyph> glyphs = GetHarfBuzzShapedGlyphs(text);
    lock.unlock();
    m_originX = 0;
    m_originY = 0;

    // cache the ellipses width
    if (!m_ellipseCached)
    {
      m_ellipseCached = true;
      Character* ellipse = GetCharacter(L'.', 0);
      if (ellipse)
        m_ellipsesWidth = ellipse->m_advance;
    }

    // Define the width of ellipses of three chars "..."
    const float ellipsesWidth = 3 * m_ellipsesWidth;

    // Check if we will really need to truncate or justify the text
    if (alignment & XBFONT_TRUNCATED)
    {
      if (maxPixelWidth <= 0.0f || GetTextWidthInternal(text, glyphs) <= maxPixelWidth)
        alignment &= ~XBFONT_TRUNCATED;
    }
    else if (alignment & XBFONT_TRUNCATED_LEFT)
    {
      if (maxPixelWidth <= 0.0f || GetTextWidthInternal(text, glyphs) <= maxPixelWidth)
        alignment &= ~XBFONT_TRUNCATED_LEFT;
    }
    else if (alignment & XBFONT_JUSTIFIED)
    {
      if (maxPixelWidth <= 0.0f)
        alignment &= ~XBFONT_JUSTIFIED;
    }

    // calculate sizing information
    float startX = 0;
    float startY = (alignment & XBFONT_CENTER_Y) ? -0.5f * m_cellHeight : 0; // vertical centering

    size_t startPosGlyph{0}; // Defines the index position where start rendering glyphs
    float textWidth{0}; // The text width, by taking in account truncate (and ellipses)

    if (alignment & XBFONT_TRUNCATED_LEFT)
    {
      // To truncate to the left, we skip all characters that exceed the maximum width,
      // so the rendering starts from the first character that falls within the maximum width,
      // taking into account also the ellipses
      textWidth = ellipsesWidth;

      // We need to iterate from the end to the beginning
      for (auto itRGlyph = glyphs.crbegin(); itRGlyph != glyphs.crend(); ++itRGlyph)
      {
        const character_t ch = text[itRGlyph->m_glyphInfo.cluster];
        Character* c =
            GetCharacter(ch, itRGlyph->m_glyphInfo.codepoint, itRGlyph->m_fontFace, silhouette);
        if (!c)
          continue;

        float nextWidth = textWidth;
        if ((ch & 0xffffffff) == static_cast<character_t>('\t'))
          nextWidth += GetTabSpaceLength();
        else
          nextWidth += c->m_advance;

        if (maxPixelWidth > 0 && nextWidth > maxPixelWidth)
        {
          // Start rendering from the glyph that does not exceed the maximum width
          startPosGlyph = std::distance(itRGlyph, glyphs.crend());
          break;
        }
        textWidth = nextWidth;
      }
    }
    else if (alignment & (XBFONT_RIGHT | XBFONT_CENTER_X))
    {
      // Calculates the text width based on the characters that can be contained within the maximum width
      if (alignment & XBFONT_TRUNCATED)
        textWidth = ellipsesWidth;

      for (const Glyph& glyph : glyphs)
      {
        const character_t ch = text[glyph.m_glyphInfo.cluster];
        Character* c = GetCharacter(ch, glyph.m_glyphInfo.codepoint, glyph.m_fontFace, silhouette);
        if (!c)
          continue;

        float nextWidth = textWidth;
        if ((ch & 0xffffffff) == static_cast<character_t>('\t'))
          nextWidth += GetTabSpaceLength();
        else
          nextWidth += c->m_advance;

        if (maxPixelWidth > 0 && nextWidth > maxPixelWidth)
          break;

        textWidth = nextWidth;
      }
    }

    if (alignment & XBFONT_RIGHT)
    {
      // Moves the x pos with the purpose of having the text effect aligned to the right
      startX += maxPixelWidth - textWidth;
    }
    else if (alignment & XBFONT_CENTER_X)
    {
      textWidth *= 0.5f;
      startX -= textWidth;
    }

    float spacePerSpaceCharacter = 0; // for justification effects
    if (alignment & XBFONT_JUSTIFIED)
    {
      // first compute the size of the text to render in both characters and pixels
      unsigned int numSpaces = 0;
      float linePixels = 0;
      for (const auto& glyph : glyphs)
      {
        Character* ch = GetCharacter(text[glyph.m_glyphInfo.cluster], glyph.m_glyphInfo.codepoint,
                                     glyph.m_fontFace, silhouette);
        if (ch)
        {
          if ((text[glyph.m_glyphInfo.cluster] & 0xffffffff) == L' ')
            numSpaces += 1;
          linePixels += ch->m_advance;
        }
      }
      if (numSpaces > 0)
        spacePerSpaceCharacter = (maxPixelWidth - linePixels) / numSpaces;
    }

    float cursorX = 0; // current position along the line
    float offsetX = 0;
    float offsetY = 0;

    // Ensure every glyph this line draws is cached before copying metrics, so a full-atlas clear
    // cannot invalidate coordinates already copied. This does not hold for a line whose drawn
    // glyphs do not fit into one atlas together.
    auto glyphBegin = glyphs.cbegin() + startPosGlyph;
    float tabWidth = 0.0f;
    bool hasTab = false;
    float neededX = (alignment & XBFONT_TRUNCATED_LEFT) ? ellipsesWidth : 0.0f;
    size_t neededGlyphs = 0;
    for (auto itGlyph = glyphBegin; itGlyph != glyphs.cend(); ++itGlyph)
    {
      ++neededGlyphs;
      const character_t character = text[itGlyph->m_glyphInfo.cluster];
      if ((character & 0xffffffff) == U'\t' && !hasTab)
      {
        hasTab = true;
        tabWidth = GetTabSpaceLength();
      }
      const Character* ch =
          GetCharacter(character, itGlyph->m_glyphInfo.codepoint, itGlyph->m_fontFace, silhouette);
      if (!ch)
        continue;

      if (maxPixelWidth > 0)
      {
        float nextX = neededX;
        if (alignment & XBFONT_TRUNCATED)
          nextX += ch->m_advance + ellipsesWidth;
        if (nextX > maxPixelWidth)
          break;
      }

      neededX += ch->m_advance;
      if ((alignment & XBFONT_JUSTIFIED) && (character & 0xffffffff) == L' ')
        neededX += spacePerSpaceCharacter;
    }
    if (alignment & (XBFONT_TRUNCATED | XBFONT_TRUNCATED_LEFT))
      GetCharacter(L'.', 0);

    std::vector<Character> characters;
    characters.reserve(neededGlyphs);

    if (alignment & XBFONT_TRUNCATED_LEFT)
      cursorX += ellipsesWidth;

    for (auto itGlyph = glyphBegin; itGlyph != glyphs.cend(); ++itGlyph)
    {
      const character_t character = text[itGlyph->m_glyphInfo.cluster];
      Character* ch =
          GetCharacter(character, itGlyph->m_glyphInfo.codepoint, itGlyph->m_fontFace, silhouette);
      if (!ch)
      {
        characters.emplace_back();
        continue;
      }
      characters.push_back(*ch);

      if (maxPixelWidth > 0)
      {
        float nextCursorX = cursorX;

        if (alignment & XBFONT_TRUNCATED)
          nextCursorX += ch->m_advance + ellipsesWidth;

        if (nextCursorX > maxPixelWidth)
          break;
      }

      cursorX += ch->m_advance;

      if ((alignment & XBFONT_JUSTIFIED) && (character & 0xffffffff) == L' ')
        cursorX += spacePerSpaceCharacter;
    }

    // Reserve vector space: 4 vertex for each glyph
    std::vector<SVertex> tempVertices;
    const size_t periods = (alignment & (XBFONT_TRUNCATED | XBFONT_TRUNCATED_LEFT)) ? 3 : 0;
    tempVertices.reserve(VERTEX_PER_GLYPH * (characters.size() + periods));
    cursorX = 0;

    for (size_t index = 0; index < characters.size(); ++index)
    {
      const auto itGlyph = glyphBegin + index;
      // If starting text on a new line, determine justification effects
      // Get the current letter in the CStdString
      KODI::UTILS::COLOR::Color color = (text[itGlyph->m_glyphInfo.cluster] >> 32) & 0xff;
      if (color >= colors.size())
        color = 0;
      color = colors[color];

      // grab the next character
      const Character* ch = &characters[index];

      if ((text[itGlyph->m_glyphInfo.cluster] & 0xffffffff) == static_cast<character_t>('\t'))
      {
        const float a = cursorX / tabWidth;
        cursorX += tabWidth - ((a - floorf(a)) * tabWidth);
        continue;
      }

      if (alignment & XBFONT_TRUNCATED)
      {
        // Check if we will be exceeded the max allowed width
        if (cursorX + ch->m_advance + ellipsesWidth > maxPixelWidth)
        {
          // Yup. Let's draw the ellipses, then bail
          // Perhaps we should really bail to the next line in this case??
          Character* period = GetCharacter(L'.', 0);
          if (!period)
            break;

          for (int i = 0; i < 3; i++)
          {
            RenderCharacter(context, startX + cursorX, startY, period, color, !hScrolling,
                            tempVertices);
            cursorX += period->m_advance;
          }
          break;
        }
      }
      else if (alignment & XBFONT_TRUNCATED_LEFT && itGlyph == glyphBegin)
      {
        // Add ellipsis only at the beginning of the text
        Character* period = GetCharacter(L'.', 0);
        if (!period)
          break;

        for (int i = 0; i < 3; i++)
        {
          RenderCharacter(context, startX + cursorX, startY, period, color, !hScrolling,
                          tempVertices);
          cursorX += period->m_advance;
        }
      }
      else if (maxPixelWidth > 0 && cursorX > maxPixelWidth)
        break; // exceeded max allowed width - stop rendering

      offsetX = static_cast<float>(
          MathUtils::round_int(static_cast<double>(itGlyph->m_glyphPosition.x_offset) / 64));
      offsetY = static_cast<float>(
          MathUtils::round_int(static_cast<double>(itGlyph->m_glyphPosition.y_offset) / 64));
      RenderCharacter(context, startX + cursorX + offsetX, startY - offsetY, ch, color, !hScrolling,
                      tempVertices);
      if (alignment & XBFONT_JUSTIFIED)
      {
        if ((text[itGlyph->m_glyphInfo.cluster] & 0xffffffff) == L' ')
          cursorX += ch->m_advance + spacePerSpaceCharacter;
        else
          cursorX += ch->m_advance;
      }
      else
        cursorX += ch->m_advance;
    }

    // Caching glyphs can flush the cache, so the entry from the first lookup may be gone
    vertexBuffer =
        &m_dynamicCache.Lookup(context, dynamicPos, colors, text, rawAlignment, maxPixelWidth,
                               hScrolling, shadow, std::chrono::steady_clock::now(), dirtyCache);
    CVertexBuffer newVertexBuffer = CreateVertexBuffer(tempVertices);
    *vertexBuffer = newVertexBuffer;
  }

  m_vertexTrans.emplace_back(x, y, 0.0f, vertexBuffer, context.GetClipRegion(), dx, dy);

  End();
}

float CGUIFontTTF::GetTextWidthInternal(std::span<const character_t> text)
{
  const std::vector<Glyph> glyphs = GetHarfBuzzShapedGlyphs(text);
  return GetTextWidthInternal(text, glyphs);
}

// this routine assumes a single line (i.e. it was called from GUITextLayout)
float CGUIFontTTF::GetTextWidthInternal(std::span<const character_t> text,
                                        const std::vector<Glyph>& glyphs)
{
  float width = 0;
  for (auto it = glyphs.begin(); it != glyphs.end(); it++)
  {
    const character_t ch = text[(*it).m_glyphInfo.cluster];
    Character* c = GetCharacter(ch, (*it).m_glyphInfo.codepoint, (*it).m_fontFace);
    if (c)
    {
      // If last character in line, we want to add render width
      // and not advance distance - this makes sure that italic text isn't
      // choped on the end (as render width is larger than advance then).
      if (std::next(it) == glyphs.end())
        width += std::max(c->m_right - c->m_left + c->m_offsetX, c->m_advance);
      else if ((ch & 0xffffffff) == static_cast<character_t>('\t'))
        width += GetTabSpaceLength();
      else
        width += c->m_advance;
    }
  }

  return width;
}

size_t CGUIFontTTF::GetFittingLengthInternal(std::span<const character_t> text,
                                             float maxPixelWidth,
                                             std::span<float> prefixWidths)
{
  const std::vector<Glyph> glyphs = GetHarfBuzzShapedGlyphs(text);
  std::ranges::fill(prefixWidths, -1.0f);
  size_t length = 0;
  bool overflow = false;
  bool hasScript = false;
  float width = 0;
  for (auto it = glyphs.begin(); it != glyphs.end(); ++it)
  {
    const character_t ch = text[it->m_glyphInfo.cluster];
    const Character* c = GetCharacter(ch, it->m_glyphInfo.codepoint, it->m_fontFace);
    float advance = 0;
    float renderWidth = 0;
    if (c)
    {
      // GetTabSpaceLength() can insert a glyph and invalidate c.
      renderWidth = std::max(c->m_right - c->m_left + c->m_offsetX, c->m_advance);
      advance =
          (ch & 0xffffffff) == static_cast<character_t>('\t') ? GetTabSpaceLength() : c->m_advance;
    }

    // Like GetTextWidthInternal(), the last glyph of the prefix counts with its render width
    const auto next = std::next(it);
    const size_t clusterEnd = next == glyphs.end() ? text.size() : next->m_glyphInfo.cluster;
    if (clusterEnd != it->m_glyphInfo.cluster)
    {
      const float prefixWidth = width + renderWidth;
      if (clusterEnd > 0 && clusterEnd <= prefixWidths.size())
      {
        // Leading punctuation and emoji can inherit their script from a later character.
        if (!hasScript)
        {
          const hb_script_t script =
              hb_unicode_script(hb_unicode_funcs_get_default(), ch & 0xffffffff);
          hasScript = script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED;
        }

        // Recheck multi-code-point clusters and boundaries that can change shaping.
        if (next == glyphs.end() ||
            (hasScript && clusterEnd == it->m_glyphInfo.cluster + 1 &&
             !(hb_glyph_info_get_glyph_flags(&next->m_glyphInfo) & HB_GLYPH_FLAG_UNSAFE_TO_BREAK) &&
             !KODI::UTILS::ContinuesEmoji(text[clusterEnd] & 0xffffffff)))
          prefixWidths[clusterEnd - 1] = prefixWidth;
      }

      if (prefixWidth > maxPixelWidth)
      {
        if (clusterEnd >= prefixWidths.size())
          break;
        overflow = true;
      }
      if (!overflow)
        length = clusterEnd;
    }
    width += advance;
  }

  return length;
}

float CGUIFontTTF::GetCharWidthInternal(character_t ch)
{
  Character* c = GetCharacter(ch, 0);
  if (c)
  {
    if ((ch & 0xffffffff) == static_cast<character_t>('\t'))
      return GetTabSpaceLength();
    else
      return c->m_advance;
  }

  return 0;
}

float CGUIFontTTF::GetTextHeight(float lineSpacing, int numLines) const
{
  return static_cast<float>(numLines - 1) * GetLineHeight(lineSpacing) + m_cellHeight;
}

float CGUIFontTTF::GetLineHeight(float lineSpacing) const
{
  if (!m_face)
    return 0.0f;

  return lineSpacing * m_face->size->metrics.height / 64.0f;
}

unsigned int CGUIFontTTF::GetTextureLineHeight() const
{
  return m_cellHeight + SPACING_BETWEEN_CHARACTERS_IN_TEXTURE;
}

unsigned int CGUIFontTTF::GetMaxFontHeight() const
{
  return m_maxFontHeight + SPACING_BETWEEN_CHARACTERS_IN_TEXTURE;
}

std::vector<CGUIFontTTF::Glyph> CGUIFontTTF::GetHarfBuzzShapedGlyphs(
    std::span<const character_t> text)
{
  std::vector<Glyph> glyphs;
  if (text.empty())
  {
    return glyphs;
  }

  glyphs.reserve(text.size());
  auto& scripts = m_scripts;
  scripts.clear();
  m_runs.clear();
  hb_unicode_funcs_t* ufuncs = hb_unicode_funcs_get_default();
  hb_script_t lastScript{HB_SCRIPT_INVALID};
  int lastScriptIndex = -1;
  int lastSetIndex = -1;

  scripts.reserve(text.size());
  for (const auto& character : text)
  {
    scripts.emplace_back(
        hb_unicode_script(ufuncs, static_cast<hb_codepoint_t>(0xffffffff & character)));
  }

  // HB_SCRIPT_COMMON or HB_SCRIPT_INHERITED should be replaced with previous script
  for (size_t i = 0; i < scripts.size(); ++i)
  {
    if (scripts[i] == HB_SCRIPT_COMMON || scripts[i] == HB_SCRIPT_INHERITED)
    {
      if (lastScriptIndex != -1)
      {
        scripts[i] = lastScript;
        lastSetIndex = i;
      }
    }
    else
    {
      for (size_t j = lastSetIndex + 1; j < i; ++j)
        scripts[j] = scripts[i];
      lastScript = scripts[i];
      lastScriptIndex = i;
      lastSetIndex = i;
    }
  }

  // Characters the font has no glyph for, or that are presented as emoji, are taken from the emoji
  // font. Sequences like flags or ZWJ sequences must stay in one run to be shaped together.
  auto& fontFaces = m_fontFaces;
  fontFaces.assign(text.size(), FontFace::Primary);
  for (size_t i = 0; i < text.size(); ++i)
  {
    const char32_t codepoint = static_cast<char32_t>(text[i] & 0xffffffff);
    if (i > 0 && (KODI::UTILS::ContinuesEmoji(codepoint) ||
                  (fontFaces[i - 1] == FontFace::Emoji && (text[i - 1] & 0xffffffff) == 0x200D)))
    {
      fontFaces[i] = fontFaces[i - 1];
      continue;
    }
    const char32_t next = i + 1 < text.size() ? static_cast<char32_t>(text[i + 1] & 0xffffffff) : 0;
    const bool emojiPresentation = next == 0xFE0F || next == 0x20E3 ||
                                   KODI::UTILS::IsEmojiModifier(next) ||
                                   (next != 0xFE0E && HasEmojiPresentation(codepoint));
    const bool missingGlyph = !FT_Get_Char_Index(m_face, codepoint);
    if (m_hbEmojiFont && (emojiPresentation || missingGlyph) &&
        FT_Get_Char_Index(m_emojiFace, codepoint))
      fontFaces[i] = FontFace::Emoji;
    else if (m_hbSymbolsFont && missingGlyph && FT_Get_Char_Index(m_symbolsFace, codepoint))
      fontFaces[i] = FontFace::Symbols;
    else if (m_hbTextFont && missingGlyph && FT_Get_Char_Index(m_textFace, codepoint))
      fontFaces[i] = FontFace::Text;
  }

  lastScript = scripts[0];
  FontFace lastFontFace = fontFaces[0];
  int lastRunStart = 0;

  for (unsigned int i = 0; i <= static_cast<unsigned int>(scripts.size()); ++i)
  {
    if (i == scripts.size() || scripts[i] != lastScript || fontFaces[i] != lastFontFace)
    {
      RunInfo run{};
      run.m_startOffset = lastRunStart;
      run.m_endOffset = i;
      run.m_script = lastScript;
      run.m_fontFace = lastFontFace;
      m_runs.emplace_back(run);

      if (i < scripts.size())
      {
        lastScript = scripts[i];
        lastFontFace = fontFaces[i];
        lastRunStart = i;
      }
      else
      {
        break;
      }
    }
  }

  if (!m_hbBuffer)
    m_hbBuffer = hb_buffer_create();

  for (const auto& run : m_runs)
  {
    hb_buffer_clear_contents(m_hbBuffer);
    hb_buffer_set_direction(m_hbBuffer, HB_DIRECTION_LTR);
    hb_buffer_set_script(m_hbBuffer, run.m_script);

    for (unsigned int j = run.m_startOffset; j < run.m_endOffset; j++)
    {
      hb_buffer_add(m_hbBuffer, static_cast<hb_codepoint_t>(0xffffffff & text[j]), j);
    }

    hb_buffer_set_content_type(m_hbBuffer, HB_BUFFER_CONTENT_TYPE_UNICODE);
    hb_font_t* font = m_hbFont;
    if (run.m_fontFace == FontFace::Emoji)
      font = m_hbEmojiFont;
    else if (run.m_fontFace == FontFace::Symbols)
      font = m_hbSymbolsFont;
    else if (run.m_fontFace == FontFace::Text)
      font = m_hbTextFont;
    hb_shape(font, m_hbBuffer, nullptr, 0);
    unsigned int glyphCount;
    const auto* glyphInfos = hb_buffer_get_glyph_infos(m_hbBuffer, &glyphCount);
    const auto* glyphPositions = hb_buffer_get_glyph_positions(m_hbBuffer, &glyphCount);

    for (size_t k = 0; k < glyphCount; k++)
    {
      glyphs.emplace_back(glyphInfos[k], glyphPositions[k], run.m_fontFace);
    }
  }

  return glyphs;
}

FT_Face CGUIFontTTF::GetFace(FontFace fontFace) const
{
  if (fontFace == FontFace::Emoji)
    return m_emojiFace;
  if (fontFace == FontFace::Symbols)
    return m_symbolsFace;
  if (fontFace == FontFace::Text)
    return m_textFace;
  return m_face;
}

character_t CGUIFontTTF::GlyphAndStyle(FT_UInt glyphIndex,
                                       uint32_t style,
                                       FontFace fontFace,
                                       bool silhouette)
{
  return (static_cast<character_t>(fontFace) << 24) |
         (fontFace == FontFace::Emoji && !silhouette ? COLOR_GLYPH : 0) | (style << 16) |
         glyphIndex;
}

CGUIFontTTF::Character* CGUIFontTTF::GetCharacter(character_t chr,
                                                  FT_UInt glyphIndex,
                                                  FontFace fontFace /* = FontFace::Primary */,
                                                  bool silhouette /* = false */)
{
  const char32_t letter = static_cast<char32_t>(chr & 0xffffffff);

  // ignore linebreaks
  if (letter == U'\r')
    return nullptr;

  // emoji are not styled
  const uint32_t style =
      fontFace == FontFace::Emoji ? 0 : static_cast<uint32_t>((chr >> 40) & 0x7); // style = 0 - 6

  if (!glyphIndex)
    glyphIndex = FT_Get_Char_Index(GetFace(fontFace), letter);

  // quick access to the most frequently used glyphs
  if (fontFace == FontFace::Primary && glyphIndex < MAX_GLYPH_IDX && style < m_charquick.size())
  {
    const auto& table = m_charquick[style];
    if (table && table[glyphIndex])
      return table[glyphIndex];
  }

  // letters are stored based on style and glyph
  character_t ch = GlyphAndStyle(glyphIndex, style, fontFace, silhouette);

  // perform binary search on sorted array by m_glyphAndStyle and
  // if not found obtains position to insert the new m_char to keep sorted
  int low = 0;
  int high = m_char.size() - 1;
  while (low <= high)
  {
    int mid = (low + high) >> 1;
    if (ch > m_char[mid].m_glyphAndStyle)
      low = mid + 1;
    else if (ch < m_char[mid].m_glyphAndStyle)
      high = mid - 1;
    else
      return &m_char[mid];
  }
  // if we get to here, then low is where we should insert the new character

  int startIndex = low;

  // increase the size of the buffer if we need it
  if (m_char.size() == m_char.capacity())
  {
    m_char.reserve(m_char.capacity() + CHAR_CHUNK);
    startIndex = 0;
  }

  // render the character to our texture
  // must End() as we can't render text to our texture during a Begin(), End() block
  unsigned int nestedBeginCount = m_nestedBeginCount;
  m_nestedBeginCount = 1;
  if (nestedBeginCount)
    End();

  m_char.emplace(m_char.begin() + low);
  if (!CacheCharacter(glyphIndex, style, fontFace, silhouette, m_char.data() + low))
  { // unable to cache character - try clearing them all out and starting over
    CLog::LogF(LOGDEBUG, "Unable to cache character. Clearing character cache of {} characters",
               m_char.size());
    ClearCharacterCache();
    low = 0;
    startIndex = 0;
    m_char.emplace(m_char.begin());
    if (!CacheCharacter(glyphIndex, style, fontFace, silhouette, m_char.data()))
    {
      CLog::LogF(LOGERROR, "Unable to cache character (out of memory?)");
      if (nestedBeginCount)
        Begin();
      m_nestedBeginCount = nestedBeginCount;
      return nullptr;
    }
  }

  if (nestedBeginCount)
    Begin();
  m_nestedBeginCount = nestedBeginCount;

  // update the lookup table with only the m_char addresses that have changed
  for (size_t i = startIndex; i < m_char.size(); ++i)
  {
    if (!(m_char[i].m_glyphAndStyle & FONT_FACE_MASK) && m_char[i].m_glyphIndex < MAX_GLYPH_IDX)
    {
      const size_t charStyle = (m_char[i].m_glyphAndStyle & 0xffff0000) >> 16;
      if (charStyle < m_charquick.size())
      {
        auto& table = m_charquick[charStyle];
        if (!table)
          table = std::make_unique<Character*[]>(MAX_GLYPH_IDX);
        table[m_char[i].m_glyphIndex] = m_char.data() + i;
      }
    }
  }

  return m_char.data() + low;
}

bool CGUIFontTTF::CacheCharacter(
    FT_UInt glyphIndex, uint32_t style, FontFace fontFace, bool silhouette, Character* ch)
{
  FT_Face face = GetFace(fontFace);
  const bool emoji = fontFace == FontFace::Emoji;
  FT_Glyph glyph = nullptr;
  if (FT_Load_Glyph(face, glyphIndex, emoji ? FT_LOAD_COLOR : FT_LOAD_TARGET_LIGHT))
  {
    CLog::LogF(LOGDEBUG, "Failed to load glyph {:x}", glyphIndex);
    return false;
  }

  if (emoji)
  {
    // the layers of color glyphs are only composed when rendering the glyph slot
    if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL))
    {
      CLog::LogF(LOGDEBUG, "Failed to render emoji glyph {:x}", glyphIndex);
      return false;
    }
  }
  else
  {
    // make bold if applicable
    if (style & FONT_STYLE_BOLD)
      SetGlyphStrength(face->glyph, GLYPH_STRENGTH_BOLD);
    // and italics if applicable
    if (style & FONT_STYLE_ITALICS)
      ObliqueGlyph(face->glyph);
    // and light if applicable
    if (style & FONT_STYLE_LIGHT)
      SetGlyphStrength(face->glyph, GLYPH_STRENGTH_LIGHT);
  }
  // grab the glyph
  if (FT_Get_Glyph(face->glyph, &glyph))
  {
    CLog::LogF(LOGDEBUG, "Failed to get glyph {:x}", glyphIndex);
    return false;
  }
  if (m_stroker && !emoji)
    FT_Glyph_StrokeBorder(&glyph, m_stroker, 0, 1);
  // render the glyph
  if (FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, nullptr, 1))
  {
    CLog::LogF(LOGDEBUG, "Failed to render glyph {:x} to a bitmap", glyphIndex);
    return false;
  }

  FT_BitmapGlyph bitGlyph = (FT_BitmapGlyph)glyph;
  FT_Bitmap bitmap = bitGlyph->bitmap;
  bool isEmptyGlyph = (bitmap.width == 0 || bitmap.rows == 0);

  std::vector<uint8_t> pixels = ToRGBA(bitmap, emoji && !silhouette);
  if (emoji && m_stroker && !isEmptyGlyph)
  {
    pixels = GrowSilhouette(pixels, static_cast<int>(bitmap.width), static_cast<int>(bitmap.rows),
                            m_borderRadius);
    bitmap.width += 2 * m_borderRadius;
    bitmap.rows += 2 * m_borderRadius;
    bitGlyph->left -= m_borderRadius;
    bitGlyph->top += m_borderRadius;
  }

  if (emoji && !silhouette && !isEmptyGlyph && !m_colorTexture)
  {
    m_colorTexture = true;
    if (m_texture)
    {
      unsigned int height = m_textureHeight;
      std::unique_ptr<CTexture> newTexture = ReallocTexture(height);
      if (!newTexture)
      {
        m_colorTexture = false;
        FT_Done_Glyph(glyph);
        CLog::LogF(LOGDEBUG, "Failed to allocate a color texture of height {}", height);
        return false;
      }
      m_texture = std::move(newTexture);
    }
  }

  if (!isEmptyGlyph)
  {
    if (bitGlyph->left < 0)
      m_posX += -bitGlyph->left;

    // check we have enough room for the character.
    // cast-fest is here to avoid warnings due to freeetype version differences (signedness of width).
    if (static_cast<int>(m_posX + bitGlyph->left + bitmap.width +
                         SPACING_BETWEEN_CHARACTERS_IN_TEXTURE) > static_cast<int>(m_textureWidth))
    { // no space - gotta drop to the next line (which means creating a new texture and copying it across)
      m_posX = 1;
      m_posY += GetTextureLineHeight();
      if (bitGlyph->left < 0)
        m_posX += -bitGlyph->left;

      if (m_posY + GetTextureLineHeight() >= m_textureHeight)
      {
        // create the new larger texture
        unsigned int newHeight = m_posY + GetTextureLineHeight();
        // check for max height
        if (newHeight > m_renderSystem->GetMaxTextureSize())
        {
          CLog::LogF(LOGDEBUG, "New cache texture is too large ({} > {} pixels long)", newHeight,
                     m_renderSystem->GetMaxTextureSize());
          FT_Done_Glyph(glyph);
          return false;
        }

        std::unique_ptr<CTexture> newTexture = ReallocTexture(newHeight);
        if (!newTexture)
        {
          FT_Done_Glyph(glyph);
          CLog::LogF(LOGDEBUG, "Failed to allocate new texture of height {}", newHeight);
          return false;
        }
        m_texture = std::move(newTexture);
      }
      m_posY = GetMaxFontHeight();
    }

    if (!m_texture)
    {
      FT_Done_Glyph(glyph);
      CLog::LogF(LOGDEBUG, "no texture to cache character to");
      return false;
    }
  }

  // set the character in our table
  ch->m_glyphAndStyle = GlyphAndStyle(glyphIndex, style, fontFace, silhouette);
  ch->m_glyphIndex = glyphIndex;
  ch->m_offsetX = static_cast<short>(bitGlyph->left);
  ch->m_offsetY = static_cast<short>(m_cellBaseLine - bitGlyph->top);
  ch->m_left = isEmptyGlyph ? 0.0f : (static_cast<float>(m_posX));
  ch->m_top = isEmptyGlyph ? 0.0f : (static_cast<float>(m_posY));
  ch->m_right = ch->m_left + bitmap.width;
  ch->m_bottom = ch->m_top + bitmap.rows;
  ch->m_advance =
      static_cast<float>(MathUtils::round_int(static_cast<double>(face->glyph->advance.x) / 64));

  // we need only render if we actually have some pixels
  if (!isEmptyGlyph)
  {
    // ensure our rect will stay inside the texture (it *should* but we need to be certain)
    unsigned int x1 = std::max(m_posX, 0);
    unsigned int y1 = std::max(m_posY, 0);
    unsigned int x2 = std::min(x1 + bitmap.width, m_textureWidth);
    unsigned int y2 = std::min(y1 + bitmap.rows, m_textureHeight);
    m_maxFontHeight = std::max(m_maxFontHeight, y2);
    CopyCharToTexture(pixels.data(), bitmap.width * 4, x1, y1, x2, y2);

    m_posX += SPACING_BETWEEN_CHARACTERS_IN_TEXTURE +
              static_cast<unsigned short>(ch->m_right - ch->m_left);
  }

  // free the glyph
  FT_Done_Glyph(glyph);

  return true;
}

void CGUIFontTTF::ClearTexturePixels(uint8_t* pixels, size_t size)
{
  for (size_t i = 0; i + 3 < size; i += 4)
  {
    pixels[i] = pixels[i + 1] = pixels[i + 2] = 255;
    pixels[i + 3] = 0;
  }
}

void CGUIFontTTF::FillNewTexture(CTexture& newTexture) const
{
  if (m_colorTexture)
    ClearTexturePixels(newTexture.GetPixels(), newTexture.GetRows() * newTexture.GetPitch());
  else
    memset(newTexture.GetPixels(), 0, newTexture.GetRows() * newTexture.GetPitch());

  if (!m_texture)
    return;

  const bool expand = m_colorTexture && m_texture->GetPitch() < m_texture->GetWidth() * 4;
  const unsigned int width = std::min(m_texture->GetWidth(), newTexture.GetWidth());
  const unsigned int rows = std::min(m_texture->GetRows(), newTexture.GetRows());
  for (unsigned int y = 0; y < rows; y++)
  {
    const uint8_t* src = m_texture->GetPixels() + y * m_texture->GetPitch();
    uint8_t* dst = newTexture.GetPixels() + y * newTexture.GetPitch();
    if (!expand)
    {
      memcpy(dst, src, std::min(m_texture->GetPitch(), newTexture.GetPitch()));
      continue;
    }
    for (unsigned int x = 0; x < width; x++)
      dst[4 * x + 3] = src[x];
  }
}

void CGUIFontTTF::WriteCharPixels(const uint8_t* pixels,
                                  unsigned int pitch,
                                  unsigned int x1,
                                  unsigned int y1,
                                  unsigned int x2,
                                  unsigned int y2)
{
  const unsigned int bpp = m_colorTexture ? 4 : 1;
  uint8_t* target = m_texture->GetPixels() + y1 * m_texture->GetPitch() + x1 * bpp;
  for (unsigned int y = y1; y < y2; y++)
  {
    if (m_colorTexture)
    {
      memcpy(target, pixels, (x2 - x1) * 4);
    }
    else
    {
      for (unsigned int x = 0; x < x2 - x1; x++)
        target[x] = pixels[4 * x + 3];
    }
    pixels += pitch;
    target += m_texture->GetPitch();
  }
}

void CGUIFontTTF::RenderCharacter(CGraphicContext& context,
                                  float posX,
                                  float posY,
                                  const Character* ch,
                                  KODI::UTILS::COLOR::Color color,
                                  bool roundX,
                                  std::vector<SVertex>& vertices)
{
  // actual image width isn't same as the character width as that is
  // just baseline width and height should include the descent
  const float width = ch->m_right - ch->m_left;
  const float height = ch->m_bottom - ch->m_top;

  // return early if nothing to render
  if (width == 0 || height == 0)
    return;

  // posX and posY are relative to our origin, and the textcell is offset
  // from our (posX, posY).  Plus, these are unscaled quantities compared to the underlying GUI resolution
  CRect vertex((posX + ch->m_offsetX), (posY + ch->m_offsetY), (posX + ch->m_offsetX + width),
               (posY + ch->m_offsetY + height));

  CRect texture(ch->m_left, ch->m_top, ch->m_right, ch->m_bottom);

  // when scaling by shader, we have to grow the vertex and texture coords
  // by .5 or we would omit pixels when animating.
#if defined(HAS_GLES)
  const auto tl = static_cast<uint16_t>(texture.x1);
  const auto tr = static_cast<uint16_t>(texture.x2 + 1);
  const auto tt = static_cast<uint16_t>(texture.y1);
  const auto tb = static_cast<uint16_t>(texture.y2 + 1);
#else
  const float tl = (texture.x1 - .5f) * m_textureScaleX;
  const float tr = (texture.x2 + .5f) * m_textureScaleX;
  const float tt = (texture.y1 - .5f) * m_textureScaleY;
  const float tb = (texture.y2 + .5f) * m_textureScaleY;
#endif

  vertices.resize(vertices.size() + VERTEX_PER_GLYPH);
  SVertex* v = &vertices[vertices.size() - VERTEX_PER_GLYPH];
  // keep the own colors of color glyphs, only apply the alpha
  if (ch->m_glyphAndStyle & COLOR_GLYPH)
    color |= 0x00ffffff;
  m_color = color;

#if !defined(HAS_DX)
  uint8_t r = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::R, color);
  uint8_t g = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::G, color);
  uint8_t b = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::B, color);
  uint8_t a = KODI::UTILS::GL::GetChannelFromARGB(KODI::UTILS::GL::ColorChannel::A, color);
#endif

  for (int i = 0; i < VERTEX_PER_GLYPH; i++)
  {
#ifdef HAS_DX
    CD3DHelper::XMStoreColor(&v[i].col, color);
#else
    v[i].r = r;
    v[i].g = g;
    v[i].b = b;
    v[i].a = a;
#endif
  }

  // nudge position to align with raster grid. messes up kerning, but also avoids
  // linear filtering (when not scaled/rotated).
  float xOffset = 0.0f;
  if (roundX)
    xOffset = (vertex.x1 - std::floor(vertex.x1));
  float yOffset = (vertex.y1 - std::floor(vertex.y1));

#if defined(HAS_DX)
  // D3D: triangle lists

  v[0].u = tl;
  v[0].v = tt;
  v[0].x = vertex.x1 - xOffset - 0.5f;
  v[0].y = vertex.y1 - yOffset - 0.5f;
  v[0].z = 0;

  v[1].u = tr;
  v[1].v = tt;
  v[1].x = vertex.x2 - xOffset + 0.5f;
  v[1].y = vertex.y1 - yOffset - 0.5f;
  v[1].z = 0;

  v[2].u = tr;
  v[2].v = tb;
  v[2].x = vertex.x2 - xOffset + 0.5f;
  v[2].y = vertex.y2 - yOffset + 0.5f;
  v[2].z = 0;

  v[3].u = tl;
  v[3].v = tb;
  v[3].x = vertex.x1 - xOffset - 0.5f;
  v[3].y = vertex.y2 - yOffset + 0.5f;
  v[3].z = 0;
#else
  // GL / GLES uses triangle strips, not quads, so have to rearrange the vertex order
  // GL uses vertex shaders to manipulate text rotation/translation/scaling/clipping.

  v[0].u = tl;
  v[0].v = tt;
  v[0].x = vertex.x1 - xOffset - 0.5f;
  v[0].y = vertex.y1 - yOffset - 0.5f;

  v[1].u = tl;
  v[1].v = tb;
  v[1].x = vertex.x1 - xOffset - 0.5f;
  v[1].y = vertex.y2 - yOffset + 0.5f;

  v[2].u = tr;
  v[2].v = tt;
  v[2].x = vertex.x2 - xOffset + 0.5f;
  v[2].y = vertex.y1 - yOffset - 0.5f;

  v[3].u = tr;
  v[3].v = tb;
  v[3].x = vertex.x2 - xOffset + 0.5f;
  v[3].y = vertex.y2 - yOffset + 0.5f;
#endif
}

// Oblique code - original taken from freetype2 (ftsynth.c)
void CGUIFontTTF::ObliqueGlyph(FT_GlyphSlot slot)
{
  /* only oblique outline glyphs */
  if (slot->format != FT_GLYPH_FORMAT_OUTLINE)
    return;

  /* we don't touch the advance width */

  /* For italic, simply apply a shear transform, with an angle */
  /* of about 12 degrees.                                      */

  FT_Matrix transform;
  transform.xx = 0x10000L;
  transform.yx = 0x00000L;

  transform.xy = 0x06000L;
  transform.yy = 0x10000L;

  FT_Outline_Transform(&slot->outline, &transform);
}

// Embolden code - original taken from freetype2 (ftsynth.c)
void CGUIFontTTF::SetGlyphStrength(FT_GlyphSlot slot, int glyphStrength)
{
  if (slot->format != FT_GLYPH_FORMAT_OUTLINE)
    return;

  /* some reasonable strength */
  FT_Pos strength = FT_MulFix(m_face->units_per_EM, m_face->size->metrics.y_scale) / glyphStrength;

  FT_BBox bbox_before, bbox_after;
  FT_Outline_Get_CBox(&slot->outline, &bbox_before);
  FT_Outline_Embolden(&slot->outline, strength); // ignore error
  FT_Outline_Get_CBox(&slot->outline, &bbox_after);

  FT_Pos dx = bbox_after.xMax - bbox_before.xMax;
  FT_Pos dy = bbox_after.yMax - bbox_before.yMax;

  if (slot->advance.x)
    slot->advance.x += dx;

  if (slot->advance.y)
    slot->advance.y += dy;

  slot->metrics.width += dx;
  slot->metrics.height += dy;
  slot->metrics.horiBearingY += dy;
  slot->metrics.horiAdvance += dx;
  slot->metrics.vertBearingX -= dx / 2;
  slot->metrics.vertBearingY += dy;
  slot->metrics.vertAdvance += dy;
}

float CGUIFontTTF::GetTabSpaceLength()
{
  const Character* c = GetCharacter(static_cast<character_t>('X'), 0);
  return c ? c->m_advance * TAB_SPACE_LENGTH : 28.0f * TAB_SPACE_LENGTH;
}
