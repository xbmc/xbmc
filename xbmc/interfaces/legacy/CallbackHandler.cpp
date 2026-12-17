/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CallbackHandler.h"

#include "AddonUtils.h"
#include "commons/Exception.h"
#include "utils/log.h"

#include <deque>
#include <map>
#include <mutex>

namespace XBMCAddon
{
  class AsyncCallbackMessage : public AddonClass
  {
  public:
    AddonClass::Ref<Callback> cb;
    AddonClass::Ref<RetardedAsyncCallbackHandler> handler;
    AsyncCallbackMessage(Callback* _cb, RetardedAsyncCallbackHandler* _handler) :
      cb(_cb), handler(_handler) { XBMC_TRACE; }
  };

  //********************************************************************
  // This holds the callback messages which will be executed. It doesn't
  //  seem to work correctly with the Ref object so we'll go with Ref*'s
  using CallbackQueue = std::deque<AddonClass::Ref<AsyncCallbackMessage>>;
  // One queue per thread that executes callbacks, by the queueKey of its handlers
  using CallbackQueues = std::map<const void*, CallbackQueue>;
  //********************************************************************

  static CCriticalSection critSection;
  static CallbackQueues g_callQueues;
  static bool g_callQueueClosed = false;

  void RetardedAsyncCallbackHandler::invokeCallback(Callback* cb)
  {
    XBMC_TRACE;
    std::unique_lock lock(critSection);
    if (g_callQueueClosed)
    {
      // Nothing runs callbacks any more, so let the callback go
      AddonClass::Ref<Callback> discard(cb);
      return;
    }
    g_callQueues[queueKey()].push_back(new AsyncCallbackMessage(cb, this));
  }

  void RetardedAsyncCallbackHandler::makePendingCalls(const void* queueKey)
  {
    XBMC_TRACE;
    std::unique_lock lock(critSection);
    CallbackQueues::iterator queue = g_callQueues.find(queueKey);
    while (queue != g_callQueues.end() && !queue->second.empty())
    {
      // remove it from the queue. No matter what we're done with
      //  this. Even if it doesn't execute for some reason.
      AddonClass::Ref<AsyncCallbackMessage> p(queue->second.front());
      queue->second.pop_front();

      // only call when we are in the right thread state. The queue is this
      //  thread's own, so otherwise the object has gone since the message
      //  was queued, and the message with it
      if(p->handler->isStateOk(p->cb->getObject()))
      {
        // we need to release the critSection lock prior to grabbing the
        //  lock on the object. Not doing so results in deadlocks. We no
        //  longer are accessing the queue so it's fine to do this now
        {
          XBMCAddonUtils::InvertSingleLockGuard unlock(lock);

          // make sure the object is not deallocating

          // we need to grab the object lock to see if the object of the call
          //  is deallocating. holding this lock should prevent it from
          //  deallocating during the execution of this call.
#ifdef ENABLE_XBMC_TRACE_API
          CLog::Log(LOGDEBUG, "{}NEWADDON executing callback 0x{:x}", _tg.getSpaces(),
                    (long)(p->cb.get()));
#endif
          AddonClass* obj = (p->cb->getObject());
          AddonClass::Ref<AddonClass> ref(obj);
          std::unique_lock lock2(*obj);
          if (!p->cb->getObject()->isDeallocating())
          {
            try
            {
              // need to make the call
              p->cb->executeCallback();
            }
            catch (XbmcCommons::Exception& e) { e.LogThrowMessage(); }
            catch (...)
            {
              CLog::Log(LOGERROR, "Unknown exception while executing callback {:#x}",
                        reinterpret_cast<int64_t>(p->cb.get()));
            }
          }
        }

        // since the state of the iterator may have been corrupted by
        //  the changing state of the list from another thread during
        //  the releasing of the lock in the immediately preceding
        //  codeblock, we need to reset it before continuing the loop
        queue = g_callQueues.find(queueKey);
      }
    }
    if (queue != g_callQueues.end())
      g_callQueues.erase(queue);
  }

  void RetardedAsyncCallbackHandler::clearAllPendingCalls()
  {
    XBMC_TRACE;
    CallbackQueues pending;
    {
      std::unique_lock lock(critSection);
      g_callQueueClosed = true;
      pending.swap(g_callQueues);
    }
    // Released here, outside the lock: releasing a message can release its
    // callback and handler.
  }

  void RetardedAsyncCallbackHandler::clearPendingCalls(void* userData)
  {
    XBMC_TRACE;
    std::unique_lock lock(critSection);
    CallbackQueues::iterator queue = g_callQueues.begin();
    while (queue != g_callQueues.end())
    {
      CallbackQueue& messages = queue->second;
      CallbackQueue::iterator iter = messages.begin();
      while (iter != messages.end())
      {
        AddonClass::Ref<AsyncCallbackMessage> p(*iter);

        if (p->handler->shouldRemoveCallback(p->cb->getObject(), userData))
        {
#ifdef ENABLE_XBMC_TRACE_API
          CLog::Log(LOGDEBUG,
                    "{}NEWADDON removing callback 0x{:x} for PyThreadState 0x{:x} from queue",
                    _tg.getSpaces(), (long)(p->cb.get()), (long)userData);
#endif
          iter = messages.erase(iter);
        }
        else
          ++iter;
      }

      if (messages.empty())
        queue = g_callQueues.erase(queue);
      else
        ++queue;
    }
  }
}

