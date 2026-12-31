/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUIFont.h"
#include "utils/ColorUtils.h"
#include "utils/Geometry.h"

#include <array>
#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <harfbuzz/hb.h>

#ifdef HAS_DX
#include <DirectXMath.h>
#include <DirectXPackedVector.h>

using namespace DirectX;
using namespace DirectX::PackedVector;
#endif

class CGraphicContext;
class CTexture;
class CRenderSystemBase;

struct FT_FaceRec_;
struct FT_LibraryRec_;
struct FT_GlyphSlotRec_;
struct FT_BitmapGlyphRec_;
struct FT_StrokerRec_;

typedef struct FT_FaceRec_* FT_Face;
typedef struct FT_LibraryRec_* FT_Library;
typedef struct FT_GlyphSlotRec_* FT_GlyphSlot;
typedef struct FT_BitmapGlyphRec_* FT_BitmapGlyph;
typedef struct FT_StrokerRec_* FT_Stroker;

typedef uint64_t character_t;
typedef std::vector<character_t> vecText;

/*!
 \ingroup textures
 \brief
 */

#ifdef HAS_DX
struct SVertex
{
  float x, y, z;
  XMFLOAT4 col;
  float u, v;
  float u2, v2;
};
#elif defined(HAS_GLES)
struct SVertex
{
  float x, y;
  unsigned char r, g, b, a;
  // Texture coordinates in texels, offset by half a texel so that the edges are whole numbers
  uint16_t u, v;
};
#else
struct SVertex
{
  float x, y, z;
  unsigned char r, g, b, a;
  float u, v;
};
#endif

#include "GUIFontCache.h"


class CGUIFontTTF
{
  // use lookup table for the first 4096 glyphs (almost any letter or symbol) to
  // speed up GUI rendering and decrease CPU usage and less memory reallocations
  static constexpr int MAX_GLYPH_IDX = 4096;

  friend class CGUIFont;

public:
  virtual ~CGUIFontTTF();

  static CGUIFontTTF* CreateGUIFontTTF(const std::string& fontIdent);

  void Clear();

  bool Load(const std::string& strFilename,
            float height = 20.0f,
            float aspect = 1.0f,
            float lineSpacing = 1.0f,
            bool border = false);

  void Begin();
  void End();
  /* The next two should only be called if we've declared we can do hardware clipping */
  virtual CVertexBuffer CreateVertexBuffer(const std::vector<SVertex>& vertices) const
  {
    assert(false);
    return CVertexBuffer();
  }
  virtual void DestroyVertexBuffer(CVertexBuffer& bufferHandle) const {}

  const std::string& GetFontIdent() const { return m_fontIdent; }

protected:
  explicit CGUIFontTTF(const std::string& fontIdent);

  enum class FontFace
  {
    Primary,
    Emoji,
    Symbols,
    Text,
  };

  struct Glyph
  {
    hb_glyph_info_t m_glyphInfo{};
    hb_glyph_position_t m_glyphPosition{};
    FontFace m_fontFace{FontFace::Primary};

    Glyph(const hb_glyph_info_t& glyphInfo,
          const hb_glyph_position_t& glyphPosition,
          FontFace fontFace)
      : m_glyphInfo(glyphInfo),
        m_glyphPosition(glyphPosition),
        m_fontFace(fontFace)
    {
    }
  };

  struct Character
  {
    short m_offsetX;
    short m_offsetY;
    float m_left;
    float m_top;
    float m_right;
    float m_bottom;
    float m_advance;
    FT_UInt m_glyphIndex;
    character_t m_glyphAndStyle;
  };

  struct RunInfo
  {
    unsigned int m_startOffset;
    unsigned int m_endOffset;
    hb_script_t m_script;
    FontFace m_fontFace;
  };

  void AddReference();
  void RemoveReference();

  std::vector<Glyph> GetHarfBuzzShapedGlyphs(std::span<const character_t> text);

  float GetTextWidthInternal(std::span<const character_t> text);
  float GetTextWidthInternal(std::span<const character_t> text, const std::vector<Glyph>& glyph);
  // Returns how many characters from the start of text fit into maxPixelWidth, without splitting
  // a cluster
  size_t GetFittingLengthInternal(std::span<const character_t> text, float maxPixelWidth);
  float GetCharWidthInternal(character_t ch);
  float GetTextHeight(float lineSpacing, int numLines) const;
  float GetTextBaseLine() const { return static_cast<float>(m_cellBaseLine); }
  float GetLineHeight(float lineSpacing) const;
  float GetFontHeight() const { return m_height; }

  void DrawTextInternal(CGraphicContext& context,
                        float x,
                        float y,
                        std::span<const KODI::UTILS::COLOR::Color> colors,
                        std::span<const character_t> text,
                        uint32_t alignment,
                        float maxPixelWidth,
                        bool hScrolling,
                        bool vScrolling,
                        float dx = 0.0f,
                        float dy = 0.0f,
                        bool shadow = false);

  float m_height{0.0f};

  // Stuff for pre-rendering for speed
  // silhouette: get emoji in the vertex color instead of their own colors
  Character* GetCharacter(character_t letter,
                          FT_UInt glyphIndex,
                          FontFace fontFace = FontFace::Primary,
                          bool silhouette = false);
  bool CacheCharacter(
      FT_UInt glyphIndex, uint32_t style, FontFace fontFace, bool silhouette, Character* ch);
  void RenderCharacter(CGraphicContext& context,
                       float posX,
                       float posY,
                       const Character* ch,
                       KODI::UTILS::COLOR::Color color,
                       bool roundX,
                       std::vector<SVertex>& vertices);
  void ClearCharacterCache();

