/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <sys/types.h>

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI::WINDOWING
{

//! The kinds of buffers a backend hands the pictures of a page over in
enum class PageBufferKind
{
  DMA_BUF, //!< DMA-BUF planes, Linux
  IOSURFACE, //!< an IOSurface, macOS
  D3D11_SHARED, //!< a shared Direct3D 11 texture, Windows
  CPU, //!< pixels in memory
};

//! The kinds of native views of a platform a backend hands a page over as
enum class NativeViewKind
{
  NSVIEW, //!< an NSView, macOS
  ANDROID_VIEW, //!< an android.view.View, as a JNI global reference
  HWND, //!< a window, Windows
  //! a DirectComposition visual the page layer holds, which the backend fills, Windows; see
  //! IPageLayer::GetNativeContainer()
  DCOMP_VISUAL,
};

//! How a window system shows Kodi's GUI above a page the platform shows
enum class TopLayerKind
{
  NONE,
  OPENGL, //!< an OpenGL or OpenGL ES 3 offscreen layer, see CWinSystemBase::BeginTopLayer()
  DIRECT3D11, //!< a Direct3D 11 swap chain with alpha above the page, see BeginTopLayer() too
};

struct PageBufferPlane
{
  int fd{-1};
  uint32_t offset{0};
  uint32_t pitch{0};
};

//! How the pixels of a page buffer are read; a page is SDR sRGB unless its engine says otherwise
struct PageBufferColor
{
  AVColorPrimaries primaries{AVCOL_PRI_BT709};
  AVColorTransferCharacteristic transfer{AVCOL_TRC_IEC61966_2_1};
  AVColorSpace matrix{AVCOL_SPC_RGB};
  bool fullRange{true};
};

/*!
 * \brief A picture of a page, handed to a page layer. It runs its release once, when it is
 * released or destroyed, whichever comes first; a moved-from buffer releases nothing.
 */
struct PageBuffer
{
  PageBuffer() = default;
  PageBuffer(const PageBuffer&) = delete;
  PageBuffer& operator=(const PageBuffer&) = delete;
  PageBuffer(PageBuffer&& other) noexcept { *this = std::move(other); }
  PageBuffer& operator=(PageBuffer&& other) noexcept
  {
    if (this == &other)
      return *this;
    Release();
    kind = other.kind;
    width = other.width;
    height = other.height;
    fourcc = other.fourcc;
    modifier = other.modifier;
    planeCount = other.planeCount;
    planes = other.planes;
    nativeHandle = other.nativeHandle;
    color = other.color;
    premultipliedAlpha = other.premultipliedAlpha;
    release = std::exchange(other.release, nullptr);
    return *this;
  }
  ~PageBuffer() { Release(); }

  void Release()
  {
    if (auto done = std::exchange(release, nullptr))
      done();
  }

  PageBufferKind kind{PageBufferKind::DMA_BUF};
  unsigned int width{0};
  unsigned int height{0};
  uint32_t fourcc{0}; //!< DRM format of DMA_BUF planes and CPU pixels
  uint64_t modifier{0}; //!< DRM format modifier of DMA_BUF planes
  unsigned int planeCount{0};
  std::array<PageBufferPlane, 4> planes{};
  void* nativeHandle{nullptr}; //!< the IOSurface, or the shared Direct3D 11 handle
  PageBufferColor color;
  bool premultipliedAlpha{true};
  std::function<void()> release;
};

//! What a backend hands over for a page: a native view of one kind, or buffers of these kinds
struct PageSource
{
  std::optional<NativeViewKind> nativeView;
  std::vector<PageBufferKind> buffers;
};

//! What the page layers of a window system take, and how they show a page
struct PageLayerCaps
{
  std::vector<NativeViewKind> nativeViews;
  std::vector<PageBufferKind> buffers;
  //! pages go on display planes of their own where the hardware has them; else Kodi composes them
  bool planes{false};
  //! the window system shows a page's video on Kodi's video layer beneath the page (path B)
  bool pageVideoOnVideoLayer{false};
  TopLayerKind topLayer{TopLayerKind::NONE};
  //! The page may stay shown while Kodi's active window is not a media window
  bool behindWindows{false};

  //! Whether a page layer takes what the source hands over
  bool Takes(const PageSource& source) const
  {
    if (source.nativeView)
      return std::find(nativeViews.begin(), nativeViews.end(), *source.nativeView) !=
             nativeViews.end();

    for (const PageBufferKind kind : source.buffers)
    {
      if (std::find(buffers.begin(), buffers.end(), kind) != buffers.end())
        return true;
    }
    return false;
  }
};

//! Where a backend best allocates the buffers it hands a page layer
struct PageAllocation
{
  std::string renderDevicePath; //!< the render node Kodi composes with
  dev_t scanoutDevice{0}; //!< the display device whose planes may show the buffers
  bool scanout{false}; //!< the buffers go on a display plane, so allocate them for scanout
};

/*!
 * \brief Takes the platform's input events in the window a page layer shows a native view in.
 * Called on the platform's UI thread.
 */
class IPageLayerInput
{
public:
  virtual ~IPageLayerInput() = default;

  //! A key event of the platform: an NSEvent*, or an android.view.KeyEvent as a JNI jobject.
  //! \return true if the page took it, false to leave it to Kodi
  virtual bool OnKey(const void* nativeEvent) = 0;

  //! A pointer or touch event of the platform, of the same kinds as for OnKey().
  //! \return true if the page took it
  virtual bool OnPointer(const void* nativeEvent) = 0;

  //! Whether the page takes pointer and touch input now. A platform that gives a whole gesture to
  //! the window it starts in asks before gestures start; the backend hands its view over again
  //! when the answer changes.
  virtual bool TakesPointer() const { return false; }
};

/*!
 * \brief The layer a shown view's page goes into, between Kodi's video layer and its GUI. The
 * window system shows it while a media window is active. Methods may be called on any thread.
 */
class IPageLayer
{
public:
  virtual ~IPageLayer() = default;

  //! Show this picture of the page from Kodi's next frame on; the picture before is released once
  //! it no longer shows.
  virtual void SetBuffer(PageBuffer buffer) = 0;

  //! Show the platform's view of the page, which the layer holds until another or nullptr comes;
  //! input in its window goes to \p input. Called on the platform's UI thread, it takes effect
  //! before it returns, so the input the layer held before is no longer used.
  virtual void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) = 0;

  /*!
   * \brief The container the backend puts the platform's view of the page into, for a kind of view
   * the window system composes itself: an IDCompositionVisual for NativeViewKind::DCOMP_VISUAL. The
   * backend names it in SetNativeView() once its page is in it, and nullptr there once it left.
   * \return nullptr for every other kind
   */
  virtual void* GetNativeContainer(NativeViewKind kind) { return nullptr; }

  //! Where the page is shown, in screen pixels.
  virtual void SetDestination(const CRect& screenPixels) = 0;

  virtual void SetVisible(bool visible) = 0;

  //! Re-evaluate the visibility conditions of a shown layer.
  virtual void UpdateVisibility() {}

  //! Called once a picture was presented, so that the engine draws the next: at the flip that
  //! showed it on a display plane, or with the GUI frame it was composed into.
  virtual void SetFrameCallback(std::function<void()> callback) = 0;

  virtual PageAllocation GetAllocation() const = 0;
};

} // namespace KODI::WINDOWING
