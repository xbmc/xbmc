/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/XBMC_keyboard.h"
#include "input/mouse/MouseTypes.h"
#include "utils/Geometry.h"

#include <cstdint>
#include <memory>
#include <string>

extern "C"
{
#include <libavutil/pixfmt.h>
}

class CVideoBuffer;

namespace KODI
{
namespace WEB
{

enum class WebNavigation
{
  BACK,
  FORWARD,
  RELOAD,
  STOP,
};

enum class WebViewError
{
  LOAD_FAILED,
  TLS_FAILED,
  ENGINE_CRASHED,
  UNRESPONSIVE,
  CONFIG_FAILED,
};

enum class WebFilterListStage
{
  CONVERT,
  COMPILE,
};

enum class WebCapability
{
  //! Kodi's windowing shows the frames the host hands over
  VIEW_FRAMES,
  //! a keyboard to type into a page with is attached
  PHYSICAL_KEYBOARD,
  //! the running engine hands the video of its pages to Kodi's video path
  VIDEO_ON_PLANE,
};

struct WebOutputMode
{
  int32_t width{0};
  int32_t height{0};
  int32_t refreshMilliHz{0};
};

/*!
 * \brief What the focused page tells about its text input: the text around
 * the caret, whether Kodi may show it, and the caret rectangle in the view's
 * pixels
 */
struct TextInputState
{
  std::string surrounding;
  bool hidden{false};
  int32_t caretX{0};
  int32_t caretY{0};
  int32_t caretWidth{0};
  int32_t caretHeight{0};
};

/*!
 * \brief Receives what the web engine and its views do. All methods run on
 * one thread of the host.
 */
class IWebHostObserver
{
public:
  virtual ~IWebHostObserver() = default;

  virtual void OnEngineReady() = 0;

  /*!
   * \brief The engine ended, or could not be started; description tells
   * how a started one ended
   */
  virtual void OnEngineExited(bool started, const std::string& description) = 0;

  virtual void OnViewCreated(const std::string& profile) = 0;
  virtual void OnViewUnavailable(const std::string& profile, const std::string& message) = 0;
  virtual void OnViewDestroyed(const std::string& profile) = 0;

  /*!
   * \brief The view shows new content; the observer takes over one reference
   * to the frame
   */
  virtual void OnViewFrame(const std::string& profile, CVideoBuffer* frame) = 0;
  virtual void OnViewUnmapped(const std::string& profile) = 0;

  /*!
   * \brief The view hands over no frame any more; it stays until it is closed
   */
  virtual void OnViewLost(const std::string& profile) = 0;

  virtual void OnViewUrl(const std::string& profile, const std::string& url) = 0;
  virtual void OnViewTitle(const std::string& profile, const std::string& title) = 0;
  virtual void OnViewProgress(const std::string& profile, uint32_t percent) = 0;
  virtual void OnViewNavigationState(const std::string& profile,
                                     bool canGoBack,
                                     bool canGoForward) = 0;
  virtual void OnViewError(const std::string& profile,
                           WebViewError code,
                           const std::string& message) = 0;
  virtual void OnViewExit(const std::string& profile) = 0;
  virtual void OnViewMediaState(const std::string& profile,
                                bool video,
                                bool audio,
                                bool paused) = 0;

  virtual void OnFilterListPrepared(const std::string& name, bool prepared) = 0;
  virtual void OnFilterListProgress(const std::string& name,
                                    WebFilterListStage stage,
                                    uint32_t done,
                                    uint32_t total) = 0;
  virtual void OnProfileCleared(const std::string& profile) = 0;

  virtual void OnTextInputEnabled(const TextInputState& state) = 0;
  virtual void OnTextInputUpdated(const TextInputState& state) = 0;
  virtual void OnTextInputDisabled() = 0;
  virtual void OnTextFieldActivated(const std::string& profile, const std::string& text) = 0;
};

struct WebVideoFormat
{
  uint32_t parN{1};
  uint32_t parD{1};
  AVColorSpace colorSpace{AVCOL_SPC_UNSPECIFIED};
  bool fullRange{false};
  AVColorPrimaries primaries{AVCOL_PRI_UNSPECIFIED};
  AVColorTransferCharacteristic transfer{AVCOL_TRC_UNSPECIFIED};
};

/*!
 * \brief Receives the frames of the web client's video
 */
class IWebVideoObserver
{
public:
  virtual ~IWebVideoObserver() = default;

  /*!
   * \brief A frame is due; the observer takes over one reference to it
   */
  virtual void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) = 0;

  /*!
   * \brief The video has ended, as the sink of its last frame said so or
   * closed, and shows nothing until its next frame
   */
  virtual void OnWebVideoClear() = 0;

  /*!
   * \brief Where on the view the video shows, in the view's pixels; an empty
   * rectangle leaves the placement to the renderer
   */
  virtual void OnWebVideoRect(const CRect& rect) = 0;
};

/*!
 * \brief Shows a page above its video while the video is on Kodi's video
 * path. All methods may be called on any thread.
 */
class IWebPresenter
{
public:
  virtual ~IWebPresenter() = default;

  /*!
   * \brief Show the page from the next flip on; takes over the caller's
   * reference to the page
   */
  virtual void SetPage(CVideoBuffer* page) = 0;