  virtual std::unique_ptr<CTexture> ReallocTexture(unsigned int& newHeight) = 0;
  // pixels: RGBA, starting at (x1, y1)
  virtual bool CopyCharToTexture(const uint8_t* pixels,
                                 unsigned int pitch,
                                 unsigned int x1,
                                 unsigned int y1,
                                 unsigned int x2,
                                 unsigned int y2) = 0;
  virtual void DeleteHardwareTexture() = 0;

  // Fills RGBA pixels with transparent white, so that filtering at glyph edges keeps the color
  static void ClearTexturePixels(uint8_t* pixels, size_t size);
  // Clears newTexture and copies the glyphs of m_texture into it, converting them to RGBA if
  // m_texture is alpha only and newTexture is not
  void FillNewTexture(CTexture& newTexture) const;
  // Writes RGBA glyph pixels to m_texture, only their alpha if m_texture is alpha only
  void WriteCharPixels(const uint8_t* pixels,
                       unsigned int pitch,
                       unsigned int x1,
                       unsigned int y1,
                       unsigned int x2,
                       unsigned int y2);

  // modifying glyphs
  void SetGlyphStrength(FT_GlyphSlot slot, int glyphStrength);
  static void ObliqueGlyph(FT_GlyphSlot slot);

  std::unique_ptr<CTexture> m_texture; // texture that holds our rendered characters
  // m_texture is RGBA once it holds color glyphs, and alpha only before
  bool m_colorTexture{false};

  unsigned int m_textureWidth{0}; // width of our texture
  unsigned int m_textureHeight{0}; // height of our texture
  int m_posX{0}; // current position in the texture
  int m_posY{0};

  /*! \brief the height of each line in the texture.
   Accounts for spacing between lines to avoid characters overlapping.
   */
  unsigned int GetTextureLineHeight() const;
  unsigned int GetMaxFontHeight() const;

  KODI::UTILS::COLOR::Color m_color{KODI::UTILS::COLOR::NONE};

  std::vector<Character> m_char; // our characters

  // room for the first MAX_GLYPH_IDX glyphs of each style, allocated when the style is first used
  std::array<std::unique_ptr<Character*[]>, FONT_STYLES_COUNT> m_charquick;

  bool m_ellipseCached{false};
  float m_ellipsesWidth{0.0f}; // this is used every character (width of '.')

  unsigned int m_cellBaseLine{0};
  unsigned int m_cellHeight{0};
  unsigned int m_maxFontHeight{0};

  unsigned int m_nestedBeginCount{0}; // speedups

  // freetype stuff
  FT_Face m_face{nullptr};
  FT_Stroker m_stroker{nullptr};
  int m_borderRadius{0}; // in pixels, for glyphs without outlines to stroke

  hb_font_t* m_hbFont{nullptr};
  hb_buffer_t* m_hbBuffer{nullptr};
  std::vector<hb_script_t> m_scripts;
  std::vector<FontFace> m_fontFaces;
  std::vector<RunInfo> m_runs;

  // fallback for emoji the font has no glyphs for
  FT_Face m_emojiFace{nullptr};
  hb_font_t* m_hbEmojiFont{nullptr};

  FT_Face m_symbolsFace{nullptr};
  hb_font_t* m_hbSymbolsFont{nullptr};

  // Kodi's own font, for letters neither the font nor the emoji and symbol fonts have
  FT_Face m_textFace{nullptr};
  hb_font_t* m_hbTextFont{nullptr};

  float m_originX{0.0f};
  float m_originY{0.0f};

  unsigned int m_nTexture{0};

  struct CTranslatedVertices
  {
    float m_translateX;
    float m_translateY;
    float m_translateZ;
    float m_offsetX; // skews the "raw" mesh before applying UI matrix (useful for scrolling)
    float m_offsetY;
    bool m_vScrolling;
    const CVertexBuffer* m_vertexBuffer;
    CRect m_clip;
    CTranslatedVertices(float translateX,
                        float translateY,
                        float translateZ,
                        const CVertexBuffer* vertexBuffer,
                        const CRect& clip,
                        float offsetX,
                        float offsetY,
                        bool vScrolling)
      : m_translateX(translateX),
        m_translateY(translateY),
        m_translateZ(translateZ),
        m_offsetX(offsetX),
        m_offsetY(offsetY),
        m_vScrolling(vScrolling),
        m_vertexBuffer(vertexBuffer),
        m_clip(clip)
    {
    }

    CPoint GetPixelAlignmentOffset(const CGraphicContext& context) const;
  };
  std::vector<CTranslatedVertices> m_vertexTrans;
  std::vector<SVertex> m_vertex;

  float m_textureScaleX{0.0f};
  float m_textureScaleY{0.0f};

  const std::string m_fontIdent;
  std::vector<uint8_t>
      m_fontFileInMemory; // used only in some cases, see CFreeTypeLibrary::GetFont()

  CGUIFontCache<CGUIFontCacheStaticPosition, CGUIFontCacheStaticValue> m_staticCache;
  CGUIFontCache<CGUIFontCacheDynamicPosition, CGUIFontCacheDynamicValue> m_dynamicCache;

  CRenderSystemBase* m_renderSystem;

private:
  FT_Face GetFace(FontFace fontFace) const;
  static character_t GlyphAndStyle(FT_UInt glyphIndex,
                                   uint32_t style,
                                   FontFace fontFace,
                                   bool silhouette);
  float GetTabSpaceLength();

  virtual bool FirstBegin() = 0;
  virtual void LastEnd() = 0;
  CGUIFontTTF(const CGUIFontTTF&) = delete;
  CGUIFontTTF& operator=(const CGUIFontTTF&) = delete;
  int m_referenceCount{0};
};
