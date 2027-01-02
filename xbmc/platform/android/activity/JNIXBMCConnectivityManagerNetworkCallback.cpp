/*
 *  Copyright (C) 2012-2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JNIXBMCConnectivityManagerNetworkCallback.h"

#include "CompileInfo.h"
#include "threads/SharedSection.h"

#include <mutex>
#include <shared_mutex>

#include <androidjni/Context.h>
#include <androidjni/jutils-details.hpp>

using namespace jni;

namespace
{

static std::string className =
    std::string(CCompileInfo::GetClass()) + "/interfaces/XBMCConnectivityManagerNetworkCallback";

// Held shared while a callback runs. Never destroyed, as a callback can come during exit.
CSharedSection& CallbackSection()
{
  static CSharedSection* section = new CSharedSection;
  return *section;
}

} // namespace

CJNIXBMCConnectivityManagerNetworkCallback::CJNIXBMCConnectivityManagerNetworkCallback()
  : CJNIBase(className)
{
  m_object = new_object(CJNIContext::getClassLoader().loadClass(ToDotClassName(className)));
  m_object.setGlobal();

  add_instance(m_object, this);
}

CJNIXBMCConnectivityManagerNetworkCallback::~CJNIXBMCConnectivityManagerNetworkCallback()
{
  remove_instance(this);
}

void CJNIXBMCConnectivityManagerNetworkCallback::DetachCallbacks()
{
  std::unique_lock lock(CallbackSection());
  remove_instance(this);
}

void CJNIXBMCConnectivityManagerNetworkCallback::RegisterNatives(JNIEnv* env)
{
  jclass cClass = env->FindClass(className.c_str());
  if (cClass)
  {
    JNINativeMethod methods[] = {
        {"_onAvailable", "(Landroid/net/Network;)V",
         reinterpret_cast<void*>(&CJNIXBMCConnectivityManagerNetworkCallback::_onAvailable)},
        {"_onLost", "(Landroid/net/Network;)V",
         reinterpret_cast<void*>(&CJNIXBMCConnectivityManagerNetworkCallback::_onLost)},
        {"_onLinkPropertiesChanged", "(Landroid/net/Network;Landroid/net/LinkProperties;)V",
         reinterpret_cast<void*>(
             &CJNIXBMCConnectivityManagerNetworkCallback::_onLinkPropertiesChanged)},
    };

    env->RegisterNatives(cClass, methods, sizeof(methods) / sizeof(methods[0]));
  }
}

void CJNIXBMCConnectivityManagerNetworkCallback::_onAvailable(JNIEnv* env,
                                                              jobject thiz,
                                                              jobject network)
{
  std::shared_lock lock(CallbackSection());
  CJNIXBMCConnectivityManagerNetworkCallback* inst = find_instance(thiz);
  if (inst)
    inst->onAvailable(CJNINetwork(jhobject::fromJNI(network)));
}

void CJNIXBMCConnectivityManagerNetworkCallback::_onLost(JNIEnv* env, jobject thiz, jobject network)
{
  std::shared_lock lock(CallbackSection());
  CJNIXBMCConnectivityManagerNetworkCallback* inst = find_instance(thiz);
  if (inst)
    inst->onLost(CJNINetwork(jhobject::fromJNI(network)));
}

void CJNIXBMCConnectivityManagerNetworkCallback::_onLinkPropertiesChanged(JNIEnv* env,
                                                                          jobject thiz,
                                                                          jobject network,
                                                                          jobject linkProperties)
{
  std::shared_lock lock(CallbackSection());
  CJNIXBMCConnectivityManagerNetworkCallback* inst = find_instance(thiz);
  if (inst)
    inst->onLinkPropertiesChanged(CJNINetwork(jhobject::fromJNI(network)),
                                  CJNILinkProperties(jhobject::fromJNI(linkProperties)));
}
