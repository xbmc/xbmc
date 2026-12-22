/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "WebPlayerKeyboard.h"
#include "WebPlayerMedia.h"
#include "WebPlayerViewOwner.h"
#include "WebPlayerVisibility.h"
#include "cores/IPlayer.h"
#include "guilib/DispResource.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "web/IWebKeyPolicy.h"
#include "web/IWebPageVideo.h"
#include "web/WebKeyRouter.h"
#include "web/WebPageGeometry.h"
#include "web/WebTypes.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CFileItem;
class CGUIDialogProgress;
class CProcessInfo;

namespace PVR
{
class CPVRGUIHbbTVApplication;
}

namespace KODI::WEB
{
class CWebViewManager;

/*!
 * \brief Plays a web page, such as a web app's: a page view of the web view layer loads the
 * item's URL, and the window system shows it in its page layer while the fullscreen web window is
 * the media window. Kodi's view settings place the page as a picture of the viewport it is written
 * for, else of the screen. The pages of a web app that says they are HbbTV applications run as one
 * without a broadcast, which takes their keys.
 */
class CWebPlayer : public IPlayer,
                   public IRenderLoop,
                   private IWebKeyPolicy,
                   private IWebPlayerView
{
public:
  explicit CWebPlayer(IPlayerCallback& callback);
  ~CWebPlayer() override;

  // implementation of IPlayer
  bool OpenFile(const CFileItem& file, const CPlayerOptions& options) override;
  bool CloseFile(bool reopen = false) override;
  bool IsPlaying() const override { return m_playing; }
  bool CanPause() const override { return false; }
  void Pause() override {}
  bool HasVideo() const override { return false; }
  bool HasAudio() const override { return false; }
  bool CanSeek() const override { return false; }
  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false) override {}
  void SetSpeed(float speed) override {}
  void SetRenderViewMode(int mode, float par, float shift, bool stretch) override;
  float GetRenderAspectRatio() const override;
  void GetRects(CRect& source, CRect& dest, CRect& view) const override;
  bool Supports(ERENDERFEATURE feature) const override;
  CVideoSettings GetVideoSettings() const override;
  void SetVideoSettings(CVideoSettings& settings) override;
  bool OnAction(const CAction& action) override;

  // implementation of IRenderLoop
  void FrameMove() override;

  //! What the media of the page hold, as reported since the play started
  WebMediaState GetPageMedia() const { return m_media.GetReported(); }

  //! The page's video showed pictures on Kodi's video layer at the last frame; on any thread
  bool ShowsPageVideo() const;

  //! Ask the engine to pause or resume the page's media, on the application thread; false if the
  //! play has no view or the engine has no such request, see IWebBackend::SetViewMediaPaused()
  bool RequestPageMediaPaused(bool paused);

private:
  // implementation of IWebPlayerView
  void OnViewCreated(WebViewId view) override;
  void OnViewEnded(bool error) override;
  WebKeyTarget OnViewKey(const WebKey& key, bool down, bool repeat) override;
  void OnViewKeyHeld() override;
  void OnViewTextField(const std::optional<WebTextField>& field) override;
  void OnViewMediaState(const WebMediaState& state) override;

  // implementation of IWebKeyPolicy
  bool KodiTakesKeys() const override;
  bool PageWantsKey(const WebKey& key) const override;
  bool PageHasTextFocus() const override;
  bool KeepsPress(const WebKey& key, bool pageWantsKey) const override { return false; }
  void OnKeyHeld(const WebKey& key) override {}
  bool DeliverKey(const WebKey& key, bool down, bool keptPress) override;

  //! The focused field of the page, which Kodi's keyboard may edit while no keyboard to type on is
  //! attached; nothing otherwise
  std::optional<WebTextField> FieldForKeyboard() const;
  void OpenKeyboard(const WebTextField& field);

  //! Where the page takes the pointer, in Kodi's GUI coordinates; on the render thread
  std::optional<CRect> PointerArea() const;
  void Start();
  void PlacePage();
  void UpdateVideoInfo();
  void UpdateVisibility();
  void ShowView(bool shown);
  bool AwaitContentFilterLists(const std::vector<std::string>& lists);
  void EndContentFilterListWait();
  void PrepareCdm(const std::string& profile, const WebViewSetup& setup);

  std::unique_ptr<CProcessInfo> m_processInfo;
  CWebPlayerMedia m_media;
  std::shared_ptr<CWebViewManager> m_manager;
  std::shared_ptr<PVR::CPVRGUIHbbTVApplication> m_hbbtv;
  std::shared_ptr<CWebPlayerViewOwner> m_owner;
  std::atomic<WebViewId> m_view{INVALID_WEB_VIEW};
  CWebPageGeometry m_pageGeometry;
  unsigned int m_viewportWidth{0};
  unsigned int m_viewportHeight{0};
  //! the page's size and where it is in screen pixels, placed on the render thread
  mutable CCriticalSection m_pageSection;
  CSize m_pageSize;
  CRect m_pageRect;
  //! what the stream information tells, on the render thread
  std::optional<WebVideoPicture> m_videoPicture;
  std::atomic<bool> m_showsPageVideo{false};
  std::string m_url;
  std::unique_ptr<CFileItem> m_item;
  CPlayerOptions m_options;
  std::atomic<bool> m_playing{false};
  //! a view ending while OpenFile() runs makes the open fail
  CCriticalSection m_playLock;
  bool m_opening{false};
  bool m_openFailed{false};
  bool m_closedWhileOpening{false};
  bool m_startWhenOpen{false};
  CGUIDialogProgress* m_filterDialog{nullptr};
  CWebPlayerVisibility m_visibility{[this](bool shown) { ShowView(shown); }};
  CWebKeyRouter m_keyRouter{*this};
  std::shared_ptr<CWebPlayerKeyboard> m_keyboard;
  static constexpr int NO_KEYBOARD_KEY = -1;
  //! Select, whose release opens Kodi's keyboard, so that the keyboard sees nothing of it
  std::atomic<int> m_keyboardKey{NO_KEYBOARD_KEY};
};

} // namespace KODI::WEB
