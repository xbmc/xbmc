/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "media/MediaType.h"
#include "video/VideoInfoTag.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI;

namespace
{
std::shared_ptr<CFileItem> LibraryMovie()
{
  auto item{std::make_shared<CFileItem>("videodb://movies/titles/1", false)};
  item->GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::MOVIE);
  item->GetVideoInfoTag()->m_iDbId = 1;
  return item;
}
} // namespace

TEST(TestListItemCan, AnswersForTheItem)
{
  CGUIInfoManager infoManager;
  const auto movie{LibraryMovie()};
  const auto plugin{std::make_shared<CFileItem>("plugin://plugin.video.example/1", false)};
  plugin->GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::MOVIE);

  EXPECT_TRUE(infoManager.EvaluateBool("ListItem.Can(UserRating)", 0, movie));
  EXPECT_FALSE(infoManager.EvaluateBool("ListItem.Can(UserRating)", 0, plugin));
  EXPECT_FALSE(infoManager.EvaluateBool("ListItem.Can(ScanNewContent)", 0, movie));
}

TEST(TestListItemCan, IsFalseWithoutAKnownCapability)
{
  CGUIInfoManager infoManager;
  const auto movie{LibraryMovie()};

  EXPECT_FALSE(infoManager.EvaluateBool("ListItem.Can(Nonsense)", 0, movie));
  EXPECT_FALSE(infoManager.EvaluateBool("ListItem.Can", 0, movie));
}