  /*!
   * \brief Forget a page not yet shown once the video path shows a page
   */
  virtual void ClearPage() = 0;

  /*!
   * \brief Show the video at a rectangle of the page, in the page's pixels; an
   * empty one is the whole page
   */
  virtual void SetVideoRect(const CRect& rect) = 0;

  /*!
   * \brief Where the page is shown, in screen pixels; empty while nothing is
   */
  virtual CRect PageRect() = 0;

  /*!
   * \brief Whether a page could not be shown above its video
   */
  virtual bool LacksPagePlane() const = 0;
};

/*!
 * \brief A web engine and what carries its views to Kodi. Views are named by
 * their profile. The methods may be called on any thread; the engine, video
 * and capability methods are not serialised by the host, CWebClientManager
 * calls them under its lock.
 */
class IWebHost
{
public:
  virtual ~IWebHost() = default;

  virtual bool Start(IWebHostObserver& observer, const WebOutputMode& mode) = 0;
  virtual void Stop() = 0;
  virtual bool HasCapability(WebCapability capability) const = 0;

  /*!
   * \brief Whether a string can name a profile, a file of a view or a shared
   * content filter list
   */
  virtual bool IsValidName(const std::string& name) const = 0;

  /*!
   * \brief Start the engine; pages load a CDM from cdmDirectory unless it is
   * empty
   */
  virtual void StartEngine(const std::string& cdmDirectory) = 0;
  virtual void StopEngine() = 0;

  /*!
   * \brief Whether an engine started now would show the video of its pages
   * another way than the engine started last
   */
  virtual bool EngineOutdated() const = 0;

  /*!
   * \brief Ask the engine for a view of the profile; a request made while no
   * engine is connected is dropped, and the engine's exit ends it
   */
  virtual void WantView(const std::string& profile, const std::string& uplink) = 0;
  virtual void CloseView(const std::string& profile) = 0;

  /*!
   * \brief Have the engine discard what the pages of a profile stored;
   * OnProfileCleared() follows once it has
   */
  virtual void ClearProfile(const std::string& profile) = 0;

  // configuration of a view before it loads its first page
  virtual void SetUserAgent(const std::string& profile, const std::string& userAgent) = 0;
  virtual void SetViewport(const std::string& profile, uint32_t width, uint32_t height) = 0;
  virtual void SetSoftwareVideoDecoding(const std::string& profile, bool allowed) = 0;

  /*!
   * \brief Give a view a script or filter; false if the file could not be
   * opened, and the engine does not get it
   */
  virtual bool AddUserScript(const std::string& profile,
                             const std::string& name,
                             const std::string& path) = 0;
  virtual bool AddContentFilter(const std::string& profile,
                                const std::string& name,
                                const std::string& path) = 0;
  virtual void AddContentFilterList(const std::string& profile, const std::string& name) = 0;

  /*!
   * \brief Keep a shared content filter list, in Adblock Plus syntax, for the
   * engine; an empty path drops the list
   */
  virtual void SetContentFilterList(const std::string& name, const std::string& path) = 0;
  virtual void SetLayoutDirection(bool rightToLeft) = 0;

  virtual void LoadUrl(const std::string& profile, const std::string& url) = 0;
  virtual void Navigate(const std::string& profile, WebNavigation action) = 0;
  virtual void SetActive(const std::string& profile, bool active) = 0;

  virtual void SetOutputMode(const WebOutputMode& mode) = 0;

  /*!
   * \brief A display refresh has passed
   */
  virtual void FrameDone() = 0;

  /*!
   * \brief Another buffer of the content of a frame the host handed over;
   * the caller gets one reference to it
   */
  virtual CVideoBuffer* ShareFrame(CVideoBuffer* frame) = 0;

  // input to the active view, positions in the view's pixels
  virtual void Key(const XBMC_keysym& key, bool pressed) = 0;
  virtual void PointerMotion(int32_t x, int32_t y) = 0;
  virtual void PointerButton(MOUSE::BUTTON_ID button, bool pressed) = 0;
  virtual void PointerAxis(int32_t value120) = 0;
  virtual void PointerScroll(int32_t x, int32_t y, int32_t pixels) = 0;
  virtual void PointerLeave() = 0;
  virtual void TouchDown(int32_t id, int32_t x, int32_t y) = 0;
  virtual void TouchMotion(int32_t id, int32_t x, int32_t y) = 0;
  virtual void TouchUp(int32_t id) = 0;
  virtual void TouchFrame() = 0;
  virtual void TouchCancel() = 0;

  /*!
   * \brief Replace the text of the focused text field
   */
  virtual void TextInputCommit(const std::string& text) = 0;

  /*!
   * \brief Send the frames of pages' video to the observer, none with nullptr
   */
  virtual void SetVideoObserver(IWebVideoObserver* observer) = 0;

  /*!
   * \brief Pages draw their video themselves from now on
   */
  virtual void DeclineVideo() = 0;

  /*!
   * \brief What shows a page above its video, or nullptr where the video of
   * pages does not go to Kodi's video path
   */
  virtual std::shared_ptr<IWebPresenter> CreatePresenter() = 0;
};

/*!
 * \brief The web host of this build
 */
std::unique_ptr<IWebHost> CreateWebHost();

} // namespace WEB
} // namespace KODI
