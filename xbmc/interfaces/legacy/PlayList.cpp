/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayList.h"

#include "AddonUtils.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "LanguageHook.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "playlists/PlayListFactory.h"
#include "playlists/PlayListFileItemClassify.h"
#include "utils/URIUtils.h"

using namespace KODI;

namespace XBMCAddon
{
  namespace xbmc
  {
    //! @todo need a means to check for a valid construction
    //!  either by throwing an exception or by an "isValid" check
    PlayList::PlayList(int playList) :
      iPlayList(playList), pPlayList(NULL)
    {
      // we do not create our own playlist, just using the ones from playlistplayer
      if (PLAYLIST::Id{iPlayList} != PLAYLIST::Id::TYPE_MUSIC &&
          PLAYLIST::Id{iPlayList} != PLAYLIST::Id::TYPE_VIDEO)
        throw PlayListException("PlayList does not exist");

      pPlayList = &CServiceBroker::GetPlaylistPlayer().GetPlaylist(PLAYLIST::Id{playList});
      iPlayList = playList;
    }

    PlayList::~PlayList() = default;

    void PlayList::add(const String& url, XBMCAddon::xbmcgui::ListItem* listitem, int index)
    {
      CFileItemList items;

      if (listitem != NULL)
      {
        // an optional listitem was passed
        // set m_strPath to the passed url
        listitem->setPath(url);

        items.Add(listitem->item);
      }
      else
      {
        CFileItemPtr item(new CFileItem(url, false));
        item->SetLabel(url);

        items.Add(item);
      }

      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      pPlayList->Insert(items, index);
    }

    bool PlayList::load(const char* cFileName)
    {
      CFileItem item{cFileName, cFileName};

      if (PLAYLIST::IsPlayList(item))
      {
        // load playlist and copy al items to existing playlist

        // load a playlist like .m3u, .pls
        // first get correct factory to load playlist
        std::unique_ptr<PLAYLIST::CPlayList> pPlayList(PLAYLIST::CPlayListFactory::Create(item));
        if (nullptr != pPlayList)
        {
          // load it
          if (!pPlayList->Load(item.GetPath()))
            //hmmm unable to load playlist?
            return false;

          {
            const XBMCAddonUtils::PlayingItemLock lock(languageHook);
            // clear current playlist
            CServiceBroker::GetPlaylistPlayer().ClearPlaylist(PLAYLIST::Id{this->iPlayList}, false);

            // add each item of the playlist to the playlistplayer
            for (int i = 0; i < pPlayList->size(); ++i)
            {
              CFileItemPtr playListItem = (*pPlayList)[i];
              if (playListItem->GetLabel().empty())
                playListItem->SetLabel(URIUtils::GetFileName(playListItem->GetPath()));

              this->pPlayList->Add(playListItem);
            }
          }

          // the main thread draws the playlist window, so it has to refresh it too
          // not a TMSG_GUI_MESSAGE, those wait while a script is being stopped
          MESSAGING::ThreadMessageCallback refresh{
              [](void*)
              {
                CGUIMessage msg(GUI_MSG_PLAYLIST_CHANGED, 0, 0);
                CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);
              },
              nullptr};
          DelayedCallGuard dg(languageHook);
          CServiceBroker::GetAppMessenger()->SendMsg(TMSG_CALLBACK, -1, -1, &refresh);
        }
      }
      else
        // filename is not a valid playlist
        throw PlayListException("Not a valid playlist");

      return true;
    }

    void PlayList::remove(const char* filename)
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      pPlayList->Remove(filename);
    }

    void PlayList::clear()
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      pPlayList->Clear();
    }

    int PlayList::size()
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      return pPlayList->size();
    }

    void PlayList::shuffle()
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      pPlayList->Shuffle();
    }

    void PlayList::unshuffle()
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      pPlayList->UnShuffle();
    }

    int PlayList::getposition()
    {
      return CServiceBroker::GetPlaylistPlayer().GetCurrentItemIdx();
    }

    XBMCAddon::xbmcgui::ListItem* PlayList::operator [](long i)
    {
      const XBMCAddonUtils::PlayingItemLock lock(languageHook);
      int iPlayListSize = pPlayList->size();

      long pos = i;
      if (pos < 0) pos += iPlayListSize;

      if (pos < 0 || pos >= iPlayListSize)
        throw PlayListException("array out of bound");

      CFileItemPtr ptr((*pPlayList)[pos]);

      return new XBMCAddon::xbmcgui::ListItem(ptr);
    }
  }
}

