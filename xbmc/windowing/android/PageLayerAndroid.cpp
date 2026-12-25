/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageLayerAndroid.h"

#include "ServiceBroker.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/android/activity/JNIXBMCPageLayer.h"

#include <mutex>
#include <utility>

#include <android/native_window.h>

using namespace KODI::WINDOWING;

namespace
{
//! A page layer of Android; any thread, the work done on the UI thread.
class CPageLayerAndroid : public IPageLayer
{
public:
  explicit CPageLayerAndroid(jni::CJNIXBMCPageLayer layer) : m_layer(std::move(layer)) {}

  ~CPageLayerAndroid() override { m_layer.release(); }

  void SetBuffer(PageBuffer buffer) override {}

  void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) override
  {
    const jobject nativeView =
        kind == NativeViewKind::ANDROID_VIEW ? static_cast<jobject>(view) : nullptr;
    m_layer.setView(nativeView, nativeView ? input : nullptr);
  }

  void SetDestination(const CRect& screenPixels) override
  {
    const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
    if (info.iScreenWidth <= 0 || info.iScreenHeight <= 0)
      return;

    // the layer's window covers the display, whose size in pixels Kodi's screen need not have
    const float width = static_cast<float>(info.iScreenWidth);
    const float height = static_cast<float>(info.iScreenHeight);
    m_layer.place(screenPixels.x1 / width, screenPixels.y1 / height, screenPixels.Width() / width,
                  screenPixels.Height() / height);
  }

  void SetVisible(bool visible) override { m_layer.setVisible(visible); }

  // A native view draws its pictures itself.
  void SetFrameCallback(std::function<void()> callback) override {}

  PageAllocation GetAllocation() const override { return {}; }

private:
  jni::CJNIXBMCPageLayer m_layer;
};
} // unnamed namespace

CPageLayersAndroid::CPageLayersAndroid(TopLayerControl topLayer) : m_topLayer(std::move(topLayer))
{
}

PageLayerCaps CPageLayersAndroid::GetCaps() const
{
  PageLayerCaps caps;
  caps.nativeViews = {NativeViewKind::ANDROID_VIEW};
  caps.topLayer = TopLayerKind::OPENGL;
  return caps;
}

std::shared_ptr<IPageLayer> CPageLayersAndroid::Create(const PageSource& source)
{
  if (!GetCaps().Takes(source))
    return nullptr;

  jni::CJNIXBMCPageLayer layer = jni::CJNIXBMCPageLayer::Create();
  if (!layer)
    return nullptr;
  return std::make_shared<CPageLayerAndroid>(std::move(layer));
}

void CPageLayersAndroid::SetTopLayerWindow(ANativeWindow* window)
{
  std::unique_lock lock(m_topLayerSection);
  if (m_topLayer)
    m_topLayer(window);
  else if (window)
    ANativeWindow_release(window);
}

void CPageLayersAndroid::Detach()
{
  std::unique_lock lock(m_topLayerSection);
  m_topLayer = nullptr;
}
